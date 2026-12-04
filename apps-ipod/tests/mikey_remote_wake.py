#!/usr/bin/env python3
"""Host test for Mikey light-sleep mode, thread stop/re-arm, and decode reset."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
mikey_src = (ROOT / "firmware/target/arm/s5l8702/ipod6g/mikey-6g.c").read_text()

# Extract mikey-6g.c body from #define MIKEY_ADDR through mikey_poll_step().
body_start = mikey_src.index("#define MIKEY_ADDR")
body_end = mikey_src.index("static void mikey_thread(void)")
mikey_body = mikey_src[body_start:body_end]

source = f"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "button.h"
#include "mikey-target.h"

#define DEFAULT_STACK_SIZE 1024
#define TIME_BEFORE(a,b) ((long)(a) - (long)(b) < 0)
#define TIME_AFTER(a,b)  ((long)(b) - (long)(a) < 0)

struct mutex {{ int locked; int locks; }};
struct semaphore {{ int count; int releases; }};

static long current_tick;
int rec_hw_ver = 1;

static bool mock_headphones = true;
static bool mock_ack = true;
static unsigned char mock_regs[8];

struct i2c_op {{
    bool write;
    unsigned char reg;
    unsigned char val;
    long tick;
}};

#define MAX_OPS 256
static struct i2c_op ops[MAX_OPS];
static int op_count;

static void mutex_lock(struct mutex *m)
{{
    assert(m->locked == 0);
    m->locked = 1;
    m->locks++;
}}
static void mutex_unlock(struct mutex *m)
{{
    assert(m->locked == 1);
    m->locked = 0;
}}
static void semaphore_release(struct semaphore *s)
{{
    s->count = 1;
    s->releases++;
}}
static void sleep(unsigned ticks) {{ current_tick += ticks; }}
static bool headphones_inserted(void) {{ return mock_headphones; }}

static int i2c_read(int bus, unsigned char addr, int reg, int count,
                    unsigned char *buf)
{{
    assert(bus == 0 && addr == 0x72 && count == 1);
    assert(reg >= 0 && reg < 8);
    if (op_count < MAX_OPS)
        ops[op_count++] = (struct i2c_op){{ false, (unsigned char)reg,
                                            mock_regs[reg], current_tick }};
    if (!mock_ack)
        return 1;
    *buf = mock_regs[reg];
    if (reg == 5 || reg == 6)
        mock_regs[reg] = 0;
    return 0;
}}

static int i2c_write(int bus, unsigned char addr, int reg, int count,
                     const unsigned char *buf)
{{
    assert(bus == 0 && addr == 0x72 && count == 1);
    assert(reg >= 0 && reg < 8);
    if (op_count < MAX_OPS)
        ops[op_count++] = (struct i2c_op){{ true, (unsigned char)reg,
                                            *buf, current_tick }};
    if (!mock_ack)
        return 1;
    mock_regs[reg] = *buf;
    return 0;
}}

{mikey_body}

static void reset_env(struct mikey_thread_state *st)
{{
    current_tick = 1000;
    rec_hw_ver = 1;
    mock_headphones = true;
    mock_ack = true;
    memset(mock_regs, 0, sizeof(mock_regs));
    mock_regs[0] = MIKEY_MODE_REMOTE;
    mock_regs[3] = MIKEY_INTM_MASK_ALL;
    mock_regs[4] = 0x80;
    op_count = 0;
    mikey_btn = BUTTON_NONE;
    mic_active = false;
    mikey_detected = false;
    mic_seen = false;
    mikey_suspended = false;
    mikey_rearm_pending = false;
    mikey_sleep_armed = false;
    track_skip = false;
    memset(&mikey_mutex, 0, sizeof(mikey_mutex));
    memset(&mikey_wake_sem, 0, sizeof(mikey_wake_sem));
    memset(&scope, 0, sizeof(scope));
    memset(st, 0, sizeof(*st));
    mikey_decode_reset(&st->decode);
    mikey_clicks_reset(&st->decode);
}}

static void test_apple_remote_sleep_and_rearm(void)
{{
    struct mikey_thread_state st;
    reset_env(&st);

    /* Arm the poll thread in active mode, hold Vol+ and start a centre click
     * so we verify no stale volume hold or click pulse survives sleep. */
    for (int i = 0; i < MIKEY_ARM_WINDOW_POLLS + 2; i++)
    {{
        current_tick += 2;
        assert(mikey_poll_step(&st) == MIKEY_POLL_TICKS);
    }}
    mock_regs[5] = MIKEY_EVT_VOLUP_DN;
    current_tick += 2;
    assert(mikey_poll_step(&st) == MIKEY_POLL_TICKS);
    assert(mikey_btn == BUTTON_MULTIMEDIA_VOLUME_UP);

    /* Trigger a centre click pulse too (3 polls long) right before sleep. */
    mock_regs[4] = 0x80 | MIKEY_BTN_CENTER | MIKEY_BTN_LINE;
    current_tick += 2;
    assert(mikey_poll_step(&st) == MIKEY_POLL_TICKS);
    assert(mikey_btn == BUTTON_MULTIMEDIA_PLAYPAUSE);
    assert(st.decode.vol_up && st.decode.center_pulse > 0);

    /* Release centre before sleep entry; stale pulse + vol_up still live. */
    mock_regs[4] = 0x80;
    mock_regs[6] = 0x23; /* stale pending interrupt bits */
    op_count = 0;

    /* Prepare for sleep: must clear reg6/5, unmask reg3=0xdc, write 0x65,
     * sleep 10ms, write 0x66, and clear mikey_btn. */
    assert(mikey_sleep_prepare());
    assert(mikey_btn == BUTTON_NONE);
    assert(mock_regs[3] == MIKEY_INTM_REMOTE);
    assert(mock_regs[0] == MIKEY_MODE_SLEEP);

    /* Verify exact write sequence: reg3=0xdc, reg0=0x65, (+1 tick), reg0=0x66. */
    int idx_intm = -1, idx_65 = -1, idx_66 = -1;
    for (int i = 0; i < op_count; i++)
    {{
        if (ops[i].write && ops[i].reg == 3 && ops[i].val == 0xdc)
            idx_intm = i;
        if (ops[i].write && ops[i].reg == 0 && ops[i].val == 0x65)
            idx_65 = i;
        if (ops[i].write && ops[i].reg == 0 && ops[i].val == 0x66)
            idx_66 = i;
    }}
    assert(idx_intm >= 0 && idx_65 > idx_intm && idx_66 > idx_65);
    assert(ops[idx_66].tick - ops[idx_65].tick >= HZ / 100);

    /* While suspended, poll thread must stop polling (zero I2C) and block. */
    op_count = 0;
    assert(mikey_poll_step(&st) == -1);
    assert(op_count == 0);
    assert(!st.decode.vol_up && st.decode.center_pulse == 0);
    assert(mikey_btn == BUTTON_NONE);

    /* Wake: simulate wake press still held (reg4=0x81) and latched reg6/reg5. */
    mock_regs[4] = 0x80 | MIKEY_BTN_CENTER;
    mock_regs[5] = MIKEY_EVT_VOLUP_DN;
    mock_regs[6] = 0x21;
    op_count = 0;
    mikey_sleep_resume(true);
    assert(mock_regs[3] == MIKEY_INTM_MASK_ALL);
    assert(mock_regs[0] == MIKEY_MODE_OFF);
    assert(mock_regs[5] == 0 && mock_regs[6] == 0);
    assert(mikey_wake_sem.releases == 1);
    assert(mikey_btn == BUTTON_NONE);

    /* First poll after wake sees mode=0x05 != 0x2f -> re-arms 0x2f. */
    assert(mikey_poll_step(&st) == HZ / 50);
    assert(mock_regs[0] == MIKEY_MODE_REMOTE);
    assert(mikey_btn == BUTTON_NONE);
    assert(!st.decode.armed);

    /* Wake press STILL held on subsequent polls -> swallowed (no play/pause). */
    for (int i = 0; i < 5; i++)
    {{
        current_tick += 2;
        assert(mikey_poll_step(&st) == MIKEY_POLL_TICKS);
        assert(mikey_btn == BUTTON_NONE);
    }}

    /* Release wake press -> arms cleanly, still BUTTON_NONE. */
    mock_regs[4] = 0x80;
    for (int i = 0; i < MIKEY_CENTER_OFF_POLLS + 1; i++)
    {{
        current_tick += 2;
        assert(mikey_poll_step(&st) == MIKEY_POLL_TICKS);
        assert(mikey_btn == BUTTON_NONE);
    }}
    assert(st.decode.armed);

    /* Next deliberate centre click works normally -> PLAYPAUSE. */
    mock_regs[4] = 0x80 | MIKEY_BTN_CENTER;
    current_tick += 2;
    assert(mikey_poll_step(&st) == MIKEY_POLL_TICKS);
    assert(mikey_btn == BUTTON_MULTIMEDIA_PLAYPAUSE);
}}

static void test_trs_plug_skips_sleep_mode(void)
{{
    struct mikey_thread_state st;
    reset_env(&st);
    /* Mic-less TRS plug shorts mic line -> reg4 bit 0 permanently 1. */
    mock_regs[4] = MIKEY_BTN_CENTER;
    op_count = 0;

    assert(!mikey_sleep_prepare());
    /* Must NOT unmask reg3 or write 0x65/0x66. */
    assert(mock_regs[3] == MIKEY_INTM_MASK_ALL);
    assert(mock_regs[0] == MIKEY_MODE_REMOTE);
    /* Poll thread is still paused during sleep and resumes cleanly after. */
    assert(mikey_poll_step(&st) == -1);
    mikey_sleep_resume(false);
    assert(mikey_poll_step(&st) == MIKEY_POLL_TICKS);
}}

static void test_no_mikey_and_empty_jack(void)
{{
    struct mikey_thread_state st;

    /* 1. Model without Mikey (rec_hw_ver == 0): zero I2C, zero lock traffic. */
    reset_env(&st);
    rec_hw_ver = 0;
    assert(!mikey_sleep_prepare());
    mikey_sleep_resume(true);
    assert(op_count == 0);
    assert(mikey_mutex.locks == 0);
    assert(mikey_wake_sem.releases == 0);

    /* 2. Empty jack on Mikey-capable model: pause thread, zero I2C. */
    reset_env(&st);
    mock_headphones = false;
    assert(!mikey_sleep_prepare());
    assert(op_count == 0);
    assert(mikey_poll_step(&st) == -1);
    mikey_sleep_resume(true);
    assert(op_count == 0);
    assert(mikey_poll_step(&st) == HZ / 2);
}}

int main(void)
{{
    (void)mikey_stack;
    test_apple_remote_sleep_and_rearm();
    test_trs_plug_skips_sleep_mode();
    test_no_mikey_and_empty_jack();
    puts("mikey_remote_wake: all 3 suites PASS");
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
#define HAVE_MIKEY_REMOTE
#define IPOD_6G
#define PLATFORM_NATIVE 1
#define CONFIG_PLATFORM PLATFORM_NATIVE
#define SIMULATOR
""")
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra",
        "-Werror", "-fsanitize=address,undefined",
        "-include", directory / "probe_config.h",
        "-I", tmp, "-I", ROOT / "firmware/export",
        "-I", ROOT / "firmware/target/arm/ipod",
        "-I", ROOT / "firmware/target/arm/s5l8702/ipod6g",
        directory / "probe.c", "-o", directory / "probe",
    ], check=True)
    subprocess.run([directory / "probe"], check=True, cwd=tmp)
