"""Exercise clock polling through the Rockbox plugin input wrappers."""
import os
from pathlib import Path
import subprocess
import tempfile

runtime = Path(__file__).resolve().parents[1] / "plugins/rock_runtime.c"
source = runtime.read_text()
wrappers = source[source.index("\n}\n", source.index("void rock_usb_takeover(void)")) + 3:
                  source.index("#ifdef HAVE_SW_POWEROFF",
                               source.index("static long rock_button_get(bool"))]
harness = """
#include <assert.h>
#include <stdbool.h>

#define HAVE_USB_PODLINK
#define SYS_USB_CONNECTED 100

static unsigned int foreground_owner = 1, caller = 1;
static bool usb_taken, raw = true;
static int event, clock_polls, usb_deferrals;

struct button_mapping;
static unsigned int thread_self(void) { return caller; }
static bool rock_ui_raw(void) { return raw; }
static void podlink_time_sync(void) { clock_polls++; }
static int button_get_data(void) { return 17; }
static void rock_iram_defer_usb(int seq) { assert(seq == 17); usb_deferrals++; }
static long button_get(bool block) { return block ? event : 0; }
static long button_get_w_tmo(int timeout) { return timeout ? event : 0; }
static int get_action(int context, int timeout) { return context + timeout + event; }
static int get_custom_action(int context, int timeout,
                             const struct button_mapping *(*map)(int))
{
    assert(!map);
    return get_action(context, timeout);
}
""" + wrappers + """
int main(void)
{
    event = 11;
    assert(rock_button_get(true) == event);
    assert(rock_button_get_w_tmo(1) == event);
    assert(rock_get_action(2, 1) == 14);
    assert(rock_get_custom_action(2, 1, 0) == 14);
    assert(clock_polls == 4);

    caller = 2;
    assert(rock_button_get(true) == event);
    caller = 1;
    raw = false;
    assert(rock_button_get(true) == event);
    raw = true;
    event = SYS_USB_CONNECTED;
    assert(rock_button_get(true) == SYS_USB_CONNECTED);
    assert(usb_deferrals == 1);
    usb_taken = true;
    assert(rock_button_get(true) == SYS_USB_CONNECTED);
    assert(usb_deferrals == 1);
    assert(clock_polls == 4);
}
"""

with tempfile.TemporaryDirectory(prefix="rock-podlink-time-") as tmp:
    probe = Path(tmp) / "probe.c"
    exe = Path(tmp) / "probe"
    probe.write_text(harness)
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", probe, "-o", exe],
                   check=True)
    subprocess.run([exe], cwd=tmp, check=True)
