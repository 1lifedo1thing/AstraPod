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

enter_source = """
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define HZ 100
#define TIME_BEFORE(a, b) ((long)(a) - (long)(b) < 0)
#define IRQ_FIQ_STATUS 0
#define EIC_N_GROUPS 1
#define GPIO_N_GROUPS 1
#define PMU_EIC 0
#define PMU_WAKE 1u
#define WHEEL_EIC 0
#define WHEEL_WAKE 2u
#define IRQ_EXT0 0
#define IRQ_EXT3 3
#define IRQ_USB_FUNC 19
#define HAVE_MIKEY_REMOTE
#define PCF5063X_REG_OOCWAKE 0
#define PCF5063X_REG_OOCSTAT 0
#define PCF5063X_INT1_ADPINS 0x01u
#define PCF5063X_INT1_USBINS 0x04u
#define PCF5063X_INT1_ALARM 0x40u
#define PCF5063X_INT2_ONKEYR 0x01u
#define PCF5063X_INT2_ONKEYF 0x02u
#define PCF5063X_INT2_EXTON1R 0x04u
#define PCF5063X_INT2_EXTON1F 0x08u
#define PCF5063X_INT2_EXTON2R 0x10u
#define PCF5063X_INT2_EXTON2F 0x20u
#define PCF5063X_INT2_EXTON3R 0x40u
#define PCF5063X_INT2_EXTON3F 0x80u
#define PCF5063X_INT4_LOWBAT 0x01u
#define PCF5063X_INT4_LOWSYS 0x02u
#define PCF50635_INT6_GPIO2 0x02u
#define PMU_WAKE_INT1_OTHER (PCF5063X_INT1_USBINS | PCF5063X_INT1_ADPINS | \\
                             PCF5063X_INT1_ALARM)
#define PMU_WAKE_INT2_ONKEY (PCF5063X_INT2_ONKEYR | PCF5063X_INT2_ONKEYF)
#define PMU_WAKE_INT2_OTHER (PCF5063X_INT2_EXTON1R | PCF5063X_INT2_EXTON1F | \\
                             PCF5063X_INT2_EXTON2R | PCF5063X_INT2_EXTON2F | \\
                             PCF5063X_INT2_EXTON3R | PCF5063X_INT2_EXTON3F)
#define PMU_WAKE_INT4_OTHER (PCF5063X_INT4_LOWBAT | PCF5063X_INT4_LOWSYS)
#define PMU_WAKE_INT6_OTHER PCF50635_INT6_GPIO2
#define REMOTE_WAKE_DEBOUNCE_TICKS (HZ / 4)
#define Q_STORAGE_PRE_WAKE 1
#define TEST_ALARM_SECONDS 60

enum ipod6g_sleep_reason
{
    IPOD6G_SLEEP_TEST,
    IPOD6G_SLEEP_PLAY,
    IPOD6G_SLEEP_MENU,
    IPOD6G_SLEEP_IDLE,
};

enum ipod6g_soc_sleep_result
{
    IPOD6G_SOC_NOT_ATTEMPTED,
    IPOD6G_SOC_RESUMED,
    IPOD6G_SOC_PENDING_IRQ,
    IPOD6G_SOC_ENTRY_TIMEOUT,
    IPOD6G_SOC_UNSUPPORTED_MIU,
};

struct sleep_irq_trace
{
    uint32_t parked;
    uint32_t armed;
    uint32_t vic_raw;
    uint32_t pending[EIC_N_GROUPS];
    uint32_t enabled[EIC_N_GROUPS];
    uint32_t wheel_type;
    uint32_t wheel_level;
    uint8_t gpio[GPIO_N_GROUPS];
    int oocwake;
    int oocstat;
};

struct sleep_pmu
{
    unsigned char alarm[7];
    unsigned char masks[4];
    bool restore_alarm;
    bool restore_masks;
};

static long current_tick = 1000;
static uint32_t eic_inten = PMU_WAKE;
static uint32_t eic_intstat;
static uint32_t VIC0RAWINTR;
static uint32_t USEC_TIMER;
static volatile uint32_t ipod6g_pmu_wake_status;
#define EIC_INTEN(g) (eic_inten)
#define EIC_INTSTAT(g) (eic_intstat)

static bool mock_eligible = true;
static bool mock_battery_safe = true;
static bool mock_lcd_active = true;
static bool mock_hold;
static bool mock_mikey_supported;
static bool mock_headphones;
static bool mock_mikey_prepare_result = true;
static unsigned long mock_activity = 1;
static int seq;
static int lcd_sleep_seq;
static int prepare_seq;
static int ata_suspend_seq;
static int soc_suspend_seq;
static int prepare_calls;
static int ata_suspend_calls;
static int ata_resume_calls;
static int lcd_awake_calls;
static int soc_suspend_calls;
static int wake_note_calls;
static int mikey_prepare_calls;
static int mikey_resume_calls;
static bool last_mikey_resume_reset;
static int pmu_wait_calls;
static int reset_buttons_calls;
static bool logged_mikey_sleep;
static unsigned int logged_remote_rejects;
static uint32_t script_wake[4];
static uint32_t script_pmu[4];
static bool script_jack_after_wake[4];
static int script_len;
static int script_idx;
static int abort_debounce_at_tick = -1;
static bool abort_in_prepare;

static bool ipod6g_sleep_eligible(void) { return mock_eligible; }
static bool audio_quiet(void) { return true; }
static bool battery_level_safe(void) { return mock_battery_safe; }
static bool lcd_active(void) { return mock_lcd_active; }
static bool is_backlight_on(bool ignore) { (void)ignore; return true; }
static bool button_hold(void) { return mock_hold; }
static bool mikey_supported(void) { return mock_mikey_supported; }
static bool headphones_inserted(void) { return mock_headphones; }
static bool mikey_sleep_prepare(void)
{
    mikey_prepare_calls++;
    return mock_mikey_prepare_result && mock_headphones;
}
static void mikey_sleep_resume(bool reset_chip)
{
    mikey_resume_calls++;
    last_mikey_resume_reset = reset_chip;
}
static unsigned long ipod6g_sleep_activity(void) { return mock_activity; }
static void ipod6g_sleep_note_activity(void) { wake_note_calls++; mock_activity++; }
static void ipod6g_wheel_ignore_play_touch(bool ignore) { (void)ignore; }
static bool pmu_prepare(struct sleep_pmu *pmu, bool test) { (void)pmu; (void)test; return true; }
static void pmu_restore(const struct sleep_pmu *pmu) { (void)pmu; }
static bool pmu_arm_alarm(time_t when) { (void)when; return true; }
static long backlight_hw_fade_off_start(void) { return 0; }
static void backlight_hw_suspend_panel(void) {}
static void backlight_hw_resume_panel(void) {}
static void backlight_off(void) {}
static void backlight_hw_on(void) {}
static void backlight_on(void) {}
static int backlight_get_current_timeout(void) { return 10; }
static void lcd_sleep(void) { lcd_sleep_seq = ++seq; mock_lcd_active = false; }
static void lcd_awake(void) { lcd_awake_calls++; mock_lcd_active = true; }
static void sleep(unsigned ticks)
{
    current_tick += ticks;
    if (abort_debounce_at_tick >= 0 && current_tick >= abort_debounce_at_tick)
    {
        abort_debounce_at_tick = -1;
        mock_activity++;
    }
}
static void battery_read_info(int *mv, int *pct) { *mv = 4000; *pct = 80; }
static time_t sleep_rtc_read(void) { return 1000; }
static bool ipod6g_ata_suspend(void) { ata_suspend_calls++; ata_suspend_seq = ++seq; return true; }
static void ipod6g_ata_resume(void) { ata_resume_calls++; }
static int read_pmu_reg(int reg) { (void)reg; return 0; }
static int disable_interrupt_save(int mask) { (void)mask; return 0; }
static void restore_interrupt(int flags) { (void)flags; }
static void ipod6g_wheel_suspend(void) {}
static void capture_sleep_irqs(struct sleep_irq_trace *t) { (void)t; }
static uint32_t pending_pmu_status;
static enum ipod6g_soc_sleep_result s5l8702_suspend(uint32_t *resume_at)
{
    soc_suspend_calls++;
    soc_suspend_seq = ++seq;
    *resume_at = USEC_TIMER;
    if (script_idx < script_len)
    {
        VIC0RAWINTR = script_wake[script_idx];
        pending_pmu_status = script_pmu[script_idx];
        mock_headphones = script_jack_after_wake[script_idx];
        script_idx++;
    }
    return IPOD6G_SOC_RESUMED;
}
static void ipod6g_pmu_capture_sleep_irq(bool pending)
{
    ipod6g_pmu_wake_status = 0;
    if (!pending)
        pending_pmu_status = 0;
}
static void ipod6g_pmu_wait_sleep_irq(void)
{
    pmu_wait_calls++;
    ipod6g_pmu_wake_status = pending_pmu_status;
}
static void ipod6g_sleep_reset_buttons(void) { reset_buttons_calls++; }
static void ipod6g_wheel_resume(bool consume) { (void)consume; }
static bool ipod6g_sleep_battery_critical(void) { return false; }
static void sys_poweroff(void) {}
static void storage_post_event(int ev, int data) { (void)ev; (void)data; }
static void log_wake(enum ipod6g_sleep_reason r, enum ipod6g_soc_sleep_result res,
                     time_t before, time_t after, int mv, int pct, uint32_t wake,
                     uint32_t frame_us, bool mikey_sleep,
                     unsigned int remote_rejects, const struct sleep_irq_trace *t)
{
    (void)r; (void)res; (void)before; (void)after; (void)mv; (void)pct;
    (void)wake; (void)frame_us; (void)t;
    logged_mikey_sleep = mikey_sleep;
    logged_remote_rejects = remote_rejects;
}
static void (*sleep_prepare_callback)(void);
"""

