/***************************************************************************
 * Original code from RockBox
 * was: apps/misc.c (shutdown, events, car adapter)
 * Copyright (C) 2002 by Daniel Stenberg
 * GNU General Public License (version 2+)
 *
 * Orderly shutdown and system events: flushing state to disk, the poweroff
 * path, the default event handler, and the car-adapter and
 * headphone-unplug behaviours.
 ****************************************************************************/

#include <stdlib.h>
#include <stdio.h>
#include "string-extra.h"
#include "config.h"
#include "plugins/rock_compat.h"
#include "plugins/rock_resident.h"
#include "podlink-plugin-test.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "dir.h"
#include "pathfuncs.h"
#include "lang.h"
#include "power.h"
#include "powermgmt.h"
#include "backlight.h"
#include "audio.h"
#include "audio/playback.h" /* add_playbacklog */
#include "storage.h"
#include "iap.h"
#include "usb_core.h"       /* usb_core_host_wrote_storage */
#include "usb.h"
#ifdef HAVE_USB_PODLINK
#include "podlink.h"
#endif
#include "widgets/usb_confirm.h"
#include "iap-usb.h"        /* iap_on_power_off */
#include "ata_idle_notify.h"
#include "dircache.h"
#include "sound.h"
#include "debug.h"
#include "rolo.h"
#include "input/action.h"
#include "settings/settings.h"
#include "speech/talk.h"
#include "speech/announce.h"
#include "widgets/splash.h"
#include "widgets/yesno.h"
#include "widgets/list.h"
#include "playlist/playlist.h"
#include "database/tagcache.h"
#include "screens/system/usb_screen.h"
#include "screens/system/power_stock.h"
#include "screens/fruit_menu.h"
#include "screens/shortcuts.h"
#include "metadata/book_resume.h"
#include "screens/playback/wps.h"      /* pause_action, unpause_action */
#include "screens/browse/browser.h"  /* browser_flush, browser_restore */
#include "audio/voice_thread.h" /* voice_wait */
#include "volume.h"      /* adjust_volume */
#include "activity.h"
#include "app_util.h"
#include "shutdown.h"
#include "output_pause.h"
#if defined(IPOD_6G) && defined(ASTRAPOD_ROCK_COMPAT) && !defined(SIMULATOR)
#include "ghost-volume-trace.h"
#endif
#include "ui/scene.h"

#ifdef BOOTFILE
/* True once this cable session's "before" BOOTFILE mtime has been recorded. */
static bool bootfile_baseline_taken = false;
/* A cable session ended before the cable was seen to be out: its comparison
 * waits for the first event that sees it out or the disk ejected. */
static bool bootfile_check_pending = false;
#endif

static void system_flush(void)
{
    playlist_shutdown();
    browser_flush();
    call_storage_idle_notifys(true); /*doesnt work on usb and shutdown from ata thread */
}

static void system_restore(void)
{
    browser_restore();
}

#if defined(IPOD_6G) && (CONFIG_PLATFORM & PLATFORM_NATIVE) && !defined(BOOTLOADER)
/* Persist dirty settings, playback resume state, logs, and database updates
 * before light sleep parks storage. Leaves playback paused in RAM and does no
 * disk I/O when nothing is dirty. */
void light_sleep_prepare(void)
{
    if (audio_status() & AUDIO_STATUS_PLAY)
    {
        struct mp3entry *id3 = audio_current_track();
        if (id3 != NULL)
            playlist_update_resume_info(id3);
    }
    book_resume_save();
    playback_log_flush();
    tagcache_shutdown();
    shortcuts_flush();
    settings_flush();
}
#endif

