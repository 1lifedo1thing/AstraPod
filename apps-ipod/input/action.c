/***************************************************************************
 * Original code from RockBox
 * was: apps/action.c
 * Copyright (C) 2006 Jonathan Gordon
 * Copyright (C) 2017 William Wilgus
 * Portions Copyright (C) 2026 RockPod contributors
 * GNU General Public License (version 2+)
 *
 * Turns raw button events into context-sensitive actions: applies the
 * keymap for the current context, handles repeat and long-press, and
 * drives the backlight and keyclick.
 *
 * A keymap is a flat table of {action, button, prerequisite-button} rows,
 * searched in order for the first row matching the button just pressed. The
 * prerequisite field is what expresses "this combination" and "this button
 * after that one"; BUTTON_NONE means no prerequisite. Contexts fall back to
 * one another, so a context need only list what it changes and the search
 * continues into the parent context on no match.
 *
 * Long presses cannot be recognised on press, only on release or on the
 * repeat timer, so get_action() holds state between calls -- the last button,
 * when it went down, and whether its action has already been reported. That
 * state is why the action layer must be driven from one place and why
 * get_action() is not reentrant.
 *
 * Parts, in order:
 *   - the pending-action state carried between calls
 *   - keymap lookup and context fallback
 *   - press, repeat, release and long-press timing
 *   - software keylock and the action filters
 *   - get_action()/get_custom_action() and the touch/scroll helpers
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "config.h"
#include "ui/perf.h"
#include "plugins/rock_compat.h"
#include "plugins/rock_keymap_format.h"
#include "lang.h"

#include "speech/language.h"

#include "system/appevents.h"
#include "button.h"
#include "kernel.h"
#include "system/activity.h"
#include "button_chord.h"
#include "action.h"
#include "input/agents_shortcut.h"
#include "ui/scene.h"
#include "ui/native_theme_runtime.h"
#include "screens/playback/wps.h"

static int wheel_transport_pressed;
static bool page_owns_play;
void action_set_page_play(bool page_play)
{
    page_owns_play = page_play;
}

static int wheel_transport_keys(int button)
{
    bool play_transport = !page_owns_play ||
                          wheel_transport_pressed == BUTTON_PLAY;
    const int transport = BUTTON_LEFT | BUTTON_RIGHT |
                          (play_transport ? BUTTON_PLAY : 0);
    if (!(button & transport) ||
        (button & (SYS_EVENT | BUTTON_MULTIMEDIA | BUTTON_REDRAW | BUTTON_REMOTE)))
        return BUTTON_NONE;

    return button & BUTTON_MAIN;
}

/* Claim physical transport keys after the Now Playing chord. */
static bool wheel_transport(int button)
{
    static bool repeated;
    int keys = wheel_transport_keys(button);
    if (keys == BUTTON_NONE)
        return false;
    if (keys != BUTTON_LEFT && keys != BUTTON_RIGHT && keys != BUTTON_PLAY)
    {
        if (repeated &&
            (wheel_transport_pressed & (BUTTON_LEFT | BUTTON_RIGHT)))
            wps_wheel_transport(ACTION_WPS_STOPSEEK);
        wheel_transport_pressed = BUTTON_NONE;
        return true;
    }

    if (button & BUTTON_REL)
    {
        if (keys == wheel_transport_pressed)
        {
            if (keys == BUTTON_PLAY)
            {
                if (!repeated)
                    wps_wheel_transport(ACTION_WPS_PLAY);
            }
            else
                wps_wheel_transport(repeated ? ACTION_WPS_STOPSEEK :
                        keys == BUTTON_LEFT ? ACTION_WPS_SKIPPREV :
                                             ACTION_WPS_SKIPNEXT);
            wheel_transport_pressed = BUTTON_NONE;
        }
    }
    else if (button & BUTTON_REPEAT)
    {
        if (keys == wheel_transport_pressed)
        {
            repeated = true;
            if (keys != BUTTON_PLAY)
                wps_wheel_transport(keys == BUTTON_LEFT ? ACTION_WPS_SEEKBACK :
                                                          ACTION_WPS_SEEKFWD);
        }
    }
    else
    {
        wheel_transport_pressed = keys;
        repeated = false;
    }
    return true;
}
#ifdef HAVE_WHEEL_WPS_CHORD
#include "screens/system/agents_screen.h"
#include "system/activity.h"
#include "thread.h"
#include "kernel.h"
static struct agents_shortcut_state shortcut;
static bool ui_polling;
static unsigned int ui_thread;

void agents_shortcut_commit_select(void)
{
    shortcut.select_committed = true;
}

#ifdef HAVE_USB_PODLINK
#include "podlink.h"
#include "screens/playback/cider.h"
#include "screens/playback/handoff.h"
#include "system/podlink_time.h"
#include "screens/system/agents_background.h"
#include "input/remote_menu.h"
#include "root_menu.h"
#ifdef IPOD_ACCESSORY_PROTOCOL
#include "iap/agents_volume.h"
#include "iap/remote_capture.h"
#endif
static struct agents_cover_chord_state cover_chord;

static int wheel_cover_button(int button, bool transport, bool *fire)
{
    /* Keep transport combinations out of the Cover Flow chord. */
    if (transport && wheel_transport_keys(button))
    {
        *fire = false;
        return button;
    }
    return agents_cover_chord_button(&cover_chord, button, button_status(),
                                    true, fire);
}
#ifdef IPOD_ACCESSORY_PROTOCOL
static long raw_remote_filter(long button);
static int raw_ui_timeout(int timeout);
#endif
#endif
static long raw_ui_cancel(void)
{
    static bool release;
    release = !release;
    return BUTTON_MENU | (release ? 0 : BUTTON_REL);
}

/* Switch between the playback and Agents screens even without a host. */
static int wheel_shortcut_button(int button, bool talking, bool raw, int *action)
{
    *action = ACTION_NONE;
    enum current_activity activity = get_current_activity();
    bool fruit_playback = ui_wheel_navigation() && activity != ACTIVITY_ARCADE &&
                          activity != ACTIVITY_SPIKE &&
                          activity != ACTIVITY_MUSICQUIZ;
    if (fruit_playback && activity == ACTIVITY_USBSCREEN && !shortcut.latched)
        return button;
    bool switch_agents = false;
#ifdef HAVE_USB_PODLINK
    switch_agents = activity == ACTIVITY_AGENTS ||
                    activity == ACTIVITY_WPS || activity == ACTIVITY_LYRICS ||
                    (!fruit_playback && podlink_host_connected());
#endif
    if (raw && switch_agents && !shortcut.latched && !shortcut.ignored)
        return button;
    bool fire;
    button = agents_shortcut_button(&shortcut, button, button_status(),
                                    switch_agents && talking, &fire);
    /* PLAY may have reached transport before SELECT joined the chord. */
    if (shortcut.latched && wheel_transport_pressed == BUTTON_PLAY)
        wheel_transport_pressed = BUTTON_NONE;
    if (fire)
    {
        if (switch_agents)
            *action = ACTION_AGENTS_SWITCH;
        else
        {
            agents_nav_request(AGENTS_NAV_WPS, false);
            *action = ACTION_TREE_WPS;
        }
    }
    return button;
}

