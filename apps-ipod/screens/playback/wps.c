/***************************************************************************
 * Original code from RockBox
 * was: apps/gui/wps.c
 * Copyright (C) 2002 Jerome Kuptz
 * Portions Copyright (C) 2026 RockPod contributors
 * GNU General Public License (version 2+)
 *
 * The While Playing Screen: the playback UI loop. Handles all playback
 * input and drives the skin engine to repaint; the layout itself lives in
 * skin/.
 *
 * This file owns behaviour, not appearance. It decides what a button does and
 * when a repaint is needed; what the screen looks like is entirely the .wps
 * skin's business. So there is almost no drawing here -- the loop asks the
 * skin engine to render and the skin pulls whatever values it wants through
 * the tag callbacks in skin/.
 *
 * gui_wps_show() is the loop and is most of the file. Entering and leaving
 * the WPS is not just a screen push: the theme is torn down and restored
 * around it (gwps_enter_wps / gwps_leave_wps), because the WPS owns the whole
 * display including the status bar.
 *
 * Parts, in order:
 *   - state init and the track-change event hook
 *   - seeking: ff/rewind, track skip, and the "hop" by time or track
 *   - backlight and LCD activation handling
 *   - entering and leaving: theme teardown, restore, and exit paths
 *   - gui_wps_show(): the input loop, one case per action
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include <stdlib.h>
#include "config.h"

#include "system.h"
#include "file.h"
#include "lcd.h"
#include "font.h"
#include "backlight.h"
#include "rbpaths.h"
#include "input/action.h"
#include "kernel.h"
#include "files/filetypes.h"
#include "settings/settings.h"
#include "audio.h"
#include "usb.h"
#include "audio/play_status.h"
#include "storage.h"
#include "track_info.h"
#include "playlist/playlist.h"
#include "draw/icon_bitmaps.h"
#include "lang.h"
#include "metadata/book_resume.h"
#include "screens/browse/book_shelf.h"   /* the bookmark actions */
#include "system/activity.h"
#include "system/app_util.h"
#include "audio/sound_feedback.h"
#include "system/shutdown.h"
#include "system/volume.h"
#if defined(IPOD_6G) && defined(ASTRAPOD_ROCK_COMPAT) && !defined(SIMULATOR)
#include "ghost-volume-trace.h"
#endif
#include "sound.h"
#include "screens/context_menu.h"
#include "audio/ab_repeat.h"
#include "audio/playback.h"
#include "widgets/splash.h"
#include "metadata/cuesheet.h"
#include "ata_idle_notify.h"
#include "root_menu.h"
#include "input/agents_shortcut.h"
#include "screens/covers/album_covers.h"
#include "speech/announce.h"
#include "quick_screen.h"
#include "screens/shortcuts.h"
#include "system/appevents.h"
#include "draw/viewport.h"
#include "audio/pcmbuf.h"
#include "widgets/option_select.h"
#include "playlist/viewer.h"
#include "wps.h"
#include "ui/native_wps.h"
#include "ui/native_theme_runtime.h"
#include "stock_wps.h"
#include "ui/scene.h"
#include "viewers/lyric_viewer/lyric_viewer.h"
#include "cider.h"
#include "cider_wps.h"
#ifdef HAVE_USB_PODLINK
#include "handoff.h"
#include "handoff_sheet.h"
#endif
#include "cider_controls.h"
#include "cider_library.h"
#include "screens/covers/carousel.h"
#include "database/sound_mix.h"
#include "database/tagcache.h"
#include "metadata.h"
#include "speech/talk.h"
#include "audio/spoken_speed.h"   /* spoken_word_track, the rewinds */

#define FF_REWIND_MAX_PERCENT 3 /* cap ff/rewind step size at max % of file */
                                /* 3% of 30min file == 54s step size */
#define MIN_FF_REWIND_STEP 500

static struct wps_state wps_state;
static bool wps_fullscreen;
static unsigned wps_track_serial;

/* initial setup of wps_data  */
static void wps_state_init(void);
static void track_info_callback(unsigned short id, void *param);

void wps_do_action(enum wps_do_action_type action, bool updatewps)
{
    if (cider_active() && get_current_activity() != ACTIVITY_WPS &&
        (action == WPS_PLAY || action == WPS_PLAYPAUSE))
        cider_local_play();
    if (cider_active())
    {
        struct cider_status source;
        cider_status(&source);
        if (source.available && (action == WPS_PLAYPAUSE ||
            (action == WPS_PLAY && !source.rate) ||
            (action == WPS_PAUSE && source.rate)))
            cider_control("toggle", 0);
        return;
    }
    announce_user_pause();

    if (action == WPS_PLAYPAUSE) /* toggle the status */
    {
        struct wps_state *state = get_wps_state();
        if (state->paused)
            action = WPS_PLAY;

        state->paused = !state->paused;
    }

    if (action == WPS_PLAY) /* unpause_action */
    {
        audio_resume();
    }
    else /* WPS_PAUSE pause_action */
    {
        audio_pause();

        int rewind = spoken_pause_rewind(audio_current_track());

        if (rewind) {
            unsigned long elapsed = audio_current_track()->elapsed;
            long newpos = elapsed - (rewind * 1000);

            audio_pre_ff_rewind();
            audio_ff_rewind(newpos > 0 ? newpos : 0);
        }
        if (action == WPS_PLAYPAUSE)
        {
            settings_save();
        }

        /* A book is usually left paused rather than stopped. */
        book_resume_save();
    }

    if (updatewps)
        native_wps_invalidate();
}