static bool clean_shutdown(enum shutdown_type sd_type,
                           void (*callback)(void *), void *parameter)
{
    long msg_id = -1;

    if (!global_settings.show_shutdown_message && get_sleep_timer_active())
        talk_disable(true);

    status_save(true);

#if CONFIG_CHARGING && !defined(HAVE_POWEROFF_WHILE_CHARGING)
    if(!charger_inserted())
#endif
    {
        bool batt_safe = battery_level_safe();
#if defined(IPOD_6G) && defined(ASTRAPOD_ROCK_COMPAT) && !defined(SIMULATOR)
        ghost_volume_trace(GHOST_CLEAN_SHUTDOWN, sd_type, battery_voltage(),
                           battery_level());
        ghost_volume_trace_flush();
#endif

        if (batt_safe)
        {
            int level;
            if (!tagcache_prepare_shutdown())
            {
                cancel_shutdown();
                splash(HZ, ID2P(LANG_TAGCACHE_BUSY));
                return false;
            }
            level = battery_level();
            if (level > 10 || level < 0)
            {
                if (global_settings.show_shutdown_message &&
                    !fruit_menu_active())
                    splash(0, str(LANG_SHUTTINGDOWN));
            }
            else
            {
                msg_id = LANG_WARNING_BATTERY_LOW;
                if (fruit_menu_active())
                    power_stock_low_battery_screen(false);
                else
                    splashf(0, "%s %s", str(LANG_WARNING_BATTERY_LOW),
                                        str(LANG_SHUTTINGDOWN));
            }
        }
        else
        {
            msg_id = LANG_WARNING_BATTERY_EMPTY;
            if (fruit_menu_active())
                power_stock_low_battery_screen(true);
            else
                splashf(0, "%s %s", str(LANG_WARNING_BATTERY_EMPTY),
                                    str(LANG_SHUTTINGDOWN));
        }

        rock_resident_shutdown(batt_safe);
        rock_media_shutdown();

        /* A USB dock is told now, while the saves below give the USB
         * thread time to send it */
        iap_on_power_off();
#ifdef HAVE_USB_PODLINK
        podlink_shutdown();
#endif

        if (batt_safe) /* do not save on critical battery */
        {
            book_resume_save();

            /* audio_stop_recording == audio_stop for HWCODEC */
            audio_stop();

            if (callback != NULL)
                callback(parameter);

#ifdef IPOD_ACCESSORY_PROTOCOL
            /* the settings are written by system_flush() */
            iap_prepare_shutdown(true);
#endif
            system_flush();
        }
        else
        {
#ifdef IPOD_ACCESSORY_PROTOCOL
            /* the settings may still be written; the playlist is not */
            iap_prepare_shutdown(false);
#endif
            /* Queued play counts and ratings, and the buffered playback log,
             * are a few sector writes -- but only to a disk already spinning.
             * A spin-up on an empty battery can brown out mid-write and
             * damage the filesystem. */
            if (storage_disk_is_active())
            {
                tagcache_shutdown();
                add_playbacklog(NULL);
            }
            dircache_disable();
        }

        if(global_settings.talk_menu)
        {
            bool enqueue = false;
            if(msg_id != -1)
            {
                talk_id(msg_id, enqueue);
                enqueue = true;
            }
            talk_id(LANG_SHUTTINGDOWN, enqueue);
            voice_wait();
        }

        if (batt_safe)
            ui_scene_fade_out();
        shutdown_hw(sd_type);
    }
    return false;
}

bool list_stop_handler(void)
{
    bool ret = false;


    /* Stop the music if it is playing */
    if(audio_status())
    {
        if (!global_settings.party_mode)
        {
            book_resume_save();
            audio_stop();
            ret = true;
        }
    }
#ifndef HAVE_POWEROFF_WHILE_CHARGING
    {
        static long last_off = 0;

        if (TIME_BEFORE(current_tick, last_off + HZ/2))
        {
            if (charger_inserted())
            {
                charging_splash();
                ret = true;  /* screen is dirty, caller needs to refresh */
            }
        }
        last_off = current_tick;
    }
#endif
    return ret;
}

static bool waiting_to_resume_play = false;
static bool paused_on_unplugged = false;
static long play_resume_tick;

static void car_adapter_mode_processing(bool inserted)
{
    if (global_settings.car_adapter_mode)
    {
        if(inserted)
        {
            /*
             * Just got plugged in, delay & resume if we were playing
             */
            if ((audio_status() & AUDIO_STATUS_PAUSE) && paused_on_unplugged)
            {
                /* delay resume a bit while the engine is cranking */
                play_resume_tick = current_tick + HZ*global_settings.car_adapter_mode_delay;
                waiting_to_resume_play = true;
            }
        }
        else
        {
            /*
             * Just got unplugged, pause if playing
             */
            if ((audio_status() & AUDIO_STATUS_PLAY) &&
                !(audio_status() & AUDIO_STATUS_PAUSE))
            {
                pause_action(true);
                paused_on_unplugged = true;
            }
            else if (!waiting_to_resume_play)
                paused_on_unplugged = false;
            waiting_to_resume_play = false;
        }
    }
}

static void car_adapter_tick(void)
{
    if (waiting_to_resume_play)
    {
        if ((audio_status() & AUDIO_STATUS_PLAY) &&
                !(audio_status() & AUDIO_STATUS_PAUSE))
                waiting_to_resume_play = false;
        if (TIME_AFTER(current_tick, play_resume_tick))
        {
            if (audio_status() & AUDIO_STATUS_PAUSE)
            {
                queue_broadcast(SYS_CAR_ADAPTER_RESUME, 0);
            }
            waiting_to_resume_play = false;
        }
    }
}

