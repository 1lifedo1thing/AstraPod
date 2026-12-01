/* iPod Classic in-place suspend. GPL version 2 or later. */
#ifndef SLEEP_6G_H
#define SLEEP_6G_H

#include <stdbool.h>
#include <stdint.h>

/* Enable automatic entry only after the RTC and physical wake tests pass. */
#ifndef IPOD6G_SLEEP_DIAGNOSTIC_ONLY
#define IPOD6G_SLEEP_DIAGNOSTIC_ONLY 1
#endif

enum ipod6g_sleep_reason
{
    IPOD6G_SLEEP_TEST,
    IPOD6G_SLEEP_PLAY,
    IPOD6G_SLEEP_MENU,
    IPOD6G_SLEEP_IDLE,
};

enum ipod6g_soc_sleep_result
{
    IPOD6G_SOC_NOT_ATTEMPTED,
    IPOD6G_SOC_RESUMED,
    IPOD6G_SOC_PENDING_IRQ,
    IPOD6G_SOC_ENTRY_TIMEOUT,
    IPOD6G_SOC_UNSUPPORTED_MIU,
};

enum ipod6g_soc_sleep_result s5l8702_suspend(void);
void ipod6g_sleep_request(enum ipod6g_sleep_reason reason);
bool ipod6g_sleep_eligible(void);
bool ipod6g_sleep_battery_critical(void);
unsigned long ipod6g_sleep_activity(void);
bool ipod6g_sleep_enter(enum ipod6g_sleep_reason reason);

bool ipod6g_ata_suspend(void);
void ipod6g_ata_resume(void);
void ipod6g_wheel_suspend(void);
void ipod6g_wheel_resume(bool consume_key);
void ipod6g_pmu_capture_sleep_irq(bool pending);
extern volatile unsigned int ipod6g_rtc_alarm_events;
extern volatile uint32_t ipod6g_pmu_wake_status;

#endif