static bool seek_loop(int button, bool seek_from_end, void (*draw)(void))
{
    unsigned int step = 0;     /* current ff/rewind step */
    unsigned int max_step = 0; /* maximum ff/rewind step */
    int ff_rewind_count = 0;   /* current ff/rewind count (in ticks) */
    int direction = -1;         /* forward=1 or backward=-1 */
    bool exit = false;
    bool usb = false;
    bool ff_rewind = false;
    const long ff_rw_accel = (global_settings.ff_rewind_accel + 3);
    struct wps_state *gstate = get_wps_state();
    struct mp3entry *old_id3 = gstate->id3;

    if (button == ACTION_NONE)
    {
        play_status_set_ffmode(0);
        return usb;
    }
    while (!exit)
    {
        struct mp3entry *id3 = gstate->id3;
        if (id3 != old_id3)
        {
            ff_rewind = false;
            ff_rewind_count = 0;
            old_id3 = id3;
        }
        if (id3 && seek_from_end)
            id3->elapsed = id3->length;

        switch ( button )
        {
            case ACTION_WPS_SEEKFWD:
                 direction = 1;
                 /* Fallthrough */
            case ACTION_WPS_SEEKBACK:
                if (ff_rewind)
                {
                    if (direction == 1)
                    {
                        /* fast forwarding, calc max step relative to end */
                        max_step = (id3->length -
                                    (id3->elapsed +
                                     ff_rewind_count)) *
                                     FF_REWIND_MAX_PERCENT / 100;
                    }
                    else
                    {
                        /* rewinding, calc max step relative to start */
                        max_step = (id3->elapsed + ff_rewind_count) *
                                   FF_REWIND_MAX_PERCENT / 100;
                    }

                    max_step = MAX(max_step, MIN_FF_REWIND_STEP);

                    if (step > max_step)
                        step = max_step;

                    ff_rewind_count += step * direction;

                    /* smooth seeking by multiplying step by: 1 + (2 ^ -accel) */
                    step += step >> ff_rw_accel;
                }
                else
                {
                    if (((audio_status() & AUDIO_STATUS_PLAY) || cider_active()) && id3 && id3->length )
                    {
                        if (!cider_active()) audio_pre_ff_rewind();
                        if (direction > 0)
                            play_status_set_ffmode(STATUS_FASTFORWARD);
                        else
                            play_status_set_ffmode(STATUS_FASTBACKWARD);

                        ff_rewind = true;

                        step = 1000 * global_settings.ff_rewind_min_step;
                    }
                    else
                        break;
                }

                if (direction > 0) {
                    if ((id3->elapsed + ff_rewind_count) > id3->length)
                        ff_rewind_count = id3->length - id3->elapsed;
                }
                else {
                    if ((int)(id3->elapsed + ff_rewind_count) < 0)
                        ff_rewind_count = -id3->elapsed;
                }

                /* set the wps state ff_rewind_count so the progess info
                   displays corectly */
                gstate->ff_rewind_count = ff_rewind_count;

                if (draw)
                    draw();
                else
                    native_wps_render(gstate, true);

                break;

            case ACTION_WPS_STOPSEEK:
                id3->elapsed = id3->elapsed + ff_rewind_count;
                if (cider_active()) cider_control("seek", id3->elapsed);
                else audio_ff_rewind(id3->elapsed);
                gstate->ff_rewind_count = 0;
                ff_rewind = false;
                play_status_set_ffmode(0);
                exit = true;
                break;

            default:
                if (button == ACTION_NONE && !draw && ff_rewind)
                    native_wps_render(gstate, true);
                if(default_event_handler(button) == SYS_USB_CONNECTED) {
                    play_status_set_ffmode(0);
                    usb = true;
                    exit = true;
                }
                break;
        }
        if (!exit)
        {
            int timeout = !draw && native_wps_animating() ? 1 : TIMEOUT_BLOCK;
            button = get_action(CONTEXT_WPS|ALLOW_SOFTLOCK, timeout);
            if (button != ACTION_WPS_SEEKFWD
                && button != ACTION_WPS_SEEKBACK
                && button != 0 && !IS_SYSEVENT(button))
                button = ACTION_WPS_STOPSEEK;
        }
    }
    /* where it landed */
    if (!usb && global_settings.talk_menu && get_wps_state()->id3)
        talk_value(get_wps_state()->id3->elapsed / 1000, UNIT_TIME, false);
    return usb;
}

static bool ffwd_rew(int button, bool seek_from_end)
{
    return seek_loop(button, seek_from_end, NULL);
}

void wps_lyrics_seek(int action, void (*draw)(void))
{
    seek_loop(action, false, draw);
}

static void gwps_caption_backlight(struct wps_state *state)
{
    if (state->id3)
    {
        if (global_settings.caption_backlight)
        {
            /* turn on backlight n seconds before track ends, and turn it off n
               seconds into the new track. n == backlight_timeout, or 5s */
            int n = global_settings.backlight_timeout * 1000;

            if ( n < 1000 )
                n = 5000; /* use 5s if backlight is always on or off */

            if (((state->id3->elapsed < 1000) ||
                 ((state->id3->length - state->id3->elapsed) < (unsigned)n)) &&
                (state->paused == false))
                backlight_on();
        }
    }
}

static void change_dir(int direction)
{
    if (global_settings.prevent_skip)
        return;

    if (direction < 0)
        audio_prev_dir();
    else if (direction > 0)
        audio_next_dir();
    /* prevent the next dir to immediatly start being ffw'd */
    action_wait_for_release();
}

/* The album of the playlist entry steps away, "" when it has none. False at
 * either end of the playlist. */