void car_adapter_mode_init(void)
{
    tick_add_task(car_adapter_tick);
}

#ifdef BOOTFILE
static void restart_firmware(void)
{
    audio_hard_stop();
    bool was_inserted = usb_inserted();
#ifdef HAVE_USBSTACK
    bool device_mode = !usb_host_probe_active();
#else
    bool device_mode = true;
#endif
    if (was_inserted && device_mode)
        usb_enable(false);
    rolo_load(BOOTDIR "/" BOOTFILE);
    if (was_inserted && device_mode && usb_detect() == USB_INSERTED)
        usb_enable(true);
}

/* A computer rewrote the database (tools/database_pb). This run holds the old
 * one's track numbers, in the playlist and the buffered tracks, so start
 * again. Tried once: a failed load leaves the database closed to this run. */
static void restart_if_database_replaced(void)
{
    static bool tried = false;

    if (!tried && tagcache_changed_over_usb())
    {
        tried = true;
        restart_firmware();
    }
}

/* Once the host has let go of the disk: a prompt any earlier would pop while
 * the disk is still mounted */
static void bootfile_session_end(void)
{
    bootfile_check_pending = false;
    bootfile_baseline_taken = false;
    if (usb_core_host_wrote_storage())
        check_bootfile(true);
}
#endif

#if defined(IPOD_6G) && defined(HAVE_USB_PODLINK)
#include "sm1-test-control.h"
#include "podlink-shell-settings.h"
#include "podlink-shell-playback.h"
#include "podlink-shell-lcd.h"
#include "screens/system/podlink_screen.h"

volatile unsigned sm1_test_submitted;
volatile unsigned sm1_test_completed;
volatile unsigned sm1_test_dispatch_tick;

uint32_t sm1_test_audio_status(void)
{
    return audio_status();
}

static void complete_shell_command(void)
{
    ++sm1_test_completed;
}
#endif

