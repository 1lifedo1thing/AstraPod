/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * An index of the documents, images and videos on the player.
 *
 * Nothing else indexes them. The tag database knows about audio and nothing
 * but audio, so a flat "every document on the device" list has no existing
 * source to read -- which is why this walks the disk itself.
 *
 * One walk produces all three lists. Classifying a file is a lookup on its
 * extension (filetype_get_attr()), so having found a file it is as cheap to
 * ask every question as one; walking again would repeat the only expensive
 * part. An .mp4 is the exception: it is a video only if it holds a track of
 * moving video, so each is opened to look. The same walk keeps the book index
 * (book_index.c) current, handing it each book with the size and time its
 * directory entry already gave, and the video index (video_index.c) each
 * video.
 *
 * The lists are plain text, one path per line, written to a .tmp and renamed
 * only on a completed walk -- so an interrupted one leaves the previous list
 * standing rather than a partial one that reads as the whole truth.
 *
 * Why this is not a normal bg_task
 * --------------------------------
 * bg_task's staleness rule is the database's entry count (see bg_task.c), and
 * that does not move when a .txt or a .jpg appears. So this uses the
 * .request-only shape -- the same one the tag database itself uses -- and
 * supplies its own triggers: the maintenance menu's Rescan row, a USB session
 * (the one moment files reliably change), and having no index at all at
 * startup. It takes its turn on the shared background thread through a tick of
 * its own, after the ranked tasks.
 *
 * Parts, in order:
 *   - the lists on disk
 *   - the walk
 *   - the tick, and what wakes it
 ****************************************************************************/

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include "config.h"
#include "system/library_files.h"
#include "system.h"
#include "kernel.h"
#include "lang.h"
#include "file.h"
#include "dir.h"
#include "fs_attr.h"
#include "rbpaths.h"
#include "usb.h"
#include "core_alloc.h"
#include "database/tagcache.h"
#include "system/bg_task.h"
#include "ui/motion_schedule.h"
#include "system/debug_log.h"
#include "files/filetypes.h"
#include "files/path_list.h"
#include "files/book_index.h"
#include "files/video_index.h"
#include "metadata/art_cache.h"     /* new covers want a pass */
#include "metadata/video_art.h"
#include "files/photo_folders.h"
#include "file_index.h"

/* By enum flat_kind */
static const char * const fi_files[] = {
    LIB_DOCUMENTS_FILE, LIB_IMAGES_FILE, LIB_VIDEOS_FILE,
};

/* Deepest nesting the walk will follow. Recursion here costs stack, and the
 * thread's is modest; anything filed deeper than this is almost certainly not
 * a document someone means to browse. */
#define FILE_INDEX_MAX_DEPTH 12

/* Set when something has happened that the lists would not reflect. */
static volatile bool fi_wants_scan;
static volatile bool fi_abort;
static volatile bool fi_busy;

/* The walk's output lists, by enum flat_kind. path_list owns the
 * .tmp-and-rename publishing, and the line accounting with it. */
static struct path_list_writer fi_lists[FLAT_KINDS];

/* One path buffer, reused down the recursion rather than one per level:
 * MAX_PATH per frame times the depth limit is far more stack than the thread
 * has. The walk appends to it and truncates on the way back out. */
static char fi_path[MAX_PATH];

bool file_index_is_busy(void)
{
    return fi_busy;
}

const char *file_index_state(void)
{
    if (fi_busy)
        return str(LANG_BG_STATE_SCANNING);
    if (fi_wants_scan)
        return str(LANG_BG_STATE_WAITING);
    return str(LANG_BG_STATE_IDLE);
}

/* The writers keep their line counts past the close, so these are the last
 * pass's totals once it has finished and its running ones while it walks. */
int file_index_count(enum flat_kind kind)
{
    return fi_lists[kind].count;
}

const char *file_index_activity(void)
{
    return fi_busy ? fi_path : "";
}

const char *file_index_list(enum flat_kind kind)
{
    return fi_files[kind];
}

/* A line of a list: the file's time (FAT date and time) in eight hex
 * digits, a tab, and the path */
static void fi_record(struct path_list_writer *w, unsigned long mtime)
{
    static char line[MAX_PATH + 10];

    snprintf(line, sizeof(line), "%08lx\t%s", mtime, fi_path);
    path_list_write_record(w, line);
}

/* ---- the walk ---------------------------------------------------------- */

