#!/usr/bin/env python3
"""Exercise light sleep pause-before-sleep and PCM drain on the host."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def extract_fn(text, name):
    m = re.search(
        r"(?m)^(?:static )?[\w *]+\b" + re.escape(name) + r"\([^;{}]*\)\s*\{",
        text,
    )
    assert m, name
    end = m.end()
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[m.start():end] + "\n\n"


power = (ROOT / "firmware/powermgmt.c").read_text()
sleep_c = (ROOT / "firmware/target/arm/s5l8702/ipod6g/sleep-6g.c").read_text()

source = """
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define HZ 100
#define TIME_BEFORE(a, b) ((long)(a) - (long)(b) < 0)
#define AUDIO_STATUS_PLAY 0x0001
#define AUDIO_STATUS_PAUSE 0x0002
#define AUDIO_STATUS_RECORD 0x0004
#define USB_EXTRACTED 0
#define USB_INSERTED 1
#define HAVE_RECORDING

enum ipod6g_sleep_reason
{
    IPOD6G_SLEEP_TEST,
    IPOD6G_SLEEP_PLAY,
    IPOD6G_SLEEP_MENU,
    IPOD6G_SLEEP_IDLE,
};

enum pcm_mixer_channel
{
    PCM_MIXER_CHAN_PLAYBACK = 0,
    PCM_MIXER_CHAN_VOICE,
    PCM_MIXER_NUM_CHANNELS,
};

enum channel_status
{
    CHANNEL_STOPPED = 0,
    CHANNEL_PLAYING,
    CHANNEL_PAUSED,
};

static long current_tick;
static int shutdown_timeout;
static volatile unsigned long light_sleep_activity_seq;
static volatile unsigned int light_sleep_requests;

static int mock_audio_status;
static enum channel_status mock_chan_status[PCM_MIXER_NUM_CHANNELS];
static bool mock_pcm_playing;
static bool mock_pcm_recording;
static bool mock_external_power;
static bool mock_battery_safe = true;
static bool mock_backlight_on = true;
static bool mock_hold;
static int mock_buttons;
static int mock_fade_ticks_left;
static bool mock_pause_stuck;
static bool mock_sleep_enter_result = true;
static int mock_abort_at_tick = -1;
static int mock_abort_kind;

static int pauses;
static int pcm_stops;
static int sleep_entries;
static int last_sleep_reason = -1;
static int poweroffs;
static int pcm_lock_depth;
static bool play_touch_ignored;
static bool saw_play_touch_ignored;

static int disable_irq_save(void) { return 0; }
static void restore_irq(int flags) { (void)flags; }
static bool power_input_present(void) { return mock_external_power; }
static bool usb_inserted(void) { return false; }
static int usb_detect(void) { return USB_EXTRACTED; }
static bool pmu_accessory_present(void) { return false; }
static bool usb_host_probe_active(void) { return false; }
static bool battery_level_safe(void) { return mock_battery_safe; }
static bool is_backlight_on(bool ignore) { (void)ignore; return mock_backlight_on; }
static int button_status(void) { return mock_buttons; }
static bool button_hold(void) { return mock_hold; }
static int audio_status(void) { return mock_audio_status; }
static bool pcm_is_playing(void) { return mock_pcm_playing; }
static bool pcm_is_recording(void) { return mock_pcm_recording; }
static enum channel_status mixer_channel_status(enum pcm_mixer_channel ch)
{
    return mock_chan_status[ch];
}
static void pcm_play_lock(void) { pcm_lock_depth++; }
static void pcm_play_unlock(void)
{
    assert(pcm_lock_depth > 0);
    pcm_lock_depth--;
}
static void pcm_play_stop_int(void)
{
    assert(pcm_lock_depth > 0);
    mock_pcm_playing = false;
    pcm_stops++;
}
static void ipod6g_wheel_ignore_play_touch(bool ignore)
{
    play_touch_ignored = ignore;
    if (ignore)
        saw_play_touch_ignored = true;
}
static void audio_pause(void)
{
    pauses++;
    if (!mock_pause_stuck && mock_audio_status == AUDIO_STATUS_PLAY)
        mock_audio_status = AUDIO_STATUS_PLAY | AUDIO_STATUS_PAUSE;
}
static void sys_poweroff(void) { poweroffs++; }
static void ipod6g_sleep_note_activity(void);