long default_event_handler_ex(long event, void (*callback)(void *), void *parameter)
{
#ifdef BOOTFILE
    /* The end-of-session tests below can run before the cable is seen to be
     * out, so every event looks again once it is. */
    if (!usb_inserted() || usb_storage_is_ejected())
    {
        if (bootfile_check_pending && event != SYS_USB_CONNECTED)
            bootfile_session_end();
        restart_if_database_replaced();
    }
#endif

    switch(event)
    {
#ifdef HAVE_PODLINK_PLUGIN_TEST
        case SYS_PODLINK_PLUGIN_TEST:
            if (podlink_plugin_test_launch())
                return SYS_USB_CONNECTED;
            break;
#endif
#ifdef HAVE_USB_CONFIRM
        case SYS_USB_CONFIRM:
            if (gui_usb_confirm_run(button_get_data()))
                button_queue_post(BUTTON_REDRAW, 0);
            break;
#endif
#if CONFIG_CPU == S5L8702 && !defined(SIMULATOR)
        case SYS_HIRES_SKIPPED:
            splash(2 * HZ, ID2P(LANG_HIRES_CONVERT_NOTICE));
            button_queue_post(BUTTON_REDRAW, 0);
            break;
#endif
#if defined(IPOD_6G) && defined(HAVE_USB_PODLINK)
        case SYS_SM1_TEST_CONTROL:
        {
            unsigned command = button_get_data();
            sm1_test_dispatch_tick = current_tick;
            if (command == SM1_TEST_REBOOT)
            {
                ++sm1_test_completed;
                if (!clean_shutdown(SHUTDOWN_REBOOT, callback, parameter))
                    return SYS_REBOOT;
                break;
            }
            if (command == SM1_TEST_OPEN_BENCH)
            {
                unsigned completed = sm1_test_completed;
                int result = podlink_screen_with_ready(complete_shell_command);
                if (sm1_test_completed == completed)
                    complete_shell_command();
                if (result != 0)
                    return SYS_USB_CONNECTED;
                button_queue_post(BUTTON_REDRAW, 0);
                break;
            }
            if (command == SM1_TEST_RECORD_LINE_WAV ||
                command == SM1_TEST_RECORD_MIC_WAV)
            {
                sm1_test_record_run(command == SM1_TEST_RECORD_MIC_WAV);
                button_queue_post(BUTTON_REDRAW, 0);
                break;
            }
            if (command == SHELL_PLAYBACK_EVENT)
                return shell_playback_dispatch();
            if (command == SHELL_LCD_EVENT)
            {
                shell_lcd_dispatch();
                break;
            }
            if (command == SHELL_SETTINGS_EVENT)
            {
                unsigned operation = shell_settings_operation();
                long result = shell_settings_dispatch();
                ++sm1_test_completed;
                if (result)
                    return result;
                if (operation == SHELL_SETTINGS_SET ||
                    operation == SHELL_SETTINGS_ACTION)
                {
                    button_queue_post(BUTTON_REDRAW, 0);
                    return BUTTON_REDRAW;
                }
                break;
            }
            if (command >= SM1_TEST_DEBUG_BASE)
                sm1_test_debug_run(command - SM1_TEST_DEBUG_BASE);
            else if (command == SM1_TEST_PLAY && file_exists(SM1_TEST_TRACK))
            {
                audio_stop();
                if (playlist_create(NULL, NULL) == 0 &&
                    playlist_insert_track(NULL, SM1_TEST_TRACK, PLAYLIST_INSERT_LAST,
                                          false, true) >= 0)
                    playlist_start(0, 0, 0);
            }
            else if (command == SM1_TEST_SEEK && (audio_status() & AUDIO_STATUS_PLAY))
            {
                audio_pre_ff_rewind();
                audio_ff_rewind(SM1_TEST_SEEK_MS);
            }
            else if (command == SM1_TEST_STOP)
                audio_stop();
            ++sm1_test_completed;
            break;
        }
#endif
        case SYS_BATTERY_UPDATE:
            if(global_settings.talk_battery_level)
            {
                talk_ids(true, VOICE_PAUSE, VOICE_PAUSE,
                         LANG_BATTERY_TIME,
                         TALK_ID(battery_level(), UNIT_PERCENT),
                         VOICE_PAUSE);
                talk_force_enqueue_next();
            }
            break;
        case SYS_USB_CONNECTED:
        {
            intptr_t seqnum = button_get_data();
            if (callback != NULL)
                callback(parameter);
            rock_usb_takeover();
            system_flush();
#ifdef BOOTFILE
            /* Take the "before" mtime once per cable session. Windows
             * unconfigures and reconfigures us mid-connect, so this runs several
             * times per plug-in; re-recording it would move the baseline past a
             * firmware file the host had already replaced, and the comparison
             * below would then see no change. */
            if (!bootfile_baseline_taken)
            {
                bootfile_baseline_taken = true;
                check_bootfile(false); /* gets initial size */
            }
            /* This session's end compares against the same baseline */
            bootfile_check_pending = false;
#endif
            gui_usb_screen_run(false, seqnum);
#ifdef BOOTFILE
            /* Only once the cable is really out or the host has ejected the
             * disk, and only if the host could have replaced the firmware.
             * Otherwise a mid-connect blip scans /.rockbox for nothing -- and
             * can pop the "Boot changed, reboot now?" prompt while the device
             * is still mounted. */
            if (!usb_inserted() || usb_storage_is_ejected())
            {
                bootfile_session_end();
                restart_if_database_replaced();
            }
            else
                bootfile_check_pending = true;
#endif
            system_restore();
            return SYS_USB_CONNECTED;
        }

        case SYS_POWEROFF:
        case SYS_REBOOT:
        {
            enum shutdown_type sd_type;
            if (event == SYS_POWEROFF)
                sd_type = SHUTDOWN_POWER_OFF;
            else
                sd_type = SHUTDOWN_REBOOT;

            if (sd_type == SHUTDOWN_POWER_OFF && fruit_menu_active() &&
                charger_inserted() && battery_level_safe())
            {
                long ev = power_stock_charging_screen();
                if (ev)
                    return default_event_handler_ex(ev, callback, parameter);
                return 0;
            }
            if (!clean_shutdown(sd_type, callback, parameter))
                return event;
        }
            break;
        case SYS_CHARGER_CONNECTED:
            car_adapter_mode_processing(true);
            return SYS_CHARGER_CONNECTED;

        case SYS_CHARGER_DISCONNECTED:
            car_adapter_mode_processing(false);
            reset_runtime();
            return SYS_CHARGER_DISCONNECTED;

        case SYS_CAR_ADAPTER_RESUME:
            unpause_action(true);
            return SYS_CAR_ADAPTER_RESUME;
        case SYS_PHONE_PLUGGED:
            output_pause_headphones(true);
            return SYS_PHONE_PLUGGED;

        case SYS_PHONE_UNPLUGGED:
            output_pause_headphones(false);
            return SYS_PHONE_UNPLUGGED;

        case SYS_OUTPUT_RESUME:
            output_pause_resume();
            return SYS_OUTPUT_RESUME;

        case SYS_ANNOUNCE_TRACK:
        case SYS_ANNOUNCE_DONE:
            announce_event(event, button_get_data());
            return event;
#ifdef HAVE_USB_HOST_AUDIO
        case SYS_USB_DAC_ON:
            splash(HZ*2, ID2P(LANG_USB_DAC_ON));
            return SYS_USB_DAC_ON;

        case SYS_USB_DAC_OFF:
            splash(HZ*2, ID2P(LANG_USB_DAC_OFF));
            return SYS_USB_DAC_OFF;
#endif
        /* An iAP accessory -- a dock, a car kit -- has identified itself */
        case SYS_ACCESSORY_CONNECTED:
            return SYS_ACCESSORY_CONNECTED;
#ifdef HAVE_MULTIMEDIA_KEYS
        /* Multimedia keys bypass the action system entirely -- action.c lets
         * them through as raw button codes, so every screen reaches them here
         * through its default case. The 6G's inline earphone remote produces
         * PLAYPAUSE, the two volume codes, and -- with Remote Track Skip on --
         * NEXT and PREV from two and three clicks of its centre button. STOP
         * is a dock or head unit over iAP. */
        case BUTTON_MULTIMEDIA_PLAYPAUSE:
        {
            int status = audio_status();
            if (status & AUDIO_STATUS_PLAY)
            {
                if (status & AUDIO_STATUS_PAUSE)
                    unpause_action(true);
                else
                    pause_action(true);
            }
            else if (playlist_resume() != -1)
            {
                playlist_start(global_status.resume_index,
                               global_status.resume_elapsed,
                               global_status.resume_offset);
            }
            return event;
        }
        case BUTTON_MULTIMEDIA_NEXT:
            audio_next();
            return event;
        case BUTTON_MULTIMEDIA_PREV:
            audio_prev();
            return event;
        case BUTTON_MULTIMEDIA_STOP:
            list_stop_handler();
            return event;
        case BUTTON_MULTIMEDIA_VOLUME_UP:
        case BUTTON_MULTIMEDIA_VOLUME_UP|BUTTON_REPEAT:
#if defined(IPOD_6G) && defined(ASTRAPOD_ROCK_COMPAT) && !defined(SIMULATOR)
            ghost_volume_trace(GHOST_VOLUME_EVENT, event, event,
                               global_status.volume);
#endif
            adjust_volume(1);
            return event;
        case BUTTON_MULTIMEDIA_VOLUME_DOWN:
        case BUTTON_MULTIMEDIA_VOLUME_DOWN|BUTTON_REPEAT:
#if defined(IPOD_6G) && defined(ASTRAPOD_ROCK_COMPAT) && !defined(SIMULATOR)
            ghost_volume_trace(GHOST_VOLUME_EVENT, event, event,
                               global_status.volume);
#endif
            adjust_volume(-1);
            return event;
        case BUTTON_MULTIMEDIA_REW:
        case BUTTON_MULTIMEDIA_FFWD:
            /* seeking would have to be driven from the WPS */
            return 0;
#endif
    }
    return 0;
}

