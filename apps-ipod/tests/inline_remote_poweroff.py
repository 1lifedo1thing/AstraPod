#!/usr/bin/env python3
"""Exercise the actual button tick with held physical and inline-remote keys."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
driver = (ROOT / "firmware/drivers/button.c").read_text()
source = "\n".join(line for line in driver.splitlines()
                   if line.startswith("#include") and "poweroff.h" in line)
source += """
#include "button.h"
#include <assert.h>
#define TIME_AFTER(a,b) ((long)(b) - (long)(a) < 0)

static long lastbtn, down_tick, current_tick;
static int lastdata, held, shutdown_requests, sleep_requests, volume_repeats;
static bool enable_sw_poweroff = true;

static void button_remote_post(void) {}
static void check_audio_peripheral_state(void) {}
static void reset_poweroff_timer(void) {}
enum { IPOD6G_SLEEP_PLAY };
static void sys_poweroff(void) { shutdown_requests++; }
static void power_off(void) { assert(0); }
static void ipod6g_sleep_request(int reason)
{
    assert(reason == IPOD6G_SLEEP_PLAY);
    sleep_requests++;
}

static bool button_chord_blocks_poweroff(int key)
{
    return (key & BUTTON_PLAY) && (key & BUTTON_SELECT);
}
static int button_read(int *data) { (void)data; return held; }

bool button_queue_try_post(long key, int data)
{
    (void)data;
    if (key == (BUTTON_MULTIMEDIA_VOLUME_UP | BUTTON_REPEAT))
        volume_repeats++;
    return true;
}
"""
source += driver[driver.index("#define REPEAT_START"):
                 driver.index("static int lastdata")]
start = driver.index("static void button_tick(void)")
source += driver[start:driver.index("\n}\n", start) + 3]
source += """
static void press(int key, int ticks)
{
    held = key;
    for (int i = 0; i < ticks; i++)
    {
        current_tick++;
        button_tick();
    }
}

int main(void)
{
    press(BUTTON_MULTIMEDIA_VOLUME_UP, 350);
    assert(volume_repeats > POWEROFF_COUNT);
    press(0, 1);
    press(BUTTON_MULTIMEDIA_VOLUME_DOWN, 350);
    press(0, 1);
    press(BUTTON_RC_PLAY, 350);
    press(0, 1);
    press(BUTTON_PLAY | BUTTON_SELECT, 350);
    assert(shutdown_requests == 0 && sleep_requests == 0);
    press(0, 1);
    press(BUTTON_PLAY, 164);
    assert(shutdown_requests == 0 && sleep_requests == 0);
    press(BUTTON_PLAY, 2);
    assert(shutdown_requests == 0);
    assert(sleep_requests == !IPOD6G_SLEEP_DIAGNOSTIC_ONLY);
    press(BUTTON_PLAY, 220);
    assert((shutdown_requests > 0) == IPOD6G_SLEEP_DIAGNOSTIC_ONLY);
    assert(sleep_requests == !IPOD6G_SLEEP_DIAGNOSTIC_ONLY);
    press(0, 1);
    press(BUTTON_PLAY, 200);
    assert(sleep_requests == 2 * !IPOD6G_SLEEP_DIAGNOSTIC_ONLY);
}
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
    for diagnostic in (0, 1):
        subprocess.run([
            os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
            f"-DIPOD6G_SLEEP_DIAGNOSTIC_ONLY={diagnostic}",
            "-include", directory / "probe_config.h",
            "-I", tmp, "-I", ROOT / "firmware/export",
            "-I", ROOT / "firmware/target/arm/ipod",
            "-I", ROOT / "firmware/target/arm/s5l8702/ipod6g",
            directory / "probe.c", "-o", directory / "probe",
        ], check=True)
        subprocess.run([directory / "probe"], check=True, cwd=tmp)
