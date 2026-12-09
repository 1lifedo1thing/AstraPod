/* Included by usb.c. GPL version 2 or later. */
#include "usb_handoff_bus.h"
#ifdef HAVE_USB_HANDOFF_TRACE
#include "s5l87xx.h"
#include "string-extra.h"
#include "usb-designware.h"

#define HANDOFF_TRACE_MAGIC 0x48544634u
#define HANDOFF_TRACE_PENDING 4u

/* As with the breadcrumbs, the uncached DRAM alias lets an interrupted
 * handoff survive a reset when DRAM survives. Nothing writes a file here. */
static struct
{
    uint32_t magic, head, tail;
    struct usb_handoff_trace records[HANDOFF_TRACE_PENDING];
    struct usb_handoff_bus bus[HANDOFF_TRACE_PENDING];
} handoff_dram __attribute__((section(".persist"), aligned(32)));

#define handoff (*(volatile __typeof__(handoff_dram) *)((uintptr_t)&handoff_dram + 0x40000000))

static volatile struct usb_handoff_trace *volatile active_handoff;
static volatile struct usb_handoff_bus *volatile active_bus;
/* SET_CONFIGURATION and the initial CBW arm precede the queue broadcast. */
static volatile struct usb_handoff_bus pending_bus;

extern const char *thread_current_name(void);

static void handoff_trace_init(void)
{
    if (handoff.magic != HANDOFF_TRACE_MAGIC ||
        handoff.head - handoff.tail > HANDOFF_TRACE_PENDING)
    {
        handoff.head = handoff.tail = 0;
        handoff.magic = HANDOFF_TRACE_MAGIC;
        return;
    }
    if (handoff.head != handoff.tail)
    {
        volatile struct usb_handoff_trace *last =
            &handoff.records[(handoff.head - 1) % HANDOFF_TRACE_PENDING];
        if (last->outcome == USB_HANDOFF_ACTIVE)
            last->outcome = USB_HANDOFF_REBOOTED;
    }
}

static void handoff_trace_begin(uint32_t seq)
{
    if (handoff.head - handoff.tail == HANDOFF_TRACE_PENDING)
        ++handoff.tail;
    active_handoff = &handoff.records[handoff.head % HANDOFF_TRACE_PENDING];
    active_handoff->seq = seq;
    active_handoff->request_tick = current_tick;
    active_handoff->ready_tick = active_handoff->command_tick =
        active_handoff->reply_tick = active_handoff->end_tick = -1;
    active_handoff->first_command = active_handoff->first_reply = -1;
    active_handoff->expected = active_handoff->ack_count = 0;
    active_handoff->recipient_count = active_handoff->unmatched_acks = 0;
    active_handoff->outcome = USB_HANDOFF_ACTIVE;
    int irq = disable_irq_save();
    unsigned int slot = handoff.head % HANDOFF_TRACE_PENDING;
    handoff.bus[slot] = pending_bus;
    active_bus = &handoff.bus[slot];
    ++handoff.head;
    restore_irq(irq);
}

static void handoff_trace_asked(unsigned int expected)
{
    active_handoff->expected = expected;
}

void usb_handoff_trace_recipient(const struct event_queue *q, const char *name,
                                 intptr_t seq)
{
    if (q == &usb_queue || !active_handoff || active_handoff->seq != (uint32_t)seq ||
        active_handoff->recipient_count == MAX_NUM_QUEUES)
        return;
    volatile struct usb_handoff_recipient *recipient =
        &active_handoff->recipients[active_handoff->recipient_count];
    recipient->queue = (uintptr_t)q;
    recipient->receiver = recipient->ack = 0;
    if (name && *name == '&')
        ++name;
    strlcpy((char *)recipient->name, name ? name : "", sizeof recipient->name);
    ++active_handoff->recipient_count;
}

