/* Native WPS source data, no layout or input loop. GPL version 2+. */
#include "config.h"
#include "lang.h"
#include "misc.h"
#include "draw/bmp.h"
#include "settings/settings.h"
#include "cider.h"
#include "cider_wps.h"
#include "widgets/splash.h"
#include "wps.h"
#include "input/action.h"
#include "button.h"
#include "metadata.h"
#include "audio/playback.h"
#include "audio/buffering.h"
#include "core_alloc.h"
#include "metadata/album_palette.h"
#include "ui/native_wps.h"
#include "kernel.h"
#include "lcd.h"
#include "system/activity.h"
#include "system/app_util.h"
#include "system/volume.h"
#include "usb.h"
#include "viewers/lyric_viewer/lyric_viewer.h"
#include <string.h>
#include <stdio.h>
static struct mp3entry id3;
static struct cider_state source;
#define COVER_EDGE 240
#define COVER_BYTES ((size_t)COVER_EDGE * COVER_EDGE * sizeof(fb_data))

static int art_buffer;
static struct bitmap bitmap;
static char key[65];
static unsigned art_generation;
static bool have_art, volume_baseline, volume_visible, source_bound;

void cider_wps_alloc(void)
{
    art_buffer = core_alloc_free_space(COVER_BYTES);
}

static bool load_art(const char *art_key)
{
    if (art_buffer <= 0 || !art_key[0])
        return false;
    fb_data *pixels = core_get_data_pinned(art_buffer);
    bool copied = cider_copy_art(art_key, "L", pixels, COVER_BYTES);
    core_put_data_pinned(pixels);
    return copied;
}

void cider_wps_enter(void)
{
    volume_baseline = volume_visible = false;
}
void cider_wps_update(struct wps_state *state)
{
    if (!cider_active())
    {
        if (source_bound)
        {
            lyrics_remote_cancel();
            state->id3 = audio_current_track();
            state->nid3 = audio_next_track();
            state->paused = (audio_status() & AUDIO_STATUS_PAUSE) != 0;
            source_bound = have_art = false;
            native_wps_invalidate();
        }
        cider_wps_enter();
        return;
    }
    source_bound = true;
    int old_volume = source.volume;
    bool old_mute = source.muted, old_available = source.available;
    uint32_t old_generation = source.generation;
    cider_snapshot(&source);
    int activity = get_current_activity();
    bool visible = activity == ACTIVITY_WPS;
    if (visible || activity == ACTIVITY_LYRICS)
        lyrics_remote_track(source.available ? source.id : "", source.generation,
                            source.library_generation, source.duration);
    if (volume_baseline && volume_visible && visible && old_available &&
        source.available && old_generation == source.generation &&
        (source.volume != old_volume || source.muted != old_mute))
        volume_mark_changed();
    volume_baseline = true;
    volume_visible = visible;
    if (strcmp(key, source.art))
    {
        snprintf(key, sizeof key, "%s", source.art);
        ++art_generation;
        have_art = false;

        native_wps_invalidate();
    }
    if (!have_art && (visible || activity == ACTIVITY_LYRICS))
        cider_request_art(key, "L");
    if (!have_art && (visible || activity == ACTIVITY_LYRICS) && load_art(key))
    {
        have_art = true;
        ++art_generation;
        album_art_opened(CIDER_ART_HANDLE);
        native_wps_invalidate();
    }
    if (have_art && get_current_activity() == ACTIVITY_WPS)
    {
        const char *neighbors[] = {source.art, source.previous_art, source.next_art};
        cider_warm_art(neighbors, ARRAYLEN(neighbors), "L");
        cider_retain_art(neighbors, ARRAYLEN(neighbors), "L");
        if (!cider_has_art(source.previous_art, "L"))
            cider_prefetch_art(source.previous_art, "L");
        if (!cider_has_art(source.next_art, "L"))
            cider_prefetch_art(source.next_art, "L");
    }
    id3.title = source.title;
    id3.artist = source.artist;
    id3.albumartist = source.artist;
    id3.album = source.album;
    id3.composer = source.composer;
    id3.length = source.duration;
    id3.elapsed = cider_playback_position(&source, current_tick, HZ);
    snprintf(id3.path, sizeof id3.path, "cider/%s", source.id);
    state->id3 = &id3;
    state->nid3 = NULL;
    state->paused = !source.available || !source.rate;
}
uint32_t cider_wps_clock(long *sample)
{
    *sample = source.position;
    return source.seq;
}