static bool peek_album(int steps, char *album, size_t size)
{
    static struct mp3entry id3;
    char buf[MAX_PATH];
    const char *name = playlist_peek(steps, buf, sizeof(buf));

    if (!name)
        return false;
    if (!tagcache_fill_tags(&id3, name) && !get_metadata(&id3, -1, name))
        id3.album = NULL;
    strlcpy(album, id3.album ? id3.album : "", size);
    return true;
}

/* Skips by album tag rather than by folder, so it works however the
 * playlist was built: forward to the first track of the next album, or back
 * to the first track of the one before the current album. Each step can
 * read the disk on the UI thread, so without the database in RAM it skips
 * by folder instead, and it looks no further than ALBUM_SCAN_MAX tracks. */
#define ALBUM_SCAN_MAX 200

static void change_album(int direction)
{
    struct wps_state *state = get_wps_state();
    int amount = MIN(playlist_amount(), ALBUM_SCAN_MAX);
    char current[MAX_PATH];
    char album[MAX_PATH];
    int steps = direction;

    if (global_settings.prevent_skip || !state->id3)
        return;
    if (!tagcache_is_in_ram())
    {
        change_dir(direction);
        return;
    }
    strlcpy(current, state->id3->album ? state->id3->album : "",
            sizeof(current));

    while (abs(steps) < amount)
    {
        if (!peek_album(steps, album, sizeof(album)))
            return;
        if (strcmp(album, current))
            break;
        steps += direction;
    }
    if (abs(steps) >= amount)
        return;

    if (direction < 0)
    {
        strlcpy(current, album, sizeof(current));
        while (abs(steps - 1) < amount
               && peek_album(steps - 1, album, sizeof(album))
               && !strcmp(album, current))
            steps--;
    }

    audio_skip(steps);
    action_wait_for_release();
}

static void prev_track(const struct mp3entry *track, unsigned long skip_thresh)
{
    if (track->elapsed < skip_thresh)
    {
        audio_prev();
        return;
    }
    else
    {
        if (track->cuesheet)
        {
            curr_cuesheet_skip(track->cuesheet, -1, track->elapsed);
            return;
        }

        audio_pre_ff_rewind();
        audio_ff_rewind(0);
    }
}

static void next_track(const struct mp3entry *track)
{
    /* take care of if we're playing a cuesheet */
    if (track->cuesheet)
    {
        if (curr_cuesheet_skip(track->cuesheet, 1, track->elapsed))
        {
            /* if the result was false, then we really want
               to skip to the next track */
            return;
        }
    }

    audio_next();
}

static void play_hop(struct mp3entry *track, int direction)
{
    struct cuesheet *cue = track->cuesheet;
    int length = global_settings.spoken_skip_length != -2
                 && spoken_word_track(track)
                 ? global_settings.spoken_skip_length
                 : global_settings.skip_length;
    long step = length*1000;
    long elapsed = track->elapsed;
    long remaining = track->length - elapsed;

    /* if cuesheet is active, then we want the current tracks end instead of
     * the total end */
    if (cue && (cue->curr_track_idx+1 < cue->track_count))
    {
        int next = cue->curr_track_idx+1;
        struct cue_track_info *t = &cue->tracks[next];
        remaining = t->offset - elapsed;
    }

    if (step < 0)
    {
        if (direction < 0)
        {
            prev_track(track, DEFAULT_SKIP_THRESH);
            return;
        }
        else if (remaining < DEFAULT_SKIP_THRESH*2)
        {
            next_track(track);
            return;
        }
        else
            elapsed += (remaining - DEFAULT_SKIP_THRESH*2);
    }
    else if (!global_settings.prevent_skip &&
           (!step ||
            (direction > 0 && step >= remaining) ||
            (direction < 0 && elapsed < DEFAULT_SKIP_THRESH)))
    {   /* Do normal track skipping */
        if (direction > 0)
            next_track(track);
        else if (direction < 0)
        {
            if (step > 0 && global_settings.rewind_across_tracks && elapsed < DEFAULT_SKIP_THRESH && playlist_check(-1))
            {
                bool audio_paused = (audio_status() & AUDIO_STATUS_PAUSE)?true:false;
                if (!audio_paused)
                    audio_pause();
                audio_prev();
                audio_ff_rewind(-step);
                if (!audio_paused)
                    audio_resume();
                return;
            }

            prev_track(track, DEFAULT_SKIP_THRESH);
        }
        return;
    }
    else if (direction == 1 && step >= remaining)
    {
        system_sound_play(SOUND_TRACK_NO_MORE);
        return;
    }
    else if (direction == -1 && elapsed < step)
    {
        elapsed = 0;
    }
    else
    {
        elapsed += step * direction;
    }
    audio_pre_ff_rewind();
    audio_ff_rewind(elapsed);
}

void wps_lyrics_skip(int direction)
{
    struct mp3entry *id3 = get_wps_state()->id3;
    if (!id3) return;
    if (direction > 0) sound_mix_skipped(id3->path, id3->elapsed);
    if (ab_repeat_mode_enabled())
    {
        if ((direction < 0 && ab_after_A_marker(id3->elapsed)) ||
            (direction > 0 && ab_before_A_marker(id3->elapsed)))
        { ab_jump_to_A_marker(); return; }
        if (direction > 0) return;
    }
    play_hop(id3, direction);
}

/*
 * If the user is unable to see the wps, because the display is deactivated,
 * we suppress updates until the wps is activated again (the lcd driver will
 * call this hook to issue an instant update)
 * */
static void wps_lcd_activation_hook(unsigned short id, void *param)
{
    (void)id;
    (void)param;
    native_wps_invalidate();
    /* force timeout in wps main loop, so that the update is instantly */
    button_queue_post(BUTTON_NONE, 0);
}