static void sleep(unsigned ticks)
{
    for (unsigned i = 0; i < ticks; i++)
    {
        current_tick++;
        if (mock_fade_ticks_left > 0)
        {
            mock_fade_ticks_left--;
            if (mock_fade_ticks_left == 0)
                mock_chan_status[PCM_MIXER_CHAN_PLAYBACK] = CHANNEL_STOPPED;
        }
        if (mock_abort_at_tick >= 0 && current_tick >= mock_abort_at_tick)
        {
            mock_abort_at_tick = -1;
            if (mock_abort_kind == 1)
                ipod6g_sleep_note_activity();
            else if (mock_abort_kind == 2)
                mock_hold = !mock_hold;
            else if (mock_abort_kind == 3)
                mock_buttons = 1;
        }
    }
}

static bool ipod6g_sleep_enter(enum ipod6g_sleep_reason reason)
{
    assert(mock_audio_status == 0 ||
           mock_audio_status == (AUDIO_STATUS_PLAY | AUDIO_STATUS_PAUSE));
    assert(!mock_pcm_playing);
    sleep_entries++;
    last_sleep_reason = reason;
    if (reason == IPOD6G_SLEEP_PLAY)
        play_touch_ignored = false;
    return mock_sleep_enter_result;
}
"""

for name in (
    "audio_quiet",
    "mixer_any_channel_playing",
    "ipod6g_sleep_quiesce_pcm",
):
    source += extract_fn(sleep_c, name)

for name in (
    "light_sleep_external_power",
    "light_sleep_audio_idle",
    "light_sleep_system_ready",
    "ipod6g_sleep_eligible",
    "ipod6g_sleep_activity",
    "ipod6g_sleep_note_activity",
    "light_sleep_idle_due",
    "light_sleep_prepare_audio",
    "handle_light_sleep",
):
    source += extract_fn(power, name)

source += """
static void reset_state(void)
{
    current_tick = 1000;
    shutdown_timeout = 0;
    light_sleep_activity_seq = 10;
    light_sleep_requests = 0;
    mock_audio_status = 0;
    for (int i = 0; i < PCM_MIXER_NUM_CHANNELS; i++)
        mock_chan_status[i] = CHANNEL_STOPPED;
    mock_pcm_playing = false;
    mock_pcm_recording = false;
    mock_external_power = false;
    mock_battery_safe = true;
    mock_backlight_on = true;
    mock_hold = false;
    mock_buttons = 0;
    mock_fade_ticks_left = 0;
    mock_pause_stuck = false;
    mock_sleep_enter_result = true;
    mock_abort_at_tick = -1;
    mock_abort_kind = 0;
    pauses = 0;
    pcm_stops = 0;
    sleep_entries = 0;
    last_sleep_reason = -1;
    poweroffs = 0;
    pcm_lock_depth = 0;
    play_touch_ignored = false;
    saw_play_touch_ignored = false;
}