/* Give up promptly for a USB session, a shutdown, or the artwork cache
 * wanting the thread -- this holds no lock, but it does hold the disk and the
 * thread, and a walk can run for minutes. */
static bool fi_check_abort(void)
{
    if (fi_abort)
        return true;

    if (ui_motion_active() || bg_task_should_stop(&file_index_task))
    {
        fi_abort = true;
        return true;
    }
    return false;
}

/* A photo rather than art: the image list holds what All Photos shows, so
 * the menu panes can read it (photo_folders.c has the rules). A music
 * library holds far more album art than anything else, and unfiltered the
 * art buries the rest. */
static bool fi_is_photo(const char *name, const struct dirinfo *info)
{
    return !(info->attribute & (ATTR_HIDDEN | ATTR_SYSTEM)) &&
           (filetype_get_attr(fi_path) & FILE_ATTR_MASK) == FILE_ATTR_IMG &&
           photo_folders_is_photo(name);
}

/* The photos of the directory 'fi_path', read again once its first reading
 * found photos and no song beside them */
static void fi_record_photos(void)
{
    size_t len = strlen(fi_path);
    DIR *dir = opendir(fi_path);
    struct dirent *entry;

    if (!dir)
        return;
    while ((entry = readdir(dir)) && !fi_check_abort())
    {
        const char *name = (const char *)entry->d_name;
        struct dirinfo info = dir_get_info(dir, entry);

        if (name[0] == '.' || (info.attribute & ATTR_DIRECTORY) ||
            len + 1 + strlen(name) >= sizeof(fi_path))
            continue;
        snprintf(fi_path + len, sizeof(fi_path) - len, "%s%s",
                 len > 1 ? "/" : "", name);
        if (fi_is_photo(name, &info))
            fi_record(&fi_lists[FLAT_IMAGES], info.mtime);
        fi_path[len] = '\0';
    }
    closedir(dir);
}

/* Every list full: nothing more can be recorded, so stop walking. */
static bool fi_lists_full(void)
{
    for (int k = 0; k < FLAT_KINDS; k++)
        if (!path_list_write_full(&fi_lists[k]))
            return false;
    return true;
}

/* Walk 'fi_path' (a directory) and everything under it, listing its photos
 * where 'photos' says the folder may hold some. */
static void fi_walk(int depth, bool photos)
{
    DIR *dir;
    struct dirent *entry;
    size_t len = strlen(fi_path);
    bool found_photos = false, found_songs = false;

    if (depth > FILE_INDEX_MAX_DEPTH)
        return;

    dir = opendir(fi_path);
    if (!dir)
        return;

    while ((entry = readdir(dir)))
    {
        struct dirinfo info;

        if (fi_check_abort() || fi_lists_full())
            break;

        /* "." and "..", and by the same test every dot-directory: none of
         * them holds anything a person filed there to read, and /.rockbox in
         * particular is full of files that would classify as documents. */
        if (entry->d_name[0] == '.')
            continue;

        /* Rebuild the path at this level each time round; the previous
         * entry's name is simply overwritten. */
        if (len + 1 + strlen((char *)entry->d_name) >= sizeof(fi_path))
            continue;
        snprintf(fi_path + len, sizeof(fi_path) - len, "%s%s",
                 len > 1 ? "/" : "", (char *)entry->d_name);

        info = dir_get_info(dir, entry);
        if (info.attribute & ATTR_DIRECTORY)
        {
            /* /Artwork holds the art cache's pictures, as cover.* does */
            if (depth > 0 || strcasecmp((char *)entry->d_name, "Artwork"))
                fi_walk(depth + 1, photos &&
                        !(info.attribute & (ATTR_HIDDEN | ATTR_SYSTEM)) &&
                        (depth > 0 ||
                         !photo_folders_skipped_root((char *)entry->d_name)));
        }
        else
        {
            int attr = filetype_get_attr(fi_path);

            switch (attr & FILE_ATTR_MASK)
            {
                case FILE_ATTR_TXT:
                case FILE_ATTR_BOOK:
                case FILE_ATTR_LYRICS:
                    fi_record(&fi_lists[FLAT_DOCUMENTS], info.mtime);
                    book_index_found(fi_path, info.size, info.mtime);
                    break;
                case FILE_ATTR_IMG:
                    found_photos |= photos &&
                                    fi_is_photo((char *)entry->d_name, &info);
                    break;
                case FILE_ATTR_AUDIO:
                case FILE_ATTR_VIDEO:
                    found_songs |= (attr & FILE_ATTR_MASK) == FILE_ATTR_AUDIO;
                    if (filetype_is_video(fi_path, attr))
                    {
                        fi_record(&fi_lists[FLAT_VIDEOS], info.mtime);
                        video_index_found(fi_path, info.size, info.mtime);
                    }
                    break;
            }
        }

        /* Back to the directory this level is walking. */
        fi_path[len] = '\0';
        yield();
    }

    closedir(dir);
    if (found_photos && !found_songs)
        fi_record_photos();
}