#ifdef HAVE_USB_PODLINK
static int raw_volume_button(int button)
{
    if (button & (SYS_EVENT | BUTTON_MULTIMEDIA | BUTTON_REDRAW)) return button;
#ifdef IPOD_ACCESSORY_PROTOCOL
    button = iap_volume_filter(button);
    if ((button & BUTTON_REMOTE) == BUTTON_RC_VOL_UP)
        return BUTTON_SCROLL_BACK;
    if ((button & BUTTON_REMOTE) == BUTTON_RC_VOL_DOWN)
        return BUTTON_SCROLL_FWD;
#endif
    return button;
}
#endif
static long raw_ui_filter(long button)
{
    /* Audio/decoder threads also read buttons; they must never write RTC. */
    if (thread_self() != ui_thread || rock_ui_raw()) return button;
#if defined(BUTTON_SCROLL_BACK) && defined(BUTTON_SCROLL_FWD)
    if (!(button & (SYS_EVENT | BUTTON_MULTIMEDIA | BUTTON_REDRAW)) &&
        (button & (BUTTON_SCROLL_BACK | BUTTON_SCROLL_FWD)))
        ui_scene_snap_push();
#endif
#ifdef HAVE_USB_PODLINK
    cider_source_poll();
#endif
    if (ui_polling) return button;
#ifdef HAVE_USB_PODLINK
    podlink_time_sync();
#endif
    if (button & SYS_EVENT) return button;
#ifdef HAVE_USB_PODLINK
    cider_play_status();
#ifdef IPOD_ACCESSORY_PROTOCOL
    iap_volume_context(false);
    if (button == BUTTON_NONE) button = iap_agents_volume_take();
    button = raw_volume_button(button);
#endif
    if (button & SYS_EVENT) return button;
    bool fire;
    button = wheel_cover_button(button, false, &fire);
    if (fire && agents_nav_pending() == AGENTS_NAV_NONE)
    {
        agents_nav_request(agents_cover_toggle_target(), false);
        return BUTTON_MENU;
    }
#endif
    int action;
    if (shortcut.latched || agents_nav_pending() == AGENTS_NAV_NONE)
        button = wheel_shortcut_button(button, false, true, &action);
    if (agents_nav_pending() != AGENTS_NAV_NONE) return raw_ui_cancel();
#ifdef IPOD_ACCESSORY_PROTOCOL
    button = raw_remote_filter(button);
    if (button == REMOTE_COVERS_BUTTON)
    {
        agents_nav_request(agents_cover_toggle_target(), true);
        return BUTTON_MENU;
    }
    return button;
#else
    return button;
#endif
}
void agents_shortcut_init(void)
{
    ui_thread = thread_self();
#ifdef IPOD_ACCESSORY_PROTOCOL
    iap_agents_volume_enable(false);
    iap_volume_context(false);
#endif
    button_set_ui_filter(raw_ui_filter);
#ifdef IPOD_ACCESSORY_PROTOCOL
    button_set_ui_timeout(raw_ui_timeout);
#endif
}
#endif

#ifdef HAVE_USB_PODLINK
static bool shortcut_talking;
static unsigned long shortcut_talking_at;
void agents_shortcut_talking(bool talking)
{
    if (talking && !shortcut_talking)
        shortcut_talking_at = current_tick;
    shortcut_talking = talking;
}
#endif
#if defined(IPOD_ACCESSORY_PROTOCOL) && defined(HAVE_USB_PODLINK)
#include "input/agents_remote.h"
#include "iap/remote_capture.h"
#include "iap/agents_volume.h"
#include "system/activity.h"
static struct agents_remote_state remote;
#endif
#include "kernel.h"
#include "core_alloc.h"

#include "widgets/splash.h"
#include "settings/settings.h"
#include "system/app_util.h"
#include "audio/sound_feedback.h"
#include "system/shutdown.h"
#include "ui/frame.h" /* ui_inhibit_flush */
#include "ui/statusbar.h"
#include "usb.h"
#include "widgets/dialog.h"
#include "screens/extras/extras_alarm_ring.h"
#include "widgets/usb_confirm.h"


#include "backlight.h"
#include "power.h"

/*#define LOGF_ENABLE*/
#include "logf.h"

#define REPEAT_WINDOW_TICKS HZ/4
#define ACTION_FILTER_TICKS HZ/2 /* timeout between filtered actions SL/BL */

/* act_cur holds action state during get_action() call */
typedef struct
{
    int                            action;
    int                            button;
    int                            context;
    int                            timeout;
    const struct button_mapping   *items;
    const struct button_mapping* (*get_context_map)(int);
    bool                           is_prebutton;
    bool                           fruit_nav;
    bool                           native_play;
} action_cur_t;

/* act_last holds action state between get_action() calls */
typedef struct
{
    int      action;
    long     tick;
    int      button;
    int      context;
    intptr_t data;

    unsigned int backlight_mask;
    long         bl_filter_tick;


    bool          repeated;
    bool          wait_for_release;

#ifndef DISABLE_ACTION_REMAP
    int     key_remap;
#endif

} action_last_t;

/* holds the action state between calls to get_action \ get_action_custom) */
static action_last_t action_last =
{
    .action           = ACTION_NONE,
    .button           = BUTTON_NONE | BUTTON_REL, /* allow the ipod wheel to
                                                     work on startup */
    .context          = CONTEXT_STD,
    .data             = 0,
    .repeated         = false,
    .tick             = 0,
    .wait_for_release = false,

#ifndef DISABLE_ACTION_REMAP
    .key_remap = 0,
#endif


    .backlight_mask = SEL_ACTION_NONE,
    .bl_filter_tick = 0,

}; /* action_last_t action_last */

#ifdef ASTRAPOD_ROCK_COMPAT
static action_last_t rock_action_last;

void rock_action_reset(void)
{
    rock_action_last = (action_last_t){ .button = BUTTON_REL,
                                      .context = CONTEXT_STD };
}

#ifdef HAVE_WHEEL_WPS_CHORD
/* Keep held raw-plugin chord keys from firing native chords after handoff. */
static bool rock_sync_native_chords(unsigned int held, bool exit_raw)
{
    const unsigned int wps = BUTTON_SELECT | BUTTON_PLAY;

    if (!(held & BUTTON_SELECT))
    {
        shortcut.select_held = false;
        shortcut.select_committed = false;
    }

    if ((held & wps) == wps)
    {
        shortcut.latched = true;
        shortcut.ignored = false;
        shortcut.remaining = wps;
        button_chord_begin();
#ifdef HAVE_USB_PODLINK
        cover_chord.latched = false;
        cover_chord.remaining = 0;
#endif
        return true;
    }

#ifdef HAVE_USB_PODLINK
    const unsigned int cover = BUTTON_SELECT | BUTTON_MENU;
    unsigned int cover_held = held & cover;
    if (cover_held == cover || (exit_raw && cover_held))
    {
        cover_chord.latched = true;
        cover_chord.remaining = cover_held;
        shortcut.latched = false;
        shortcut.ignored = false;
        shortcut.remaining = 0;
        return true;
    }
    cover_chord.remaining &= held;
    if (!cover_chord.remaining && !cover_held)
        cover_chord.latched = false;
#else
    (void)exit_raw;
#endif

    shortcut.remaining &= held;
    if (!shortcut.remaining && !(held & wps))
        shortcut.latched = false;
    if (!(held & wps))
        shortcut.ignored = false;
    return false;
}
#endif

void rock_action_handoff_native(bool wait_for_release, bool exit_raw)
{
    bool chord_latched = false;
#ifdef HAVE_WHEEL_WPS_CHORD
    chord_latched = rock_sync_native_chords(button_status(), exit_raw);
#else
    (void)exit_raw;
#endif
    if (wait_for_release && !chord_latched)
    {
        /* Native UI must finish the keypress begun by the raw plugin. */
        action_last.button = rock_action_last.button;
        action_wait_for_release_preserve_queue();
        return;
    }
    action_handoff_enter();
}
#endif

/******************************************************************************
** INTERNAL ACTION FUNCTIONS **************************************************
*******************************************************************************
*/

/******************************************
* has_flag compares value to a (SINGLE) flag
* returns true if set, false otherwise
*/
static inline bool has_flag(unsigned int value, unsigned int flag)
{
    return ((value & flag) == flag);
}

/* HELPER FUNCTIONS selective softlock and backlight */

