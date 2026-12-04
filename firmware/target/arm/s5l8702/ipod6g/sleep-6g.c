/* iPod Classic light sleep. GPL version 2 or later. */

#include <string.h>

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "hang_catch.h"
#include "audio.h"
#include "backlight.h"
#include "backlight-target.h"
#include "button.h"
#include "file.h"
#include "dir.h"
#include "lcd.h"
#include "lcd-s5l8702.h"
#include "pcm.h"
#include "pcm-internal.h"
#include "pcm_mixer.h"
#include "pmu-target.h"
#include "powermgmt.h"
#include "power.h"
#include "rtc.h"
#include "storage.h"
#include "timefuncs.h"
#include "usb.h"
#ifdef HAVE_MIKEY_REMOTE
#include "mikey-target.h"
#endif
#include "sleep-6g.h"

#define WHEEL_GPIO 0x04
#define WHEEL_WAKE (1u << EIC_INDEX(WHEEL_GPIO))
#define WHEEL_EIC EIC_GROUP(WHEEL_GPIO)
#define PMU_WAKE (1u << EIC_INDEX(GPIO_EINT_PMU))
#define PMU_EIC EIC_GROUP(GPIO_EINT_PMU)

#define PMU_WAKE_INT1_OTHER (PCF5063X_INT1_USBINS | PCF5063X_INT1_ADPINS | \
                             PCF5063X_INT1_ALARM)
#define PMU_WAKE_INT2_ONKEY (PCF5063X_INT2_ONKEYR | PCF5063X_INT2_ONKEYF)
#define PMU_WAKE_INT2_OTHER (PCF5063X_INT2_EXTON1R | PCF5063X_INT2_EXTON1F | \
                             PCF5063X_INT2_EXTON2R | PCF5063X_INT2_EXTON2F | \
                             PCF5063X_INT2_EXTON3R | PCF5063X_INT2_EXTON3F)
#define PMU_WAKE_INT4_OTHER (PCF5063X_INT4_LOWBAT | PCF5063X_INT4_LOWSYS)
#define PMU_WAKE_INT6_OTHER PCF50635_INT6_GPIO2

#define REMOTE_WAKE_DEBOUNCE_TICKS (HZ / 4) /* 250 ms, matching stock 2.0.5 */

#define LOG_DIR ROCKBOX_DIR "/logs"
#define TEST_ALARM_SECONDS 60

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

static time_t sleep_rtc_read(void)
{
    struct tm now;
    if (rtc_read_datetime(&now) < 0 || !valid_time(&now) ||
        now.tm_year > 137)
        return -1;

    time_t stamp = clock_civil_seconds(&now);
    struct tm checked;
    gmtime_r(&stamp, &checked);
    return checked.tm_mday == now.tm_mday ? stamp : -1;
}

static bool pmu_arm_alarm(time_t utc)
{
    struct tm when;
    gmtime_r(&utc, &when);
    unsigned char alarm[7] = {
        DEC2BCD(when.tm_sec), DEC2BCD(when.tm_min),
        DEC2BCD(when.tm_hour), 0x07,
        DEC2BCD(when.tm_mday), DEC2BCD(when.tm_mon + 1),
        DEC2BCD(when.tm_year - 100),
    };

    unsigned char checked[sizeof(alarm)];
    return !pmu_write_multiple(PCF5063X_REG_RTCSCA, sizeof(alarm), alarm) &&
           !pmu_read_multiple(PCF5063X_REG_RTCSCA, sizeof(checked), checked) &&
           memcmp(alarm, checked, sizeof(alarm)) == 0;
}

static bool pmu_prepare(struct sleep_pmu *state, bool test)
{
    unsigned char masks[4];

    if (pmu_read_multiple(PCF5063X_REG_INT1M, sizeof(state->masks),
                          state->masks))
        return false;
    memcpy(masks, state->masks, sizeof(masks));
    masks[0] &= ~(PCF5063X_INT1_USBINS | PCF5063X_INT1_ADPINS);
    masks[1] &= ~(PCF5063X_INT2_ONKEYR | PCF5063X_INT2_ONKEYF |
                  PCF5063X_INT2_EXTON1R | PCF5063X_INT2_EXTON1F);
    masks[3] &= ~(PCF5063X_INT4_LOWBAT | PCF5063X_INT4_LOWSYS);

    if (test)
    {
        /* An existing unmasked user alarm owns these registers. */
        if (!(masks[0] & PCF5063X_INT1_ALARM) ||
            pmu_read_multiple(PCF5063X_REG_RTCSCA, sizeof(state->alarm),
                              state->alarm))
            return false;
        state->restore_alarm = true;

        time_t utc = sleep_rtc_read();
        if (utc < 0 || !pmu_arm_alarm(utc + 2))
            return false;
        masks[0] &= ~PCF5063X_INT1_ALARM;
    }

    state->restore_masks = true;
    unsigned int prior = ipod6g_rtc_alarm_events;
    if (pmu_write_multiple(PCF5063X_REG_INT1M, sizeof(masks), masks))
        return false;
    if (!test)
        return true;

    /* Prove the fallback reaches the stock PMU IRQ before stopping clocks. */
    long deadline = current_tick + 3 * HZ;
    while (ipod6g_rtc_alarm_events == prior &&
           TIME_BEFORE(current_tick, deadline))
        sleep(1);
    if (ipod6g_rtc_alarm_events == prior)
        return false;

    return true;
}