static void suspend_playback(bool keep_page)
{
    cider_spectrum_wps(false);
    if (keep_page)
        native_wps_suspend(true);
    else
        native_wps_close();
    if (wps_fullscreen)
    {
        viewportmanager_theme_undo(SCREEN_MAIN, false);
        wps_fullscreen = false;
    }
    remove_event(LCD_EVENT_ACTIVATION, wps_lcd_activation_hook);
}

static void leave_playback(void)
{
    suspend_playback(false);
}

static void resume_playback(void)
{
    if (!wps_fullscreen)
    {
        viewportmanager_theme_enable(SCREEN_MAIN, false, NULL);
        wps_fullscreen = true;
    }
    native_wps_suspend(false);
    add_event(LCD_EVENT_ACTIVATION, wps_lcd_activation_hook);
}

static void enter_playback(const struct wps_state *state)
{
    resume_playback();
    if (!native_wps_active())
        native_wps_open(state);
    native_wps_invalidate();
}

static long do_wps_exit(long action)
{
    audio_pause();
    book_resume_save();
    audio_stop();

    ab_reset_markers();

    leave_playback();
    (void)action;
    if (global_settings.browse_current)
        return GO_TO_PREVIOUS_BROWSER;
    return GO_TO_PREVIOUS;
}

static long do_party_mode(long action)
{
    if (global_settings.party_mode)
    {
        switch (action)
        {
#ifdef ACTION_WPSAB_SINGLE
            case ACTION_WPSAB_SINGLE:
                if (!ab_repeat_mode_enabled())
                    break;
                /* Note: currently all targets use ACTION_WPS_BROWSE
                 * if mapped to any of below actions this will cause problems */
#endif
            case ACTION_WPS_PLAY:
            case ACTION_WPS_SEEKFWD:
            case ACTION_WPS_SEEKBACK:
            case ACTION_WPS_SKIPPREV:
            case ACTION_WPS_SKIPNEXT:
            case ACTION_WPS_ABSETB_NEXTDIR:
            case ACTION_WPS_ABSETA_PREVDIR:
            case ACTION_WPS_NEXT_ALBUM:
            case ACTION_WPS_PREV_ALBUM:
            case ACTION_WPS_STOP:
                return ACTION_NONE;
                break;
            default:
                break;
        }
    }
    return action;
}

/* A wheel seek accumulates while the key repeats. Only release commits it,
 * so the current page keeps polling input and system events during the hold. */
void wps_wheel_transport(int action)
{
    static struct cider_state source;
    static char seek_id[sizeof(source.id)];
    static uint32_t seek_generation;
    static char seek_path[MAX_PATH];
    static int seek_index;
    static bool seek_remote;
    static int seek_direction;
    static long seek_position, seek_step;
    bool remote = cider_active();
    if (audio_status() & AUDIO_STATUS_RECORD)
    {
        seek_direction = 0;
        return;
    }

    if (action == ACTION_WPS_PLAY || action == ACTION_WPS_SKIPPREV ||
        action == ACTION_WPS_SKIPNEXT)
    {
        seek_direction = 0;
        if (remote)
        {
            cider_wps_action(action);
            return;
        }
        if (do_party_mode(action) == ACTION_NONE)
            return;
        const struct mp3entry *track = audio_current_track();
        if (action == ACTION_WPS_PLAY)
        {
            int status = audio_status();
            if (status & AUDIO_STATUS_PLAY)
                wps_do_action(status & AUDIO_STATUS_PAUSE ?
                              WPS_PLAY : WPS_PAUSE, true);
            else if (playlist_amount() > 0)
                playlist_resume_track(MAX(0, global_status.resume_index),
                                      global_status.resume_crc32,
                                      global_status.resume_elapsed,
                                      global_status.resume_offset);
        }
        else if (track && action == ACTION_WPS_SKIPNEXT)
            next_track(track);
        else if (track)
            prev_track(track, DEFAULT_SKIP_THRESH);
        return;
    }

    const struct mp3entry *track = remote ? NULL : audio_current_track();
    if (remote)
        cider_snapshot(&source);
    int index = remote ? 0 : playlist_get_display_index();
    bool same = remote == seek_remote &&
        (remote ? source.generation == seek_generation &&
                  !strcmp(source.id, seek_id) :
                  track && index == seek_index && !strcmp(track->path, seek_path));
    if ((!remote && global_settings.party_mode) ||
        (remote && (!source.available || !source.have)) || (!remote && !track))
    {
        seek_direction = 0;
        return;
    }

    if (action == ACTION_WPS_STOPSEEK)
    {
        if (seek_direction && same)
        {
            if (remote)
                cider_control("seek", seek_position);
            else
            {
                audio_pre_ff_rewind();
                audio_ff_rewind(seek_position);
            }
        }
        seek_direction = 0;
        return;
    }

    long length = remote ? source.duration : track->length;
    if (length <= 0)
        return;
    int direction = action == ACTION_WPS_SEEKFWD ? 1 : -1;
    if (!same || direction != seek_direction)
    {
        seek_remote = remote;
        if (remote)
        {
            strlcpy(seek_id, source.id, sizeof(seek_id));
            seek_generation = source.generation;
        }
        else
        {
            seek_index = index;
            strlcpy(seek_path, track->path, sizeof(seek_path));
        }
        seek_position = remote ? cider_position(&source, current_tick, HZ) :
                                 track->elapsed;
        seek_step = 1000L * global_settings.ff_rewind_min_step;
        seek_direction = direction;
    }
    else
        seek_step += seek_step >> (global_settings.ff_rewind_accel + 3);

    long remaining = direction > 0 ? length - seek_position : seek_position;
    seek_step = MIN(seek_step, MAX(remaining * FF_REWIND_MAX_PERCENT / 100,
                                  MIN_FF_REWIND_STEP));
    seek_position = MAX(0L, MIN(length, seek_position + direction * seek_step));
}

