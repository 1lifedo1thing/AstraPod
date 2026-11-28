/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Interface to photo_folders.c: the pictures copied to the player as files,
 * grouped by the folder that holds them.
 ****************************************************************************/
#ifndef _PHOTO_FOLDERS_H
#define _PHOTO_FOLDERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PHOTO_FOLDER_LIMIT 2048

struct photo_file {
    uint32_t name;          /* offset of its file name in names */
    uint32_t size;
    uint32_t mtime;         /* local time, as the directory entry gives it */
    uint16_t folder;
    /* The rest is the thumbnail cache's (photo_thumbs.c) */
    uint8_t thumb_w;        /* the picture's extent inside its thumbnail */
    uint8_t thumb_h;
    int32_t thumb;          /* its record on disk */
    int16_t ram;            /* its slot in memory, or -1 */
    uint16_t pad;
};

struct photo_folder {
    uint32_t path;          /* offset of its path in names, "/" for the root */
    uint32_t label;         /* offset of the name shown for it */
    int first;              /* its files in files[], in name order */
    int count;
};

/* Albums are the folders in label order; files run album by album. The root
 * is no album: its pictures are in files[] ahead of the first album's. */
struct photo_folders {
    struct photo_folder *folders;
    int album_count;
    struct photo_file *files;
    int file_count;
    char *names;
    const char *directory;  /* browser path, or NULL for an All Photos walk */
};

/* Indexes directory and lists its child folders, or walks the disk if
 * directory is NULL. Returns the bytes kept from the start of buf.
 * A non-NULL directory must remain valid while its photo paths are used.
 * Returns zero if checkpoint() cancels the walk or buf is too small.
 * skip_full_resolution leaves out the folder iTunes copies a Photo
 * Database's originals to. */
size_t photo_folders_scan(struct photo_folders *pf, void *buf, size_t size,
                          const char *directory, bool skip_full_resolution,
                          bool (*checkpoint)(void));

/* The pictures a file index list (files/file_index.c) names, less those the
 * walk would leave out by name or place, as files of no album. A list knows
 * no sizes, so each is zero. Returns the bytes kept from the start of buf,
 * zero when there is no list or buf cannot hold it. */
size_t photo_folders_read_list(struct photo_folders *pf, void *buf,
                               size_t size, const char *list);

/* Whether a picture's name makes it a photo rather than album art: art is
 * cover.*, folder.*, front.*, albumart* and every .bmp. A picture beside a
 * song is art whatever its name. */
bool photo_folders_is_photo(const char *name);

/* Whether a folder at the root holds no photos, though it holds pictures */
bool photo_folders_skipped_root(const char *name);

/* How many photos a file index list names, by the rules above, and with
 * pick >= 0 the pick-th's path and time. Reads the list a block at a time,
 * so any thread may ask. */
int photo_folders_list_pick(const char *list, int pick, char *path,
                            size_t size, uint32_t *mtime);

/* A file's whole path, false when it does not fit */
bool photo_folders_path(const struct photo_folders *pf, int file, char *buf,
                        size_t size);

static inline const char *photo_folders_label(const struct photo_folders *pf,
                                              int album)
{
    return pf->names + pf->folders[album].label;
}

#endif /* _PHOTO_FOLDERS_H */
