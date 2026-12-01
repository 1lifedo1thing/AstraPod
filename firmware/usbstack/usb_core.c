/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2007 by Björn Stenberg
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/
#include "system.h"
#include "thread.h"
#include "kernel.h"
#include "string.h"
#include "panic.h"
/*#define LOGF_ENABLE*/
#include "logf.h"

#include "usb.h"
#include "usb_ch9.h"
#include "usb_core.h"
#include "usb_handoff_bus.h"
#include "usb_profile.h"
#include "usb_plugin_hid.h"
#include "usb_class_driver.h"
#include "usb_log.h"
#if defined(IPOD_6G) && defined(HAVE_USB_PODLINK)
#include "backlight.h"
#include "button.h"
#include "lcd.h"
#include "sm1-test-control.h"
#include "podlink-shell-settings.h"
#include "podlink-shell-playback.h"
#include "podlink-shell-lcd.h"
#include "podlink-plugin-test.h"
#include "podlink.h"
#define SHELL_HOLD_INDEX 0x4956
#endif
#include "button_usb_remote.h"

#if defined(USB_ENABLE_STORAGE)
#include "usb_storage.h"
#endif

#if defined(USB_ENABLE_SERIAL)
#include "usb_serial.h"
#endif

#if defined(USB_ENABLE_CHARGING_ONLY)
#include "usb_charging_only.h"
#endif

#ifdef USB_ENABLE_HID
#include "usb_hid.h"
#endif

#ifdef USB_ENABLE_AUDIO
#include "usb_audio.h"
#include "usb_audio_def.h" // DEBUG
#endif

#ifdef USB_ENABLE_IAP
#include "usb_iap.h"
#endif

/* include order matters, include driver header before usb_drv.h */
#if CONFIG_USBOTG == USBOTG_DESIGNWARE
#include "usb-designware.h"
#elif CONFIG_USBOTG == USBOTG_RK27XX
#include "usb-rk27xx.h"
#endif
#include "usb_drv.h"

/* TODO: Move target-specific stuff somewhere else (serial number reading) */

#if defined(IPOD_ARCH) && defined(CPU_PP)
// no need to include anything
#elif defined(HAVE_AS3514)
#include "ascodec.h"
#include "as3514.h"
#elif (CONFIG_CPU == IMX233) && IMX233_SUBTARGET >= 3700
#include "ocotp-imx233.h"
#elif defined(SANSA_CONNECT)
#include "cryptomem-sansaconnect.h"
#elif (CONFIG_STORAGE & STORAGE_ATA)
#include "ata.h"
#endif

#ifndef USB_MAX_CURRENT
#define USB_MAX_CURRENT 500
#endif

#ifdef USB_ENABLE_IAP
#define NUM_CONFIGS 2
#else
#define NUM_CONFIGS 1
#endif

/* How many configurations the host is told of: Drive Only offers the one, as
 * Apple's own disk mode does -- a car that sees a second takes the player for
 * a phone. */
static int offered_configs(void)
{
    if (usb_plugin_hid_latched())
        return 1;
    return usb_profile_config_count(NUM_CONFIGS, usb_drive_only(),
#ifdef HAVE_USB_PODLINK
                                    usb_podlink_active()
#else
                                    false
#endif
                                   );
}

/*-------------------------------------------------------------------------*/
/* USB protocol descriptors: */

static struct usb_device_descriptor __attribute__((aligned(2)))
                                          device_descriptor=
{
    .bLength            = sizeof(struct usb_device_descriptor),
    .bDescriptorType    = USB_DT_DEVICE,
#ifndef USB_NO_HIGH_SPEED
    .bcdUSB             = 0x0210,
#else
    .bcdUSB             = 0x0110,
#endif
    .bDeviceClass       = USB_CLASS_PER_INTERFACE,
    .bDeviceSubClass    = 0,
    .bDeviceProtocol    = 0,
    .bMaxPacketSize0    = 64,
    .idVendor           = USB_VENDOR_ID,
    .idProduct          = USB_PRODUCT_ID,
    .bcdDevice          = 0x0100,
    .iManufacturer      = USB_STRING_INDEX_MANUFACTURER,
    .iProduct           = USB_STRING_INDEX_PRODUCT,
    .iSerialNumber      = USB_STRING_INDEX_SERIAL,
    .bNumConfigurations = NUM_CONFIGS
} ;

/* bcdUSB 2.10, as an iPhone reports, promises a BOS: one USB 2.0 Extension
 * with LPM clear, which neither controller driver handles */
static const uint8_t bos_descriptor[12] =
{
    5, USB_DT_BOS, 12, 0, 1,
    7, 0x10, 0x02, 0, 0, 0, 0,
};

static struct usb_config_descriptor __attribute__((aligned(2)))
                                    config_descriptor =
{
    .bLength             = sizeof(struct usb_config_descriptor),
    .bDescriptorType     = USB_DT_CONFIG,
    .wTotalLength        = 0, /* will be filled in later */
    .bNumInterfaces      = 1,
    .bConfigurationValue = 0, /* will be filled in later */
    .iConfiguration      = 0,
    .bmAttributes        = USB_CONFIG_ATT_ONE | USB_CONFIG_ATT_SELFPOWER,
    .bMaxPower           = (USB_MAX_CURRENT + 1) / 2, /* In 2mA units */
};

static struct usb_qualifier_descriptor __attribute__((aligned(2)))
                                             qualifier_descriptor =
{
    .bLength            = sizeof(struct usb_qualifier_descriptor),
    .bDescriptorType    = USB_DT_DEVICE_QUALIFIER,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = 0,
    .bDeviceSubClass    = 0,
    .bDeviceProtocol    = 0,
    .bMaxPacketSize0    = 64,
    .bNumConfigurations = NUM_CONFIGS
};

/* The existing PodLink host matches this manufacturer, VID/PID and serial. */
static const struct usb_string_descriptor usb_string_iManufacturer =
USB_STRING_INITIALIZER(u"PodBox");

static const struct usb_string_descriptor usb_string_iProduct =
USB_STRING_INITIALIZER(u"AstraPod media player");

#ifdef USB_ENABLE_IAP
/* An iPhone's name for its iAP configuration, given to the player's while
 * answering iAP2. */
static const struct usb_string_descriptor usb_string_iap_config =
USB_STRING_INITIALIZER(u"iPod USB Interface");
#define USB_STRING_INDEX_IAP_CONFIG USB_STRING_INDEX_MAX
#endif

static struct usb_string_descriptor usb_string_iSerial =
USB_STRING_INITIALIZER(u"00000000000000000000000000000000000000000");

/* Generic for all targets */

/* this is stringid #0: languages supported */
static const struct usb_string_descriptor __attribute__((aligned(2)))
                                    lang_descriptor =
USB_STRING_INITIALIZER(u"\x0409"); /* LANGID US English */

static const struct usb_string_descriptor* const usb_strings[USB_STRING_INDEX_MAX] =
{
    [USB_STRING_INDEX_LANGUAGE] = &lang_descriptor,
    [USB_STRING_INDEX_MANUFACTURER] = &usb_string_iManufacturer,
    [USB_STRING_INDEX_PRODUCT] = &usb_string_iProduct,
    [USB_STRING_INDEX_SERIAL] = &usb_string_iSerial,
};

static int usb_address = 0;
static int usb_config = 0;
static bool initialized = false;
static volatile bool bus_reset_pending = false;
static enum { DEFAULT, ADDRESS, CONFIGURED } usb_state;

#ifdef HAVE_USB_CHARGING_ENABLE
static int usb_charging_mode = USB_CHARGING_DISABLE;
static int usb_charging_current_requested = 100;
static int usb_charging_current_granted = 100;
static volatile bool usb_suspended;
static struct timeout usb_no_host_timeout;
static bool usb_no_host = false;

static int usb_no_host_callback(struct timeout *tmo)
{
    (void)tmo;
    usb_no_host = true;
    usb_charger_update();
    return 0;
}
#endif

static struct usb_ctrlrequest handling_request;
static struct usb_ctrlrequest pending_request;
static volatile bool have_pending_request;

/* control endpoint typical state flow
 * READY -setup_received(IN, wLength==0)->
 *           HANDLING_TX_CONTROL -control_response(size==0)->
 *           EXPECT_TX_STATUS_COMP -transfer_complete(OUT)->
 *           READY
 *       -setup_received(IN, wLength>0)->
 *           HANDLING_TX_CONTROL -control_response(size>0)->
 *           EXPECT_TX_DATA_STATUS_COMP
 *           -transfer_complete(OUT)->
 *               EXPECT_TX_DATA_COMP -transfer_complete(IN)->
 *               READY
 *           -transfer_complete(IN)->
 *               EXPECT_TX_STATUS_COMP -transfer_complete(OUT)->
 *               READY
 *       -setup_received(OUT, wLength==0)->
 *           HANDLING_RX_CONTROL -control_response(size==0)->
 *           EXPECT_RX_STATUS_COMP -transfer_complete(IN)->
 *           READY
 *       -setup_received(OUT, wLength>0)->
 *           HANDLING_RX_CONTROL ->
 *           EXPECT_RX_DATA_COMP -transfer_complete(OUT)->
 *           HANDLING_TX_CONTROL -control_response(size==0)->
 *           EXPECT_RX_STATUS_COMP -transfer_complete()->
 *           READY
 * */