/* Album covers takes ownership of the display. True when the WPS
 * is to be left, for the screen in *go_to. */
static bool show_album_covers(long *go_to, bool return_agents, uint32_t action_us)
{
    carousel_wps_capture_return(action_us);
    if (cover_nav_playing())
    {
        leave_playback();
        int destination = carousel_wps_back();
        *go_to = destination == GO_TO_ALBUM_COVERS ? destination :
                 cider_active() ? cider_browse_covers(false) : GO_TO_ALBUM_COVERS;
        return true;
    }

    if (cider_active())
    {
        cover_nav_begin(GO_TO_WPS);
        leave_playback();
        *go_to = cider_browse_covers(true);
        return true;
    }
    leave_playback();
    cover_nav_begin(GO_TO_WPS);
    bool remote_return;
    int ret = album_covers_return(NULL, &remote_return);
    if (ret == GO_TO_PREVIOUS)
    {
        cover_nav_finish();
        album_covers_cancel_resume();
        if (!remote_return)
        {
            leave_playback();
            *go_to = return_agents ? GO_TO_AGENTS : GO_TO_PREVIOUS;
            return true;
        }
    }
    else if (ret != GO_TO_WPS && ret != GO_TO_ALBUM_COVERS_TRACKS)
    {
        cover_nav_finish();
        album_covers_cancel_resume();
    }
    if (ret == GO_TO_ALBUM_COVERS_TRACKS || ret == GO_TO_ROOT ||
        ret == GO_TO_AGENTS || ret == GO_TO_WPS)
        *go_to = ret;
    /* audio stopped in Album covers; return to WPS
       via wpsscrn() which handles playlist resume */
    else if (!(audio_status() & AUDIO_STATUS_PLAY))
        *go_to = GO_TO_WPS;
    else
        return false;

    leave_playback();
    return true;
}

static void select_cover_source(void)
{
    bool was_remote = cider_active();
    cider_remote_source();
    if (cover_nav_active() && (!cover_nav_playing() || was_remote != cider_active()))
    {
        cover_nav_finish();
        album_covers_cancel_resume();
    }
}

/* Where the context menu or a button's action leaves Now Playing for, from
 * its context_menu_show() result. False to stay. Music stopped in the menu
 * leaves for the root. */
static bool context_go_to(int retval, long *go_to)
{
    if (retval == ONPLAY_LEAVE)
        *go_to = context_menu_leave_for();
    else if (retval == ONPLAY_MAINMENU || !audio_status())
        *go_to = GO_TO_ROOT;
    else if (retval == ONPLAY_REVEAL_FILE)
        *go_to = GO_TO_FILEBROWSER;
    else if (retval == ONPLAY_GO_TO_LIBRARY)
        *go_to = GO_TO_ALBUM_COVERS_TRACKS;
    else if (retval == ONPLAY_PLAYLIST)
        *go_to = GO_TO_PLAYLIST_VIEWER;
    else
        return false;
    return true;
}

/* The WPS can be left in two ways:
 *      a)  call a function, which draws over the wps. In this case, the wps
 *          will be still active (i.e. the below function didn't return)
 *      b)  return with a value evaluated by root_menu.c, in this case the wps
 *          is really left, and root_menu will handle the next screen
 *
 * Leave playback to restore the normal status-bar viewport.
 */
static long wps_run(bool return_agents, struct ui_scene *lyrics_scene);
long gui_wps_show(bool return_agents)
{
    if (!agents_nav_enter(AGENTS_NAV_WPS)) return GO_TO_PREVIOUS;
    struct ui_scene lyrics_scene = {0};
    bool cover_sheet = carousel_wps_pending();
    if (cover_sheet)
        carousel_wps_begin();
    long result = wps_run(return_agents, &lyrics_scene);
    ui_scene_cancel(&lyrics_scene);
    if (cover_sheet)
        carousel_wps_end(carousel_wps_returning());
    agents_nav_leave(AGENTS_NAV_WPS);
    return result;
}