void usb_handoff_trace_receive(const struct event_queue *q, intptr_t seq)
{
    if (!active_handoff || active_handoff->seq != (uint32_t)seq)
        return;
    for (unsigned int i = 0; i < active_handoff->recipient_count; ++i)
    {
        volatile struct usb_handoff_recipient *recipient = &active_handoff->recipients[i];
        if (recipient->queue == (uintptr_t)q && !recipient->ack)
        {
            recipient->receiver = thread_self();
            return;
        }
    }
}

static void handoff_trace_ack(intptr_t seq)
{
    if (!active_handoff || active_handoff->seq != (uint32_t)seq ||
        active_handoff->ack_count == MAX_NUM_QUEUES)
        return;
    volatile struct usb_handoff_ack *ack =
        &active_handoff->acks[active_handoff->ack_count];
    ack->id = thread_self();
    ack->tick = current_tick;
    strlcpy((char *)ack->name, thread_current_name(), sizeof ack->name);
    ++active_handoff->ack_count;

    volatile struct usb_handoff_recipient *match = NULL;
    for (unsigned int i = 0; i < active_handoff->recipient_count; ++i)
    {
        volatile struct usb_handoff_recipient *recipient = &active_handoff->recipients[i];
        if (recipient->receiver != ack->id || recipient->ack)
            continue;
        if (match)
        {
            match = NULL;
            break;
        }
        match = recipient;
    }
    if (match)
        match->ack = active_handoff->ack_count;
    else
        ++active_handoff->unmatched_acks;
}

static void handoff_trace_ready(void)
{
    active_handoff->ready_tick = current_tick;
}

void usb_handoff_trace_command(unsigned int command)
{
    if (active_handoff && active_handoff->first_command < 0)
    {
        active_handoff->command_tick = current_tick;
        active_handoff->first_command = command;
    }
}

void usb_handoff_trace_reply(unsigned int status)
{
    if (active_handoff && active_handoff->first_command >= 0 && active_handoff->first_reply < 0)
    {
        active_handoff->reply_tick = current_tick;
        active_handoff->first_reply = status;
    }
}

static void handoff_trace_end(void)
{
    /* Stop collecting IRQ observations before publishing the final record. */
    active_bus = NULL;
    active_handoff->end_tick = current_tick;
    active_handoff->outcome =
        usb_disk_ejected ? USB_HANDOFF_EJECTED :
        active_handoff->ready_tick != -1 ? USB_HANDOFF_RELEASED : USB_HANDOFF_ABORTED;
    active_handoff = NULL;
}

void usb_handoff_bus_start(void)
{
    int irq = disable_irq_save();
    pending_bus = (struct usb_handoff_bus) {
        .config_tick = -1, .arm_tick = -1, .out_tick = -1, .irq_tick = -1,
        .reset_tick = -1, .reset_done_tick = -1, .enum_tick = -1,
        .address_tick = -1, .out_irq_tick = -1,
        .sample = { { .tick = -1 }, { .tick = -1 } },
    };
    restore_irq(irq);
}

void usb_handoff_bus_config(unsigned int config)
{
    if (config)
    {
        pending_bus.config_tick = current_tick;
        pending_bus.config = config;
        pending_bus.arm_tick = -1;
        pending_bus.ep = 0;
        pending_bus.arm_result = 0;
    }
}

static struct usb_handoff_soc_sample handoff_trace_read_soc(void)
{
    int irq = disable_irq_save();
    struct usb_handoff_soc_sample soc = {
        .ahb_gates = PWRCON_AHB,
        .apb_gates = PWRCON_APB,
    };
    /* A gated register block can return a stale bus value. */
    if (!(soc.ahb_gates & (1u << CLOCKGATE_USBOTG)))
        soc.core_id = DWC_GSNPSID;
    if (!(soc.apb_gates & (1u << (CLOCKGATE_USBPHY - 32))))
    {
        soc.phy_power = OPHYPWR;
        soc.phy_reset = ORSTCON;
    }
    restore_irq(irq);
    return soc;
}