static void pmu_restore(struct sleep_pmu *state)
{
    if (state->restore_masks)
        pmu_write_multiple(PCF5063X_REG_INT1M, sizeof(state->masks),
                           state->masks);
    if (state->restore_alarm)
        pmu_write_multiple(PCF5063X_REG_RTCSCA, sizeof(state->alarm),
                           state->alarm);
}

static bool audio_quiet(void)
{
    return !pcm_is_playing()
#ifdef HAVE_RECORDING
           && !pcm_is_recording()
#endif
           ;
}

static bool mixer_any_channel_playing(void)
{
    for (int ch = 0; ch < PCM_MIXER_NUM_CHANNELS; ch++)
    {
        if (mixer_channel_status(ch) == CHANNEL_PLAYING)
            return true;
    }
    return false;
}

/* Return true once PCM DMA is stopped. When all mixer channels are inactive,
 * let silence frames flush for 100 ms before cutting the 3 s idle tail. */
bool ipod6g_sleep_quiesce_pcm(bool reset)
{
    static bool silence_armed;
    static long silence_until;

    if (reset)
        silence_armed = false;

#ifdef HAVE_RECORDING
    if (pcm_is_recording())
    {
        silence_armed = false;
        return false;
    }
#endif
    if (!pcm_is_playing())
    {
        silence_armed = false;
        return true;
    }
    if (mixer_any_channel_playing())
    {
        silence_armed = false;
        return false;
    }
    if (!silence_armed)
    {
        silence_armed = true;
        silence_until = current_tick + HZ / 10;
        return false;
    }
    if (TIME_BEFORE(current_tick, silence_until))
        return false;

    silence_armed = false;
    pcm_play_lock();
    if (!mixer_any_channel_playing() && pcm_is_playing()
#ifdef HAVE_RECORDING
        && !pcm_is_recording()
#endif
    )
        pcm_play_stop_int();
    pcm_play_unlock();
    return audio_quiet();
}

static int read_pmu_reg(int reg)
{
    unsigned char value;
    return pmu_read_multiple(reg, 1, &value) ? -1 : value;
}

static void capture_sleep_irqs(struct sleep_irq_trace *trace)
{
    trace->vic_raw = VIC0RAWINTR;
    for (int group = 0; group < EIC_N_GROUPS; group++)
    {
        trace->pending[group] = EIC_INTSTAT(group);
        trace->enabled[group] = EIC_INTEN(group);
    }
    trace->wheel_type = EIC_INTTYPE(WHEEL_EIC);
    trace->wheel_level = EIC_INTLEVEL(WHEEL_EIC);
    for (int port = 0; port < GPIO_N_GROUPS; port++)
        trace->gpio[port] = PDAT(port);
}