static long wps_run(bool return_agents, struct ui_scene *lyrics_scene)
{
    long button = 0;
    bool restore = true;
    bool exit = false;
    bool lyrics_requested = false;
    long last_left = 0, last_right = 0;
    struct wps_state *state = get_wps_state();

    struct stock_wps stock = {0};
    bool fruit = ui_theme_style(UI_STYLE_MENU_TREE) == UI_MENU_TREE_STOCK &&
                 ui_theme_style(UI_STYLE_WPS_LAYOUT) == UI_WPS_LAYOUT_CLASSIC;

    ab_reset_markers();

    wps_state_init();
    while ( 1 )
    {
        enum agents_nav_screen nav = agents_nav_pending();
        if (nav == AGENTS_NAV_WPS) agents_nav_take(nav);
        else if (nav == AGENTS_NAV_AGENTS)
        {
            leave_playback();
            return GO_TO_AGENTS;
        }
        else if (nav == AGENTS_NAV_BACK)
        {
            agents_nav_take(nav);
            if (cover_nav_active()) cover_nav_finish();
            album_covers_cancel_resume();
        }
        else if (nav == AGENTS_NAV_COVERS)
        {
            agents_nav_take(nav);
            select_cover_source();
            long go_to;
            if (show_album_covers(&go_to, return_agents, USEC_TIMER)) return go_to;
            restore = true;
        }
        if (!cider_wps_poll())
        {
            if (wps_fullscreen)
                leave_playback();
            return GO_TO_PREVIOUS;
        }
        cider_wps_update(state);
        bool audio_paused = cider_active() ? state->paused :
                            (audio_status() & AUDIO_STATUS_PAUSE) != 0;
        /* did someone else (i.e power thread) change audio pause mode? */
        if (state->paused != audio_paused) {
            state->paused = audio_paused;

            /* if another thread paused audio, we are probably in car mode,
               about to shut down. lets save the settings. */
            if (state->paused) {
                settings_save();
            }
        }

        bool submit = true;
#ifdef HAVE_USB_PODLINK
        submit = !handoff_take_dissolve();
#endif
        if (restore)
        {
            restore = false;
            stock = (struct stock_wps){0};
            enter_playback(state);
        }
        else
            gwps_caption_backlight(state);
        if (fruit)
        {
            stock_wps_update(&stock, state, wps_track_serial);
            native_wps_stock_controls(&stock.controls);
        }
        if (carousel_wps_present_pending())
            carousel_wps_present(state);
        else
        {
            native_wps_render(state, submit);
#ifdef HAVE_USB_PODLINK
            if (!submit)
                handoff_present_remote();
#endif
        }

        if (exit)
        {
            return do_wps_exit(button);
        }

        if (button && !IS_SYSEVENT(button) )
            storage_spin();

        button = lyrics_requested ? ACTION_WPS_LYRICS :
                 get_action(CONTEXT_WPS | ALLOW_SOFTLOCK, native_wps_timeout());
        lyrics_requested = false;
        uint32_t action_us = USEC_TIMER;
        if (button == ACTION_WPS_LYRICS_PREPARE)
        {
            lyric_viewer_prepare();
            continue;
        }
        /* Anything but the hold that opens Lyrics gives its lyrics back. */
        if (button != ACTION_NONE && button != ACTION_WPS_LYRICS)
            lyric_viewer_unprepare();

#ifdef HAVE_USB_PODLINK
        if (button == ACTION_NONE && cider_active())
            lyrics_remote_step();
#endif

        /* Exit if audio has stopped playing. This happens e.g. at end of
           playlist or if using the sleep timer. */
        if (!cider_active() && !(audio_status() & AUDIO_STATUS_PLAY))
            exit = true;
        if (fruit && !exit)
        {
            int raw;
            get_action_statuscode(&raw);
            if (button == ACTION_WPS_CONTEXT && (raw & BUTTON_PLAY))
                continue;
            stock_wps_update(&stock, state, wps_track_serial);
            if (stock_wps_action(&stock, state, button))
                continue;
        }
        /* Keep the WPS pixels until Lyrics captures its animated underlay. */
        if ((!fruit && button == ACTION_WPS_BROWSE) ||
            button == ACTION_WPS_LYRICS)
        {
            /* A pending volume or seek value belongs to the playback page.
             * Close its trace and view before handing over the same pixels. */
            ui_scene_interrupt();
            bool transform = native_wps_art_turned() && lyrics_classic_layout();
            if (!transform)
                ui_scene_open_modal(lyrics_scene, "lyrics-up");
            native_wps_close();
            cider_spectrum_wps(false);
            int lyrics_ret = transform ? lyric_viewer_from_wps(lyrics_scene)
                                       : lyric_viewer();
            if (!transform)
                ui_scene_close_modal(lyrics_scene, true, "lyrics-down");
            if (lyrics_ret == GO_TO_ROOT)
            {
                leave_playback();
                return GO_TO_ROOT;
            }
            restore = true;
            continue;
        }
        if (cider_wps_action(button))
            continue;
        if (cider_active() && (button == ACTION_WPS_SEEKFWD ||
                              button == ACTION_WPS_SEEKBACK))
        {
            ffwd_rew(button, false);
            continue;
        }
        button = do_party_mode(button); /* block select actions in party mode */

        struct mp3entry *track = state->id3;
        switch(button)
        {
#ifdef HAVE_USB_PODLINK
            case ACTION_AGENTS_REMOTE_SWITCH:
            case ACTION_AGENTS_SWITCH:
                leave_playback();
                return GO_TO_AGENTS;
#endif
            case ACTION_WPS_CONTEXT:
            {
                long go_to;

                if (cider_active())
                {
                    /* Native Now Playing rows bound to the Cider source. */
                    if (!cider_available()) break;
                    leave_playback();
                    if (cider_context_show()) return cider_context_destination();
                    restore = true;
                    break;
                }
                if (!track) break;
                leave_playback();
                int result = context_menu_show(track->path, FILE_ATTR_AUDIO,
                                               CONTEXT_WPS, false,
                                               ONPLAY_NO_CUSTOMACTION);
                if (context_go_to(result, &go_to))
                    return go_to;
                lyrics_requested = result == ONPLAY_LYRICS;
                restore = true;
            }
            break;

                /* play/pause */
            case ACTION_WPS_PLAY:
                wps_do_action(WPS_PLAYPAUSE, true);
                if (global_settings.talk_menu)
                    talk_id(audio_status() & AUDIO_STATUS_PAUSE
                            ? LANG_PAUSE : LANG_PLAY, false);
                break;

            case ACTION_WPS_VOLUP: /* fall through */
            case ACTION_WPS_VOLDOWN:
#if defined(IPOD_6G) && defined(ASTRAPOD_ROCK_COMPAT) && !defined(SIMULATOR)
            {
                int key;
                get_action_statuscode(&key);
                ghost_volume_trace(GHOST_VOLUME_EVENT, key, button,
                                   global_status.volume);
            }
#endif
                if (button == ACTION_WPS_VOLUP)
                    adjust_volume(1);
                else
                    adjust_volume(-1);

                setvol();
                talk_settle();
                if (global_settings.talk_menu)
                    talk_value_decimal(sound_val2phys(SOUND_VOLUME,
                                                      global_status.volume),
                                       UNIT_DB, sound_numdecimals(SOUND_VOLUME),
                                       false);
                break;
            /* fast forward
                OR next dir if this is straight after ACTION_WPS_SKIPNEXT */
            case ACTION_WPS_SEEKFWD:
                if (!track) break;
                if (current_tick -last_right < HZ)
                {
                    if (track->cuesheet && playlist_check(1))
                    {
                        audio_next();
                    }
                    else
                    {
                        change_dir(1);
                    }
                }
                else
                    ffwd_rew(ACTION_WPS_SEEKFWD, false);
                last_right = last_left = 0;
                break;
            /* fast rewind
                OR prev dir if this is straight after ACTION_WPS_SKIPPREV,*/
            case ACTION_WPS_SEEKBACK:
                if (!track) break;
                if (current_tick - last_left < HZ)
                {
                    if (track->cuesheet && playlist_check(-1))
                    {
                        audio_prev();
                    }
                    else
                    {
                        change_dir(-1);
                    }
                } else if (global_settings.rewind_across_tracks
                           && track->elapsed < DEFAULT_SKIP_THRESH
                           && playlist_check(-1))
                {
                    if (!audio_paused)
                        audio_pause();
                    audio_prev();
                    ffwd_rew(ACTION_WPS_SEEKBACK, true);
                    if (!audio_paused)
                        audio_resume();
                }
                else
                    ffwd_rew(ACTION_WPS_SEEKBACK, false);
                last_left = last_right = 0;
                break;

                /* prev / restart */
            case ACTION_WPS_SKIPPREV:
                if (!track) break;
                last_left = current_tick;

                /* if we're in A/B repeat mode and the current position
                   is past the A marker, jump back to the A marker... */
                if ( ab_repeat_mode_enabled() && ab_after_A_marker(track->elapsed) )
                {
                    ab_jump_to_A_marker();
                    break;
                }
                else /* ...otherwise, do it normally */
                    play_hop(track, -1);
                break;

                /* next
                   OR if skip length set, hop by predetermined amount. */
            case ACTION_WPS_SKIPNEXT:
                if (!track) break;
                last_right = current_tick;

                /* Left this early into it, on a playlist the engine built:
                   whatever the numbers said, this one was not a match. */
                sound_mix_skipped(track->path, track->elapsed);

                /* if we're in A/B repeat mode and the current position is
                   before the A marker, jump to the A marker... */
                if ( ab_repeat_mode_enabled() )
                {
                    if ( ab_before_A_marker(track->elapsed) )
                    {
                        ab_jump_to_A_marker();
                        break;
                    }
                }
                else /* ...otherwise, do it normally */
                    play_hop(track, 1);
                break;
                /* next / prev directories */
                /* and set A-B markers if in a-b mode */
            case ACTION_WPS_ABSETB_NEXTDIR:
                if (ab_repeat_mode_enabled())
                {
                    if (!track) break;
                    ab_set_B_marker(track->elapsed);
                    ab_jump_to_A_marker();
                }
                else
                {
                    change_dir(1);
                }
                break;
            case ACTION_WPS_ABSETA_PREVDIR:
                if (ab_repeat_mode_enabled())
                {
                    if (track) ab_set_A_marker(track->elapsed);
                }
                else
                {
                    change_dir(-1);
                }
                break;
            case ACTION_WPS_NEXT_ALBUM:
                change_album(1);
                break;
            case ACTION_WPS_PREV_ALBUM:
                change_album(-1);
                break;
            /* menu key functions */
            case ACTION_WPS_MENU:
            {
                int destination = carousel_wps_back();
                if (destination == GO_TO_PREVIOUS && cover_nav_playing())
                {
                    if (cider_active())
                        destination = GO_TO_CIDER;
                    else
                        destination = album_covers_reopen_tracks() ? GO_TO_ALBUM_COVERS_TRACKS
                                                                   : GO_TO_ALBUM_COVERS;
                }
                if (destination == GO_TO_ALBUM_COVERS || destination == GO_TO_CIDER)
                    carousel_wps_capture_return(action_us);
                leave_playback();
#ifdef HAVE_USB_PODLINK
                if (destination == GO_TO_CIDER)
                    return cider_browse_covers(false);
#endif
                if (destination != GO_TO_PREVIOUS)
                    return destination;
                return return_agents ? GO_TO_AGENTS : GO_TO_PREVIOUS;
            }


            case ACTION_WPS_QUICKSCREEN:
            {
                bool cider = cider_active();
                if (cider && !cider_available())
                    break;

                bool enter_shortcuts_menu = !cider && global_settings.shortcuts_replaces_qs;
                /* Keep the retained page while the HUD owns the LCD. Its
                 * restored pixels are still the page's last frame. */
                suspend_playback(!enter_shortcuts_menu && quick_screen_uses_hud());
                if (!enter_shortcuts_menu)
                {
                    int ret = cider ? quick_screen_cider(button) : quick_screen_quick(button);
                    if (ret & QUICKSCREEN_RESTORED)
                    {
                        resume_playback();
                        break;
                    }
                    native_wps_close();
                    if (ret == QUICKSCREEN_IN_USB)
                        return GO_TO_ROOT;
                    enter_shortcuts_menu = ret == QUICKSCREEN_GOTO_SHORTCUTS_MENU;
                    restore = !enter_shortcuts_menu;
                }

                if (enter_shortcuts_menu)
                {
                    global_status.last_screen = GO_TO_SHORTCUTMENU;
                    int ret = do_shortcut_menu(NULL);
                    return (ret == GO_TO_PREVIOUS ? GO_TO_WPS : ret);
                }
            }
            break;

                /* screen settings */

            /* reset A&B markers */
            case ACTION_WPS_ABRESET:
                if (ab_repeat_mode_enabled())
                {
                    ab_reset_markers();
                }
                break;

                /* iPod Classic 6G custom: open Album covers instead of stopping */
            case ACTION_WPS_STOP:
#ifdef HAVE_USB_PODLINK
            case ACTION_AGENTS_COVERS:
            case ACTION_AGENTS_REMOTE_COVERS:
#endif
                {
                    if (button == ACTION_AGENTS_REMOTE_COVERS || button == ACTION_AGENTS_COVERS)
                        select_cover_source();
                    long go_to;
                    if (show_album_covers(&go_to, return_agents, action_us))
                        return go_to;
                    restore = true;
                }
                break;

            /* Bound only by a keymap file of the user's own */
            case ACTION_WPS_LIST_BOOKMARKS:
                leave_playback();
                if (book_shelf_playing_marks() == GO_TO_ROOT)
                    return GO_TO_ROOT;
                restore = true;
                break;

            case ACTION_WPS_CREATE_BOOKMARK:
                leave_playback();
                book_shelf_create_mark();
                restore = true;
                break;

            case ACTION_WPS_ID3SCREEN:
            {
                struct mp3entry *info = cider_active() ? track : audio_current_track();
                if (!info) break;
                leave_playback();
                if (browse_id3(info,
                        cider_active() ? 1 : playlist_get_display_index(),
                        cider_active() ? 1 : playlist_amount(), NULL, 1, NULL))
                    return GO_TO_ROOT;
                restore = true;
            }
            break;
             /* this case is used by the softlock feature
              * it requests a full update here */
            case ACTION_REDRAW:
                native_wps_invalidate();
                break;
            case ACTION_NONE:
                break;
            case ACTION_WPS_VIEW_PLAYLIST:
                leave_playback();
                return GO_TO_PLAYLIST_VIEWER;
                break;
            default:
                switch(default_event_handler(button))
                {   /* music has been stopped by the default handler */
                    case SYS_USB_CONNECTED:
                    case SYS_CALL_INCOMING:
                    case BUTTON_MULTIMEDIA_STOP:
                        leave_playback();
                        return GO_TO_ROOT;
                }
                break;
        }
    }
    return GO_TO_ROOT; /* unreachable - just to reduce compiler warnings */
}

