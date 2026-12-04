#!/usr/bin/env python3
"""Host test for Mikey inline-remote decode and clickwheel merge logic."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
mikey_src = (ROOT / "firmware/target/arm/s5l8702/ipod6g/mikey-6g.c").read_text()
button_src = (ROOT / "firmware/drivers/button.c").read_text()

# Extract the pure decode declarations/functions from mikey-6g.c.
mikey_defs = mikey_src[
    mikey_src.index("#define MIKEY_ADDR"):
    mikey_src.index("bool mikey_supported(void)")
]
mikey_decode = mikey_src[
    mikey_src.index("/* Decode one volume button's"):
    mikey_src.index("/* ---- the register scope")
]

# Extract button_tick() and button_read() from firmware/drivers/button.c.
button_consts = button_src[
    button_src.index("#define REPEAT_START"):
    button_src.index("static int lastdata")
]
tick_start = button_src.index("static void button_tick(void)")
button_tick = button_src[tick_start:button_src.index("\n}\n", tick_start) + 3]
read_start = button_src.index("static int button_read(int *data)\n{")
button_read = button_src[read_start:button_src.index("\n}\n", read_start) + 3]

source = f"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "button.h"
#include "inline-remote-poweroff.h"
#include "mikey-target.h"

#define TIME_BEFORE(a,b) ((long)(a) - (long)(b) < 0)
#define TIME_AFTER(a,b)  ((long)(b) - (long)(a) < 0)

static long current_tick;
static long lastbtn, down_tick, last_read;
static int lastdata;
static bool enable_sw_poweroff = true;
static int shutdown_requests, sleep_requests;

enum {{ IPOD6G_SLEEP_PLAY }};

static void button_remote_post(void) {{}}
static void check_audio_peripheral_state(void) {{}}
static void reset_poweroff_timer(void) {{}}
static void sys_poweroff(void) {{ shutdown_requests++; }}
static void power_off(void) {{ assert(0); }}
static void ipod6g_sleep_request(int reason)
{{
    assert(reason == IPOD6G_SLEEP_PLAY);
    assert(lastbtn == BUTTON_NONE);
    sleep_requests++;
}}
static bool button_chord_blocks_poweroff(int key)
{{
    return (key & BUTTON_PLAY) && (key & BUTTON_SELECT);
}}

#define MAX_EVENTS 1024
static long events[MAX_EVENTS];
static int event_count;

bool button_queue_try_post(long key, int data)
{{
    (void)data;
    assert(event_count < MAX_EVENTS);
    events[event_count++] = key;
    return true;
}}

{mikey_defs}
{mikey_decode}

static struct mikey_button_merge merge_state;
static int sim_wheel;
static int sim_serial;
static int sim_remote;

int button_read_device(void)
{{
    return mikey_merge_buttons(&merge_state, sim_wheel | sim_serial,
                               sim_remote);
}}

{button_consts}
static int button_read(int *data);
{button_tick}
{button_read}

static void reset_all(struct mikey_decode *d)
{{
    current_tick = 1000;
    lastbtn = down_tick = last_read = 0;
    lastdata = 0;
    shutdown_requests = sleep_requests = 0;
    event_count = 0;
    track_skip = false;
    sim_wheel = sim_serial = sim_remote = 0;
    memset(&merge_state, 0, sizeof(merge_state));
    mikey_decode_reset(d);
    mikey_clicks_reset(d);
    /* Run button_tick once with idle state to reset static locals. */
    button_tick();
    current_tick++;
    button_tick();
    event_count = 0;
}}

static bool is_single_multimedia_or_none(int code)
{{
    return code == BUTTON_NONE
        || code == BUTTON_MULTIMEDIA_PLAYPAUSE
        || code == BUTTON_MULTIMEDIA_NEXT
        || code == BUTTON_MULTIMEDIA_PREV
        || code == BUTTON_MULTIMEDIA_VOLUME_UP
        || code == BUTTON_MULTIMEDIA_VOLUME_DOWN;
}}

static int poll_step(struct mikey_decode *d, unsigned char btn,
                     unsigned char evt, int dt)
{{
    current_tick += dt;
    int code = mikey_decode_poll(d, btn, evt);
    assert(is_single_multimedia_or_none(code));
    return code;
}}

static void arm_decode(struct mikey_decode *d)
{{
    for (int i = 0; i < MIKEY_ARM_WINDOW_POLLS + 2; i++)
        assert(poll_step(d, 0x80, 0x00, 2) == BUTTON_NONE);
}}

static void run_ticks(int n)
{{
    for (int i = 0; i < n; i++)
    {{
        current_tick++;
        button_tick();
    }}
}}

/* Advance ticks while polling mikey every 2 ticks (20ms). */
static void run_poll_ticks(struct mikey_decode *d, unsigned char btn,
                           unsigned char evt, int n)
{{
    for (int i = 0; i < n; i++)
    {{
        current_tick++;
        if (i == 0 || (i % 2) == 0)
        {{
            unsigned char e = (i == 0) ? evt : 0;
            sim_remote = mikey_decode_poll(d, btn, e);
            assert(is_single_multimedia_or_none(sim_remote));
        }}
        button_tick();
    }}
}}

static int count_event(long ev)
{{
    int n = 0;
    for (int i = 0; i < event_count; i++)
        if (events[i] == ev)
            n++;
    return n;
}}

static void assert_no_bare_wheel_release(void)
{{
    for (int i = 0; i < event_count; i++)
    {{
        long ev = events[i];
        if ((ev & BUTTON_REL) && !(ev & BUTTON_MULTIMEDIA))
            assert(!(ev & BUTTON_MAIN));
    }}
}}

static void test_lost_release(void)
{{
    struct mikey_decode d;
    reset_all(&d);
    arm_decode(&d);

    /* Press Vol+ and never deliver a release edge at normal 20ms cadence. */
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLUP_DN, 2)
           == BUTTON_MULTIMEDIA_VOLUME_UP);
    /* Still held past a full 4.5s volume sweep (225 polls = 4.5s). */
    for (int i = 0; i < 225; i++)
        assert(poll_step(&d, 0x80, 0, 2) == BUTTON_MULTIMEDIA_VOLUME_UP);
    /* Drops once MIKEY_VOL_HOLD_MAX (6s = 600 ticks) elapses. */
    int cleared = 0;
    for (int i = 0; i < 100; i++)
    {{
        int r = poll_step(&d, 0x80, 0, 2);
        if (r == BUTTON_NONE)
        {{
            cleared = 1;
            break;
        }}
        assert(r == BUTTON_MULTIMEDIA_VOLUME_UP);
    }}
    assert(cleared);
    assert(poll_step(&d, 0x80, 0, 2) == BUTTON_NONE);

    /* Same for Vol-. */
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLDN_DN, 2)
           == BUTTON_MULTIMEDIA_VOLUME_DOWN);
    cleared = 0;
    for (int i = 0; i < 320; i++)
    {{
        int r = poll_step(&d, 0x80, 0, 2);
        if (r == BUTTON_NONE)
        {{
            cleared = 1;
            break;
        }}
        assert(r == BUTTON_MULTIMEDIA_VOLUME_DOWN);
    }}
    assert(cleared);

    /* Opposite volume press immediately clears a latched volume hold. */
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLUP_DN, 2)
           == BUTTON_MULTIMEDIA_VOLUME_UP);
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLDN_DN, 2)
           == BUTTON_MULTIMEDIA_VOLUME_DOWN);
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLDN_UP, 2) == BUTTON_NONE);

    /* Corrupt reg5 with both press bits still emits a single multimedia code. */
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLUP_DN | MIKEY_EVT_VOLDN_DN, 2)
           == BUTTON_MULTIMEDIA_VOLUME_UP);
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLUP_UP | MIKEY_EVT_VOLDN_UP, 2)
           == BUTTON_NONE);

    /* Same-poll press+release stretches over MIKEY_CLICK_POLLS and passes
     * button_read()'s two-tick debounce cleanly. */
    reset_all(&d);
    arm_decode(&d);
    run_poll_ticks(&d, 0x80, MIKEY_EVT_VOLUP_DN | MIKEY_EVT_VOLUP_UP, 8);
    assert(count_event(BUTTON_MULTIMEDIA_VOLUME_UP) == 1);
    assert(count_event(BUTTON_MULTIMEDIA_VOLUME_UP | BUTTON_REL) == 1);
    assert_no_bare_wheel_release();
}}

static void test_late_poll(void)
{{
    struct mikey_decode d;
    reset_all(&d);
    arm_decode(&d);

    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLUP_DN, 2)
           == BUTTON_MULTIMEDIA_VOLUME_UP);
    /* A 50ms gap is still within the window. */
    assert(poll_step(&d, 0x80, 0, 5) == BUTTON_MULTIMEDIA_VOLUME_UP);
    /* A >=60ms gap drops held volume because a release edge may be gone. */
    assert(poll_step(&d, 0x80, 0, 6) == BUTTON_NONE);
    assert(poll_step(&d, 0x80, 0, 2) == BUTTON_NONE);

    /* A late poll carrying a fresh press still reports the fresh press. */
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLUP_DN, 2)
           == BUTTON_MULTIMEDIA_VOLUME_UP);
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLDN_DN, 7)
           == BUTTON_MULTIMEDIA_VOLUME_DOWN);
    assert(poll_step(&d, 0x80, MIKEY_EVT_VOLDN_UP, 2) == BUTTON_NONE);
}}

static void test_overlapping_vol_and_centre(void)
{{
    struct mikey_decode d;
    reset_all(&d);
    arm_decode(&d);

    /* Hold Vol+, then click centre while Vol+ stays held. */
    run_poll_ticks(&d, 0x80, MIKEY_EVT_VOLUP_DN, 10);
    assert(count_event(BUTTON_MULTIMEDIA_VOLUME_UP) == 1);

    /* Click centre (reg4 sets CENTER | LINE). */
    run_poll_ticks(&d, 0x80 | MIKEY_BTN_CENTER | MIKEY_BTN_LINE, 0, 6);
    /* Release centre while Vol+ stays held. */
    run_poll_ticks(&d, 0x80, 0, 10);
    /* Release Vol+ while line_window is still open! */
    run_poll_ticks(&d, 0x80, MIKEY_EVT_VOLUP_UP, 6);

    assert(count_event(BUTTON_MULTIMEDIA_PLAYPAUSE) == 1);
    assert(count_event(BUTTON_MULTIMEDIA_VOLUME_UP | BUTTON_REL) == 1);
    assert_no_bare_wheel_release();
    assert(shutdown_requests == 0 && sleep_requests == 0);
    assert(lastbtn == BUTTON_NONE);

    /* Same with track_skip enabled: double-click centre while holding Vol-. */
    reset_all(&d);
    track_skip = true;
    arm_decode(&d);

    run_poll_ticks(&d, 0x80, MIKEY_EVT_VOLDN_DN, 10);
    /* First click. */
    run_poll_ticks(&d, 0x80 | MIKEY_BTN_CENTER | MIKEY_BTN_LINE, 0, 4);
    run_poll_ticks(&d, 0x80, 0, 6);
    /* Second click within 360ms window. */
    run_poll_ticks(&d, 0x80 | MIKEY_BTN_CENTER | MIKEY_BTN_LINE, 0, 4);
    run_poll_ticks(&d, 0x80, 0, 44); /* wait past 360ms + pulse */
    /* Release Vol-. */
    run_poll_ticks(&d, 0x80, MIKEY_EVT_VOLDN_UP, 6);

    assert(count_event(BUTTON_MULTIMEDIA_NEXT) == 1);
    assert_no_bare_wheel_release();
    assert(lastbtn == BUTTON_NONE);

    /* Generic headset regression check: line-gated button names after release,
     * and centre button's false volume event is still dropped. */
    reset_all(&d);
    arm_decode(&d);
    assert(poll_step(&d, 0x20 | MIKEY_BTN_LINE, 0, 2) == BUTTON_NONE);
    assert(poll_step(&d, 0x20, 0, 2) == BUTTON_NONE);
    assert(poll_step(&d, 0x20, MIKEY_EVT_VOLUP_DN, 2)
           == BUTTON_MULTIMEDIA_VOLUME_UP);
    assert(poll_step(&d, 0x20, MIKEY_EVT_VOLUP_UP, 2)
           == BUTTON_MULTIMEDIA_VOLUME_UP);
    assert(poll_step(&d, 0x20, 0, 2) == BUTTON_NONE);

    /* Generic centre button followed by false volume pair -> no volume. */
    assert(poll_step(&d, 0x20 | MIKEY_BTN_LINE | MIKEY_BTN_CENTER, 0, 2)
           == BUTTON_MULTIMEDIA_PLAYPAUSE);
    assert(poll_step(&d, 0x20, 0, 2) == BUTTON_MULTIMEDIA_PLAYPAUSE);
    assert(poll_step(&d, 0x20, 0, 2) == BUTTON_MULTIMEDIA_PLAYPAUSE);
    assert(poll_step(&d, 0x20, MIKEY_EVT_VOLUP, 2) == BUTTON_NONE);
}}

static void test_wheel_held_during_remote(void)
{{
    struct mikey_decode d;
    reset_all(&d);
    arm_decode(&d);

    /* Hold wheel SELECT while remote VOL+, PLAYPAUSE, VOL- come and go. */
    sim_wheel = BUTTON_SELECT;
    run_ticks(6);
    assert(count_event(BUTTON_SELECT) == 1);

    sim_remote = BUTTON_MULTIMEDIA_VOLUME_UP;
    run_ticks(10);
    sim_remote = BUTTON_MULTIMEDIA_PLAYPAUSE;
    run_ticks(6);
    sim_remote = BUTTON_MULTIMEDIA_VOLUME_DOWN;
    run_ticks(6);
    sim_remote = BUTTON_NONE;
    run_ticks(10);

    /* SELECT stayed held continuously: pressed once, never released yet. */
    assert(count_event(BUTTON_SELECT) == 1);
    assert(count_event(BUTTON_SELECT | BUTTON_REL) == 0);

    /* Release wheel SELECT -> single clean release. */
    sim_wheel = BUTTON_NONE;
    run_ticks(4);
    assert(count_event(BUTTON_SELECT) == 1);
    assert(count_event(BUTTON_SELECT | BUTTON_REL) == 1);
    assert(lastbtn == BUTTON_NONE);

    /* Hold wheel PLAY for 1.65s while remote fires -> long-Play sleep works. */
    reset_all(&d);
    sim_wheel = BUTTON_PLAY;
    run_ticks(50);
    sim_remote = BUTTON_MULTIMEDIA_VOLUME_UP;
    run_ticks(50);
    sim_remote = BUTTON_MULTIMEDIA_PLAYPAUSE;
    run_ticks(20);
    sim_remote = BUTTON_NONE;
    run_ticks(50);
    assert(sleep_requests == 1);
    assert(shutdown_requests == 0);
    assert(count_event(BUTTON_PLAY) == 1);
    assert(count_event(BUTTON_PLAY | BUTTON_REL) == 0);
    sim_wheel = BUTTON_NONE;
    run_ticks(4);
    assert(count_event(BUTTON_PLAY | BUTTON_REL) == 0);

    /* Wheel PLAY released while remote VOLUME_UP is still held (shared 0x40). */
    reset_all(&d);
    sim_wheel = BUTTON_PLAY;
    run_ticks(6);
    sim_remote = BUTTON_MULTIMEDIA_VOLUME_UP;
    run_ticks(4);
    sim_wheel = BUTTON_NONE;
    run_ticks(8);
    sim_remote = BUTTON_NONE;
    run_ticks(4);

    assert(event_count == 4);
    assert(events[0] == BUTTON_PLAY);
    assert(events[1] == (BUTTON_PLAY | BUTTON_REL));
    assert(events[2] == BUTTON_MULTIMEDIA_VOLUME_UP);
    assert(events[3] == (BUTTON_MULTIMEDIA_VOLUME_UP | BUTTON_REL));

    /* Remote VOLUME_UP held, then wheel PLAY pressed (shared 0x40). */
    reset_all(&d);
    sim_remote = BUTTON_MULTIMEDIA_VOLUME_UP;
    run_ticks(6);
    sim_wheel = BUTTON_PLAY;
    run_ticks(8);
    sim_remote = BUTTON_NONE;
    run_ticks(4);
    sim_wheel = BUTTON_NONE;
    run_ticks(4);

    assert(event_count == 4);
    assert(events[0] == BUTTON_MULTIMEDIA_VOLUME_UP);
    assert(events[1] == (BUTTON_MULTIMEDIA_VOLUME_UP | BUTTON_REL));
    assert(events[2] == BUTTON_PLAY);
    assert(events[3] == (BUTTON_PLAY | BUTTON_REL));

    /* Remote PLAYPAUSE released for 1 tick only, then wheel SELECT pressed
     * on the very next tick (shared 0x01): debounce must still flush release. */
    reset_all(&d);
    sim_remote = BUTTON_MULTIMEDIA_PLAYPAUSE;
    run_ticks(6);
    sim_remote = BUTTON_NONE;
    run_ticks(1);
    sim_wheel = BUTTON_SELECT;
    run_ticks(8);
    sim_wheel = BUTTON_NONE;
    run_ticks(4);

    assert(event_count == 4);
    assert(events[0] == BUTTON_MULTIMEDIA_PLAYPAUSE);
    assert(events[1] == (BUTTON_MULTIMEDIA_PLAYPAUSE | BUTTON_REL));
    assert(events[2] == BUTTON_SELECT);
    assert(events[3] == (BUTTON_SELECT | BUTTON_REL));

    /* Wheel held while register-driven remote events (Vol+ and centre) fire. */
    reset_all(&d);
    arm_decode(&d);
    sim_wheel = BUTTON_SELECT;
    run_poll_ticks(&d, 0x80, 0, 6);
    assert(count_event(BUTTON_SELECT) == 1);
    run_poll_ticks(&d, 0x80, MIKEY_EVT_VOLUP_DN, 8);
    run_poll_ticks(&d, 0x80 | MIKEY_BTN_CENTER | MIKEY_BTN_LINE, 0, 6);
    run_poll_ticks(&d, 0x80, MIKEY_EVT_VOLUP_UP, 6);
    assert(count_event(BUTTON_SELECT) == 1);
    assert(count_event(BUTTON_SELECT | BUTTON_REL) == 0);
    sim_wheel = BUTTON_NONE;
    run_poll_ticks(&d, 0x80, 0, 4);
    assert(count_event(BUTTON_SELECT) == 1);
    assert(count_event(BUTTON_SELECT | BUTTON_REL) == 1);

    /* Serial dock remote bits are preserved alongside wheel and inline remote. */
    reset_all(&d);
    sim_serial = BUTTON_RC_PLAY;
    assert(button_read_device() == BUTTON_RC_PLAY);
    sim_wheel = BUTTON_SELECT;
    assert(button_read_device() == (BUTTON_RC_PLAY | BUTTON_SELECT));
    sim_wheel = BUTTON_NONE;
    assert(button_read_device() == BUTTON_RC_PLAY);
    assert(button_read_device() == BUTTON_RC_PLAY);
    sim_remote = BUTTON_MULTIMEDIA_VOLUME_UP;
    assert(button_read_device() == (BUTTON_RC_PLAY | BUTTON_MULTIMEDIA_VOLUME_UP));

    /* Remote VOLUME_UP held past POWEROFF_COUNT: blocked from poweroff/sleep. */
    reset_all(&d);
    sim_remote = BUTTON_MULTIMEDIA_VOLUME_UP;
    run_ticks(350);
    assert(shutdown_requests == 0 && sleep_requests == 0);
    assert(count_event(BUTTON_MULTIMEDIA_VOLUME_UP | BUTTON_REPEAT)
           > POWEROFF_COUNT);
    sim_remote = BUTTON_NONE;
    run_ticks(4);
    assert_no_bare_wheel_release();
}}

int main(void)
{{
    test_lost_release();
    test_late_poll();
    test_overlapping_vol_and_centre();
    test_wheel_held_during_remote();
    puts("mikey_remote_test OK");
    return 0;
}}
"""

with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    (directory / "probe.c").write_text(source)
    (directory / "probe_config.h").write_text("""
#define __CONFIG_H__
#define INIT_ATTR
#define HZ 100
#define HAVE_SW_POWEROFF
#define HAVE_MIKEY_REMOTE
#define HAVE_POWEROFF_WHILE_CHARGING
#define IPOD_ACCESSORY_PROTOCOL
#define IPOD_6G
#define PLATFORM_NATIVE 1
#define CONFIG_PLATFORM PLATFORM_NATIVE
""")
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra",
        "-Werror", "-include", directory / "probe_config.h",
        "-I", tmp, "-I", ROOT / "firmware/export",
        "-I", ROOT / "firmware/target/arm/ipod",
        "-I", ROOT / "firmware/target/arm/s5l8702/ipod6g",
        directory / "probe.c", "-o", directory / "probe",
    ], check=True)
    subprocess.run([directory / "probe"], check=True, cwd=tmp)