enum {
    EP0_READY,                      /* waiting for new setup packet */
    /* IN request */
    EP0_HANDLING_TX_CONTROL,        /* control in received, usb thread is processing it */
    EP0_EXPECT_TX_DATA_STATUS_COMP, /* sending control in data phase */
    EP0_EXPECT_TX_DATA_COMP,        /* status packet received earlier than tx completion */
    EP0_EXPECT_TX_STATUS_COMP,      /* receiving status */
    /* OUT request */
    EP0_HANDLING_RX_CONTROL,        /* control out received, usb thread is processing it */
    EP0_EXPECT_RX_DATA_COMP,        /* receiving control out data phase */
    EP0_EXPECT_RX_STATUS_COMP,      /* sending status */
};
static volatile int ep0_state;
static bool control_cancelled;

#define TRACE_EP0_STATE 0
#if TRACE_EP0_STATE == 1
#define set_ep0_state(new) \
    { \
        logf("usb_core:%d ep0_state %d -> %d", __LINE__, ep0_state, new); \
        ep0_state = new; \
    }
#else
#define set_ep0_state(new) {ep0_state = new;}
#endif

struct usb_transfer_completion_event_data
{
    struct usb_ctrlrequest* req;
    unsigned char ep;
    int status;
    int length;
};

static struct
{
    struct usb_class_driver* driver;
    struct usb_transfer_completion_event_data completion_event;
} ep_data[USB_NUM_ENDPOINTS][2];

struct ep_alloc_state {
    int8_t type[2];
    struct usb_class_driver* owner[2];
};

struct config_state {
    struct usb_drv_ep_alloc_ctx ep_alloc_ctx;
    struct ep_alloc_state ep_alloc_states[USB_NUM_ENDPOINTS];
    uint8_t num_interfaces;
};

struct config_state config_states[NUM_CONFIGS];

static struct usb_class_driver* drivers[USB_NUM_DRIVERS] =
{
#ifdef USB_ENABLE_STORAGE
    [USB_DRIVER_MASS_STORAGE] = &usb_cdrv_storage,
#endif
#ifdef USB_ENABLE_SERIAL
    [USB_DRIVER_SERIAL] = &usb_cdrv_serial,
#endif
#ifdef USB_ENABLE_CHARGING_ONLY
    [USB_DRIVER_CHARGING_ONLY] = &usb_cdrv_charging_only,
#endif
#ifdef USB_ENABLE_HID
    [USB_DRIVER_HID] = &usb_cdrv_hid,
#endif
#ifdef USB_ENABLE_AUDIO
    [USB_DRIVER_AUDIO] = &usb_cdrv_audio,
#endif
#ifdef USB_ENABLE_IAP
    [USB_DRIVER_IAP] = &usb_cdrv_iap,
#endif
};

static int usb_core_do_set_config(uint8_t new_config);

#ifdef USB_ENABLE_IAP
/* The disk handover held for a second while iAP2 is Auto (usb_iap.h): a
 * car picks configuration 1, sends 0x53 and moves to the iAP one within
 * half a second; a computer stays. The timer posts the configuration
 * notification with STORAGE_HELD, out of a configuration's range, to make
 * the handover on the USB thread if the host is still there. */
#define STORAGE_HELD 0x100
static struct timeout storage_tmo;
static bool storage_held;

static int storage_tmo_cb(struct timeout *tmo)
{
    (void)tmo;
    usb_signal_notify(USB_NOTIFY_SET_CONFIG, STORAGE_HELD);
    return 0;
}

static void storage_hold(bool on)
{
    storage_held = on;
    if (on)
        timeout_register(&storage_tmo, storage_tmo_cb, HZ, 0);
    else
        timeout_cancel(&storage_tmo);
}
#endif
static void usb_core_control_request_handler(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size);

#define is_active(driver) ((driver)->enabled && !(driver)->error && (driver)->config == usb_config)
#define has_if(driver, interface) ((interface) >= (driver)->first_interface && (interface) < (driver)->last_interface)

#ifdef HAVE_USB_PLUGIN_HID
bool usb_core_plugin_hid_ready(void)
{
    return usb_state == CONFIGURED && !bus_reset_pending &&
#ifdef HAVE_USB_CHARGING_ENABLE
           !usb_suspended &&
#endif
           is_active(drivers[USB_DRIVER_HID]);
}
#endif

/** NOTE Serial Number
 * The serial number string is split into two parts:
 * - the first character indicates the set of interfaces enabled
 * - the other characters form a (hopefully) unique device-specific number
 * The implementation of set_serial_descriptor should left the first character
 * of usb_string_iSerial unused, ie never write to
 * usb_string_iSerial.wString[0] but should take it into account when
 * computing the length of the descriptor
 */