void usb_handoff_bus_arm(unsigned int ep, int result)
{
    pending_bus.arm_tick = current_tick;
    pending_bus.ep = ep;
    pending_bus.arm_result = result;
    pending_bus.arm_soc = handoff_trace_read_soc();
}

void usb_handoff_bus_out_irq(unsigned int ep, uint32_t status)
{
    volatile struct usb_handoff_bus *bus = active_bus;
    if (bus && bus->ep == ep && bus->out_irq_tick == -1)
    {
        bus->out_irq_status = status;
        bus->out_irq_tick = current_tick;
    }
}

void usb_handoff_bus_out(int status, int length, uint32_t signature)
{
    if (active_bus && active_bus->out_tick == -1)
    {
        active_bus->out_status = status;
        active_bus->out_length = length;
        active_bus->out_signature = signature;
        active_bus->out_tick = current_tick;
    }
}

void usb_handoff_bus_irq(uint32_t status, bool reset)
{
    volatile struct usb_handoff_bus *bus = active_bus;
    if (!bus)
        return;
    if (active_handoff->first_command < 0)
    {
        bus->irq_status = status;
        bus->irq_tick = current_tick;
    }
    if (reset)
    {
        bus->reset_tick = current_tick;
        if (active_handoff->ready_tick != -1)
            ++bus->resets_after_ready;
    }
}

void usb_handoff_bus_wait(unsigned int stage, uint32_t value)
{
    volatile struct usb_handoff_bus *bus = active_bus;
    if (!bus)
        bus = &pending_bus;
    bus->wait_stage = stage;
    bus->wait_value = value;
}

void usb_handoff_bus_reset_done(void)
{
    if (active_bus)
        active_bus->reset_done_tick = current_tick;
}

void usb_handoff_bus_enum(void)
{
    if (active_bus)
        active_bus->enum_tick = current_tick;
}

void usb_handoff_bus_address(void)
{
    if (active_bus)
        active_bus->address_tick = current_tick;
}

static void handoff_trace_poll(void)
{
    if (!active_bus || active_handoff->ready_tick == -1 ||
        active_handoff->first_reply >= 0 || !active_bus->ep)
        return;

    for (unsigned int i = 0; i < ARRAYLEN(active_bus->sample); ++i)
    {
        long deadline = active_handoff->ready_tick + (i == 0 ? HZ : 5 * HZ);
        if (active_bus->sample[i].tick == -1 &&
            !TIME_BEFORE(current_tick, deadline))
        {
            struct usb_handoff_bus_sample sample;
            usb_handoff_bus_snapshot(active_bus->ep, &sample);
            sample.soc = handoff_trace_read_soc();
            active_bus->sample[i] = sample;
        }
    }
}

void usb_handoff_bus_read(uint32_t cursor, struct usb_handoff_bus *bus)
{
    *bus = handoff.bus[cursor % HANDOFF_TRACE_PENDING];
}

bool usb_handoff_trace_peek(struct usb_handoff_trace *record, uint32_t *cursor)
{
    if (exclusive_storage_requested || exclusive_storage_enabled || handoff.tail == handoff.head)
        return false;
    *cursor = handoff.tail;
    *record = handoff.records[*cursor % HANDOFF_TRACE_PENDING];
    return record->outcome != USB_HANDOFF_ACTIVE;
}

void usb_handoff_trace_saved(uint32_t cursor)
{
    if (handoff.tail == cursor)
        ++handoff.tail;
}
#else
#define handoff_trace_init() do {} while (0)
#define handoff_trace_begin(seq) do {} while (0)
#define handoff_trace_asked(expected) do {} while (0)
#define handoff_trace_ack(seq) do {} while (0)
#define handoff_trace_ready() do {} while (0)
#define handoff_trace_end() do {} while (0)
#endif
