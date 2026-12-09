"""Exercise the persisted handoff trace with mock S5L8702 registers."""

import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]

PROBE = r"""
#include <assert.h>
#include <stdio.h>
#include "queue.h"

#define HZ 100
#define TIME_BEFORE(a, b) ((a) < (b))
#define ARRAYLEN(a) (sizeof(a) / sizeof((a)[0]))

static struct event_queue usb_queue;
static bool usb_disk_ejected, exclusive_storage_requested, exclusive_storage_enabled;
static long current_tick;
static uint32_t ahb, apb, core, power, reset;
static unsigned int core_reads, phy_reads;
static int disable_irq_save(void) { return 0; }
static void restore_irq(int flags) { (void)flags; }
static unsigned int thread_self(void) { return 1; }
const char *thread_current_name(void) { return "probe"; }
#include "trace.inc"

void usb_handoff_bus_snapshot(unsigned int ep, struct usb_handoff_bus_sample *s)
{
    assert(ep == 2);
    *s = (struct usb_handoff_bus_sample){ .tick = current_tick };
}

int main(void)
{
    uint32_t cursor;
    struct usb_handoff_trace record;
    struct usb_handoff_bus bus;
    handoff_trace_init();
    usb_handoff_bus_start();
    usb_handoff_bus_config(1);
    core = 0x4f542000;
    usb_handoff_bus_arm(2, 0);
    handoff_trace_begin(1);
    handoff_trace_asked(1);
    handoff_trace_ack(1);
    handoff_trace_ready();
    usb_handoff_trace_command(0x12);

    ahb = 1u << CLOCKGATE_USBOTG;
    apb = 1u << (CLOCKGATE_USBPHY - 32);
    current_tick = HZ;
    handoff_trace_poll();
    assert(core_reads == 1 && phy_reads == 2);

    ahb = apb = 0;
    power = 0xf;
    reset = 7;
    current_tick = 5 * HZ;
    handoff_trace_poll();
    handoff_trace_end();
    assert(usb_handoff_trace_peek(&record, &cursor));
    usb_handoff_bus_read(cursor, &bus);
    assert(bus.arm_soc.core_id == core && bus.arm_soc.phy_power == 0);
    assert(bus.sample[0].tick == HZ && bus.sample[0].soc.core_id == 0);
    assert(bus.sample[0].soc.ahb_gates == (1u << CLOCKGATE_USBOTG));
    assert(bus.sample[0].soc.apb_gates == (1u << (CLOCKGATE_USBPHY - 32)));
    assert(bus.sample[1].tick == 5 * HZ && bus.sample[1].soc.core_id == core);
    assert(bus.sample[1].soc.phy_power == 0xf && bus.sample[1].soc.phy_reset == 7);

    usb_handoff_bus_start();
    usb_handoff_bus_config(1);
    usb_handoff_bus_arm(2, 0);
    handoff_trace_begin(2);
    handoff_trace_ready();
    usb_handoff_trace_command(0x12);
    usb_handoff_trace_reply(0);
    current_tick += 5 * HZ;
    handoff_trace_poll();
    assert(core_reads == 3 && phy_reads == 6);
}
"""


def main():
    trace = (ROOT / "firmware/usbstack/usb_handoff_trace.inc").read_text()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "trace.inc").write_text(trace.replace(" + 0x40000000", ""))
        (tmp / "queue.h").write_text(
            "#pragma once\n#include <stdbool.h>\n#include <stdint.h>\n"
            "#define HAVE_USB_HANDOFF_TRACE\n#define MAX_NUM_QUEUES 32\n"
            "struct event_queue { int unused; };\n"
        )
        (tmp / "string-extra.h").write_text(
            '#define strlcpy(d, s, n) snprintf((d), (n), "%s", (s))\n'
        )
        (tmp / "s5l87xx.h").write_text(
            "#define CLOCKGATE_USBOTG 2\n#define CLOCKGATE_USBPHY 35\n"
            "#define PWRCON_AHB ahb\n#define PWRCON_APB apb\n"
            "#define OPHYPWR (++phy_reads, power)\n"
            "#define ORSTCON (++phy_reads, reset)\n"
        )
        (tmp / "usb-designware.h").write_text(
            "#define DWC_GSNPSID (++core_reads, core)\n"
        )
        (tmp / "probe.c").write_text(PROBE)
        executable = tmp / "probe"
        subprocess.run(
            [os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
             "-I", str(tmp), "-I", str(ROOT / "firmware/export"),
             "-I", str(ROOT / "firmware/usbstack"), str(tmp / "probe.c"),
             "-o", str(executable)],
            check=True,
        )
        subprocess.run([str(executable)], check=True)
    print("PASS USB handoff SoC trace")


if __name__ == "__main__":
    main()