static const short hex[16] = {'0', '1', '2', '3', '4', '5', '6', '7',
                        '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};
#if defined(IPOD_ARCH) && defined(CPU_PP)
static void set_serial_descriptor(void)
{
#ifdef IPOD_VIDEO
    uint32_t* serial = (uint32_t*)0x20004034;
#else
    uint32_t* serial = (uint32_t*)0x20002034;
#endif

    /* We need to convert from a little-endian 64-bit int
       into a utf-16 string of hex characters */
    short* p = &usb_string_iSerial.wString[24];
    uint32_t x;
    int i, j;

    for(i = 0; i < 2; i++) {
       x = serial[i];
       for(j = 0; j < 8; j++) {
          *p-- = hex[x & 0xf];
          x >>= 4;
       }
    }
    usb_string_iSerial.bLength = 52;
}
#elif defined(HAVE_AS3514)
static void set_serial_descriptor(void)
{
    unsigned char serial[AS3514_UID_LEN];
    /* Align 32 digits right in the 40-digit serial number */
    short* p = &usb_string_iSerial.wString[1];
    int i;

    ascodec_readbytes(AS3514_UID_0, AS3514_UID_LEN, serial);
    for(i = 0; i < AS3514_UID_LEN; i++) {
        *p++ = hex[(serial[i] >> 4) & 0xF];
        *p++ = hex[(serial[i] >> 0) & 0xF];
    }
    usb_string_iSerial.bLength = 36 + (2 * AS3514_UID_LEN);
}
#elif (CONFIG_CPU == IMX233) && IMX233_SUBTARGET >= 3700
// FIXME where is the STMP3600 serial number stored ?
static void set_serial_descriptor(void)
{
    short* p = &usb_string_iSerial.wString[1];
    for(int i = 0; i < IMX233_NUM_OCOTP_OPS; i++) {
        uint32_t ops = imx233_ocotp_read(&HW_OCOTP_OPSn(i));
        for(int j = 0; j < 8; j++) {
            *p++ = hex[(ops >> 28) & 0xF];
            ops <<= 4;
        }
    }
    usb_string_iSerial.bLength = 2 + 2 * (1 + IMX233_NUM_OCOTP_OPS * 8);
}
#elif defined(SANSA_CONNECT)
static void set_serial_descriptor(void)
{
    char deviceid[32];
    short* p = &usb_string_iSerial.wString[1];
    int i;

    if(!cryptomem_read_deviceid(deviceid)) {
        for(i = 0; i < 32; i++) {
            *p++ = deviceid[i];
        }
        usb_string_iSerial.bLength = 2 + 2 * (1 + 32);
    } else {
        device_descriptor.iSerialNumber = 0;
    }
}
#elif (CONFIG_STORAGE & STORAGE_ATA)
/* If we don't know the device serial number, use the one
 * from the disk */
static void set_serial_descriptor(void)
{
    short* p = &usb_string_iSerial.wString[1];
    unsigned short* identify = ata_get_identify();
    char sn[20];
    char length = 20;
    int i;

    for (i = 0; i < length / 2; i++) {
        ((unsigned short*)sn)[i] = htobe16(identify[i + 10]);
    }

    char is_printable = 1;
    for (i = 0; i < length; i++) {
        if (sn[i] < 32 || sn[i] > 126) {
            is_printable = 0;
            break;
        }
    }

    if (is_printable) {
        /* trim ALL spaces */
        int totallen = length;
        for (i = 0; i < length; i++) {
            if (sn[i] == ' ') {
                totallen--;
                continue;
            }
            *p++ = sn[i];
        }

        usb_string_iSerial.bLength = 2 + 2 * (1 + totallen);
    }
    else {
        for (i = 0; i < length; i++) {
            char x = sn[i];
            *p++ = hex[(x >> 4) & 0xF];
            *p++ = hex[x & 0xF];
        }

        usb_string_iSerial.bLength = 2 + 2 * (1 + length * 2);
    }
}
#elif (CONFIG_STORAGE & STORAGE_RAMDISK)
/* This "serial number" isn't unique, but it should never actually
   appear in non-testing use */
static void set_serial_descriptor(void)
{
    short* p = &usb_string_iSerial.wString[1];
    int i;
    for(i = 0; i < 16; i++) {
        *p++ = hex[(2 * i) & 0xF];
        *p++ = hex[(2 * i + 1) & 0xF];
    }
    usb_string_iSerial.bLength = 68;
}
#else
static void set_serial_descriptor(void)
{
    device_descriptor.iSerialNumber = 0;
}
#endif

void usb_core_init(void)
{
    int i;
    if (initialized)
        return;

#ifdef HAVE_USB_HANDOFF_TRACE
    usb_handoff_bus_start();
#endif
    usb_drv_init();

    /* class driver init functions should be safe to call even if the driver
     * won't be used. This simplifies other logic (i.e. we don't need to know
     * yet which drivers will be enabled */
    for(i = 0; i < USB_NUM_DRIVERS; i++) {
        drivers[i]->enabled = false;
        drivers[i]->error = false;
        drivers[i]->first_interface = 0;
        drivers[i]->last_interface = 0;
        if(drivers[i]->init != NULL) {
            drivers[i]->init();
        }
    }

    initialized = true;
    usb_state = DEFAULT;
    usb_config = 0;
#ifdef HAVE_USB_CHARGING_ENABLE
    usb_no_host = false;
    usb_suspended = false;
    usb_charging_current_requested = 100;
    usb_charging_current_granted = 100;
    /* Settings at boot and extraction can leave the input suspended (0 mA).
     * Restore the safe attached budget even if no host ever configures us. */
    usb_charging_maxcurrent_change(usb_charging_maxcurrent());
    timeout_register(&usb_no_host_timeout, usb_no_host_callback, HZ*10, 0);
#endif
    logf("usb_core_init() finished");
}

bool usb_core_is_enabled(void)
{
    return initialized;
}

int usb_core_get_state(void)
{
    return usb_state;
}

/* Exposed here because usb_storage.h is private to the stack; the app layer
 * uses this to skip the post-USB database and dircache rebuild when the host
 * only ever read from us. */
bool usb_core_host_wrote_storage(void)
{
#ifdef USB_ENABLE_STORAGE
    return usb_storage_host_wrote();
#else
    return false;
#endif
}

bool usb_core_storage_pending(void)
{
#ifdef USB_ENABLE_IAP
    if(storage_held)
        return true;
#endif
    return usb_config == 0;
}

void usb_core_exit(void)
{
#ifdef HAVE_PODLINK_PLUGIN_TEST
    podlink_plugin_test_clear_keys();
#endif
    usb_core_do_set_config(0);
    if(initialized) {
        usb_drv_exit();
        initialized = false;
    }
    usb_state = DEFAULT;
#ifdef HAVE_USB_CHARGING_ENABLE
    usb_no_host = false;
    usb_suspended = false;
    timeout_cancel(&usb_no_host_timeout);
    usb_charging_maxcurrent_change(usb_charging_maxcurrent());
#endif
    logf("usb_core_exit() finished");
}

#if defined(IPOD_6G) && defined(HAVE_USB_PODLINK)
static void shell_hold_request(const struct usb_ctrlrequest *req,
                               uint8_t *buffer, bool allowed)
{
    if (allowed && req->bRequestType == 0x40 &&
        req->wLength == 0 && req->wValue <= 1)
    {
        button_set_virtual_hold(req->wValue != 0);
        usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
        return;
    }
    if (allowed && req->bRequestType == 0xc0 &&
        req->wLength == 1 && req->wValue == 0)
    {
        int level = disable_irq_save();
        buffer[0] = button_virtual_hold() | (button_hold() << 1) |
                    (is_backlight_on(true) << 2) | (lcd_active() << 3);
        restore_irq(level);
        usb_core_control_response(USB_CONTROL_ACK, buffer, 1);
        return;
    }
    usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
}
#endif

/* for sending/receiving control data */
#if defined(IPOD_6G) && defined(HAVE_USB_PODLINK)
static uint8_t usb_control_data[SHELL_SETTINGS_OUT_SIZE] USB_DEVBSS_ATTR;
#else
static uint8_t usb_control_data[256] USB_DEVBSS_ATTR;
#endif
#ifdef HAVE_PODLINK_PLUGIN_TEST
_Static_assert(sizeof(usb_control_data) >= PODLINK_TEST_CHUNK_SIZE,
               "EP0 buffer must fit a screenshot chunk");
#endif

void usb_core_handle_transfer_completion(
    struct usb_transfer_completion_event_data* event)
{
    int num = EP_NUM(event->ep);
    int dir = EP_DIR(event->ep);

    if(num == EP_CONTROL) {
        logf("ctrl handled %ld req=0x%x", current_tick,event->req->bRequest);
#ifdef HAVE_PODLINK_PLUGIN_TEST
        if (podlink_plugin_test_matches(event->req))
        {
            bool allowed = usb_state == CONFIGURED && usb_podlink_active() &&
                !usb_exclusive_storage() && !bus_reset_pending && !control_cancelled &&
                event->status == 0 && ((event->req->bRequestType & USB_DIR_IN) ||
                                       event->length == event->req->wLength);
            podlink_plugin_test_request(event->req, usb_control_data,
                                        sizeof(usb_control_data), allowed);
            return;
        }
#endif
#if defined(IPOD_6G) && defined(HAVE_USB_PODLINK)
        if (event->req->bRequest == SM1_TEST_USB_REQUEST &&
            (event->req->wIndex == SHELL_SETTINGS_INDEX ||
             event->req->wIndex == SHELL_PLAYBACK_INDEX ||
             event->req->wIndex == SHELL_LCD_INDEX ||
             event->req->wIndex == SHELL_HOLD_INDEX))
        {
            bool allowed = usb_state == CONFIGURED && usb_podlink_active() &&
                !usb_exclusive_storage() && !bus_reset_pending &&
                !control_cancelled && event->status == 0 &&
                ((event->req->bRequestType & USB_DIR_IN) ||
                 event->length == event->req->wLength);
            if (event->req->wIndex == SHELL_SETTINGS_INDEX)
                shell_settings_request(event->req, usb_control_data,
                                       sizeof(usb_control_data), allowed);
            else if (event->req->wIndex == SHELL_PLAYBACK_INDEX)
                shell_playback_request(event->req, usb_control_data,
                                       sizeof(usb_control_data), allowed);
            else if (event->req->wIndex == SHELL_LCD_INDEX)
                shell_lcd_request(event->req, usb_control_data, allowed);
            else
                shell_hold_request(event->req, usb_control_data, allowed);
            return;
        }
#endif
        usb_core_control_request_handler(event->req, usb_control_data, sizeof(usb_control_data));
        return;
    }

    struct usb_class_driver* driver = ep_data[num][dir].driver;
    if(driver && driver->transfer_complete)
        driver->transfer_complete(num, dir == DIR_IN ? USB_DIR_IN : USB_DIR_OUT, event->status, event->length);
}

void usb_core_enable_driver(int driver, bool enabled)
{
    drivers[driver]->enabled = enabled;
}

bool usb_core_driver_enabled(int driver)
{
    return drivers[driver]->enabled;
}

#ifdef HAVE_HOTSWAP
void usb_core_hotswap_event(int volume, bool inserted)
{
    int i;
    for(i = 0; i < USB_NUM_DRIVERS; i++)
        if(is_active(drivers[i]) && drivers[i]->notify_hotswap != NULL)
            drivers[i]->notify_hotswap(volume, inserted);
}
#endif


#ifdef USB_BATCH_NON_NATIVE
static uint8_t batch_ep = 0;
static bool batch_stopped;
static usb_drv_batch_get_more batch_get_more;
static volatile uint32_t batch_failed;

int usb_drv_batch_init(int ep, usb_drv_batch_get_more get_more)
{
    if(batch_ep != 0) {
        logf("usb_core: batch api in use user=0x%02X", batch_ep);
        return -1;
    }
    batch_ep = ep;
    batch_get_more = get_more;
    batch_stopped  = false;
    return 0;
}

int usb_drv_batch_deinit(void)
{
    logf("usb_core: batch deinit");
    usb_drv_batch_stop();
    batch_ep = 0;
    return 0;
}

static int batch_get_and_send(void)
{
    const void* ptr;
    size_t len;
    batch_get_more(&ptr, &len);
    if(len == 0 || batch_stopped) {
        return 0;
    }
    return usb_drv_send_nonblocking(EP_NUM(batch_ep), (void*)ptr, len);
}

int usb_drv_batch_start(void)
{
    logf("usb_core: batch start");
    batch_stopped = false;
    return batch_get_and_send();
}

int usb_drv_batch_stop(void)
{
    batch_stopped = true;
    return 0;
}

static void batch_xfer_complete(int status) {
    /* a failed transfer was cancelled (e.g. by SET_CONFIGURATION), and the
     * endpoint is about to be torn down, so do not queue another one */
    if(batch_stopped || status != 0) {
        return;
    }
    batch_get_and_send();
}

void usb_drv_batch_take_counts(uint32_t *ran_empty, uint32_t *failed,
                               uint32_t *buffer_errors)
{
    const int irq = disable_irq_save();
    *ran_empty = 0;
    *buffer_errors = 0;
    *failed = batch_failed;
    batch_failed = 0;
    restore_irq(irq);
}
#endif

static void usb_core_set_serial_function_id(void)
{
    int i, id = 0;

    for(i = 0; i < USB_NUM_DRIVERS; i++)
        if(drivers[i]->enabled)
            id |= 1 << i;

    usb_string_iSerial.wString[0] = usb_profile_serial_prefix(id);
}

/* synchronize endpoint initialization state to allocation state */
static void init_deinit_endpoints(int config, bool init) {
    for(int epnum = 0; epnum < USB_NUM_ENDPOINTS; epnum += 1) {
        for(int dir = 0; dir < 2; dir += 1) {
            struct config_state* cstate = &config_states[config - 1];
            struct ep_alloc_state* astate = &cstate->ep_alloc_states[epnum];
            struct usb_class_driver* driver = astate->owner[dir];
            if(driver == NULL) {
                continue;
            }
            int ep = epnum | (dir == DIR_OUT ? USB_DIR_OUT : USB_DIR_IN);
            if(init) {
                usb_drv_ep_init(&cstate->ep_alloc_ctx, ep);
                ep_data[epnum][dir].driver = driver;
            } else {
                usb_drv_ep_deinit(&cstate->ep_alloc_ctx, ep);
            }
        }
    }
}

#ifndef usb_drv_ep_alloc_ctx
/* default endpoint allocator using usb_drv_ep_specs table */
static void usb_drv_ep_reset_alloc_ctx(struct usb_drv_ep_alloc_ctx* ctx) {
    for(int i = 0; i < USB_NUM_ENDPOINTS; i += 1) {
        ctx->type[i][0] = -1;
        ctx->type[i][1] = -1;
    }
}

static bool usb_drv_ep_allocate(struct usb_drv_ep_alloc_ctx* ctx, int ep, int type, int max_packet_size) {
    const uint8_t epnum = EP_NUM(ep);
    const uint8_t epdir = EP_DIR(ep);

    struct usb_drv_ep_spec* spec = &usb_drv_ep_specs[epnum];

    const int8_t spec_type = spec->type[epdir];
    if(spec_type != type && spec_type != USB_ENDPOINT_TYPE_ANY) {
        return false;
    }

    const int8_t other_type = ctx->type[epnum][!epdir];
    if(usb_drv_ep_specs_flags & USB_ENDPOINT_SPEC_IO_EXCLUSIVE && other_type != -1) {
        /* the other side is allocated */
        return false;
    }

    if(usb_drv_ep_specs_flags & USB_ENDPOINT_SPEC_FORCE_IO_TYPE_MATCH && other_type != -1 && other_type != type) {
        /* the other side is allocated with another type */
        return false;
    }

    ctx->type[epnum][epdir] = type;
    ctx->max_packet_size[epnum][epdir] = max_packet_size;

    return true;
}
#endif

/* When a configuration cannot hold every enabled driver's endpoints, the
 * lowest ranked driver holding endpoints there is left out: HID before the
 * sound card before the disk. Unranked drivers rank lowest, and a tie leaves
 * out the driver that did not fit. */
static int driver_rank(int i)
{
    switch(i) {
#ifdef USB_ENABLE_STORAGE
    case USB_DRIVER_MASS_STORAGE: return 3;
#endif
#ifdef USB_ENABLE_AUDIO
    case USB_DRIVER_AUDIO: return 2;
#endif
#ifdef USB_ENABLE_HID
    case USB_DRIVER_HID: return 1;
#endif
    default: return 0;
    }
}

static int driver_to_leave_out(int config, int failed)
{
    int out = failed;
    for(int i = 0; i < USB_NUM_DRIVERS; i++) {
        struct usb_class_driver* d = drivers[i];
        if(!d->enabled || d->error || d->config != config || d->ep_allocs_size == 0) {
            continue;
        }
        if(driver_rank(i) < driver_rank(out)) {
            out = i;
        }
    }
    return out;
}

static void allocate_interfaces_and_endpoints(void)
{
    int enabled = 0;
    for(int i = 0; i < USB_NUM_DRIVERS; i++)
        if(drivers[i]->enabled)
            enabled |= 1 << i;
    usb_log(USB_LOG_ALLOC, enabled, usb_state, 0, 0);

    if(usb_config != 0) {
        /* deinit currently used endpoints */
        init_deinit_endpoints(usb_config, false);
    }

retry:
    /* reset allocations */
    for(int i = 0; i < NUM_CONFIGS; i += 1) {
        config_states[i].num_interfaces = 0;
        memset(config_states[i].ep_alloc_states, 0, sizeof(config_states[i].ep_alloc_states));
        usb_drv_ep_reset_alloc_ctx(&config_states[i].ep_alloc_ctx);
    }

    for(int i = 0; i < USB_NUM_DRIVERS; i++) {
        struct usb_class_driver* driver = drivers[i];
        struct config_state* cstate = &config_states[driver->config - 1];

        if(!driver->enabled || driver->error) {
            continue;
        }

        /* assign endpoints */
        for(int reqnum = 0; reqnum < driver->ep_allocs_size; reqnum += 1) {
            /* find matching ep */
            struct usb_class_driver_ep_allocation* req = &driver->ep_allocs[reqnum];
            req->ep = 0;
            for(int epnum = 1; epnum < USB_NUM_ENDPOINTS; epnum += 1) {
                /* free check */
                struct ep_alloc_state* alloc = &cstate->ep_alloc_states[epnum];
                if(alloc->owner[req->dir] != NULL) {
                    continue;
                }

                /* driver specific check */
                const int ep = epnum | (req->dir == DIR_OUT ? USB_DIR_OUT : USB_DIR_IN);
                if(!usb_drv_ep_allocate(&cstate->ep_alloc_ctx, ep, req->type, req->mps)) {
                    continue;
                }

                /* all checks passed, assign it */
                req->ep = ep;
                alloc->owner[req->dir] = driver;
                alloc->type[req->dir] = req->type;
                break;
            }
            usb_log(USB_LOG_EP_ALLOC, i, req->ep ? req->ep : (req->dir == DIR_IN ? USB_DIR_IN : 0),
                    req->type, req->optional);
            if(req->ep == 0 && !req->optional) {
                /* no matching ep found, retry allocation without the lowest
                 * ranked driver, which may be this one */
                int out = driver_to_leave_out(driver->config, i);
                logf("usb_core: no endpoint allocated for driver %d, leaving out %d", i, out);
                usb_log(USB_LOG_DRV_DROPPED, out, 0, 0, 0);
                drivers[out]->enabled = false;
                goto retry;
            }
        }

        /* assign interfaces */
        driver->first_interface = cstate->num_interfaces;
        cstate->num_interfaces = driver->set_first_interface(cstate->num_interfaces);
        driver->last_interface = cstate->num_interfaces;
        usb_log(USB_LOG_INTERFACES, i, driver->first_interface,
                driver->last_interface, 0);
    }
}

static void control_request_handler_drivers(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    int i, interface = req->wIndex & 0xff;
    bool handled = false;

    for(i = 0; i < USB_NUM_DRIVERS; i++) {
        struct usb_class_driver* driver = drivers[i];
        if(!is_active(driver) || !has_if(driver, interface) || driver->control_request == NULL) {
            continue;
        }

        /* Check for SET_INTERFACE and GET_INTERFACE */
        if((req->bRequestType & USB_RECIP_MASK) == USB_RECIP_INTERFACE &&
                (req->bRequestType & USB_TYPE_MASK) == USB_TYPE_STANDARD) {
            if(req->bRequest == USB_REQ_SET_INTERFACE) {
                logf("usb_core: SET INTERFACE 0x%x 0x%x", req->wValue, req->wIndex);
                if(driver->set_interface && driver->set_interface(req->wIndex, req->wValue) >= 0) {
                    usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
                    handled = true;
                }
                break;
            } else if(req->bRequest == USB_REQ_GET_INTERFACE) {
                int alt = -1;
                logf("usb_core: GET INTERFACE 0x%x", req->wIndex);

                if(driver->get_interface)
                    alt = driver->get_interface(req->wIndex);

                if(alt >= 0 && alt < 255) {
                    reqdata[0] = alt;
                    usb_core_control_response(USB_CONTROL_ACK, reqdata, 1);
                    handled = true;
                }
                break;
            }
        }

        handled = driver->control_request(req, reqdata, reqdata_size);
        break; /* no other driver can handle it because it's interface specific */
    }
    if(!handled) {
        /* nope. flag error */
        logf("bad req 0x%x:0x%x:0x%x:0x%x:0x%x", req->bRequestType,req->bRequest,
            req->wValue, req->wIndex, req->wLength);
        usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
    }
}

static void request_handler_device_get_descriptor(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    int size;
    const void* ptr = NULL;
    int length = req->wLength;
    int type = req->wValue >> 8;
    int index = req->wValue & 0xff;

    switch(type) {
        case USB_DT_DEVICE:
            device_descriptor.idProduct = USB_PRODUCT_ID;
#ifdef USB_ENABLE_IAP
            /* Identify As, only with Accessory Protocol on; the sound
             * card's own ID below still wins */
            if(drivers[USB_DRIVER_IAP]->enabled && usb_identity()->product_id)
                device_descriptor.idProduct = usb_identity()->product_id;
#endif
#if defined(USB_ENABLE_AUDIO) && defined(USB_PRODUCT_ID_AUDIO)
            if(drivers[USB_DRIVER_AUDIO]->enabled)
                device_descriptor.idProduct = USB_PRODUCT_ID_AUDIO;
#endif
            device_descriptor.bNumConfigurations = offered_configs();
            ptr = &device_descriptor;
            size = sizeof(struct usb_device_descriptor);
            break;

        case USB_DT_OTHER_SPEED_CONFIG:
        case USB_DT_CONFIG: {
            if(index >= offered_configs()) {
                logf("invalid config dt index %u", index);
                break;
            }
            int i, max_packet_size;

            if(type == USB_DT_CONFIG) {
                max_packet_size = (usb_drv_port_speed() ? 512 : 64);
                config_descriptor.bDescriptorType = USB_DT_CONFIG;
            }
            else {
                max_packet_size = (usb_drv_port_speed() ? 64 : 512);
                config_descriptor.bDescriptorType = USB_DT_OTHER_SPEED_CONFIG;
            }
#ifdef HAVE_USB_CHARGING_ENABLE
            int requested = usb_charging_mode == USB_CHARGING_DISABLE ?
                            100 : 500;
            config_descriptor.bMaxPower = requested / 2;
            /* An OTHER_SPEED query must not change the current granted
             * for the configuration at the actual bus speed. */
            if (type == USB_DT_CONFIG)
                usb_charging_current_requested = requested;
#endif
            size = sizeof(struct usb_config_descriptor);

            for(i = 0; i < USB_NUM_DRIVERS; i++) {
                if(drivers[i]->enabled && !drivers[i]->error && drivers[i]->config == index + 1 && drivers[i]->get_config_descriptor) {
                    size += drivers[i]->get_config_descriptor(reqdata + size, max_packet_size);
                }
            }

            config_descriptor.bNumInterfaces = config_states[index].num_interfaces;
            config_descriptor.bConfigurationValue = index + 1;
            config_descriptor.wTotalLength = (uint16_t)size;
#ifdef USB_ENABLE_IAP
            config_descriptor.iConfiguration =
                usb_iap2_offered() &&
                drivers[USB_DRIVER_IAP]->config == index + 1 ?
                USB_STRING_INDEX_IAP_CONFIG : 0;
#endif
            memcpy(reqdata, &config_descriptor, sizeof(struct usb_config_descriptor));

            ptr = reqdata;
        } break;
        case USB_DT_STRING:
            logf("STRING %d", index);
            if((unsigned)index < USB_STRING_INDEX_MAX) {
                size = usb_strings[index]->bLength;
                ptr = usb_strings[index];
            }
#ifdef USB_ENABLE_IAP
            else if(index == USB_STRING_INDEX_IAP_CONFIG) {
                size = usb_string_iap_config.bLength;
                ptr = &usb_string_iap_config;
            }
#endif
            else if(index == 0xee) {
                /* We don't have a real OS descriptor, and we don't handle
                 * STALL correctly on some devices, so we return any valid
                 * string (we arbitrarily pick the manufacturer name)
                 */
                size = usb_string_iManufacturer.bLength;
                ptr = &usb_string_iManufacturer;
            }
            else {
                logf("bad string id %d", index);
                ptr = NULL;
            }
            break;

        case USB_DT_DEVICE_QUALIFIER:
            qualifier_descriptor.bNumConfigurations = offered_configs();
            ptr = &qualifier_descriptor;
            size = sizeof(struct usb_qualifier_descriptor);
            break;

        case USB_DT_BOS:
            ptr = bos_descriptor;
            size = sizeof(bos_descriptor);
            break;

        default:
            logf("ctrl desc.");
            control_request_handler_drivers(req, reqdata, reqdata_size);
            return;
    }

    if(ptr) {
        logf("data %d (%d)", size, length);
        length = MIN(size, length);

        if (ptr != reqdata)
            memcpy(reqdata, ptr, length);

        usb_core_control_response(USB_CONTROL_ACK, reqdata, length);
    } else {
        usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
    }
}

static void usb_core_init_interfaces(void)
{
    if(usb_state == DEFAULT) {
        set_serial_descriptor();
        usb_core_set_serial_function_id();
        allocate_interfaces_and_endpoints();
    }
}

static void usb_core_set_address(uint8_t address)
{
#ifndef BOOTLOADER
    /* The controller drivers answer SET_ADDRESS themselves, so the request
     * never reaches the core's setup log; this is where it is seen. */
    usb_record_waypoint(USB_WP_SET_ADDR, address, 0);
#endif
    logf("usb_core: SET_ADR %d", address);
    usb_log(USB_LOG_SET_ADDR, address, usb_state, 0, 0);
    /* A host may address the device before making any other request;
      * the driver answers SET_ADDRESS itself, so nothing has been
      * allocated yet. */
    usb_core_init_interfaces();
    usb_address = address;
    usb_state = ADDRESS;
}

#if !defined(HAVE_PRIORITY_SCHEDULING)
#define thread_set_priority(...)
#define thread_get_priority(...)
#endif /* HAVE_PRIORITY_SCHEDULING */

static int usb_core_do_set_config(uint8_t new_config)
{
#ifndef BOOTLOADER
    usb_record_waypoint(USB_WP_SET_CONFIG, new_config, 0);
#endif
    logf("usb_core: SET_CONFIG %d to %d", usb_config, new_config);
    usb_log(USB_LOG_SET_CONFIG, new_config, usb_drv_port_speed(), 0, 0);

    if(new_config > offered_configs()) {
        logf("usb_core: invalid config number");
        return -1;
    }

#if defined(IPOD_6G) && defined(HAVE_USB_PODLINK)
    button_set_virtual_hold(false);
#endif

    /* deactivate old config */
    if(usb_config != 0) {
        for(int i = 0; i < USB_NUM_DRIVERS; i++) {
            if(is_active(drivers[i]) && drivers[i]->disconnect != NULL) {
                drivers[i]->disconnect();
            }
        }
        init_deinit_endpoints(usb_config, false);

        /* clear any pending transfer completions,
         * because they are depend on contents of ep_data */
        usb_clear_pending_transfer_completion_events();
        /* reset endpoint states */
        memset(ep_data, 0, sizeof(ep_data));
    }

    usb_config = new_config;
    usb_state = usb_config == 0 ? ADDRESS : CONFIGURED;
#ifdef HAVE_USB_CHARGING_ENABLE
    usb_charging_current_granted = usb_config ?
                                  usb_charging_current_requested : 100;
#endif

    bool require_exclusive = false;
    bool require_cpu_boost = false;
#ifndef BOOTLOADER
    int dbg_active = 0, dbg_error = 0;
#endif

    /* activate new config */
    if(usb_config != 0) {
        init_deinit_endpoints(usb_config, true);
        for(int i = 0; i < USB_NUM_DRIVERS; i++) {
            if(!is_active(drivers[i])) {
                continue;
            }
#ifndef BOOTLOADER
            dbg_active |= 1 << i;
#endif
            if(drivers[i]->init_connection != NULL && drivers[i]->init_connection() < 0) {
                drivers[i]->error = true;
#ifndef BOOTLOADER
                dbg_error |= 1 << i;
#endif
                continue;
            }
            require_exclusive |= drivers[i]->needs_exclusive_storage;
            require_cpu_boost |= drivers[i]->needs_cpu_boost;
        }
    }

#ifndef BOOTLOADER
    usb_record_waypoint(USB_WP_DRIVERS, dbg_active, dbg_error);
    usb_log(USB_LOG_DRIVERS, dbg_active, dbg_error, 0, 0);
    usb_record_waypoint(USB_WP_EXCLUSIVE, require_exclusive, 0);
#endif

#ifdef HAVE_USB_CONFIRM
    usb_confirm_configured(usb_config != 0,
#ifdef USB_ENABLE_IAP
        usb_config == usb_cdrv_iap.config ||
        usb_iap2_car_seen(),
        usb_iap2_offered()
#else
        false, false
#endif
        );
#endif

#ifdef USB_ENABLE_IAP
    if(require_exclusive && usb_iap2_offered()) {
        /* Held while the host may yet prove a car; a car, never */
        if(!usb_iap_answer_iap2() && !storage_held)
            storage_hold(true);
    } else
#endif
    if(require_exclusive) {
        /* Also preserve a pending handover across repeated SET_CONFIG.
         * Restarting it discards acknowledgements and races the USB UI. */
        usb_request_exclusive_storage();
    } else {
#ifdef USB_ENABLE_IAP
        storage_hold(false);
#endif
        if(!bus_reset_pending)
            usb_release_exclusive_storage();
    }
    /* A bus reset is not a physical disconnect. Keep the storage handover
     * (and its acknowledgement epoch) until the host selects a new config
     * or the cable is removed; remounting here races re-enumeration.
     * If the host never sends SET_CONFIGURATION again, local storage stays
     * unavailable until unplug. We expect reconfiguration promptly after a
     * reset, but deliberately do not remount on a timer. */
#ifdef USB_ENABLE_IAP
    if(usb_config != 0 && usb_config != usb_cdrv_iap.config)
        usb_iap_end_reset_hold(true);
#endif
    if(require_cpu_boost) {
        trigger_cpu_boost();
        thread_set_priority(thread_self(), PRIORITY_REALTIME);
    } else {
        thread_set_priority(thread_self(), PRIORITY_SYSTEM);
        cancel_cpu_boost();
    }


    #ifdef HAVE_USB_CHARGING_ENABLE
    usb_charging_maxcurrent_change(usb_charging_maxcurrent());
    #endif

    return 0;
}

#if defined(USB_ENABLE_STORAGE) && !defined(BOOTLOADER)
/* USB thread, once the host has ejected the disk: the boost and priority
 * usb_core_do_set_config() chose, now without mass storage */
void usb_core_storage_ejected(void)
{
    for(int i = 0; i < USB_NUM_DRIVERS; i++) {
        if(i != USB_DRIVER_MASS_STORAGE && is_active(drivers[i]) &&
           drivers[i]->needs_cpu_boost)
            return;
    }
    thread_set_priority(thread_self(), PRIORITY_SYSTEM);
    cancel_cpu_boost();
}
#endif

static void usb_core_do_clear_feature(int recip, int recip_nr, int feature)
{
    logf("usb_core: CLEAR FEATURE (%d,%d,%d)", recip, recip_nr, feature);
    if(recip == USB_RECIP_ENDPOINT)
    {
        if(feature == USB_ENDPOINT_HALT)
            usb_drv_stall(EP_NUM(recip_nr), false, EP_DIR(recip_nr));
    }
}

static void request_handler_device(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    switch(req->bRequest) {
        case USB_REQ_GET_CONFIGURATION:
            logf("usb_core: GET_CONFIG");
            reqdata[0] = usb_config;
            usb_core_control_response(USB_CONTROL_ACK, reqdata, 1);
            break;
        case USB_REQ_SET_CONFIGURATION:
#ifdef HAVE_USB_HANDOFF_TRACE
            usb_handoff_bus_config(req->wValue);
#endif
            usb_drv_cancel_all_transfers();
            if(usb_core_do_set_config(req->wValue) == 0) {
                usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
            } else {
                usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
            }
            break;
        case USB_REQ_GET_DESCRIPTOR:
            logf("usb_core: GET_DESC %d", req->wValue >> 8);
            request_handler_device_get_descriptor(req, reqdata, reqdata_size);
            break;
        case USB_REQ_SET_FEATURE:
            if(req->wValue==USB_DEVICE_TEST_MODE) {
                int mode = req->wIndex >> 8;
                usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
                usb_drv_set_test_mode(mode);
            } else {
                usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
            }
            break;
        case USB_REQ_GET_STATUS:
            reqdata[0] = 0;
            reqdata[1] = 0;
            usb_core_control_response(USB_CONTROL_ACK, reqdata, 2);
            break;
        #ifdef USB_ENABLE_IAP
        case USB_REQ_APPLE_SET_AVAIL_CURRENT:
            usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
            break;
        case USB_REQ_APPLE_0x53:
            /* An iPhone answers four zero bytes; an iPod refuses it. */
            if(usb_iap2_offered() &&
               (req->bRequestType & USB_DIR_IN) && req->wLength <= 4) {
                usb_iap2_host_is_car();
#ifdef HAVE_USB_CONFIRM
                usb_confirm_configured(true, true, false);
#endif
                usb_car_found();
                memset(reqdata, 0, req->wLength);
                usb_core_control_response(USB_CONTROL_ACK, reqdata,
                                          req->wLength);
            } else {
                usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
            }
            break;
        #endif
        default:
            logf("bad req:desc %d:%d", req->bRequest, req->wValue);
            usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
            break;
    }
}

static void request_handler_interface_standard(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    switch (req->bRequest)
    {
        case USB_REQ_SET_INTERFACE:
            logf("usb_core: SET_INTERFACE");
        case USB_REQ_GET_INTERFACE:
            control_request_handler_drivers(req, reqdata, reqdata_size);
            break;
        case USB_REQ_GET_STATUS:
            reqdata[0] = 0;
            reqdata[1] = 0;
            usb_core_control_response(USB_CONTROL_ACK, reqdata, 2);
            break;
        case USB_REQ_CLEAR_FEATURE:
        case USB_REQ_SET_FEATURE:
            /* TODO: These used to be ignored (erroneously).
             * Should they be passed to the drivers instead? */
            usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
            break;
        default:
            control_request_handler_drivers(req, reqdata, reqdata_size);
            break;
    }
}

static void request_handler_interface(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    switch(req->bRequestType & USB_TYPE_MASK) {
        case USB_TYPE_STANDARD:
            request_handler_interface_standard(req, reqdata, reqdata_size);
            break;
        case USB_TYPE_CLASS:
            control_request_handler_drivers(req, reqdata, reqdata_size);
            break;
        case USB_TYPE_VENDOR:
        default:
            logf("bad req:desc %d", req->bRequest);
            usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
            break;
    }
}

static void request_handler_endpoint_drivers(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    int num = EP_NUM(req->wIndex);
    int dir = EP_DIR(req->wIndex);

    if(num >= USB_NUM_ENDPOINTS)
        goto error;

    struct usb_class_driver* driver = ep_data[num][dir].driver;

    if(!driver || !driver->control_request)
        goto error;

    if(!driver->control_request(req, reqdata, reqdata_size))
        goto error;

    return;

error:
        /* nope. flag error */
        logf("bad req 0x%x:0x%x:0x%x:0x%x:0x%x", req->bRequestType,req->bRequest,
             req->wValue, req->wIndex, req->wLength);
        usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
}

static void request_handler_endpoint_standard(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    switch (req->bRequest) {
        case USB_REQ_CLEAR_FEATURE:
            usb_core_do_clear_feature(USB_RECIP_ENDPOINT,
                                      req->wIndex,
                                      req->wValue);
            usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
            break;
        case USB_REQ_SET_FEATURE:
            logf("usb_core: SET FEATURE (%d)", req->wValue);
            if(req->wValue == USB_ENDPOINT_HALT)
               usb_drv_stall(EP_NUM(req->wIndex), true, EP_DIR(req->wIndex));

            usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
            break;
        case USB_REQ_GET_STATUS:
            reqdata[0] = 0;
            reqdata[1] = 0;
            logf("usb_core: GET_STATUS");
            if(req->wIndex > 0)
                reqdata[0] = usb_drv_stalled(EP_NUM(req->wIndex),
                                             EP_DIR(req->wIndex));

            usb_core_control_response(USB_CONTROL_ACK, reqdata, 2);
            break;
        default:
            request_handler_endpoint_drivers(req, reqdata, reqdata_size);
            break;
    }
}

static void request_handler_endpoint(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    switch(req->bRequestType & USB_TYPE_MASK) {
        case USB_TYPE_STANDARD:
            request_handler_endpoint_standard(req, reqdata, reqdata_size);
            break;
        case USB_TYPE_CLASS:
            request_handler_endpoint_drivers(req, reqdata, reqdata_size);
            break;
        case USB_TYPE_VENDOR:
        default:
            logf("bad req:desc %d", req->bRequest);
            usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
            break;
    }
}

/* Handling USB requests starts here */
static void usb_core_control_request_handler(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
#ifdef HAVE_USB_PODLINK
#if defined(IPOD_6G)
    if (req->bRequest == SM1_TEST_USB_REQUEST && (req->wIndex == SM1_TEST_USB_INDEX ||
         req->wIndex == SM1_TEST_DEBUG_INDEX))
    {
        if (usb_state == CONFIGURED && usb_podlink_active() && !usb_exclusive_storage())
        {
            if (req->wIndex == SM1_TEST_DEBUG_INDEX && req->bRequestType == 0xc0 &&
                req->wLength == SM1_TEST_DEBUG_NAME_SIZE &&
                reqdata_size >= SM1_TEST_DEBUG_NAME_SIZE)
            {
                const char *name = sm1_test_debug_name(req->wValue);
                memset(reqdata, 0, SM1_TEST_DEBUG_NAME_SIZE);
                if (name)
                    memcpy(reqdata, name, MIN(strlen(name), SM1_TEST_DEBUG_NAME_SIZE - 1));
                usb_core_control_response(USB_CONTROL_ACK, reqdata, SM1_TEST_DEBUG_NAME_SIZE);
                return;
            }
            if (req->wIndex == SM1_TEST_USB_INDEX &&
                req->bRequestType == 0xc0 && req->wValue == 0 &&
                req->wLength == 16 && reqdata_size >= 16)
            {
                uint32_t status[] = {current_tick, sm1_test_submitted,
                                     sm1_test_completed, sm1_test_dispatch_tick};
                memcpy(reqdata, status, sizeof(status));
                usb_core_control_response(USB_CONTROL_ACK, reqdata, sizeof(status));
                return;
            }
            if (req->wIndex == SM1_TEST_USB_INDEX && req->bRequestType == 0xc0 &&
                req->wValue == SM1_TEST_AUDIO_STATUS_VALUE &&
                req->wLength == sizeof(uint32_t) && reqdata_size >= sizeof(uint32_t))
            {
                uint32_t flags = sm1_test_audio_status();
                memcpy(reqdata, &flags, sizeof(flags));
                usb_core_control_response(USB_CONTROL_ACK, reqdata, sizeof(flags));
                return;
            }
            if (req->wIndex == SM1_TEST_USB_INDEX &&
                req->bRequestType == 0xc0 &&
                req->wValue == SM1_TEST_RECORD_STATUS_VALUE &&
                req->wLength == SM1_TEST_RECORD_STATUS_SIZE &&
                reqdata_size >= SM1_TEST_RECORD_STATUS_SIZE)
            {
                sm1_test_record_status(reqdata);
                usb_core_control_response(USB_CONTROL_ACK, reqdata,
                                          SM1_TEST_RECORD_STATUS_SIZE);
                return;
            }
            if (req->wIndex == SM1_TEST_USB_INDEX &&
                req->bRequestType == 0xc0 &&
                req->wValue == SM1_TEST_RECORD_ERROR_VALUE &&
                req->wLength == SM1_TEST_RECORD_ERROR_SIZE &&
                reqdata_size >= SM1_TEST_RECORD_ERROR_SIZE)
            {
                sm1_test_record_error(reqdata);
                usb_core_control_response(USB_CONTROL_ACK, reqdata,
                                          SM1_TEST_RECORD_ERROR_SIZE);
                return;
            }
            unsigned command = 0;
            if (req->wIndex == SM1_TEST_USB_INDEX &&
                req->wValue >= SM1_TEST_REBOOT &&
                req->wValue <= SM1_TEST_RECORD_STOP)
                command = req->wValue;
            else if (req->wIndex == SM1_TEST_DEBUG_INDEX &&
                     sm1_test_debug_name(req->wValue))
                command = SM1_TEST_DEBUG_BASE + req->wValue;

            bool command_request = req->bRequestType == 0x40 &&
                                   req->wLength == 0;
            if (command_request && command == SM1_TEST_RECORD_STOP)
            {
                enum usb_control_response response =
                    sm1_test_record_request_stop() ? USB_CONTROL_ACK
                                                   : USB_CONTROL_STALL;
                usb_core_control_response(response, NULL, 0);
                return;
            }
            if (command_request && command &&
                sm1_test_submitted == sm1_test_completed &&
                !sm1_test_record_active() &&
                (command != SM1_TEST_OPEN_BENCH ||
                 podlink_state() == PODLINK_CLOSED))
            {
                ++sm1_test_submitted;
                if (button_queue_try_post(SYS_SM1_TEST_CONTROL, command))
                {
                    usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
                    return;
                }
                --sm1_test_submitted;
            }
        }
        usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
        return;
    }
#endif
    if (req->bRequest == 0x5c)
    {
        if (usb_state == CONFIGURED && req->bRequestType == 0xc0 &&
            req->wValue == 0 && req->wIndex == 0 && req->wLength == 8)
        {
            usb_disk_status(reqdata);
            usb_core_control_response(USB_CONTROL_ACK, reqdata, 8);
        }
        else if (usb_state == CONFIGURED && req->bRequestType == 0x40 &&
                 req->wLength == 0 &&
                 usb_disk_flush_ack((uint32_t)req->wValue | (uint32_t)req->wIndex << 16))
            usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
        else
            usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
        return;
    }
#endif
#ifdef USB_REMOTE_KEY_ENABLED
    if (req->bRequest == USB_REMOTE_KEY_REQUEST)
    {
        bool accepted = usb_state == CONFIGURED &&
#ifdef HAVE_USB_PLUGIN_HID
                        !usb_plugin_hid_latched() &&
#endif
                        button_usb_remote_request(req);
        usb_core_control_response(accepted ? USB_CONTROL_ACK :
                                  USB_CONTROL_STALL, NULL, 0);
        return;
    }
#endif
#ifdef HAVE_USB_CHARGING_ENABLE
    timeout_cancel(&usb_no_host_timeout);
    if(usb_no_host) {
        usb_no_host = false;
        usb_charging_maxcurrent_change(usb_charging_maxcurrent());
    }
#endif
    usb_core_init_interfaces();

    switch(req->bRequestType & USB_RECIP_MASK) {
        case USB_RECIP_DEVICE:
            request_handler_device(req, reqdata, reqdata_size);
            break;
        case USB_RECIP_INTERFACE:
            request_handler_interface(req, reqdata, reqdata_size);
            break;
        case USB_RECIP_ENDPOINT:
            request_handler_endpoint(req, reqdata, reqdata_size);
            break;
        default:
            logf("unsupported recipient");
            usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
            break;
    }
}

bool usb_core_bus_resetting(void)
{
    return bus_reset_pending;
}

static void do_bus_reset(void) {
#ifdef HAVE_PODLINK_PLUGIN_TEST
    podlink_plugin_test_clear_keys();
#endif
    usb_address = 0;
    usb_state = DEFAULT;
    bus_reset_pending = false;
    set_ep0_state(EP0_READY);
    have_pending_request = false;
#ifdef HAVE_USB_HANDOFF_TRACE
    usb_handoff_bus_reset_done();
#endif
#ifdef HAVE_USB_CHARGING_ENABLE
    usb_suspended = false;
    usb_no_host = false;
    /* Keep the descriptor for this attachment: after a reset the host
     * may reuse its cached configuration without reading it again. The
     * active grant is dropped by deconfiguration, not by this cache. */
#endif
}

/* called by usb_drv_int() */
void usb_core_bus_reset(void)
{
#ifndef BOOTLOADER
    /* Counted here, not at the notify below: that one is only posted once a
     * configuration is set, so before then resets are handled inline and never
     * reach usb_core_handle_notify() at all. */
    usb_record_waypoint(USB_WP_BUS_RESET, 0, 0);
#endif
    usb_log(USB_LOG_BUS_RESET, usb_drv_port_speed(), 0, 0, 0);
    logf("usb_core: bus reset");
    if(bus_reset_pending) {
        return;
    }
    bus_reset_pending = true;
#ifdef HAVE_USB_CHARGING_ENABLE
    /* Drop the old grant before deferred class-driver teardown. */
    usb_charger_update();
#endif
    if(usb_config == 0) {
        do_bus_reset();
    } else {
        /* need to disconnect class drivers, defer it to usb thread */
        usb_signal_notify(USB_NOTIFY_BUS_RESET, 0);
    }
}

static void signal_xfer_complete(int ep, struct usb_ctrlrequest* req, int status, int length) {
    struct usb_transfer_completion_event_data* completion_event =
        &ep_data[EP_NUM(ep)][EP_DIR(ep)].completion_event;

    completion_event->req = req;
    completion_event->ep = ep;
    completion_event->status = status;
    completion_event->length = length;
    usb_signal_transfer_completion(completion_event);
}

static void process_setup_request(struct usb_ctrlrequest* req) {
    control_cancelled = false;
    set_ep0_state(req->bRequestType & USB_DIR_IN ? EP0_HANDLING_TX_CONTROL : EP0_HANDLING_RX_CONTROL);

    if(ep0_state == EP0_HANDLING_TX_CONTROL || req->wLength == 0) {
        signal_xfer_complete(EP_CONTROL | USB_DIR_IN, req, 0, 0);
        return;
    }

    /* start control out data phase without usb thread interaction */
    size_t capacity = 256;
#if defined(IPOD_6G) && defined(HAVE_USB_PODLINK)
    if (req->bRequest == SM1_TEST_USB_REQUEST && req->wIndex == SHELL_SETTINGS_INDEX)
        capacity = sizeof(usb_control_data);
    if (req->bRequest == SM1_TEST_USB_REQUEST && req->wIndex == SHELL_PLAYBACK_INDEX)
        capacity = SHELL_PLAYBACK_OUT_SIZE;
#endif
    if(req->wLength > capacity) {
        logf("usb_core: control write too large %u > %u", req->wLength, capacity);
        usb_log(USB_LOG_RESPONSE, USB_LOG_RESP_TOO_LONG, req->bRequest,
                req->wLength, 0);
        usb_drv_stall(EP_CONTROL, true, false);
        set_ep0_state(EP0_READY);
        return;
    }
    set_ep0_state(EP0_EXPECT_RX_DATA_COMP);
    usb_drv_recv_nonblocking(EP_CONTROL, usb_control_data, req->wLength);
    return;
}

static bool check_for_new_setup(void) {
    int oldlevel = disable_irq_save();
    if(!have_pending_request) {
        restore_irq(oldlevel);
        return false;
    }
    have_pending_request = false;
    handling_request = pending_request;
    process_setup_request(&handling_request);
    restore_irq(oldlevel);
    return true;
}

/* called by usb_drv_transfer_completed() */
void usb_core_transfer_complete(int ep, int dir, int status, int length) {
#ifdef USB_BATCH_NON_NATIVE
    /* batch api */
    if(batch_ep != 0 && (ep | dir) == batch_ep) {
        if(status != 0)
            batch_failed++;
        batch_xfer_complete(status);
        return;
    }
#endif

    /* Fast notification */
    struct usb_class_driver* driver = ep_data[ep][EP_DIR(dir)].driver;
    if(driver && driver->fast_transfer_complete && driver->fast_transfer_complete(ep, dir, status, length)) {
        return; /* do not dispatch to the queue if handled */
    }

    /* Non-control packet handling */
    if(ep != EP_CONTROL) {
        signal_xfer_complete(ep | dir, NULL, status, length);
        return;
    }

    /* Control packet handling */
    switch(dir | ep0_state) {
    /* EXPECT_TX_DATA_STATUS_COMP -(status comp)-> EXPECT_TX_DATA_COMP -(data comp)-> READY
     *                            -(data comp)-> EXPECT_TX_STATUS_COMP -(status comp)-> READY */
    case USB_DIR_OUT | EP0_EXPECT_TX_DATA_STATUS_COMP:
        logf("usb_core: control-in done success=%d", status == 0 && length == 0);
        set_ep0_state(EP0_EXPECT_TX_DATA_COMP);
        break;
    case USB_DIR_IN | EP0_EXPECT_TX_DATA_STATUS_COMP:
        set_ep0_state(EP0_EXPECT_TX_STATUS_COMP);
        break;
    case USB_DIR_OUT | EP0_EXPECT_TX_STATUS_COMP:
        logf("usb_core: control-in done success=%d", status == 0 && length == 0);
        set_ep0_state(EP0_READY);
        break;
    case USB_DIR_IN | EP0_EXPECT_TX_DATA_COMP:
        set_ep0_state(EP0_READY);
        break;
    /* EXPECT_RX_DATA_COMP -(data comp)-> HANDLING_RX_CONTROL [-(send status)-> EXPECT_RX_STATUS_COMP] -(status comp)-> READY
     *                                                        ^ done in control_response() */
    case USB_DIR_OUT | EP0_EXPECT_RX_DATA_COMP:
        set_ep0_state(EP0_HANDLING_RX_CONTROL);
        signal_xfer_complete(EP_CONTROL | USB_DIR_OUT, &handling_request, status, length);
        break;
    case USB_DIR_IN | EP0_EXPECT_RX_STATUS_COMP:
        logf("usb_core: control-out done success=%d", status == 0 && length == 0);
        set_ep0_state(EP0_READY);
        break;
    default:
        panicf("unhandled endpoint xfer completion ep0_state=%d dir=%d", ep0_state, dir);
        break;
    }

    if(ep0_state == EP0_READY) {
        check_for_new_setup();
    }
}

void usb_core_handle_notify(long id, intptr_t data)
{
    switch(id)
    {
        case USB_NOTIFY_SET_ADDR:
            usb_core_set_address(data);
            break;
        case USB_NOTIFY_SET_CONFIG:
#ifdef USB_ENABLE_IAP
            if(data == STORAGE_HELD) {
                /* still on a configuration that needs the disk */
                if(storage_held) {
                    storage_held = false;
                    if(!usb_iap_answer_iap2())
                        usb_request_exclusive_storage();
                }
                break;
            }
#endif
            usb_core_do_set_config(data);
            break;
        case USB_NOTIFY_BUS_RESET:
            /* counted in usb_core_bus_reset(), which posted this */
            usb_core_do_set_config(0);
            do_bus_reset();
#ifdef HAVE_USB_CHARGING_ENABLE
            usb_charging_maxcurrent_change(usb_charging_maxcurrent());
#endif
            break;
        case USB_NOTIFY_CLASS_DRIVER: {
            /* HACK: index is uint8 but promoted to int to avoid a compiler
               warning when USB_NUM_DRIVERS is 0, mainly in bootloaders.
               This hack can be removed once usb_core is no longer built
               for BOOTLOADER && !HAVE_BOOTLOADER_USB_MODE */
            int index = data >> 24;
            if(index < 0 || index >= USB_NUM_DRIVERS) {
                logf("usb_core: invalid notification destination index=%u", index);
                return;
            }
            if(is_active(drivers[index]) && drivers[index]->notify_event != NULL) {
                drivers[index]->notify_event(data & 0x00ffffff);
            }
        } break;
        default:
            break;
    }
}

void usb_core_control_cancelled(void)
{
    /* A newer SETUP supersedes even a request deferred behind a handler. */
    have_pending_request = false;
    /* A queued/running handler still owns handling_request and the shared
     * buffer. Suppress its response; a later SETUP may replace it on return. */
    if(ep0_state == EP0_HANDLING_TX_CONTROL || ep0_state == EP0_HANDLING_RX_CONTROL)
        control_cancelled = true;
    else
        set_ep0_state(EP0_READY);
}

void usb_core_setup_received(struct usb_ctrlrequest* req) {
#ifndef BOOTLOADER
    /* Every control request but SET_ADDRESS, which the controller driver
     * takes first, lands here, so this answers "did the host talk to us at
     * all" independently of what we did next. */
    usb_record_waypoint(USB_WP_SETUP, req->bRequest, 0);
#endif
    usb_log(USB_LOG_SETUP, req->bRequestType, req->bRequest,
            req->wValue | (uint32_t)req->wIndex << 16,
            req->wLength | (uint32_t)(bus_reset_pending ? USB_LOG_SETUP_DROPPED :
                            ep0_state != EP0_READY ? USB_LOG_SETUP_QUEUED : 0) << 16);
    if(bus_reset_pending) {
        logf("usb_core: bus resetting tick=%lu", current_tick);
        return;
    }
    /* Drivers cancel abandoned EP0 transfers before delivering replacement
     * SETUP. A handler may still own the request buffer; defer until it returns. */
    if(ep0_state != EP0_READY) {
        logf("usb_core: control pending tick=%lu", current_tick);
        pending_request = *req;
        have_pending_request = true;
        return;
    }
    have_pending_request = false;
    handling_request = *req;
    process_setup_request(&handling_request);
}

void usb_core_control_response(enum usb_control_response response, const void* data, size_t size) {
    logf("usb_core: response ack=%d size=%u ep0_state=%d tick=%lu", response, size, ep0_state, current_tick);
    /* d: which product a device descriptor named. Identify As and the sound
     * card change it, and a host may judge the player by it. */
    usb_log(USB_LOG_RESPONSE, response == USB_CONTROL_STALL ? USB_LOG_RESP_STALL : USB_LOG_RESP_ACK,
            handling_request.bRequest, size,
            (response != USB_CONTROL_STALL
             && (handling_request.bRequestType & USB_TYPE_MASK) == USB_TYPE_STANDARD
             && handling_request.bRequest == USB_REQ_GET_DESCRIPTOR
             && (handling_request.wValue >> 8) == USB_DT_DEVICE)
                ? device_descriptor.idProduct : 0);

    int oldlevel = disable_irq_save();
    if(bus_reset_pending) {
        restore_irq(oldlevel);
        return;
    }
    if((ep0_state == EP0_HANDLING_TX_CONTROL || ep0_state == EP0_HANDLING_RX_CONTROL) && check_for_new_setup()) {
        restore_irq(oldlevel);
        return;
    }

    if(control_cancelled) {
        control_cancelled = false;
        set_ep0_state(EP0_READY);
        restore_irq(oldlevel);
        return;
    }

    if(response == USB_CONTROL_STALL) {
        set_ep0_state(EP0_READY);
        usb_drv_stall(EP_CONTROL, true, true);
        restore_irq(oldlevel);
        return;
    }

    switch(ep0_state) {
    case EP0_HANDLING_TX_CONTROL:
        if(size == 0) {
            /* non-data control-in */
            set_ep0_state(EP0_EXPECT_TX_STATUS_COMP);
            usb_drv_recv_nonblocking(EP_CONTROL, NULL, 0);
        } else {
            /* control-in data phase */
            set_ep0_state(EP0_EXPECT_TX_DATA_STATUS_COMP);
            /* prepare for a status packet before sending data.
             * note that it is driver and host-dependent that which completion
             * of the following two commands is notified first. */
            usb_drv_recv_nonblocking(EP_CONTROL, NULL, 0);
            /* send data packets */
            usb_drv_send_nonblocking(EP_CONTROL, (void*)data, size);
        }
        break;
    case EP0_HANDLING_RX_CONTROL:
        if(size == 0) {
            /* non-data control-out */
            set_ep0_state(EP0_EXPECT_RX_STATUS_COMP);
            /* send status packet*/
            usb_drv_send_nonblocking(EP_CONTROL, NULL, 0);
        } else {
            /* control-out data phase */
            /* should not happen, we've received it internally */
            logf("usb_core: receiving control data by class drivers is not allowed");
        }
        break;
    default:
        /* A handler that outlasted the host's patience answers a request
         * already abandoned, or answered by a handler run twice */
        usb_log(USB_LOG_RESPONSE, USB_LOG_RESP_LATE, handling_request.bRequest,
                ep0_state, 0);
        break;
    }
    restore_irq(oldlevel);
}

void usb_core_notify_set_address(uint8_t addr)
{
    logf("notify set addr received %ld", current_tick);
    usb_signal_notify(USB_NOTIFY_SET_ADDR, addr);
}

void usb_core_notify_set_config(uint8_t config)
{
    logf("notify set config received %ld", current_tick);
    usb_signal_notify(USB_NOTIFY_SET_CONFIG, config);
}

#ifdef HAVE_USB_CHARGING_ENABLE
/* IRQ-safe: target charging callbacks run in the USB thread. */
void usb_core_bus_suspend(bool suspended)
{
    usb_suspended = suspended;
    usb_charger_update();
}

void usb_charging_enable(int state)
{
    usb_charging_mode = state;
#ifdef IPOD_6G
    usb_charging_guard_reset();
#endif
    usb_charging_maxcurrent_change(usb_charging_maxcurrent());
}

int usb_charging_get_mode(void)
{
    return usb_charging_mode;
}

int usb_charging_current_grant(void)
{
    if (usb_detect() == USB_EXTRACTED || !initialized || usb_suspended ||
        bus_reset_pending || usb_state != CONFIGURED)
        return 0;
    return usb_charging_current_granted;
}

int usb_charging_maxcurrent(void)
{
    if (usb_detect() == USB_EXTRACTED || usb_suspended)
        return 0;
    if (usb_charging_mode == USB_CHARGING_DISABLE)
        return 100;
#ifndef BOOTLOADER
    /* The player never powers the port, so 5V on it in host mode is a
     * charger's */
    if (usb_host_probe_active())
        return 500;
#endif
    if (!initialized || bus_reset_pending)
        return 100;
    if (usb_state == CONFIGURED)
        return usb_charging_current_granted;
    if (usb_charging_mode == USB_CHARGING_FORCE && usb_no_host)
        return 500;
    return 100;
}
#endif