/****************************************************************
* is_action_filtered, selective softlock and backlight use this
* to lookup which actions are filtered, matches are only true if
* action is found and supplied SEL_ACTION mask has the flag.
* returns false if the action isn't found or isn't enabled,
* true if the action is found and is enabled
*/
static bool is_action_filtered(int action, unsigned int mask, int context)
{
    /* context is read only by the logf() in the default case below, which
     * compiles away without ROCKBOX_HAS_LOGF -- on both players. Callers pass
     * it and logf builds use it, so it stays. */
    (void)context;

    bool match = false;

    switch (action)
    {
        case ACTION_NONE:
            break;
        /* Actions that are not mapped will not turn on the backlight */
        case ACTION_UNKNOWN:
            match = has_flag(mask, SEL_ACTION_NOUNMAPPED);
            break;
        case ACTION_WPS_PLAY:
            match = has_flag(mask, SEL_ACTION_PLAY);
            break;
        /* case ACTION_STD_PREVREPEAT:*/ /* seek not exempted outside of WPS */
        /* case ACTION_STD_NEXTREPEAT: */
        case ACTION_WPS_SEEKBACK:
        case ACTION_WPS_SEEKFWD:
        case ACTION_WPS_STOPSEEK:
            match = has_flag(mask, SEL_ACTION_SEEK);
            break;
        /* case ACTION_STD_PREV: */ /* skip/scrollwheel not */
        /* case ACTION_STD_NEXT: */ /* exempted outside of WPS */
        case ACTION_WPS_SKIPNEXT:
        case ACTION_WPS_SKIPPREV:
            match = has_flag(mask, SEL_ACTION_SKIP);
            break;
        case ACTION_WPS_VOLUP:
        case ACTION_WPS_VOLDOWN:
            match = has_flag(mask, SEL_ACTION_VOL);
            break;
        case ACTION_SETTINGS_INC:
        case ACTION_SETTINGS_INCREPEAT:
        case ACTION_SETTINGS_DEC:
        case ACTION_SETTINGS_DECREPEAT:
            /* Never a volume action here. Listed explicitly rather than left
             * to default:, which logs every action it sees as unfiltered. */
            match = false;
            break;
        default:
            /* display action code of unfiltered actions */
            logf ("unfiltered actions: context: %d action: %d, last btn: %d, \
                  mask: %d", context, action, action_last.button, mask);
            break;
    }/*switch*/

    return match;
}

/*******************************************************************************
* is_action_discarded:
* Most every action takes two rounds through get_action_worker,
* once for the keypress and once for the key release,
* actions with pre_button codes take even more, some actions however, only
* take once; actions defined with only a button and no release/repeat event,
* these actions should be acted upon immediately except when we have
* selective backlighting/softlock enabled and in this case we only act upon
* them immediately if there is no chance they have another event tied to them
* determined using !is_prebutton or if action is completed
* returns true if event was discarded and false if it was kept
*/
static bool is_action_discarded(action_cur_t *cur, bool filtered, long *tick)
{
    bool ret = true;
    bool completed = (cur->button & (BUTTON_REPEAT | BUTTON_REL)) != 0;

    /* Scrollwheel doesn't generate release events  */
    completed |= (cur->button & (BUTTON_SCROLL_BACK | BUTTON_SCROLL_FWD)) != 0;

    /*directly after a match a key release event may trigger another*/
    if (filtered && cur->action != ACTION_UNKNOWN)
    {
        *tick = current_tick + ACTION_FILTER_TICKS;
    }
    /* has button been released/repeat or is this the only action it could be */
    if (completed || !cur->is_prebutton)
    {
        /* if the action is not filtered and this isn't just a
        * key release event then return false
        * keeping action, and reset tick
        */
        if (!filtered && *tick < current_tick)
        {
            *tick = 0;
             ret  = false;
        }
    }

    return ret;
}

/*******************************************************
* action_handle_backlight is used to both delay
* and activate the backlight if HAVE_BACKLIGHT
* and SEL_ACTION_ENABLED; backlight state is
* set true/false and ignore_next sets the backlight
* driver to ignore backlight_on commands from
* other modules for a finite duration;
* Ignore is set each time the action system
* handles the backlight as a precaution since, if
* the action system was not triggered the device would
* appear unresponsive to the user.
* If a backlight_on event hasn't been handled in the
* ignore duration it will timeout and the next call
* to backlight_on will trigger as normal
*/
static void action_handle_backlight(bool backlight, bool ignore_next)
{
    if (backlight)
    {
        backlight_on_ignore(false, 0);
        backlight_on();
    }

    backlight_on_ignore(ignore_next, 5*HZ);/*must be set everytime we handle bl*/


}


static long action_wait_button(int timeout)
{
    if (!ui_perf_enabled())
        return button_get_w_tmo(timeout);
    uint32_t start = USEC_TIMER;
    long button = button_get_w_tmo(timeout);
    ui_perf_note_button_wait((uint32_t)USEC_TIMER - start);
    return button;
}

/******************************************************************
* action_poll_button filters button presses for get_action_worker;
* if button_get_w_tmo returns...
* BUTTON_NONE, SYS_EVENTS, MULTIMEDIA BUTTONS, ACTION_REDRAW
* they are allowed to pass immediately through to handler.
* if waiting for button release ACTION_NONE is returned until
* button is released/repeated.
*/
#if defined(IPOD_ACCESSORY_PROTOCOL) && defined(HAVE_USB_PODLINK)
static int remote_context(int context)
{
    if (context == CONTEXT_AGENTS)
        return agents_fruit_nav() ? REMOTE_AGENTS_FRUIT : REMOTE_AGENTS;
    if (context == CONTEXT_WPS) return REMOTE_WPS;
    if (context == CONTEXT_QUICKSCREEN) return REMOTE_QUICKSCREEN;
    if (context == (CONTEXT_PLUGIN | CONTEXT_PHOTO_VIEW))
        return REMOTE_NATIVE;
    if (get_current_activity() == ACTIVITY_ALBUMCOVERS) return REMOTE_COVERS;
    if (agents_nav_has(AGENTS_NAV_TRACKS) &&
        get_current_activity() == ACTIVITY_DATABASEBROWSER) return REMOTE_ALBUM_LIST;
    return REMOTE_OTHER;
}
static int raw_ui_timeout(int timeout)
{
    if (rock_ui_raw()) return timeout;
    if (thread_self() != ui_thread || ui_polling || remote_input_active) return timeout;
    if (remote.queued) return TIMEOUT_NOBLOCK;
    if (agents_remote_pending(&remote) && (timeout < 0 || timeout > HZ / 10))
        return HZ / 10;
    return timeout;
}
static long raw_remote_filter(long button)
{
    if (remote_input_active) return button;
    return agents_remote_button(&remote, remote_context(CONTEXT_STD), button,
                                button_status(), current_tick);
}
static int remote_poll(int timeout, int context)
{
    (void)context;
    if (remote_input_active)
    {
        remote = (struct agents_remote_state){0};
        return action_wait_button(timeout);
    }
    if (remote.queued) return BUTTON_NONE;
    if (agents_remote_pending(&remote) && (timeout < 0 || timeout > HZ / 10))
        timeout = HZ / 10;
    if (remote.tap_pending && !remote.second)
    {
        unsigned long age = (unsigned long)current_tick - remote.released;
        int left = age > REMOTE_TAP_WINDOW_TICKS ? 0 :
                   REMOTE_TAP_WINDOW_TICKS - age + 1;
        if (timeout < 0 || timeout > left) timeout = left;
    }
    int button = action_wait_button(TIMEOUT_NOBLOCK);
    if (button == BUTTON_NONE)
        button = iap_agents_volume_take();
    if (button == BUTTON_NONE && timeout != TIMEOUT_NOBLOCK)
        button = action_wait_button(timeout);
    if (button == BUTTON_NONE)
        button = iap_agents_volume_take();
    return button;
}
#endif