static void log_wake(enum ipod6g_sleep_reason reason,
                     enum ipod6g_soc_sleep_result result,
                     time_t before, time_t after, int before_mv,
                     int before_pct, uint32_t wake, uint32_t frame_us,
                     bool mikey_sleep, unsigned int remote_rejects,
                     const struct sleep_irq_trace *trace)
{
    int after_pct, after_mv;
    battery_read_info(&after_mv, &after_pct);

    mkdir(LOG_DIR);
    int fd = open(LOG_DIR "/light-sleep.log", O_WRONLY | O_CREAT | O_APPEND,
                  0666);
    if (fd < 0)
        return;

    uint32_t pmu = ipod6g_pmu_wake_status;
    unsigned int int1 = pmu & 0xff;
    unsigned int int2 = (pmu >> 8) & 0xff;
    unsigned int int6 = pmu >> 24;
#ifdef HAVE_MIKEY_REMOTE
    bool mikey_on = mikey_supported();
#else
    bool mikey_on = false;
#endif
    bool onkey = !!(int2 & PMU_WAKE_INT2_ONKEY);
    fdprintf(fd, "reason=%d slept=%d soc_result=%d rtc_before=%ld rtc_after=%ld "
             "battery_before_pct=%d battery_before_mv=%d "
             "battery_after_pct=%d battery_after_mv=%d "
             "ext0=%d pmu=%d usb_irq=%d "
             "pmu_int1=%02x pmu_int2=%02x pmu_int4=%02x pmu_int6=%02x "
             "resume_to_frame_us=%lu",
             reason, result == IPOD6G_SOC_RESUMED, result,
             (long)before, (long)after, before_pct, before_mv,
             after_pct, after_mv, !!(wake & (1u << IRQ_EXT0)),
             !!(wake & (1u << IRQ_EXT3)), !!(wake & (1u << IRQ_USB_FUNC)),
             (unsigned)(pmu & 0xff), (unsigned)((pmu >> 8) & 0xff),
             (unsigned)((pmu >> 16) & 0xff), (unsigned)(pmu >> 24),
             (unsigned long)frame_us);
    if (result == IPOD6G_SOC_RESUMED)
        fdprintf(fd, " wake_irq_to_frame_us=%lu wake_wheel=%d wake_hold=%d"
                 " wake_usb=%d wake_rtc=%d wake_remote=%d"
                 " mikey_sleep=%d remote_reject=%u",
                 (unsigned long)frame_us,
                 !!((wake & (1u << IRQ_EXT0)) ||
                    (int2 & (PCF5063X_INT2_EXTON1R | PCF5063X_INT2_EXTON1F)) ||
                    (!mikey_on && onkey)),
                 !!(int6 & PCF50635_INT6_GPIO2),
                 !!((wake & (1u << IRQ_USB_FUNC)) ||
                    (int1 & PCF5063X_INT1_USBINS) ||
                    (int2 & PCF5063X_INT2_EXTON2R)),
                 !!(int1 & PCF5063X_INT1_ALARM),
                 mikey_on && onkey,
                 mikey_sleep, remote_rejects);
    if (trace)
    {
        fdprintf(fd, " oocwake=%d oocstat=%d vic_before=%08lx"
                 " ext0_parked=%08lx ext0_armed=%08lx"
                 " ext0_type=%08lx ext0_level=%08lx",
                 trace->oocwake, trace->oocstat, (unsigned long)trace->vic_raw,
                 (unsigned long)trace->parked, (unsigned long)trace->armed,
                 (unsigned long)trace->wheel_type,
                 (unsigned long)trace->wheel_level);
        for (int group = 0; group < EIC_N_GROUPS; group++)
            fdprintf(fd, " eic%d=%08lx/%08lx", group,
                     (unsigned long)trace->pending[group],
                     (unsigned long)trace->enabled[group]);
        fdprintf(fd, " gpio=");
        for (int port = 0; port < GPIO_N_GROUPS; port++)
            fdprintf(fd, "%02x", (unsigned)trace->gpio[port]);
    }
    fdprintf(fd, "\n");
    close(fd);
}

static void (*sleep_prepare_callback)(void);

void ipod6g_sleep_set_prepare_callback(void (*callback)(void))
{
    sleep_prepare_callback = callback;
}

static bool sleep_wake_aborted(unsigned long activity, bool hold_initial)
{
    return !ipod6g_sleep_eligible() || !audio_quiet() ||
           ipod6g_sleep_activity() != activity ||
           button_hold() != hold_initial;
}

static bool sleep_wake_is_onkey_only(uint32_t wake, uint32_t pmu)
{
    unsigned int int1 = pmu & 0xff;
    unsigned int int2 = (pmu >> 8) & 0xff;
    unsigned int int4 = (pmu >> 16) & 0xff;
    unsigned int int6 = pmu >> 24;

    if (!(int2 & PMU_WAKE_INT2_ONKEY))
        return false;
    if ((wake & ((1u << IRQ_EXT0) | (1u << IRQ_USB_FUNC))) ||
        (int1 & PMU_WAKE_INT1_OTHER) ||
        (int2 & PMU_WAKE_INT2_OTHER) ||
        (int4 & PMU_WAKE_INT4_OTHER) ||
        (int6 & PMU_WAKE_INT6_OTHER))
        return false;
    return true;
}

/* Qualify a PMU ONKEY-only wake against headphone unplug (stock 2.0.5):
 * wait 250 ms and sample headphone detect (PDAT10 bit 6). An empty jack
 * rejects the wake to return to sleep; a plug completes the wake. */