struct wps_state *get_wps_state(void)
{
    static bool remote;
    bool source = cider_active();
    if (source) cider_wps_update(&wps_state);
    else if (remote)
    {
        wps_state.id3 = audio_current_track();
        wps_state.nid3 = audio_next_track();
        wps_state.ff_rewind_count = 0;
        wps_state.paused = (audio_status() & AUDIO_STATUS_PAUSE) != 0;
    }
    remote = source;
    return &wps_state;
}

/* From the USB and iAP threads, so it only asks for a redraw */
void wps_set_seek_preview(struct mp3entry *id3, unsigned long position)
{
    if (cider_active())
        return;
    long offset = 0;
    if (id3 && wps_state.id3 == id3)
        offset = (long)position - (long)id3->elapsed;
    wps_state.ff_rewind_count = offset;
    native_wps_invalidate();
}

/* this is called from the playback thread so NO DRAWING! */
static void track_info_callback(unsigned short id, void *param)
{
    if (cider_active()) return;
    struct wps_state *state = &wps_state;

    if (id == PLAYBACK_EVENT_TRACK_CHANGE)
        ++wps_track_serial;
    if (id == PLAYBACK_EVENT_TRACK_CHANGE || id == PLAYBACK_EVENT_CUR_TRACK_READY)
    {
        state->id3 = ((struct track_event *)param)->id3;
        state->ff_rewind_count = 0;
        if (state->id3 && state->id3->cuesheet)
        {
            cue_find_current_track(state->id3->cuesheet, state->id3->elapsed);
        }
    }
    else if (id == PLAYBACK_EVENT_TRACK_SKIP)
    {
        state->id3 = audio_current_track();
    }
    if (id == PLAYBACK_EVENT_NEXTTRACKID3_AVAILABLE)
        state->nid3 = audio_next_track();
    native_wps_invalidate();
}

static void wps_state_init(void)
{
    struct wps_state *state = get_wps_state();
    state->paused = false;
    if (cider_active())
    {
        cider_wps_update(state);
    }
    else if(audio_status() & AUDIO_STATUS_PLAY)
    {
        state->id3 = audio_current_track();
        state->nid3 = audio_next_track();
    }
    else
    {
        state->id3 = NULL;
        state->nid3 = NULL;
    }
    /* We'll be updating due to restore initialized with true */
    native_wps_invalidate();
    /* add the WPS track event callbacks */
    add_event(PLAYBACK_EVENT_TRACK_CHANGE, track_info_callback);
    add_event(PLAYBACK_EVENT_NEXTTRACKID3_AVAILABLE, track_info_callback);
    /* Use the same callback as ..._TRACK_CHANGE for when remaining handles have
       finished */
    add_event(PLAYBACK_EVENT_CUR_TRACK_READY, track_info_callback);
    add_event(PLAYBACK_EVENT_TRACK_SKIP, track_info_callback);
}