#ifdef HAVE_USB_PODLINK
int agents_shortcut_get_button(int timeout)
{
    if (agents_nav_pending() != AGENTS_NAV_NONE) return raw_ui_cancel();
    int activity = get_current_activity();
    ui_polling = true;
#ifdef IPOD_ACCESSORY_PROTOCOL
    iap_volume_context(false);
    int context = remote_context(activity == ACTIVITY_AGENTS ? CONTEXT_AGENTS : CONTEXT_STD);
    int button = remote_poll(timeout, context);
#else
    int button = action_wait_button(timeout);
#endif
    ui_polling = false;
    podlink_time_sync();
    agents_background_play_tone();
    bool fire;
    button = wheel_cover_button(button, false, &fire);
    if (fire || button == REMOTE_COVERS_BUTTON)
    {
        agents_nav_request(agents_cover_toggle_target(), !fire);
        return BUTTON_MENU;
    }
    int action;
    button = wheel_shortcut_button(button,
                                    shortcut_talking &&
                                    (unsigned long)current_tick -
                                    shortcut_talking_at > (3 * HZ + 19) / 20,
                                    false, &action);
    if (action == ACTION_TREE_WPS) return raw_ui_cancel();
    if (action == ACTION_AGENTS_SWITCH) return AGENTS_SHORTCUT_BUTTON;
#ifdef IPOD_ACCESSORY_PROTOCOL
    if (!remote_input_active)
        button = agents_remote_button(&remote, context, button, button_status(),
                                       current_tick);
    if (remote_input_active) return button;
    if (button == REMOTE_COVERS_BUTTON)
    {
        agents_nav_request(agents_cover_toggle_target(), true);
        return BUTTON_MENU;
    }
#endif
    return remote_menu_button(raw_volume_button(button));
}
#endif

#if defined(IPOD_ACCESSORY_PROTOCOL) && defined(HAVE_USB_PODLINK)
static bool remote_volume_action(action_cur_t *cur)
{
    int button = cur->button;
    if (button & (SYS_EVENT | BUTTON_MULTIMEDIA | BUTTON_REDRAW)) return false;
    int key = button & BUTTON_REMOTE;
    if (key != BUTTON_RC_VOL_UP && key != BUTTON_RC_VOL_DOWN) return false;
    bool up = key == BUTTON_RC_VOL_UP;
    if (cur->context == CONTEXT_WPS)
    {
        if (!cider_active() && get_current_activity() != ACTIVITY_LYRICS) return false;
        cur->action = up ? ACTION_WPS_VOLUP : ACTION_WPS_VOLDOWN;
        return true;
    }
    if (cur->context == CONTEXT_AGENTS) return false;
    if (cur->context == CONTEXT_QUICKSCREEN)
    {   /* Remote arrows select slots; only the wheel changes volume. */
        /* Ordinary release is not another step. REL|REPEAT is the existing
         * atomic per-report step from the host volume bridge. */
        cur->action = (button & BUTTON_REL) && !(button & BUTTON_REPEAT) ?
                      ACTION_NONE : up ? ACTION_QS_TOP : ACTION_QS_DOWN;
        return true;
    }
    if (cur->context == CONTEXT_PLUGIN &&
        get_current_activity() == ACTIVITY_ALBUMCOVERS)
    {
        cur->button = up ? BUTTON_SCROLL_BACK : BUTTON_SCROLL_FWD;
        return false;
    }
    /* Non-list contexts ignore list movement; no volume shortcut. */
    cur->action = up ? ACTION_STD_PREV : ACTION_STD_NEXT;
    return true;
}
#endif

static inline bool action_poll_button(action_last_t *last, action_cur_t *cur)
{
    bool ret = true;
    int *button = &cur->button;
#ifdef ASTRAPOD_ROCK_COMPAT
    if (last == &rock_action_last)
    {
        *button = action_wait_button(cur->timeout);
        goto classify_button;
    }
#endif
#ifdef HAVE_WHEEL_WPS_CHORD
    ui_polling = true;
#endif

#if defined(IPOD_ACCESSORY_PROTOCOL) && defined(HAVE_USB_PODLINK)
    iap_volume_context(cur->context == CONTEXT_WPS && !cider_active());
    int context = remote_context(cur->context);
    *button = remote_poll(cur->timeout, context);
    *button = iap_volume_filter(*button);
    int volume_button = *button;
    if (remote_volume_action(cur))
    {
        /* A queued remote step cannot reuse the wheel's acceleration data. */
        last->button = volume_button;
        last->data = 0;
        last->action = cur->action;
        last->tick = current_tick;
        last->repeated = false;
        last->wait_for_release = false;
        ui_polling = false;
        podlink_time_sync();
        return true;
    }
#else
    *button = action_wait_button(cur->timeout);
#endif
#ifdef HAVE_WHEEL_WPS_CHORD
    ui_polling = false;
#endif
    bool transport = cur->fruit_nav && ui_wheel_navigation();
#ifdef HAVE_WHEEL_WPS_CHORD
#ifdef HAVE_USB_PODLINK
    podlink_time_sync();
    agents_background_play_tone();
    bool fire;
    *button = wheel_cover_button(*button, transport, &fire);
    if (fire)
    {
        last->button = BUTTON_REL;
        last->action = ACTION_NONE;
        last->wait_for_release = false;
        *button = ACTION_AGENTS_COVERS;
        return true;
    }
    bool talking = shortcut_talking &&
        (unsigned long)current_tick - shortcut_talking_at > (3 * HZ + 19) / 20;
#else
    bool talking = false;
#endif
    int shortcut_action;
    *button = wheel_shortcut_button(*button, talking, false, &shortcut_action);
    if (shortcut_action != ACTION_NONE)
    {
        last->button = BUTTON_REL;
        last->action = ACTION_NONE;
        last->wait_for_release = false;
        *button = shortcut_action;
        if (shortcut_action == ACTION_TREE_WPS)
        {
            /* Use the lyrics viewer's normal exit to its owning WPS. */
            *button = get_current_activity() == ACTIVITY_LYRICS ?
                      ACTION_WPS_MENU : ACTION_NONE;
        }
        return true;
    }
#endif

    if (transport && wheel_transport(*button))
    {
        cur->action = ACTION_NONE;
        return true;
    }

#if defined(IPOD_ACCESSORY_PROTOCOL) && defined(HAVE_USB_PODLINK)
    int physical_button = *button;
    if (!remote_input_active)
        *button = agents_remote_button(&remote, context, *button,
                                        button_status(), current_tick);
    /* The dock can synthesize native Play events for its own shortcuts. */
    cur->native_play = *button == physical_button;
    if (*button == REMOTE_LYRICS_BUTTON)
    {
        /* The gesture consumes the physical release across both views. */
        last->button = BUTTON_REL;
        last->action = ACTION_NONE;
        last->wait_for_release = false;
        *button = ACTION_WPS_LYRICS;
        return true;
    }
    if (*button == REMOTE_WPS_BUTTON)
    {
        *button = ACTION_REMOTE_WPS;
        return true;
    }
    if (*button == REMOTE_SWITCH_BUTTON)
    {
        last->button = BUTTON_REL;
        last->action = ACTION_NONE;
        last->wait_for_release = false;
        *button = ACTION_AGENTS_REMOTE_SWITCH;
        return true;
    }
    if (*button == REMOTE_COVERS_BUTTON)
    {
        last->button = BUTTON_REL;
        last->action = ACTION_NONE;
        last->wait_for_release = false;
        *button = ACTION_AGENTS_REMOTE_COVERS;
        return true;
    }
#endif

#ifdef ASTRAPOD_ROCK_COMPAT
classify_button:
#endif
   /* ********************************************************
    * Can return button immediately, sys_event & multimedia
    * button presses don't use the action system, Data from
    * sys events can be pulled with button_get_data.
    * BUTTON_REDRAW should result in a screen refresh
    */
    if (*button == BUTTON_NONE || (*button & (SYS_EVENT|BUTTON_MULTIMEDIA)) != 0)
    {
        return true;
    }
    else if (*button == BUTTON_REDRAW)
    {   /* screen refresh */
        *button = ACTION_REDRAW;
        return true;
    }
   /* *************************************************
    * If waiting for release, Don't send any buttons
    * through until we see the release event
    */
    if (last->wait_for_release)
    {
        if (has_flag(*button, BUTTON_REL))
        { /* remember the button for button eating on context change */
            last->wait_for_release = false;
            last->button = *button;
        }

        *button = ACTION_NONE;
    }
   /* *********************************************
    * Scrollwheel doesn't generate release events
    * further processing needed
    */
    else if ((last->button & (BUTTON_SCROLL_BACK | BUTTON_SCROLL_FWD)) != 0)
    {
        ret = false;
    }
   /* *************************************************************
    * On Context Changed eat all buttons until the previous button
    * was |BUTTON_REL (also eat the |BUTTON_REL button)
    */
    else if ((cur->context != last->context) && ((last->button & BUTTON_REL) == 0))
    {
        if (has_flag(*button, BUTTON_REL))
        {
            last->button = *button;
            last->action = ACTION_NONE;
            *button = ACTION_NONE;
        }
        else if ((*button & (BUTTON_SCROLL_BACK | BUTTON_SCROLL_FWD)) != 0)
        {
            /* Scrollwheel has no release events so it can never satisfy the
             * context-change gate.  Let it through and update the context. */
            ret = false;
        }
        else
        {
            *button = ACTION_NONE;
        }
    }
   /* ****************************
    * regular button press,
    * further processing needed
    */
    else
    {
        ret = false;
    }

    /* current context might contain ALLOW_SOFTLOCK save prior to stripping it */
    if (!ret)
    {
        last->context = cur->context;
    }

    return ret;
}

