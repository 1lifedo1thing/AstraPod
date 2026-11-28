/* USB storage handoff diagnostics. GPL version 2 or later. */
#ifndef USB_HANDOFF_TRACE_H
#define USB_HANDOFF_TRACE_H

#include "config.h"

#if defined(IPOD_6G) && defined(HAVE_USB_PODLINK) && !defined(SIMULATOR) && !defined(BOOTLOADER)
#define HAVE_USB_HANDOFF_TRACE

#include "kernel.h"

#define USB_HANDOFF_NAME_SIZE 20

enum usb_handoff_outcome
{
    USB_HANDOFF_ACTIVE,
    USB_HANDOFF_ABORTED,
    USB_HANDOFF_RELEASED,
    USB_HANDOFF_EJECTED,
    USB_HANDOFF_REBOOTED,
};

struct usb_handoff_ack
{
    unsigned int id;
    long tick;
    char name[USB_HANDOFF_NAME_SIZE];
};

struct usb_handoff_trace
{
    uint32_t seq;
    long request_tick, ready_tick, command_tick, reply_tick, end_tick;
    int first_command, first_reply;
    enum usb_handoff_outcome outcome;
    unsigned int expected, ack_count;
    struct usb_handoff_ack acks[MAX_NUM_QUEUES];
};

void usb_handoff_trace_command(unsigned int command);
void usb_handoff_trace_reply(unsigned int status);
bool usb_handoff_trace_peek(struct usb_handoff_trace *record, uint32_t *cursor);
void usb_handoff_trace_saved(uint32_t cursor);

#endif
#endif
