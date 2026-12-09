/* Controller diagnostics for the USB storage handoff log. GPL v2 or later. */
#ifndef USB_HANDOFF_BUS_H
#define USB_HANDOFF_BUS_H

#include "usb_handoff_trace.h"

#ifdef HAVE_USB_HANDOFF_TRACE
struct usb_handoff_soc_sample
{
    uint32_t ahb_gates, apb_gates, core_id, phy_power, phy_reset;
};

struct usb_handoff_bus_sample
{
    long tick;
    uint32_t out_ctl, out_size, out_int, ep0_ctl, ep0_size;
    uint32_t dctl, dsts, gintsts, gintmsk, gahbcfg, pcgcctl;
    struct usb_handoff_soc_sample soc;
};

struct usb_handoff_bus
{
    long config_tick, arm_tick, out_irq_tick, out_tick, irq_tick;
    long reset_tick, reset_done_tick, enum_tick, address_tick;
    unsigned int config, ep, resets_after_ready;
    int arm_result, out_status, out_length;
    uint32_t out_signature, out_irq_status, irq_status;
    unsigned int wait_stage;
    uint32_t wait_value;
    struct usb_handoff_soc_sample arm_soc;
    struct usb_handoff_bus_sample sample[2];
};

void usb_handoff_bus_start(void);
void usb_handoff_bus_config(unsigned int config);
void usb_handoff_bus_arm(unsigned int ep, int result);
void usb_handoff_bus_out_irq(unsigned int ep, uint32_t status);
void usb_handoff_bus_out(int status, int length, uint32_t signature);
void usb_handoff_bus_irq(uint32_t status, bool reset);
void usb_handoff_bus_wait(unsigned int stage, uint32_t value);
void usb_handoff_bus_reset_done(void);
void usb_handoff_bus_enum(void);
void usb_handoff_bus_address(void);
void usb_handoff_bus_snapshot(unsigned int ep, struct usb_handoff_bus_sample *s);
void usb_handoff_bus_read(uint32_t cursor, struct usb_handoff_bus *bus);
#endif
#endif
