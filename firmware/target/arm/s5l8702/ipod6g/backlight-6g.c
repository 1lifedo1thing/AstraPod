/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2009 by Dave Chapman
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
#include <stdbool.h>

#include "config.h"
#include "kernel.h"
#include "backlight.h"
#include "lcd.h"
#include "backlight-target.h"
#include "pmu-target.h"

#ifdef HAVE_LCD_SLEEP
bool lcd_active(void);
void lcd_awake(void);
void lcd_update(void);
#endif

#define BACKLIGHT_DIMSTEP 0x14

#ifndef BOOTLOADER
/* Margin past the PCF5063x step count for prescaler phase and decay. */
#define BACKLIGHT_FADE_MARGIN_TICKS 6
#define BACKLIGHT_MAX_FADE_TICKS \
    (((MAX_BRIGHTNESS_SETTING * 16 * BACKLIGHT_DIMSTEP * HZ) + 32767) / 32768 \
     + BACKLIGHT_FADE_MARGIN_TICKS)

static bool panel_suspended;
static int hw_brightness = DEFAULT_BRIGHTNESS_SETTING;
static bool hw_enabled;
static bool hw_fading;
static long fade_done_tick;

static long backlight_fade_ticks(int level)
{
    if (level <= 0)
        return 0;
    if (level > MAX_BRIGHTNESS_SETTING)
        level = MAX_BRIGHTNESS_SETTING;
    return ((long)level * 16 * BACKLIGHT_DIMSTEP * HZ + 32767) / 32768
           + BACKLIGHT_FADE_MARGIN_TICKS;
}
#endif

void backlight_hw_brightness(int brightness)
{
#ifndef BOOTLOADER
    hw_brightness = brightness;
#endif
    pmu_write(0x28, brightness);
}

void backlight_hw_on(void)
{
#ifndef BOOTLOADER
    if (panel_suspended)
        return;
#endif
#ifdef HAVE_LCD_SLEEP
    if (!lcd_active())
    {
        lcd_awake();
    }
#endif
#ifndef BOOTLOADER
    if (panel_suspended)
        return;
    hw_enabled = true;
    hw_fading = false;
#endif
    pmu_write(0x29, 1);
}

void backlight_hw_off(void)
{
#ifndef BOOTLOADER
    bool was_enabled = hw_enabled;
    lcd_wait_idle();
    hw_enabled = false;
#endif
    pmu_write(0x29, 0);
#ifndef BOOTLOADER
    if (was_enabled)
    {
        long ticks = backlight_fade_ticks(hw_brightness);
        hw_fading = ticks > 0;
        fade_done_tick = current_tick + ticks;
    }
#endif
}

bool backlight_hw_init(void)
{
    /* LEDCTL: overvoltage protection enabled, OCP limit is 500mA */
    pmu_write(0x2a, 0x05);

    pmu_write(0x2b, BACKLIGHT_DIMSTEP);  /* T_dimstep = 16 * value / 32768 */
    backlight_hw_brightness(DEFAULT_BRIGHTNESS_SETTING);

    backlight_hw_on();

    return true;
}

/* Kill the backlight, instantly. */
void backlight_hw_kill(void)
{
#ifndef BOOTLOADER
    hw_enabled = false;
    hw_fading = false;
#endif
    pmu_write(0x2b, 0);  /* T_dimstep = 0 */
    pmu_write(0x29, 0);
}

#ifndef BOOTLOADER
bool backlight_hw_panel_suspended(void)
{
    return panel_suspended;
}

/* Start or join the hardware dimmer ramp-down while the LCD stays active.
 * Returns the remaining ticks until the boost converter is dark. */
long backlight_hw_fade_off_start(void)
{
    panel_suspended = true;
    if (hw_enabled)
    {
        pmu_write(0x2b, BACKLIGHT_DIMSTEP);
        backlight_hw_off();
    }
    if (!hw_fading)
        return 0;

    long remaining = fade_done_tick - current_tick;
    if (remaining <= 0)
    {
        hw_fading = false;
        return 0;
    }
    if (remaining > BACKLIGHT_MAX_FADE_TICKS)
        remaining = BACKLIGHT_MAX_FADE_TICKS;
    return remaining;
}

void backlight_hw_suspend_panel(void)
{
    panel_suspended = true;
    backlight_hw_kill();
}

void backlight_hw_resume_panel(void)
{
    pmu_write(0x2b, BACKLIGHT_DIMSTEP);
    panel_suspended = false;
}
#endif