/*********************************************
* update_screen_has_lock sets screen_has_lock
* if passed context contains ALLOW_SOFTLOCK
* and removes ALLOW_SOFTLOCK from the passed
* context flag
*/
static inline void update_screen_has_lock(action_last_t *last, action_cur_t *cur)
{
    (void) last;
    (void) cur;
    return;
}

/***********************************************
* handles touch event processing
*/
static inline bool get_action_touchscreen(action_last_t *last, action_cur_t *cur)
{
    (void) last;
    (void) cur;
    return false;
}

/******************************************************************************
* button_flip_horizontally, passed button is horizontally inverted to support
* RTL language if the given language and context combination require it
* Affected contexts: CONTEXT_STD, CONTEXT_TREE, CONTEXT_LIST, CONTEXT_MAINMENU
* Affected buttons with rtl language:
* BUTTON_LEFT, BUTTON_RIGHT,
* Affected buttons with rtl language and !simulator:
* BUTTON_SCROLL_BACK, BUTTON_SCROLL_FWD, BUTTON_MINUS, BUTTON_PLUS
*/
static inline void button_flip_horizontally(int context, int *button)
{

    int newbutton = *button;
    if (!(lang_is_rtl() && ((context == CONTEXT_STD) ||
        (context == CONTEXT_TREE) || (context == CONTEXT_LIST) ||
        (context == CONTEXT_MAINMENU))))
    {
        return;
    }

#if defined(BUTTON_LEFT) && defined(BUTTON_RIGHT)
    newbutton &= ~(BUTTON_LEFT | BUTTON_RIGHT);
    if (has_flag(*button, BUTTON_LEFT))
    {
        newbutton |= BUTTON_RIGHT;
    }

    if (has_flag(*button, BUTTON_RIGHT))
    {
        newbutton |= BUTTON_LEFT;
    }
#else
#warning "BUTTON_LEFT / BUTTON_RIGHT not defined!"
#endif

    newbutton &= ~(BUTTON_SCROLL_BACK | BUTTON_SCROLL_FWD);
    if (has_flag(*button, BUTTON_SCROLL_BACK))
    {
        newbutton |= BUTTON_SCROLL_FWD;
    }

    if (has_flag(*button, BUTTON_SCROLL_FWD))
    {
        newbutton |= BUTTON_SCROLL_BACK;
    }


    *button = newbutton;
} /* button_flip_horizontally */

/**********************************************************************
* action_code_worker is the worker function for action_code_lookup.
* returns ACTION_UNKNOWN or the requested return value from the list.
* BE AWARE IF YOUR DESIRED ACTION IS IN A LOWER 'CHAINED' CONTEXT::
* *** is_prebutton can miss pre_buttons
* ** An action without pre_button_code (pre_button_code = BUTTON_NONE)
* *  will be returned from the higher context
*/
static inline int action_code_worker(action_last_t *last,
                                     action_cur_t  *cur,
                                              int  *end  )
{
    int ret = ACTION_UNKNOWN;
    int i = *end;
    unsigned int found = 0;
    while (cur->items[i].button_code != BUTTON_NONE)
    {
        if (cur->items[i].button_code == cur->button)
        {
            /********************************************************
            * { Action Code,   Button code,    Prereq button code }
            * CAVEAT: This will allways return the action without
            * pre_button_code (pre_button_code = BUTTON_NONE)
            * if it is found before 'falling through'
            * to a lower 'chained' context.
            *
            * Example: button = UP|REL, last_button = UP;
            *  while looking in CONTEXT_WPS there is an action defined
            *  {ACTION_FOO, BUTTON_UP|BUTTON_REL, BUTTON_NONE}
            *  then ACTION_FOO in CONTEXT_WPS will be returned
            *  EVEN THOUGH you are expecting a fully matched
            *  ACTION_BAR from CONTEXT_STD
            *  {ACTION_BAR, BUTTON_UP|BUTTON_REL, BUTTON_UP}
            */
            if (cur->items[i].pre_button_code == last->button)
            {   /* Always allow an exact match */
                found++;
                *end = i;
            }
            else if (!found && cur->items[i].pre_button_code == BUTTON_NONE)
            {   /* Only allow Loose match if exact match wasn't found */
                found++;
                *end = i;
            }
        }
        else if (has_flag(cur->items[i].pre_button_code, cur->button))
        { /* This could be another action depending on next button press */
            cur->is_prebutton = true;
            if (found > 1) /* There is already an exact match */
            {
                break;
            }
        }
        i++;
    }

    if (!found)
    {
        *end = i;
    }
    else
    {
        ret = cur->items[*end].action_code;
    }

    return ret;
}

/***************************************************************************
* get_next_context returns the next CONTEXT to be searched for action_code
* by action_code_lookup(); if needed it first continues incrementing till
* the end of current context map is reached; If there is another
* 'chained' context below the current context this new context is returned
* if there is not a 'chained' context to return, CONTEXT_STD is returned;
*/
static inline int get_next_context(const struct button_mapping *items, int i)
{
    while (items[i].button_code != BUTTON_NONE)
    {
        i++;
    }

    return (items[i].action_code == ACTION_NONE ) ?
            CONTEXT_STD : items[i].action_code;
}

/************************************************************************
* action_code_lookup passes current button, last button and is_prebutton
* to action_code_worker() which uses the current button map to
* lookup action_code.
* BE AWARE IF YOUR DESIRED ACTION IS IN A LOWER 'CHAINED' CONTEXT::
* *** is_prebutton can miss pre_buttons
* ** An action without pre_button_code (pre_button_code = BUTTON_NONE)
* *  will be returned from the higher context see action_code_worker()
*  for a more in-depth explanation
* places action into current_action
*/