for name in (
    "ipod6g_sleep_set_prepare_callback",
    "sleep_wake_aborted",
    "sleep_wake_is_onkey_only",
    "sleep_reject_onkey_wake",
    "ipod6g_sleep_enter",
):
    enter_source += extract_fn(sleep_c, name)

enter_source += """
static void mock_prepare(void)
{
    prepare_calls++;
    prepare_seq = ++seq;
    if (abort_in_prepare)
        mock_activity++;
}

static void reset_enter(void)
{
    current_tick = 1000;
    VIC0RAWINTR = 0;
    ipod6g_pmu_wake_status = 0;
    pending_pmu_status = 0;
    mock_eligible = true;
    mock_battery_safe = true;
    mock_lcd_active = true;
    mock_hold = false;
    mock_mikey_supported = false;
    mock_headphones = false;
    mock_mikey_prepare_result = true;
    mock_activity = 1;
    seq = 0;
    lcd_sleep_seq = prepare_seq = ata_suspend_seq = soc_suspend_seq = 0;
    prepare_calls = ata_suspend_calls = ata_resume_calls = 0;
    lcd_awake_calls = soc_suspend_calls = wake_note_calls = 0;
    mikey_prepare_calls = mikey_resume_calls = pmu_wait_calls = 0;
    reset_buttons_calls = 0;
    last_mikey_resume_reset = false;
    logged_mikey_sleep = false;
    logged_remote_rejects = 0;
    script_len = script_idx = 0;
    abort_debounce_at_tick = -1;
    abort_in_prepare = false;
    ipod6g_sleep_set_prepare_callback(NULL);
}

int main(void)
{
    /* 1. Prepare runs after lcd_sleep and before ipod6g_ata_suspend. */
    reset_enter();
    ipod6g_sleep_set_prepare_callback(mock_prepare);
    assert(ipod6g_sleep_enter(IPOD6G_SLEEP_PLAY));
    assert(prepare_calls == 1 && ata_suspend_calls == 1 && soc_suspend_calls == 1);
    assert(lcd_sleep_seq < prepare_seq && prepare_seq < ata_suspend_seq &&
           ata_suspend_seq < soc_suspend_seq);

    /* 2. Critical battery skips prepare callback (no disk writes). */
    reset_enter();
    mock_battery_safe = false;
    ipod6g_sleep_set_prepare_callback(mock_prepare);
    assert(ipod6g_sleep_enter(IPOD6G_SLEEP_IDLE));
    assert(prepare_calls == 0 && ata_suspend_calls == 1 && soc_suspend_calls == 1);

    /* 3. Wake activity during prepare aborts before ATA suspend and SoC sleep. */
    reset_enter();
    abort_in_prepare = true;
    ipod6g_sleep_set_prepare_callback(mock_prepare);
    assert(!ipod6g_sleep_enter(IPOD6G_SLEEP_MENU));
    assert(prepare_calls == 1 && ata_suspend_calls == 0 && soc_suspend_calls == 0);
    assert(wake_note_calls == 1 && mock_lcd_active);

    /* 4. NULL prepare callback sleeps normally. */
    reset_enter();
    assert(ipod6g_sleep_enter(IPOD6G_SLEEP_IDLE));
    assert(prepare_calls == 0 && ata_suspend_calls == 1 && soc_suspend_calls == 1);

    /* 5. ONKEY + jack present -> wait 250ms, wake cleanly, reset/re-arm Mikey. */
    reset_enter();
    mock_mikey_supported = true;
    mock_headphones = true;
    script_wake[0] = 1u << IRQ_EXT3;
    script_pmu[0] = PCF5063X_INT2_ONKEYF << 8;
    script_jack_after_wake[0] = true;
    script_len = 1;
    assert(ipod6g_sleep_enter(IPOD6G_SLEEP_PLAY));
    assert(soc_suspend_calls == 1);
    assert(pmu_wait_calls == 1);
    assert(current_tick == 1025); /* 250 ms debounce */
    assert(mikey_prepare_calls == 1 && mikey_resume_calls == 1);
    assert(last_mikey_resume_reset);
    assert(logged_mikey_sleep && logged_remote_rejects == 0);
    assert(reset_buttons_calls == 1 && lcd_awake_calls == 1 && ata_resume_calls == 1);

    /* 6. ONKEY + jack empty -> wait 250ms, reject and go back to sleep without
     * waking LCD or storage; subsequent wheel wake completes normally. */
    reset_enter();
    mock_mikey_supported = true;
    mock_headphones = true;
    script_wake[0] = 1u << IRQ_EXT3;
    script_pmu[0] = PCF5063X_INT2_ONKEYR << 8;
    script_jack_after_wake[0] = false; /* unplugged */
    script_wake[1] = 1u << IRQ_EXT0;
    script_pmu[1] = 0;
    script_jack_after_wake[1] = false;
    script_len = 2;
    assert(ipod6g_sleep_enter(IPOD6G_SLEEP_IDLE));
    assert(soc_suspend_calls == 2);
    assert(pmu_wait_calls == 1);
    assert(current_tick == 1025);
    assert(ata_suspend_calls == 1 && ata_resume_calls == 1);
    assert(lcd_awake_calls == 1 && mock_lcd_active);
    assert(mikey_prepare_calls == 1 && mikey_resume_calls == 1);
    assert(logged_mikey_sleep && logged_remote_rejects == 1);

    /* 7. ONKEY + simultaneous wheel/USB/Hold/lowbat -> wake immediately, no 250ms wait. */
    uint32_t combo_wakes[] = {
        (1u << IRQ_EXT3) | (1u << IRQ_EXT0),
        (1u << IRQ_EXT3) | (1u << IRQ_USB_FUNC),
        1u << IRQ_EXT3,
        1u << IRQ_EXT3,
    };
    uint32_t combo_pmus[] = {
        PCF5063X_INT2_ONKEYF << 8,
        PCF5063X_INT2_ONKEYF << 8,
        (PCF5063X_INT2_ONKEYF << 8) | (PCF50635_INT6_GPIO2 << 24),
        (PCF5063X_INT2_ONKEYF << 8) | PCF5063X_INT1_USBINS,
    };
    for (int i = 0; i < 4; i++)
    {
        reset_enter();
        mock_mikey_supported = true;
        mock_headphones = true;
        script_wake[0] = combo_wakes[i];
        script_pmu[0] = combo_pmus[i];
        script_jack_after_wake[0] = false;
        script_len = 1;
        assert(ipod6g_sleep_enter(IPOD6G_SLEEP_IDLE));
        assert(soc_suspend_calls == 1);
        assert(current_tick == 1000);
        assert(logged_remote_rejects == 0);
    }

    /* 8. Activity during 250ms ONKEY debounce aborts rejection and wakes. */
    reset_enter();
    mock_mikey_supported = true;
    mock_headphones = true;
    script_wake[0] = 1u << IRQ_EXT3;
    script_pmu[0] = PCF5063X_INT2_ONKEYF << 8;
    script_jack_after_wake[0] = false;
    script_len = 1;
    abort_debounce_at_tick = 1010;
    assert(ipod6g_sleep_enter(IPOD6G_SLEEP_IDLE));
    assert(soc_suspend_calls == 1);
    assert(current_tick == 1010);
    assert(logged_remote_rejects == 0);

    /* 9. Models without Mikey (!mikey_supported): never touch Mikey, never
     * reject or delay ONKEY wakes even when jack is empty. */
    reset_enter();
    mock_mikey_supported = false;
    mock_headphones = false;
    script_wake[0] = 1u << IRQ_EXT3;
    script_pmu[0] = PCF5063X_INT2_ONKEYF << 8;
    script_jack_after_wake[0] = false;
    script_len = 1;
    assert(ipod6g_sleep_enter(IPOD6G_SLEEP_IDLE));
    assert(soc_suspend_calls == 1);
    assert(current_tick == 1000);
    assert(mikey_prepare_calls == 0 && mikey_resume_calls == 0);
    assert(!logged_mikey_sleep && logged_remote_rejects == 0);

    puts("light_sleep_prepare_hook: all 9 cases PASS");
    return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    for stem, text in (("probe", source), ("probe_enter", enter_source)):
        c_file = directory / f"{stem}.c"
        exe = directory / stem
        c_file.write_text(text)
        subprocess.run([
            os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra",
            "-Werror", "-fsanitize=address,undefined",
            str(c_file), "-o", str(exe),
        ], check=True)
        subprocess.run([str(exe)], check=True, cwd=tmp)