long default_event_handler(long event)
{
    return default_event_handler_ex(event, NULL, NULL);
}

#ifdef BOOTFILE
/*
    memorize/compare details about the BOOTFILE
    we don't use dircache because it may not be up to date after
    USB disconnect (scanning in the background)
*/
void check_bootfile(bool do_rolo)
{
    static time_t mtime = 0;
    DIR* dir = NULL;
    struct dirent* entry = NULL;

    /* 1. open BOOTDIR and find the BOOTFILE dir entry */
    dir = opendir(BOOTDIR);

    if(!dir) return; /* do we want an error splash? */

    /* loop all files in BOOTDIR */
    while(0 != (entry = readdir(dir)))
    {
        if(!strcasecmp(entry->d_name, BOOTFILE))
        {
            struct dirinfo info = dir_get_info(dir, entry);
            /* found the bootfile */
            if(mtime && do_rolo)
            {
                if(info.mtime != mtime)
                {
                    static const char *lines[] = { ID2P(LANG_BOOT_CHANGED),
                                                   ID2P(LANG_REBOOT_NOW) };
                    static const struct text_message message={ lines, 2 };
                    button_clear_queue(); /* Empty the keyboard buffer */
                    if(gui_syncyesno_run(&message, NULL, NULL) == YESNO_YES)
                    {
                        mtime = info.mtime;
                        closedir(dir);
                        restart_firmware();
                        return;
                    }
                }
            }
            mtime = info.mtime;
            break;
        }
    }
    closedir(dir);
}
#endif