static inline void action_code_lookup(action_last_t *last, action_cur_t *cur)
{
    int  action, i;
    int  context = cur->context;
    cur->is_prebutton = false;


#ifndef DISABLE_ACTION_REMAP
        /* attempt to look up the button in user supplied remap */
        if(last->key_remap && (context & CONTEXT_PLUGIN) == 0)
        {
            if ((cur->button & BUTTON_REMOTE) != 0)
            {
                context |= CONTEXT_REMOTE;
            }
            cur->items = core_get_data(last->key_remap);
            i = 0;
            action = ACTION_UNKNOWN;
            /* check the lut at the beginning for the desired context */
            while (cur->items[i].button_code != BUTTON_NONE)
            {
                if (cur->items[i].action_code == CORE_CONTEXT_REMAP(context))
                {
                    int entry = cur->items[i].button_code;
                    action = action_code_worker(last, cur, &entry);
                    if (action != ACTION_UNKNOWN)
                    {
                        cur->action = action;
                        return;
                    }
                }
                i++;
            }
        }
#endif

    i = 0;
    action  = ACTION_NONE;
    /* attempt to look up the button in the in-built keymaps */
    for(;;)
    {
        /* logf("context = %x",context); */
#if (BUTTON_REMOTE != 0)
        if ((cur->button & BUTTON_REMOTE) != 0)
        {
            context |= CONTEXT_REMOTE;
        }
#endif

        if ((context & CONTEXT_PLUGIN) && cur->get_context_map)
        {
            cur->items = cur->get_context_map(context);
        }
        else
        {
            cur->items = get_context_mapping(context);
        }

        if (cur->items != NULL)
        {
            action = action_code_worker(last, cur, &i);

            if (action == ACTION_UNKNOWN)
            {
                context = get_next_context(cur->items, i);

                if (context != (int)CONTEXT_STOPSEARCHING)
                {
                    i = 0;
                    continue;
                }
            }
        }
        /* No more items, action was found, or STOPSEARCHING was specified */
        break;
    }
    cur->action = action;
}


/*****************************************************
* do_softlock Handles softlock once action is known
* selective softlock allows user selected actions to
* bypass a currently locked state, special lock state
* autolock is handled here as well if HAVE_BACKLIGHT
*/
static inline void do_softlock(action_last_t *last, action_cur_t *cur)
{
    (void) last;
    (void) cur;
    return;
}

/**********************************************************************
* update_action_last copies the current action values into action_last
* saving the current state & allowing get_action_worker() to return
* while waiting for the next button press; Since some actions take
* multiple buttons, this allows those actions to be looked up and
* returned in a non-blocking way;
* Returns action, checks\sets repeated, plays keyclick (if applicable)
*/
static inline int update_action_last(action_last_t *last, action_cur_t *cur)
{
    int  action = cur->action;

    logf ("action system: context: %d last context: %d, action: %d, \
           last action: %d, button %d, last btn: %d, last repeated: %d, \
           last_data: %d", cur->context, last->context, cur->action,
           last->action, cur->button, last->button, last->repeated, last->data);

    if (action == last->action)
    {
        last->repeated = (current_tick < last->tick + REPEAT_WINDOW_TICKS);
    }
    else
    {
        last->repeated = false;
    }

    last->action = action;
#if defined(BUTTON_SCROLL_FWD) && defined(BUTTON_SCROLL_BACK)
    /* A click can move the touch sensor before the switch is released. */
    int context = cur->context & ~CONTEXT_REMOTE;
    int button = cur->button & ~BUTTON_REPEAT;
    bool photo_scroll = (context == (CONTEXT_PLUGIN | CONTEXT_PHOTO_GRID) ||
                         context == (CONTEXT_PLUGIN | CONTEXT_PHOTO_VIEW)) &&
                        (button == BUTTON_SCROLL_FWD ||
                         button == BUTTON_SCROLL_BACK);
    int previous = last->button & ~BUTTON_REPEAT;
    if (!photo_scroll || (previous != BUTTON_SELECT && previous != BUTTON_MENU))
#endif
        last->button = cur->button;
#ifdef BUTTON_REMOTE
    last->data   = cur->button & BUTTON_REMOTE ? 0 : button_get_data();
#else
    last->data   = button_get_data();
#endif
    last->tick   = current_tick;

    /* Produce keyclick */
    keyclick_click(false, action);

    return action;
}

/********************************************************
* init_act_cur initializes passed struct action_cur_t
* with context, timeout,and get_context_map.
* other values set to default
* if get_context_map is NULL standard
* context mapping will be used
*/
static void init_act_cur(action_cur_t *cur,
                         int  context, int  timeout,
                         const struct button_mapping* (*get_context_map)(int))
{
    cur->action              = ACTION_UNKNOWN;
    cur->button              = BUTTON_NONE;
    cur->context             = context & ~CONTEXT_FRUIT_NAV;
    cur->fruit_nav           = (context & CONTEXT_FRUIT_NAV) != 0;
    cur->is_prebutton        = false;
    cur->native_play         = true;
    cur->items               = NULL;
#ifdef HAVE_USB_PODLINK
    if (handoff_pending() && (timeout < 0 || timeout > HZ / 10))
        timeout = HZ / 10;
#endif
    cur->timeout             = timeout;
    cur->get_context_map = get_context_map;
}

/*******************************************************
* do_backlight allows exemptions to the backlight on
* user selected actions; Actions need to be looked up
* before the decision to turn on backlight is made,
* if selective backlighting is enabled then
* filter first keypress events may need
* to be taken into account as well
* IF SEL_ACTION_ENABLED then:
* Returns action or is FFKeypress is enabled,
* ACTION_NONE on first keypress
* delays backlight_on until action is known
* handles backlight_on if needed
*/
static inline int do_backlight(action_last_t *last, action_cur_t *cur, int action)
{

    if (!has_flag(last->backlight_mask, SEL_ACTION_ENABLED)
        || (action & (SYS_EVENT|BUTTON_MULTIMEDIA)) != 0
        || action == ACTION_REDRAW)
    {
        return action;
    }

    bool filtered;
    bool bl_activate = false;
    bool bl_is_off = !is_backlight_on(false);

    bl_is_off &= !(has_flag(last->backlight_mask, SEL_ACTION_NOEXT)
                     && power_input_present());
    /* skip if backlight on | incorrect context | SEL_ACTION_NOEXT + ext pwr */
    if (bl_is_off && (cur->context == CONTEXT_WPS ||
       cur->context == CONTEXT_MAINMENU))
    {
        filtered = is_action_filtered(action, last->backlight_mask, cur->context);
        bl_activate = !is_action_discarded(cur, filtered, &last->bl_filter_tick);
    }
    else /* standard backlight behaviour */
    {
        bl_activate = true;
    }

    if (action != ACTION_NONE && bl_activate)
    {
        action_handle_backlight(true, true);
        /* Handle first keypress enables backlight only. Not for a remote
         * with no screen of its own, as in button.c's filter. */
        if (has_flag(last->backlight_mask, SEL_ACTION_FFKEYPRESS) && bl_is_off
#if defined(BUTTON_REMOTE) && !defined(HAVE_REMOTE_LCD)
            && !(cur->button & BUTTON_REMOTE)
#endif
           )
        {
            action       = ACTION_NONE;
            last->button = BUTTON_NONE;
        }
    }
    else
    {
        action_handle_backlight(false, true);/* set ignore next true */
    }

    return action;
}

/********************************************************************
* get_action_worker() searches the button list of the passed context
* for the just pressed button. If there is a match it returns the
* value from the list. If there is no match, the last item in the
* list "points" to the next context in a chain so the "chain" is
* followed until the button is found. ACTION_NONE int the button
* list will get CONTEXT_STD which is always the last list checked.
*
* BE AWARE IF YOUR DESIRED ACTION IS IN A LOWER 'CHAINED' CONTEXT::
* *** is_prebutton can miss pre_buttons
* ** An action without pre_button_code (pre_button_code = BUTTON_NONE)
* *  will be returned from the higher context see action_code_worker()
*  for a more in-depth explanation
*
*   Timeout can be: TIMEOUT_NOBLOCK to return immediatly
*                   TIMEOUT_BLOCK   to wait for a button press
*                   Any number >0   to wait that many ticks for a press
*/
static enum current_activity wps_play_origin;