/* One complete pass. */
static void fi_run_scan(void)
{
    bool completed;
    long started;
    int k;

    fi_abort = false;
    fi_busy = true;

    /* All or none. One walk fills every list, so a pass that could open only
     * some of them has nothing worth publishing -- and publishing part of a
     * pass would leave the lists describing different walks. */
    for (k = 0; k < FLAT_KINDS; k++)
        if (!path_list_write_open(&fi_lists[k], fi_files[k]))
            break;
    if (k < FLAT_KINDS)
    {
        for (k = 0; k < FLAT_KINDS; k++)
            path_list_write_close(&fi_lists[k], false);
        fi_busy = false;
        fi_wants_scan = true;     /* no room to write now; try again later */
        return;
    }

    debug_log(DEBUG_LOG_TASKS, "%s: walk started", file_index_task.name);
    started = current_tick;
    book_index_begin();
    video_index_begin();
    strcpy(fi_path, "/");
    fi_walk(0, true);

    completed = !fi_abort;
    if (book_index_end(completed))
    {
        debug_log(DEBUG_LOG_TASKS, "%s: book index changed",
                  file_index_task.name);
        bg_task_update(&art_cache_task);
    }
    video_index_end(completed);
    if (completed)
        bg_task_update(&video_art_task);
    debug_log(DEBUG_LOG_TASKS, "%s: walk %s after %ld s",
              file_index_task.name, completed ? "done" : "interrupted",
              (long)(current_tick - started) / HZ);
    for (k = 0; k < FLAT_KINDS; k++)
        path_list_write_close(&fi_lists[k], completed);

    fi_busy = false;
    fi_wants_scan = !completed;   /* interrupted: try again later */
}

/* ---- the tick, and what wakes it --------------------------------------- */

/* bg_task.tick: this task's turn on the shared thread. */
static void fi_tick(void)
{
    /* Only while the database is leaving the disk alone: both walk it, and two
     * at once makes each slower than the pair run in turn. Nor ahead of a
     * task that outranks this one, which would only stop the walk again.
     *
     * And never while a host has hold of us: the disk is about to be taken
     * back. The run is gated rather than the arming, so the request stays
     * pending and a real extraction still gets its scan however early the
     * question is asked. */
    if (fi_wants_scan && !tagcache_is_busy() && !usb_host_wants_storage()
        && !bg_task_preempted(&file_index_task))
    {
        fi_wants_scan = false;
        fi_run_scan();
    }
}

/* bg_task.request: both triggers do the same thing here. There is nothing to
 * keep between passes -- the walk rewrites every list from scratch -- so a
 * rebuild and an update are the same walk. The thread sends one after a USB
 * session too: the host has had the disk, the one moment files reliably
 * appear and disappear without anyone telling us. */
static void fi_request(bool rebuild)
{
    (void)rebuild;
    fi_wants_scan = true;
}

struct bg_task file_index_task =
{
    .name    = "books, documents, images & videos",
    .rank    = BG_RANK_FILES,
    .work_bytes = BOOK_INDEX_WORK_BYTES,
    .request = fi_request,
    .tick    = fi_tick,
};

void file_index_init(void)
{
    bg_task_init(&file_index_task);

    /* A list of every image, art too, which pictures.dat replaces */
    remove(LIB_CACHE_DIR "/images.dat");

    /* Nothing to read on a first boot, or after the lists were deleted; no
     * video list or video index, which an older version did not write; or
     * a book index an older version wrote, which only a walk replaces. */
    if (!file_exists(LIB_DOCUMENTS_FILE) || !file_exists(LIB_IMAGES_FILE)
        || !file_exists(LIB_VIDEOS_FILE) || book_index_stale()
        || video_index_stale())
        fi_wants_scan = true;
}