bool cider_wps_poll(void)
{
    if (!cider_play_pending()) return true;
    if (cider_play_status() < 0)
    {
        splashf(HZ, str(LANG_REMOTE_PLAY_FAILED), cider_remote_name());
        return !cider_connected() || cider_active();
    }
    return true;
}
bool cider_wps_action(int action)
{
    if (!cider_active())
        return false;
#ifdef HAVE_MULTIMEDIA_KEYS
    /* These raw keys bypass action.c's WPS keymap. Keep them on the
     * selected remote source, including when Lyrics uses this dispatcher. */
    switch (action)
    {
        case BUTTON_MULTIMEDIA_PLAYPAUSE: action = ACTION_WPS_PLAY; break;
        case BUTTON_MULTIMEDIA_NEXT: action = ACTION_WPS_SKIPNEXT; break;
        case BUTTON_MULTIMEDIA_PREV: action = ACTION_WPS_SKIPPREV; break;
        case BUTTON_MULTIMEDIA_VOLUME_UP:
        case BUTTON_MULTIMEDIA_VOLUME_UP | BUTTON_REPEAT:
            action = ACTION_WPS_VOLUP; break;
        case BUTTON_MULTIMEDIA_VOLUME_DOWN:
        case BUTTON_MULTIMEDIA_VOLUME_DOWN | BUTTON_REPEAT:
            action = ACTION_WPS_VOLDOWN; break;
    }
#endif
    /* Keep skip intent on the live session during a transient CA=0. The
     * host logs and ACKs an explicit refusal rather than silently losing it. */
    if (action == ACTION_WPS_SKIPNEXT || action == ACTION_WPS_SKIPPREV)
    {
        cider_control(action == ACTION_WPS_SKIPNEXT ? "next" : "previous", 0);
        return true;
    }
    if (action == ACTION_WPS_VOLUP || action == ACTION_WPS_VOLDOWN)
    {
        cider_control("volume-step", action == ACTION_WPS_VOLUP ? 1 : -1);
        return true;
    }
    if (cider_available())
        switch (action)
        {
            case ACTION_WPS_PLAY:
                cider_control("toggle", 0);
                break;
            case ACTION_WPS_SKIPNEXT:
                cider_control("next", 0);
                break;
            case ACTION_WPS_SKIPPREV:
                cider_control("previous", 0);
                break;
        }
    switch (action)
    {
        case ACTION_WPS_PLAY:
        case ACTION_WPS_SKIPNEXT:
        case ACTION_WPS_SKIPPREV:
            return true;
        case ACTION_WPS_SEEKFWD:
        case ACTION_WPS_SEEKBACK:
            return !cider_available();
        case ACTION_WPS_MENU:
        case ACTION_WPS_CONTEXT:     /* Cider shuffle/repeat page, wps.c */
        case ACTION_WPS_QUICKSCREEN: /* Cider quick screen, wps.c */
        case SYS_POWEROFF:
        case ACTION_WPS_STOP:
        case ACTION_AGENTS_COVERS:
        case ACTION_AGENTS_REMOTE_COVERS:
        case ACTION_AGENTS_SWITCH:
        case ACTION_AGENTS_REMOTE_SWITCH:
        case ACTION_REDRAW:
        case ACTION_WPS_ID3SCREEN:
        case ACTION_NONE:
            return false;
        default:
            return true; /* local file/queue actions have no remote meaning */
    }
}
unsigned cider_wps_art_generation(void)
{
    return art_generation;
}

const char *cider_wps_art_key(void)
{
    return cider_active() ? key : "";
}

int wps_art_handle(int slot)
{
    if (cider_active())
        return have_art ? CIDER_ART_HANDLE : -1;
    return playback_current_aa_hid(slot);
}
bool wps_art_bitmap(int handle, struct bitmap **out)
{
    if (handle == CIDER_ART_HANDLE)
    {
        if (!have_art)
            return false;
        bitmap.width = bitmap.height = COVER_EDGE;
        bitmap.format = FORMAT_NATIVE;
        bitmap.data = core_get_data(art_buffer);
        *out = &bitmap;
        return true;
    }
    return bufgetdata(handle, 0, (void *)out) > 0;
}
bool wps_art_pin(int handle, bool pin)
{
    if (handle != CIDER_ART_HANDLE)
        return buf_pin_handle(handle, pin);
    if (pin)
    {
        if (!have_art)
            return false;
        core_pin(art_buffer);
    }
    else
        core_unpin(art_buffer);
    return true;
}
int cider_wps_volume(bool *muted)
{
    struct cider_status s;
    cider_status(&s);
    if (muted)
        *muted = s.muted;
    return s.volume;
}

/* Share the WPS L surface rather than allocating another 115 KiB image. */
bool cider_wps_show_art(void)
{
    bool usb = false;
    action_wait_for_release();
    for (;;)
    {
        cider_snapshot(&source);
        cider_request_art(source.art, "L");
        if (load_art(source.art))
        {
            fb_data *pixels = core_get_data_pinned(art_buffer);
            lcd_set_viewport(NULL);
            lcd_clear_display();
            lcd_bitmap(pixels, (LCD_WIDTH - COVER_EDGE) / 2, (LCD_HEIGHT - COVER_EDGE) / 2,
                       COVER_EDGE, COVER_EDGE);
            core_put_data_pinned(pixels);
            lcd_update();
        }
        int action = get_action(CONTEXT_STD, HZ / 10);
        if (action == ACTION_STD_CANCEL || action == ACTION_STD_MENU || action == ACTION_STD_OK) break;
        if (default_event_handler(action) == SYS_USB_CONNECTED) { usb = true; break; }
    }
    /* The surface may now belong to another track; make the WPS rebind it. */
    have_art = false;
    return usb;
}