/* The player takes about 0.15 s from the Lyrics action to the page's first
 * moving frame, so the hold opens it that much early and it moves at one
 * second. Play's repeats then deliver it at 0.89 s. */
#define WPS_LYRICS_HOLD (HZ - 15 * HZ / 100)

static int wps_play_action(int button, enum current_activity activity)
{
    static long down_at;

    if (button == BUTTON_PLAY)
    {
        /* The press time, not this event's: a busy page reads it late. */
        down_at = button_down_tick();
        wps_play_origin = activity;
        return ACTION_NONE;
    }
    bool pressed = wps_play_origin == activity;
    unsigned long held = (unsigned long)current_tick - down_at;
    if (button == (BUTTON_PLAY | BUTTON_REPEAT))
    {
        /* Lyrics opens while Play is still held; the release that follows
         * is then ignored. */
        if (!pressed || held < WPS_LYRICS_HOLD)
            return ACTION_NONE;
        wps_play_origin = ACTIVITY_UNKNOWN;
        return ACTION_WPS_LYRICS;
    }
    wps_play_origin = ACTIVITY_UNKNOWN;
    if (!pressed)
        return ACTION_NONE;
    /* A release past the hold whose repeat has not arrived is still one. */
    return held < WPS_LYRICS_HOLD ? ACTION_WPS_PLAY : ACTION_WPS_LYRICS;
}

static int get_action_worker(action_last_t *last, action_cur_t *cur)
{
    send_event(GUI_EVENT_ACTIONUPDATE, NULL);
    cur->timeout = sb_motion_timeout(cur->timeout);

    enum current_activity activity = get_current_activity();
    bool playback = last == &action_last && cur->context == CONTEXT_WPS &&
        (activity == ACTIVITY_WPS || activity == ACTIVITY_LYRICS);
    if (!playback)
        wps_play_origin = ACTIVITY_UNKNOWN;

    /*if button = none/special; returns immediately*/
    if (action_poll_button(last, cur))
    {
        if (cur->button == SYS_POWEROFF
#ifdef HAVE_WHEEL_WPS_CHORD
            || shortcut.latched
#endif
           )
            wps_play_origin = ACTIVITY_UNKNOWN;
        return cur->action != ACTION_UNKNOWN ? cur->action : cur->button;
    }

    update_screen_has_lock(last, cur);

    if (get_action_touchscreen(last, cur))
    {
        do_softlock(last, cur);
        return cur->action;
    }

    button_flip_horizontally(cur->context, &cur->button);

    if (playback && cur->native_play &&
                    (cur->button == BUTTON_PLAY ||
                     cur->button == (BUTTON_PLAY | BUTTON_REPEAT) ||
                     cur->button == (BUTTON_PLAY | BUTTON_REL)))
    {
        cur->is_prebutton = cur->button == BUTTON_PLAY;
        cur->action = wps_play_action(cur->button, activity);
    }
    else
        action_code_lookup(last, cur);

    do_softlock(last, cur);

    return update_action_last(last, cur);
}
/*
*******************************************************************************
* END INTERNAL ACTION FUNCTIONS ***********************************************
*******************************************************************************/

/******************************************************************************
* EXPORTED ACTION FUNCTIONS ***************************************************
*******************************************************************************
*/

bool action_userabort(int timeout)
{
    /* This is the "poll for cancel during a long operation" call, used while a
     * progress splash is on screen (database build, file ops, playlist build,
     * ...). get_custom_action fires GUI_EVENT_ACTIONUPDATE, which re-renders
     * and flushes the status-bar skin over the splash -> flicker. Inhibit the
     * flush across the poll so the splash keeps the screen. A caller already
     * holding the inhibit keeps it afterwards. */
    bool inhibited = ui_flush_inhibited();
    ui_inhibit_flush(true);
    int  action = get_custom_action(CONTEXT_STD, timeout, NULL);
    ui_inhibit_flush(inhibited);
    bool ret    = (action == ACTION_STD_CANCEL);
    if (!ret)
    {
        default_event_handler(action);
    }

    return ret;
}

void action_wait_for_release(void)
{
    if (!(action_last.button & BUTTON_REL))
        action_last.wait_for_release = true;
    button_clear_pressed();
}

void action_wait_for_release_preserve_queue(void)
{
    if (!(action_last.button & BUTTON_REL))
        action_last.wait_for_release = true;
}


#if defined(HAVE_USB_PODLINK) || defined(ASTRAPOD_ROCK_COMPAT)
void action_handoff_enter(void)
{
    /* Disown the previous screen's button without discarding queued input.
     * A bare release still has no matching press in the standard keymap. */
    action_last.wait_for_release = false;
    action_last.button = BUTTON_REL;
}
#endif


#ifdef HAVE_WHEEL_WPS_CHORD
static bool shortcut_screen_context(int context)
{
    return context == CONTEXT_WPS || context == CONTEXT_AGENTS ||
        (context == CONTEXT_PLUGIN &&
         get_current_activity() == ACTIVITY_ALBUMCOVERS);
}

#endif

static int step_handoff(int action)
{
#ifdef HAVE_USB_PODLINK
    if (thread_self() == ui_thread)
    {
        if (handoff_pending())
        {
            ui_scene_interrupt();
            dialog_interrupt_transition();
        }
        int result = handoff_step();
        if (result == 2)
            return get_current_activity() == ACTIVITY_WPS ? ACTION_REDRAW : ACTION_REMOTE_WPS;
        if (result == 3)
        {
            if (get_current_activity() == ACTIVITY_WPS) return ACTION_REDRAW;
            agents_nav_request(AGENTS_NAV_WPS, false);
            root_menu_wps_shortcut();
            return agents_nav_pending() != AGENTS_NAV_NONE ? ACTION_STD_CANCEL : ACTION_REDRAW;
        }
        if (result == 1) return ACTION_REDRAW;
    }
#endif
    return action;
}

static int route_screen_shortcut(int action, int context)
{
#ifdef HAVE_USB_PODLINK
    if (action == ACTION_REMOTE_WPS || action == ACTION_AGENTS_REMOTE_COVERS ||
        action == ACTION_AGENTS_COVERS)
        cider_remote_source();
    bool covers = action == ACTION_AGENTS_COVERS ||
                  action == ACTION_AGENTS_REMOTE_COVERS;
    bool agents = action == ACTION_AGENTS_SWITCH ||
                  action == ACTION_AGENTS_REMOTE_SWITCH;
    if (agents && context != CONTEXT_AGENTS && !agents_nav_has(AGENTS_NAV_AGENTS))
        agents_screen_shortcut_entry();
    if ((!covers && !agents && action != ACTION_REMOTE_WPS) ||
        shortcut_screen_context(context)) return action;
#ifdef IPOD_ACCESSORY_PROTOCOL
    bool capture = remote_input_active;
    remote_input_active = false;
#endif
    enum agents_nav_screen target = covers ?
        (agents_cover_toggle_target()) :
        agents ? AGENTS_NAV_AGENTS : AGENTS_NAV_WPS;
    agents_nav_request(target, action == ACTION_AGENTS_REMOTE_COVERS);
    if (covers) { /* The owner/modal unwinds to the root dispatcher. */ }
    else if (agents) root_menu_agents_shortcut();
    else root_menu_wps_shortcut();
#ifdef IPOD_ACCESSORY_PROTOCOL
    remote_input_active = capture;
#endif
    return agents_nav_pending() != AGENTS_NAV_NONE ? ACTION_STD_CANCEL : ACTION_REDRAW;
#else
    (void)context;
    return action;
#endif
}