static bool sleep_reject_onkey_wake(uint32_t wake, uint32_t pmu,
                                    unsigned long activity, bool hold_initial)
{
#ifdef HAVE_MIKEY_REMOTE
    if (!mikey_supported() || !sleep_wake_is_onkey_only(wake, pmu))
        return false;

    long deadline = current_tick + REMOTE_WAKE_DEBOUNCE_TICKS;
    while (TIME_BEFORE(current_tick, deadline))
    {
        if (sleep_wake_aborted(activity, hold_initial))
            return false;
        sleep(1);
    }
    if (sleep_wake_aborted(activity, hold_initial))
        return false;
    return !headphones_inserted();
#else
    (void)wake;
    (void)pmu;
    (void)activity;
    (void)hold_initial;
    return false;
#endif
}

bool ipod6g_sleep_enter(enum ipod6g_sleep_reason reason)
{
    const bool test = reason == IPOD6G_SLEEP_TEST;
    struct sleep_pmu pmu = {0};
    struct sleep_irq_trace trace;
    enum ipod6g_soc_sleep_result result = IPOD6G_SOC_NOT_ATTEMPTED;
    bool slept = false, panel_sleep = false, attempted = false;
    bool backlight_faded = false, wake_aborted = false;
    bool mikey_paused = false, mikey_sleep = false;
    bool lcd_was_active = lcd_active();
    bool backlight_was_on = is_backlight_on(true);
    bool hold_initial = button_hold();
    unsigned int remote_rejects = 0;
    uint32_t wake = 0, resume_at = 0;
    int before_mv, before_pct;
    time_t before = -1;
    long tick_before = 0;
    unsigned long activity = ipod6g_sleep_activity();

    if (!ipod6g_sleep_eligible() || !audio_quiet())
        goto finish;
    if (reason == IPOD6G_SLEEP_PLAY)
        ipod6g_wheel_ignore_play_touch(true);
    if (!pmu_prepare(&pmu, test))
        goto finish;
    if (sleep_wake_aborted(activity, hold_initial))
    {
        wake_aborted = true;
        goto finish;
    }

    /* Fade the backlight out with the panel still active so the display
     * darkens smoothly without flashing white, then sleep the panel. */
    long fade_ticks = backlight_hw_fade_off_start();
    backlight_faded = true;
    if (fade_ticks > 0)
    {
        long deadline = current_tick + fade_ticks;
        while (TIME_BEFORE(current_tick, deadline))
        {
            if (sleep_wake_aborted(activity, hold_initial))
            {
                wake_aborted = true;
                goto finish;
            }
            sleep(1);
        }
        if (sleep_wake_aborted(activity, hold_initial))
        {
            wake_aborted = true;
            goto finish;
        }
    }

    /* Use the regular panel and storage shutdown paths while IRQs can run. */
    backlight_hw_suspend_panel();
    backlight_off();
    lcd_sleep();
    panel_sleep = true;
    if (lcd_active())
        goto finish;

    /* Flush dirty app state before parking storage so a later reset or empty
     * battery does not lose settings or playback position. */
    if (sleep_prepare_callback && battery_level_safe())
    {
        sleep_prepare_callback();
        if (sleep_wake_aborted(activity, hold_initial))
        {
            wake_aborted = true;
            goto finish;
        }
    }

    battery_read_info(&before_mv, &before_pct);
    before = sleep_rtc_read();
    tick_before = current_tick;
    if (!ipod6g_ata_suspend())
        goto finish;

    if (test)
    {
        time_t now = sleep_rtc_read();
        if (now < 0 || !pmu_arm_alarm(now + TEST_ALARM_SECONDS))
            goto storage_ready;
    }

    if (test)
    {
        trace.oocwake = read_pmu_reg(PCF5063X_REG_OOCWAKE);
        trace.oocstat = read_pmu_reg(PCF5063X_REG_OOCSTAT);
    }

#ifdef HAVE_MIKEY_REMOTE
    if (mikey_supported() && !sleep_wake_aborted(activity, hold_initial))
    {
        mikey_sleep = mikey_sleep_prepare();
        mikey_paused = true;
    }
#endif

    while (1)
    {
        bool iter_attempted = false, iter_slept = false;
        int flags = disable_interrupt_save(IRQ_FIQ_STATUS);
        /* PMU's active-low handler is removed while its thread drains IRQs. */
        if (!sleep_wake_aborted(activity, hold_initial) && !lcd_active() &&
            (EIC_INTEN(PMU_EIC) & PMU_WAKE))
        {
            uint32_t wheel_enable = EIC_INTEN(WHEEL_EIC);
            EIC_INTEN(WHEEL_EIC) = 0;
            ipod6g_wheel_suspend();
            if (test)
                trace.parked = EIC_INTSTAT(WHEEL_EIC);

            /* Stock clears the edge latches after arming the wake sources.
             * Clear only the wheel bit, leaving unrelated pending sources. */
            EIC_INTEN(WHEEL_EIC) = WHEEL_WAKE;
            if (test)
                trace.armed = EIC_INTSTAT(WHEEL_EIC);
            EIC_INTSTAT(WHEEL_EIC) = WHEEL_WAKE;
            if (test)
                capture_sleep_irqs(&trace);
            attempted = iter_attempted = true;
            enum ipod6g_soc_sleep_result iter_result =
                s5l8702_suspend(&resume_at);
            iter_slept = iter_result == IPOD6G_SOC_RESUMED;
            if (iter_slept || !slept)
                result = iter_result;
            if (iter_slept)
                slept = true;
            wake = VIC0RAWINTR;
            ipod6g_pmu_capture_sleep_irq(wake & (1u << IRQ_EXT3));

            EIC_INTEN(WHEEL_EIC) = wheel_enable;
            EIC_INTSTAT(WHEEL_EIC) = WHEEL_WAKE;
            ipod6g_sleep_reset_buttons();
            ipod6g_wheel_resume(reason == IPOD6G_SLEEP_PLAY ||
                                (iter_slept && (wake & ((1u << IRQ_EXT0) |
                                                        (1u << IRQ_EXT3)))));
        }
        else if (sleep_wake_aborted(activity, hold_initial))
            wake_aborted = true;
        restore_interrupt(flags);

        if (iter_attempted && (wake & (1u << IRQ_EXT3)))
            ipod6g_pmu_wait_sleep_irq();
        if (!iter_slept)
            break;
        if (!sleep_reject_onkey_wake(wake, ipod6g_pmu_wake_status,
                                     activity, hold_initial))
            break;
        remote_rejects++;
    }

storage_ready:
    ipod6g_ata_resume();
finish:
    if (reason == IPOD6G_SLEEP_PLAY)
        ipod6g_wheel_ignore_play_touch(false);
    if (wake_aborted)
        ipod6g_sleep_note_activity();
    if (panel_sleep || backlight_faded)
    {
        if (panel_sleep && (slept || lcd_was_active) && !lcd_active())
            lcd_awake();
        backlight_hw_resume_panel();
        if ((slept || backlight_was_on || wake_aborted) &&
            backlight_get_current_timeout() >= 0)
        {
            backlight_hw_on();
            backlight_on();
        }
    }
    uint32_t frame_us = attempted ? USEC_TIMER - resume_at : 0;

    pmu_restore(&pmu);
#ifdef HAVE_MIKEY_REMOTE
    if (mikey_paused)
    {
        bool onkey_wake = slept &&
            (((ipod6g_pmu_wake_status >> 8) & PMU_WAKE_INT2_ONKEY) != 0);
        mikey_sleep_resume((slept && mikey_sleep) || onkey_wake);
    }
#else
    (void)mikey_paused;
#endif
    time_t after = attempted ? sleep_rtc_read() : -1;
    if (slept)
    {
        /* The PMU RTC keeps UTC while the SoC interval timer is gated.
         * Advance absolute kernel deadlines once, without replaying ticks. */
        if (before >= 0 && after > before &&
            (unsigned long)(after - before) < INT32_MAX / HZ)
        {
            int flags = disable_interrupt_save(IRQ_FIQ_STATUS);
            long awake_ticks = current_tick - tick_before;
            long elapsed_ticks = (after - before) * HZ;
            if (elapsed_ticks > awake_ticks)
                current_tick += elapsed_ticks - awake_ticks;
#ifdef HAVE_HANG_CATCH_FIQ
            hang_ui_ran = current_tick;
#endif
            restore_interrupt(flags);
        }
        if (ipod6g_pmu_wake_status &
            ((PCF5063X_INT4_LOWBAT | PCF5063X_INT4_LOWSYS) << 16))
        {
            if (ipod6g_sleep_battery_critical())
            {
                sys_poweroff();
                return true;
            }
        }
        storage_post_event(Q_STORAGE_PRE_WAKE, 1);
    }
    if (attempted)
        log_wake(reason, result, before, after, before_mv, before_pct, wake,
                 frame_us, mikey_sleep, remote_rejects, test ? &trace : NULL);
    else if (test && before >= 0)
        log_wake(reason, result, before, -1, before_mv, before_pct, 0, 0,
                 mikey_sleep, remote_rejects, NULL);

    return slept;
}