int main(void)
{
    /* 1. Playing + PLAY request -> pause, fade, silence flush, sleep. */
    reset_state();
    mock_audio_status = AUDIO_STATUS_PLAY;
    mock_chan_status[PCM_MIXER_CHAN_PLAYBACK] = CHANNEL_PLAYING;
    mock_pcm_playing = true;
    mock_fade_ticks_left = 35;
    light_sleep_requests = 1u << IPOD6G_SLEEP_PLAY;
    handle_light_sleep();
    assert(pauses == 1);
    assert(mock_audio_status == (AUDIO_STATUS_PLAY | AUDIO_STATUS_PAUSE));
    assert(!mock_pcm_playing && pcm_stops == 1);
    assert(sleep_entries == 1 && last_sleep_reason == IPOD6G_SLEEP_PLAY);
    assert(poweroffs == 0);
    assert(saw_play_touch_ignored && !play_touch_ignored);
    assert(current_tick == 1045);

    /* 2. Playing + MENU request -> pause, drain, sleep, no poweroff. */
    reset_state();
    mock_audio_status = AUDIO_STATUS_PLAY;
    mock_chan_status[PCM_MIXER_CHAN_PLAYBACK] = CHANNEL_PAUSED;
    mock_pcm_playing = true;
    light_sleep_requests = 1u << IPOD6G_SLEEP_MENU;
    handle_light_sleep();
    assert(pauses == 1);
    assert(mock_audio_status == (AUDIO_STATUS_PLAY | AUDIO_STATUS_PAUSE));
    assert(!mock_pcm_playing && pcm_stops == 1);
    assert(sleep_entries == 1 && last_sleep_reason == IPOD6G_SLEEP_MENU);
    assert(poweroffs == 0);
    assert(!saw_play_touch_ignored && !play_touch_ignored);

    /* 3. Recently paused (silence tail still running) + PLAY -> no extra pause. */
    reset_state();
    mock_audio_status = AUDIO_STATUS_PLAY | AUDIO_STATUS_PAUSE;
    mock_chan_status[PCM_MIXER_CHAN_PLAYBACK] = CHANNEL_PAUSED;
    mock_pcm_playing = true;
    light_sleep_requests = 1u << IPOD6G_SLEEP_PLAY;
    handle_light_sleep();
    assert(pauses == 0);
    assert(!mock_pcm_playing && pcm_stops == 1);
    assert(sleep_entries == 1 && last_sleep_reason == IPOD6G_SLEEP_PLAY);
    assert(poweroffs == 0);

    /* 4. Playing + IDLE due -> never pauses, never sleeps, never powers off. */
    reset_state();
    mock_audio_status = AUDIO_STATUS_PLAY;
    mock_chan_status[PCM_MIXER_CHAN_PLAYBACK] = CHANNEL_PLAYING;
    mock_pcm_playing = true;
    mock_backlight_on = false;
    handle_light_sleep();
    current_tick += 121 * HZ;
    handle_light_sleep();
    assert(pauses == 0 && sleep_entries == 0 && poweroffs == 0);
    assert(mock_audio_status == AUDIO_STATUS_PLAY);

    /* 5. Playing + PLAY when pause/drain times out -> fallback to sys_poweroff. */
    reset_state();
    mock_audio_status = AUDIO_STATUS_PLAY;
    mock_chan_status[PCM_MIXER_CHAN_PLAYBACK] = CHANNEL_PLAYING;
    mock_pcm_playing = true;
    mock_pause_stuck = true;
    light_sleep_requests = 1u << IPOD6G_SLEEP_PLAY;
    handle_light_sleep();
    assert(pauses == 1);
    assert(sleep_entries == 0 && poweroffs == 1);
    assert(!play_touch_ignored);
    assert(current_tick == 1200);

    /* 6. Playing + PLAY aborted by wake input during fade -> no sleep/poweroff. */
    for (int kind = 1; kind <= 3; kind++)
    {
        reset_state();
        mock_audio_status = AUDIO_STATUS_PLAY;
        mock_chan_status[PCM_MIXER_CHAN_PLAYBACK] = CHANNEL_PLAYING;
        mock_pcm_playing = true;
        mock_fade_ticks_left = 40;
        mock_abort_at_tick = 1015;
        mock_abort_kind = kind;
        light_sleep_requests = 1u << IPOD6G_SLEEP_PLAY;
        handle_light_sleep();
        assert(pauses == 1);
        assert(sleep_entries == 0 && poweroffs == 0);
        assert(!play_touch_ignored);
    }

    /* 7. Playing + PLAY on external power -> no pause, fallback to poweroff. */
    reset_state();
    mock_audio_status = AUDIO_STATUS_PLAY;
    mock_pcm_playing = true;
    mock_external_power = true;
    light_sleep_requests = 1u << IPOD6G_SLEEP_PLAY;
    handle_light_sleep();
    assert(pauses == 0 && sleep_entries == 0 && poweroffs == 1);

    /* 8. Playing + PLAY when sleep_enter fails -> fallback to sys_poweroff. */
    reset_state();
    mock_audio_status = AUDIO_STATUS_PLAY;
    mock_chan_status[PCM_MIXER_CHAN_PLAYBACK] = CHANNEL_PLAYING;
    mock_pcm_playing = true;
    mock_fade_ticks_left = 10;
    mock_sleep_enter_result = false;
    light_sleep_requests = 1u << IPOD6G_SLEEP_PLAY;
    handle_light_sleep();
    assert(pauses == 1 && sleep_entries == 1 && poweroffs == 1);
    assert(!play_touch_ignored);

    puts("light_sleep_pause: all 8 cases PASS");
    return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    (directory / "probe.c").write_text(source)
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra",
        "-Werror", "-fsanitize=address,undefined",
        str(directory / "probe.c"), "-o", str(directory / "probe"),
    ], check=True)
    subprocess.run([str(directory / "probe")], check=True, cwd=tmp)