static void scene_takeover(int action)
{
    bool system_takeover = action == SYS_USB_CONNECTED ||
        action == SYS_USB_DISCONNECTED || action == SYS_ACCESSORY_CONNECTED ||
        action == SYS_HOTSWAP_INSERTED || action == SYS_HOTSWAP_EXTRACTED ||
        action == SYS_POWEROFF || action == SYS_REBOOT;
    if (system_takeover || action == ACTION_REMOTE_WPS ||
        action == ACTION_AGENTS_REMOTE_COVERS || action == ACTION_AGENTS_COVERS ||
        action == ACTION_AGENTS_SWITCH || action == ACTION_AGENTS_REMOTE_SWITCH)
        ui_scene_interrupt();
    if (system_takeover)
        dialog_interrupt_transition();
    bool scrolling = action == ACTION_STD_PREV || action == ACTION_STD_PREVREPEAT ||
        action == ACTION_STD_NEXT || action == ACTION_STD_NEXTREPEAT ||
        action == ACTION_LISTTREE_PGUP || action == ACTION_LISTTREE_PGDOWN;
#if defined(BUTTON_SCROLL_BACK) && defined(BUTTON_SCROLL_FWD)
    scrolling |= action != ACTION_NONE && !system_takeover &&
                 (action_last.button & (BUTTON_SCROLL_BACK | BUTTON_SCROLL_FWD));
#endif
    if (scrolling)
        ui_scene_snap_push();
}

static bool menu_back;
bool action_set_menu_back(bool enabled)
{
    bool previous = menu_back;
    menu_back = enabled;
    return previous;
}
bool action_menu_back(void) { return menu_back; }
static int menu_back_action(int action)
{
    return menu_back && action == ACTION_STD_MENU ? ACTION_STD_CANCEL : action;
}

#ifdef ASTRAPOD_ROCK_COMPAT
static int get_rock_action(int context, int timeout,
                           const struct button_mapping *(*map)(int))
{
    /* The plugin owns the click wheel, including native PLA prebuttons. */
    action_cur_t current;
    init_act_cur(&current, context, timeout, map);
    current.timeout = timeout;
    rock_action_last.backlight_mask = action_last.backlight_mask;
    int action = get_action_worker(&rock_action_last, &current);
    return do_backlight(&rock_action_last, &current, action);
}
#endif

static int get_action_measured(action_cur_t *current)
{
    if (!ui_perf_enabled())
        return get_action_worker(&action_last, current);

    uint32_t start = USEC_TIMER;
    int timeout = current->timeout;
    int action = get_action_worker(&action_last, current);
    ui_perf_note_action_wait((uint32_t)USEC_TIMER - start, timeout);
    return action;
}

int get_action(int context, int timeout)
{
    wheel_set_detent_mode(false);
#ifdef ASTRAPOD_ROCK_COMPAT
    if (rock_ui_raw())
        return get_rock_action(context, timeout, NULL);
#endif
#ifdef HAVE_USB_PODLINK
    podlink_time_sync();
#endif
#ifdef HAVE_WHEEL_WPS_CHORD
    if (agents_nav_pending() != AGENTS_NAV_NONE && !shortcut_screen_context(
            context & ~CONTEXT_FRUIT_NAV))
        return ACTION_STD_CANCEL;
#endif
    if (extras_alarm_ring_poll(&timeout))
        return ACTION_REDRAW;
#ifdef HAVE_USB_CONFIRM
    if (gui_usb_confirm_run_deferred())
        return ACTION_REDRAW;
#endif
    action_cur_t current;
    init_act_cur(&current, context, ui_scene_poll(timeout), NULL);

    int action = get_action_measured(&current);

    action = do_backlight(&action_last, &current, action);
#ifdef HAVE_USB_CONFIRM
    if (action == SYS_USB_CONFIRM)
        return gui_usb_confirm_run(button_get_data()) ? ACTION_REDRAW : ACTION_NONE;
#endif
    scene_takeover(action);
    action = route_screen_shortcut(step_handoff(action), current.context);
    return menu_back_action(action);
}

int action_set_keymap(struct button_mapping* core_keymap, int count)
{
#ifdef DISABLE_ACTION_REMAP
    (void)core_keymap;
    (void)count;
    return -1;
#else
    if (count <= 0 || core_keymap == NULL)
        return action_set_keymap_handle(0, 0);

    if (!rock_keymap_valid(core_keymap, count))
        return -2;

    size_t keyremap_buf_size = count * sizeof(struct button_mapping);
    int handle = core_alloc(keyremap_buf_size);
    if (handle < 0)
        return -6;

    memcpy(core_get_data(handle), core_keymap, keyremap_buf_size);
    return action_set_keymap_handle(handle, count);
#endif
}

int action_set_keymap_handle(int handle, int count)
{
#ifdef DISABLE_ACTION_REMAP
    (void)handle;
    (void)count;
    return -1;
#else
    if (handle < 0)
        return -2;

    if (handle > 0 && !rock_keymap_valid(core_get_data(handle), count))
    {
        core_free(handle);
        return -2;
    }

    core_free(action_last.key_remap);
    action_last.key_remap = handle;
    return handle > 0 ? count : 0;
#endif
}

int get_custom_action(int context,int timeout,
                      const struct button_mapping* (*get_context_map)(int))
{
    wheel_set_detent_mode((context & CONTEXT_WHEEL_DETENTS) != 0);
    context &= ~CONTEXT_WHEEL_DETENTS;
#ifdef ASTRAPOD_ROCK_COMPAT
    if (rock_ui_raw())
        return get_rock_action(context, timeout, get_context_map);
#endif
#ifdef HAVE_USB_PODLINK
    podlink_time_sync();
#endif
#ifdef HAVE_WHEEL_WPS_CHORD
    if (agents_nav_pending() != AGENTS_NAV_NONE && !shortcut_screen_context(
            context & ~CONTEXT_FRUIT_NAV))
        return ACTION_STD_CANCEL;
#endif
#ifdef HAVE_USB_CONFIRM
    if (gui_usb_confirm_run_deferred())
        return ACTION_REDRAW;
#endif
    action_cur_t current;
    init_act_cur(&current, context, ui_scene_poll(timeout), get_context_map);

    int action = get_action_measured(&current);

    action = do_backlight(&action_last, &current, action);
#ifdef HAVE_USB_CONFIRM
    if (action == SYS_USB_CONFIRM)
        return gui_usb_confirm_run(button_get_data()) ? ACTION_REDRAW : ACTION_NONE;
#endif
    scene_takeover(action);
    action = route_screen_shortcut(step_handoff(action), current.context);
    return menu_back_action(action);
}

intptr_t get_action_data(void)
{
    return action_last.data;
}

long get_action_tick(void)
{
    return action_last.tick;
}

int get_action_statuscode(int *button)
{
    int ret = 0;
    if (button)
    {
        *button = action_last.button;
    }

    if (has_flag(action_last.button, BUTTON_REMOTE))
    {
        ret |= ACTION_REMOTE;
    }

    if (action_last.repeated)
    {
        ret |= ACTION_REPEAT;
    }

    return ret;
}

/* Enable selected actions to leave the backlight off */
void set_selective_backlight_actions(bool selective, unsigned int mask,
                                                              bool filter_fkp)
{
    action_handle_backlight(true, selective);
    if (selective) /* we will handle filter_first_keypress here so turn it off*/
    {
        set_backlight_filter_keypress(false);/* turnoff ffkp in button.c */
        action_last.backlight_mask = mask | SEL_ACTION_ENABLED;
        if (filter_fkp)
        {
            action_last.backlight_mask |= SEL_ACTION_FFKEYPRESS;
        }
    }
    else
    {
        set_backlight_filter_keypress(filter_fkp);
        action_last.backlight_mask = SEL_ACTION_NONE;
    }
}


/*
*******************************************************************************
* END EXPORTED ACTION FUNCTIONS ***********************************************
*******************************************************************************/
