/***************************************************************************
 *          __________               __   ___.
 *    _____/ ____/ __ \ ____   ____ |  | _\_ |__   _______  ___
 *   /  __/ /   / /_/ //  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   \___  /    \____/ \____/\___  >__|_ \| \_\ (_____/\___/
 *       \/                      \/     \/|___ \/
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 ****************************************************************************/

#include "config.h"
#include "system.h"
#include "sleep-6g.h"

#define SLEEP_WAKE_IRQS ((1u << IRQ_EXT0) | (1u << IRQ_EXT3) | \
                         (1u << IRQ_USB_FUNC))
#define MIU_IRAM_REMAP (1u << 11)
#define MIU_SELF_REFRESH (1u << 20)
#define MIU_SLEEP_TIMING_MASK (0xfu << 24)
#define MIU_SLEEP_TIMING (0xau << 24)
#define ALV_SLEEP_CLK (ALVCON_CKSEL_BIT | ALVCON_CKDIVEN_BIT | \
                       (ALVCON_CKDIV_MSK << ALVCON_CKDIV_POS))
#define ALV_RESUME_REQUEST 0x1002u
#define ALV_RESUME_ACK (1u << 12)
#define ALV_POLL_LIMIT 8192
#define SCTLR_MMU_CACHE_BITS 0x1005u
#define SLEEP_STACK_BYTES 256
#define SLEEP_STRING_(value) #value
#define SLEEP_STRING(value) SLEEP_STRING_(value)

static uint32_t suspend_wake_at IBSS_ATTR;

static uint8_t suspend_stack[SLEEP_STACK_BYTES]
    IBSS_ATTR USED_ATTR __attribute__((aligned(8)));

static inline __attribute__((always_inline)) void
set_cp15_control(uint32_t control)
{
    /* ARM926EJ-S flushes the prefetch buffer when the MMU changes state.
     * CP15 c7,c5,4 is not defined on this core. */
    asm volatile("mcr p15, 0, %0, c1, c0, 0"
                 : : "r"(control) : "memory");
}

static inline __attribute__((always_inline)) bool
wait_for_alv(uint32_t mask)
{
    for (unsigned int i = 0; i < ALV_POLL_LIMIT; ++i)
        if (ALVCON & mask)
            return true;
    return false;
}

/* Stock mode 0 keeps both RAM rails on. The MIU remaps IRAM to its
 * identity-mapped low address, including this code and stack. Disable
 * the MMU so no TLB refill can touch the SDRAM page tables during sleep. */
static bool ICODE_ATTR USED_ATTR suspend_iram(void)
{
    const uint32_t miu = MIUCON;
    const uint32_t miu_mapping = MIU_REG(0x14);
    const uint32_t clk0 = CLKCON0;
    const uint32_t clk1 = CLKCON1;
    const uint32_t clk2 = CLKCON2;
    const uint32_t clk3 = CLKCON3;
    const uint32_t clk4 = CLKCON4;
    const uint32_t clk5 = CLKCON5;
    const uint32_t pll = PLLMODE;
    const uint32_t pll2 = PLLMOD2;
    const uint32_t ahb = PWRCON_AHB;
    const uint32_t apb = PWRCON_APB;
    const uint32_t alv = ALVCON;
    uint32_t control;
    asm volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(control));
    commit_discard_idcache();
    set_cp15_control(control & ~SCTLR_MMU_CACHE_BITS);

    MIUCON = (miu & ~MIU_SLEEP_TIMING_MASK) | MIU_SLEEP_TIMING |
             MIU_SELF_REFRESH;
    MIU_REG(0x14) = 1;

    ALVCON &= ~0x600u;
    PWRCON_AHB = 0xffffffe3u;
    PWRCON_APB = 0xffffeff7u;
    CLKCON5 = 0x8000;
    CLKCON4 = 0x80008000u;
    CLKCON3 = 0x80008000u;
    CLKCON2 = 0x80008000u;
    CLKCON0 = 0x80008000u;
    PLLMODE = PLLMODE_OSCSEL_BIT;
    ALVCON |= ALV_SLEEP_CLK;
    ALVCON |= ALVCON_OSCSEL_BIT;

    const bool slept = wait_for_alv(ALVCON_OSCSEL_BIT);
    bool resumed = true;
    if (slept)
    {
        asm volatile("mcr p15, 0, %0, c7, c10, 4\n"
                     "mcr p15, 0, %0, c7, c0, 4"
                     : : "r"(0) : "memory");
        ALVCON |= ALV_RESUME_REQUEST;
        resumed = wait_for_alv(ALV_RESUME_ACK);
    }

    ALVCON &= ~ALVCON_OSCSEL_BIT;
    ALVCON &= ~ALV_SLEEP_CLK;
    PLLMODE = pll;
    PLLMOD2 = pll2;
    PWRCON_AHB = ahb;
    PWRCON_APB = apb;
    CLKCON0 = clk0;
    CLKCON1 = clk1;
    CLKCON2 = clk2;
    CLKCON3 = clk3;
    CLKCON4 = clk4;
    CLKCON5 = clk5;
    ALVCON = alv;
    /* Timer E is gated in WFI. Sample at its first usable point in SRAM. */
    if (slept)
        suspend_wake_at = USEC_TIMER;

    /* Losing the wake handshake leaves SDRAM access untrusted. */
    if (!resumed)
        goto reset;

    MIUCON &= ~MIU_SELF_REFRESH;
    MIU_REG(0x14) = miu_mapping;
    MIUCON = miu;
    if (MIUCON & MIU_SELF_REFRESH)
        goto reset;

    set_cp15_control(control);
    return slept;

reset:
    WDTCON = 0x100000;
    while (1)
        asm volatile("" : : : "memory");
}

static bool ICODE_ATTR __attribute__((naked, noinline))
suspend_on_iram_stack(void)
{
    asm volatile("push {r4, lr}\n"
                 "mov r4, sp\n"
                 "ldr sp, =suspend_stack + " SLEEP_STRING(SLEEP_STACK_BYTES) "\n"
                 "bl suspend_iram\n"
                 "mov sp, r4\n"
                 "pop {r4, pc}\n"
                 ".ltorg");
}

/* Caller masks IRQ/FIQ and arms EIC wake sources before entering. */
enum ipod6g_soc_sleep_result s5l8702_suspend(uint32_t *wake_at)
{
    if ((MIUCON & (MIU_IRAM_REMAP | MIU_SELF_REFRESH)) != MIU_IRAM_REMAP)
    {
        *wake_at = USEC_TIMER;
        return IPOD6G_SOC_UNSUPPORTED_MIU;
    }

    const uint32_t vic0 = VIC0INTENABLE;
    const uint32_t vic1 = VIC1INTENABLE;
    VIC0INTENCLEAR = ~SLEEP_WAKE_IRQS;
    VIC1INTENCLEAR = ~0u;
    VIC0INTENABLE = SLEEP_WAKE_IRQS;

    enum ipod6g_soc_sleep_result result = IPOD6G_SOC_PENDING_IRQ;
    if (!(VIC0RAWINTR & SLEEP_WAKE_IRQS))
        result = suspend_on_iram_stack() ? IPOD6G_SOC_RESUMED :
                                          IPOD6G_SOC_ENTRY_TIMEOUT;

    VIC0INTENCLEAR = SLEEP_WAKE_IRQS & ~vic0;
    VIC0INTENABLE = vic0;
    VIC1INTENABLE = vic1;
    *wake_at = result == IPOD6G_SOC_RESUMED ? suspend_wake_at : USEC_TIMER;
    return result;
}
