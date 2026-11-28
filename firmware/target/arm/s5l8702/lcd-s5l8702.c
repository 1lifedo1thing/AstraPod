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
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "config.h"

#include "kernel.h"
#include "system.h"
#include "cpu.h"
#include "lcd.h"
#include "hw_h264.h"
#ifdef IPOD_6G
#include "pmu-target.h"
#ifndef BOOTLOADER
#include "lcd-te-s5l8702.h"
#include "lcd-experiment-s5l8702.h"
#include "lcd-hwscroll.h"
#define HAVE_LCD_TE_QUEUE
#endif
#endif
#include "backlight-target.h"

#include "s5l87xx.h"
#include "clocking-s5l8702.h"
#include "dma-s5l8702.h"
#include "lcd-s5l8702.h"
#include "lcd-target.h"
#include "podlink-plugin-test.h"
#include "crumbs.h"
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
#include "videoout.h"
#endif


// TODO TODO TODO: HAVE_LCD_ENABLE

/* Switch command/frame mode:
 *
 * XXX: WIP, TBC
 *
 * Configures MPU interface and pixel mode.
 *
 * Frame mode:
 *   6g:
 *       16-bit 8080-series parallel MPU interface
 *       pixel mode: RBG565/1-transfer
 *       APB[15:0] -> D[17:10,8:1]
 *   nano3g:
 *       9-bit 8080-series parallel PMU interface (TBC)
 *       pixel mode: RGB565/2-transfers (TBC)
 *       APB[15:0] -> D[8:1] + D[8:1] (TBC)
 *
 * Command mode:
 *   LCD HW that uses 8-bit command set (6g, nano3g):
 *       8-bit 8080-series parallel MPU interface
 *       APB[7:0] -> D[8:1]
 *   LCD HW that uses 16-bit command set (6g):
 *       18-bit 8080-series parallel MPU interface (TBC)
 *       APB[15:0] -> D[17:10,8:1]
 *
 * See ILI9320, ILI9326, ILI9340 DS.
 */
/* XXX: see ili9340, pg.27 for MCU interface selection,
 *      bit31 could be the one that selects interface D[7:0] or D[8:1] for 8-bit), Type-I uses D[7:0] and Type-II uses D[17:10] (ILI9340)
 *                                                                           9-bit               D[8:0]                D[17:9]
 *                                                                          16-bit               D[15:0]               D[17:10],D[8:1]
 *                                                                          18-bit               D[17:0]               D[17:0]
 *      bit24 could be the one that selects interface D[8:1] or D[17:10]
 *                                          MCU_interface Mode          Pins            Write                           Read
 * #define LCD_MODE_8      0x80000c20       8080 MCU 8-bit bus iface    D[8:1]          APB[7:0] -> D[8:1]              D[8:1] -> LCD_DBUFF[8:1]
 * #define LCD_MODE_9      0x81100db8                9-bit
 * #define LCD_MODE_16     0x80100db0               16-bit              D[17:10,8:1]    APB[15:0] -> D[17:10,8:1]
 * #define LCD_MODE_18     0x80000da8               18-bit              D[17:0]         APB[17:0] -> D[17:0] (TBC)
 *
 * #define LCD_MODE_8      0x80000c20          // LCD_MODE_P8T1        // paralled 8-bit, 1 transfer, TBC: DB[17:10] or DB[8:1] ???
 * #define LCD_MODE_9      0x81100db8          // LCD_MODE_P9T2        // TBC: DB[8:1] or DB[17:10] ???, 2-transfers or 1.5-transfers, RGB565 or RBG666 ???
 * #define LCD_MODE_16     0x80100db0          // LCD_MODE_P16T1       // TBC: DB[17:10,8:1]
 * #define LCD_MODE_18     0x80000da8          // LCD_MODE_P18T1       // TBC: DB[17:10,8:1]
 */

#define LCD_MODE_P8     0x80000c20          // LCD_MODE_P8T1        // paralled 8-bit, 1 transfer, TBC: DB[17:10] or DB[8:1] ???
#define LCD_MODE_P8b    0x80100c20          // TODO: see if it influences, so far we are using it in nano3g with 0x80000c20 and it seems to be working fine
                                            // It may be a "pixel format" setting for 8 bit, which would only affect DATA and not CMD ???
#define LCD_MODE_P9     0x81100db8          // LCD_MODE_P9T2        // TBC: DB[8:1] or DB[17:10] ???, 2-transfers or 1.5-transfers, RGB565 or RBG666 ???
#define LCD_MODE_P16    0x80100db0          // LCD_MODE_P16T1       // TBC: DB[17:10,8:1]
#define LCD_MODE_P18    0x80000da8          // LCD_MODE_P18T1       // TBC: DB[17:10,8:1]

#define LCD_MODE_S8     0x41000c20          // nano4g
#define LCD_MODE_S9     0x41100db8          // nano4g



#ifdef S5L_LCD_WITH_CMDSET16
/* LCD type 16-bit register defines */
#define R_HORIZ_GRAM_ADDR_SET     0x200
#define R_VERT_GRAM_ADDR_SET      0x201
#define R_WRITE_DATA_TO_GRAM      0x202
#define R_HORIZ_ADDR_START_POS    0x210
#define R_HORIZ_ADDR_END_POS      0x211
#define R_VERT_ADDR_START_POS     0x212
#define R_VERT_ADDR_END_POS       0x213
#endif

/* LCD type 8-bit register defines */
#define R_COLUMN_ADDR_SET         0x2a
#define R_ROW_ADDR_SET            0x2b
#define R_MEMORY_WRITE            0x2c


/** globals **/

int lcd_type; /* also needed in debug-s5l8702.c */
static struct mutex lcd_mutex;
static uint16_t lcd_dblbuf[LCD_HEIGHT][LCD_WIDTH] CACHEALIGN_ATTR;
static bool lcd_ispowered;
#ifdef HAVE_LCD_TE_QUEUE
static bool lcd_recording_idle;
#endif

/* TODO: there is no info about these specific drivers,
   some useful info on similar HW such as ILI9320, ILI9326, ILI9340 and */

static struct lcd_info_rec *lcd_info;
static void (*lcd_run_seq)(void*);

/* LCD_CONFIG values for command/frame modes */
static uint32_t lcd_cmd_mode IDATA_ATTR;
static uint32_t lcd_frame_mode IDATA_ATTR;


// TODO
/* Each target must define a list containing all supported LCD types */
// extern struct lcd_info_rec lcd_info_list[];
// static struct lcd_info_rec lcd_info_list[];


/* DMA configuration */

/* One single transfer at once, needed LLIs:
 *   screen_size / (DMAC_LLI_MAX_COUNT << swidth) =
 *   (320*240*2) / (4095*2) = 19
 */
#define LCD_DMA_TSKBUF_SZ   1   /* N tasks, MUST be pow2 */
#define LCD_DMA_LLIBUF_SZ   32  /* N LLIs, MUST be pow2 */

static struct dmac_tsk lcd_dma_tskbuf[LCD_DMA_TSKBUF_SZ];
static struct dmac_lli volatile \
            lcd_dma_llibuf[LCD_DMA_LLIBUF_SZ] CACHEALIGN_ATTR;

#ifdef HAVE_LCD_TE_QUEUE
static uint16_t lcd_second_stage[LCD_HEIGHT * LCD_WIDTH] CACHEALIGN_ATTR;
static struct semaphore lcd_progress;
static uint32_t lcd_dma_start_usec;
static volatile uint32_t lcd_dma_complete_usec;
static bool next_stage, lcd_async = true;
static struct {
    uint16_t *pixels;
    int x, y, width;
} pending_rect;

static void lcd_dma_done(void *data)
{
    uint32_t now = USEC_TIMER;
    lcd_dma_complete_usec = now;
    uint32_t elapsed = now - lcd_dma_start_usec;
    unsigned int size = (uintptr_t)data;
    if (size)
    {
        lcd_te_dma_done(size & 0xffff, size >> 16, elapsed);
        if (!is_thread_context())
            semaphore_release(&lcd_progress);
    }
}
#endif

static struct dmac_ch lcd_dma_ch =
{
    .dmac = &s5l8702_dmac0,
    .prio = DMAC_CH_PRIO(4),
#ifdef HAVE_LCD_TE_QUEUE
    .cb_fn = lcd_dma_done,
    .start_usec = &lcd_dma_start_usec,
#endif

    .tskbuf = lcd_dma_tskbuf,
    .tskbuf_mask = LCD_DMA_TSKBUF_SZ - 1,
    .queue_mode = QUEUE_NORMAL,

    .llibuf = lcd_dma_llibuf,
    .llibuf_mask = LCD_DMA_LLIBUF_SZ - 1,
    .llibuf_bus = DMAC_MASTER_AHB1,
};

static struct dmac_ch_cfg lcd_dma_ch_cfg =
{
    .srcperi = S5L8702_DMAC0_PERI_MEM,
    .dstperi = S5L8702_DMAC0_PERI_LCD_WR,
    .sbsize  = DMACCxCONTROL_BSIZE_1,
    .dbsize  = DMACCxCONTROL_BSIZE_1,
    .swidth  = DMACCxCONTROL_WIDTH_16,
    .dwidth  = DMACCxCONTROL_WIDTH_16,
    .sbus    = DMAC_MASTER_AHB1,
    .dbus    = DMAC_MASTER_AHB1,
    .sinc    = DMACCxCONTROL_INC_ENABLE,
    .dinc    = DMACCxCONTROL_INC_DISABLE,
    .prot    = DMAC_PROT_CACH | DMAC_PROT_BUFF | DMAC_PROT_PRIV,
    .lli_xfer_max_count = DMAC_LLI_MAX_COUNT,
};


/*** clocks ***/

#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
static bool lcd_clocks_requested = true;
#endif

// TODO: In mks5lboot --mkraw put a command to specify the address of the binary,
// for example --address 0x6000, it must be greater than 0x310 which would be the default address,
// pass this address (0x310..128Kb) in the dfu_options flag

// TODO: to lcd-target.c
static void lcd_target_enable_clocks(bool enable)
{
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
    lcd_clocks_requested = enable;

    /* The composite mixer shares this LCD AHB gate. Keep the controller
     * clocked while video output is scanning even if the backlight sleeps. */
    if (!enable && videoout_lcd_clock_required())
        return;
#endif

    clockgate_enable(CLOCKGATE_LCD, enable);
#ifdef IPOD_NANO4G
    clockgate_enable(CLOCKGATE_LCD_2, enable);
#endif
}

#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
void lcd_videoout_clock_acquire(void)
{
    clockgate_enable(CLOCKGATE_LCD, true);
}

void lcd_videoout_clock_release(void)
{
    if (!lcd_clocks_requested)
        clockgate_enable(CLOCKGATE_LCD, false);
}
#endif


/*** LCD controller - low level functions ***/

static void s5l_lcd_write_config(uint32_t config) ICODE_ATTR;
static void s5l_lcd_write_config(uint32_t config)
{
    while (!(LCD_STATUS & 0x2));
    udelay(1);
    LCD_CON = config;
}

static void s5l_lcd_write_cmd(uint16_t cmd) ICODE_ATTR;
static void s5l_lcd_write_cmd(uint16_t cmd)
{
    while (LCD_STATUS & 0x10);
    LCD_WCMD = cmd;
}

static void s5l_lcd_write_data(uint16_t data) ICODE_ATTR;
static void s5l_lcd_write_data(uint16_t data)
{
    while (LCD_STATUS & 0x10);
    LCD_WDATA = data;
}

static void s5l_lcd_send_cmd8(uint8_t cmd, int len, uint8_t *data) ICODE_ATTR;
static void s5l_lcd_send_cmd8(uint8_t cmd, int len, uint8_t *data)
{
    s5l_lcd_write_cmd(cmd);
    while (len--)
        s5l_lcd_write_data(*data++);
}

#ifdef S5L_LCD_WITH_READID
static void s5l_lcd_recv_cmd8(uint8_t cmd, int len, uint8_t *buf)
{
    s5l_lcd_write_cmd(cmd);
    while (len--) {
        while (!(LCD_STATUS & 0x2));
        LCD_RDATA = 0;
        while (!(LCD_STATUS & 1));
        *buf++ = LCD_DBUFF >> 1;
    }
}
#endif

#define s5l_lcd_set_command_mode()  s5l_lcd_write_config(lcd_cmd_mode)
#define s5l_lcd_set_frame_mode()    s5l_lcd_write_config(lcd_frame_mode)

static void s5l_lcd_run_seq8(void *seq8)
{
    uint8_t *seq = seq8;

    while (1) switch (*seq++)
    {
        case CMD:
        {
            uint8_t cmd = *seq++;
            int len = *seq++;
            s5l_lcd_send_cmd8(cmd, len, seq);
            seq += len;
            break;
        }
        case SLEEP:
            sleep(*seq++);
            break;
        case END:
        default:
            /* bye */
            return;
    }
}

#ifdef S5L_LCD_WITH_CMDSET16
static void s5l_lcd_write_reg(uint16_t cmd, uint16_t data) ICODE_ATTR;
static void s5l_lcd_write_reg(uint16_t cmd, uint16_t data)
{
    s5l_lcd_write_cmd(cmd);
    s5l_lcd_write_data(data);
}

static void s5l_lcd_run_seq16(void *seq16)
{
    uint16_t *seq = seq16;
    int action, param;
    uint16_t reg;

    while (1)
    {
        action = *seq & 0xff;
        param = *seq++ >> 8;

        switch (action)
        {
            case CMD:
                s5l_lcd_write_cmd(*seq++);
                break;
            case MREG:
                reg = *seq++;
                while (param--)
                    s5l_lcd_write_reg(reg++, *seq++);
                break;
            case SLEEP:
                sleep(param);
                break;
            case DELAY:
                udelay(param<<6);
                break;
            case END:
            default:
                /* bye */
                return;
        }
    }
}
#endif /* S5L_LCD_WITH_CMDSET16 */


/*** Update functions ***/

/* Update the display.
   This must be called after all other LCD functions that change the display. */
void lcd_update(void) ICODE_ATTR;
void lcd_update(void)
{
    lcd_update_rect(0, 0, LCD_WIDTH, LCD_HEIGHT);
}

static void displaylcd_setup(int x, int y, int width, int height) ICODE_ATTR;
static void displaylcd_setup(int x, int y, int width, int height)
{
    int xe = (x + width) - 1;           /* max horiz */
    int ye = (y + height) - 1;          /* max vert */

#ifdef HAVE_LCD_TE_QUEUE
    if (lcd_hwscroll_offset())
        lcd_hwscroll_reset();
#endif
    s5l_lcd_set_command_mode();

#ifdef S5L_LCD_WITH_CMDSET16
    if (lcd_info->cmdset == LCD_CMDSET_16BIT)
    {
        s5l_lcd_write_reg(R_HORIZ_ADDR_START_POS, x);
        s5l_lcd_write_reg(R_HORIZ_ADDR_END_POS,   xe);
        s5l_lcd_write_reg(R_VERT_ADDR_START_POS,  y);
        s5l_lcd_write_reg(R_VERT_ADDR_END_POS,    ye);

        s5l_lcd_write_reg(R_HORIZ_GRAM_ADDR_SET,  x);
        s5l_lcd_write_reg(R_VERT_GRAM_ADDR_SET,   y);

        s5l_lcd_write_cmd(R_WRITE_DATA_TO_GRAM);
    }
    else
#endif
    {
        uint8_t col[] = { x >> 8, x & 0xff, xe >> 8, xe & 0xff };
        uint8_t row[] = { y >> 8, y & 0xff, ye >> 8, ye & 0xff };
        s5l_lcd_send_cmd8(R_COLUMN_ADDR_SET, 4, col);
        s5l_lcd_send_cmd8(R_ROW_ADDR_SET, 4, row);

        s5l_lcd_write_cmd(R_MEMORY_WRITE);
    }
}

static void displaylcd_dma(int width, int height)
{
    s5l_lcd_set_frame_mode();
    commit_dcache();
    void *data = NULL;
#ifdef HAVE_LCD_TE_QUEUE
    if (lcd_te_supported())
    {
        lcd_te_untimed_start();
        data = (void *)(uintptr_t)((unsigned int)height << 16 | width);
    }
#endif
    dmac_ch_queue(&lcd_dma_ch, lcd_dblbuf[0],
                  (void *)S5L8702_DADDR_PERI_LCD_WR, width * height * 2, data);
}

#ifdef HAVE_LCD_TE_QUEUE
bool lcd_te_dma_busy(void)
{
    return dmac_ch_running(&lcd_dma_ch);
}

static bool lcd_bus_idle(void)
{
    return (LCD_STATUS & 0x12) == 0x02;
}

/* Type 1 uses DCS commands. Never spin indefinitely in the timer IRQ. */
static bool displaylcd_try_setup(int x, int y, int width, int rows,
                                 uint32_t until)
{
    if (!lcd_bus_idle())
        return false;

    int xe = x + width - 1;
    int ye = y + rows - 1;
    const uint8_t seq[] = {
        R_COLUMN_ADDR_SET, x >> 8, x, xe >> 8, xe,
        R_ROW_ADDR_SET, y >> 8, y, ye >> 8, ye,
        R_MEMORY_WRITE,
    };

    udelay(1);
    LCD_CON = lcd_cmd_mode;
    for (unsigned int i = 0; i < sizeof seq; i++)
    {
        while (LCD_STATUS & 0x10)
            if (!TIME_BEFORE(USEC_TIMER, until))
                return false;
        if (i % 5)
            LCD_WDATA = seq[i];
        else
            LCD_WCMD = seq[i];
    }
    while (!(LCD_STATUS & 0x2))
        if (!TIME_BEFORE(USEC_TIMER, until))
            return false;
    udelay(1);
    LCD_CON = lcd_frame_mode;
    return true;
}

int lcd_te_start_dma(int offset, int rows, bool timed,
                     uint32_t deadline, uint32_t *started)
{
    uint32_t until = USEC_TIMER + 100;
    if (timed && TIME_BEFORE(deadline, until))
        until = deadline;
    int y = pending_rect.y + offset;
    rows = lcd_hwscroll_run(y, rows);
    if (!displaylcd_try_setup(pending_rect.x, lcd_hwscroll_map(y),
                              pending_rect.width, rows, until))
        return 0;

    int width = pending_rect.width;
    uint16_t *src = pending_rect.pixels + offset * width;
    void *data = (void *)(uintptr_t)((unsigned int)rows << 16 | width);
    void *dst = (void *)S5L8702_DADDR_PERI_LCD_WR;
    unsigned int bytes = width * rows * sizeof(uint16_t);
    if (timed)
    {
        if (!dmac_ch_queue_until(&lcd_dma_ch, src, dst,
                                 bytes, data, deadline))
            return 0;
    }
    else
        dmac_ch_queue(&lcd_dma_ch, src, dst, bytes, data);
    *started = lcd_dma_start_usec;
    semaphore_release(&lcd_progress);
    return rows;
}

bool lcd_hwscroll_start_dma(const uint16_t *pixels, int x, int y,
                            int width, int rows)
{
    uint32_t until = USEC_TIMER + 100;
    while (!lcd_bus_idle())
        if (!TIME_BEFORE(USEC_TIMER, until))
            return false;
    if (!displaylcd_try_setup(x, y, width, rows, until))
        return false;

    void *data = (void *)(uintptr_t)((unsigned int)rows << 16 | width);
    dmac_ch_queue(&lcd_dma_ch, (void *)pixels,
                  (void *)S5L8702_DADDR_PERI_LCD_WR,
                  width * rows * sizeof(uint16_t), data);
    semaphore_release(&lcd_progress);
    return true;
}

static uint16_t *displaylcd_stage(void)
{
    /* One waiter owns the producer mutex. The IRQ releases the slot when
     * it claims its buffer; the other buffer cannot be in use by DMA. */
    while (lcd_te_pending())
        semaphore_wait(&lcd_progress, TIMEOUT_BLOCK);
    next_stage = !next_stage;
    return next_stage ? lcd_second_stage : lcd_dblbuf[0];
}

static void displaylcd_submit(uint16_t *pixels, int x, int y,
                              int width, int height, uint32_t copy)
{
    int flags = disable_irq_save();
    pending_rect.pixels = pixels;
    pending_rect.x = x;
    pending_rect.y = y;
    pending_rect.width = width;
    lcd_te_submit(y, width, height, copy);
    restore_irq(flags);
}
#endif

/* Panic rendering cannot wait for its own DMA or timer interrupt. */
static void displaylcd_wait_dma(void) ICODE_ATTR;
static void displaylcd_wait_dma(void)
{
    bool can_wait = is_thread_context() && irq_enabled();
    uint32_t stop = USEC_TIMER + 50000;

#ifdef HAVE_LCD_TE_QUEUE
    if (lcd_te_supported())
    {
        if (can_wait)
        {
            while (lcd_te_pending() || dmac_ch_running(&lcd_dma_ch))
                semaphore_wait(&lcd_progress, TIMEOUT_BLOCK);
        }
        else
            lcd_te_cancel();
    }
#endif

    while (dmac_ch_running(&lcd_dma_ch))
    {
        if (can_wait)
            yield();
        else if (TIME_BEFORE(USEC_TIMER, stop))
            dmac_ch_poll(&lcd_dma_ch);
        else
            dmac_ch_stop(&lcd_dma_ch);
    }

#ifdef HAVE_LCD_TE_QUEUE
    if (lcd_te_supported() && lcd_ispowered)
    {
        stop = USEC_TIMER + 5000;
        while (!lcd_bus_idle() && TIME_BEFORE(USEC_TIMER, stop))
            if (can_wait)
                yield();
    }
#endif
}

#ifdef HAVE_LCD_TE_QUEUE
bool lcd_te_async_enabled(void)
{
    return lcd_te_supported() && lcd_async;
}

void lcd_te_set_async_enabled(bool enable)
{
    if (!lcd_te_supported())
        return;

    mutex_lock(&lcd_mutex);
    displaylcd_wait_dma();
    lcd_async = enable;
    mutex_unlock(&lcd_mutex);
}

void lcd_wait_idle(void)
{
    if (!is_thread_context() || !irq_enabled())
        return;

    mutex_lock(&lcd_mutex);
    displaylcd_wait_dma();
    mutex_unlock(&lcd_mutex);
}

bool lcd_te_acquire_bus(void)
{
    if (!lcd_te_supported() || !is_thread_context() || !irq_enabled() ||
        !lcd_ispowered || lcd_mutex.blocker.thread)
        return false;

    mutex_lock(&lcd_mutex);
    if (!lcd_ispowered)
    {
        mutex_unlock(&lcd_mutex);
        return false;
    }
    displaylcd_wait_dma();
    return true;
}

void lcd_te_release_bus(void)
{
    mutex_unlock(&lcd_mutex);
}

bool lcd_hwscroll_send(uint8_t cmd, const uint8_t *data, unsigned int size)
{
    return lcd_hwscroll_send_until(cmd, data, size, USEC_TIMER + 5000);
}

bool lcd_hwscroll_send_until(uint8_t cmd, const uint8_t *data,
                             unsigned int size, uint32_t deadline)
{
    while (!lcd_bus_idle())
        if (!TIME_BEFORE(USEC_TIMER, deadline))
            return false;

    udelay(1);
    LCD_CON = lcd_cmd_mode;
    LCD_WCMD = cmd;
    while (size--)
    {
        while (LCD_STATUS & 0x10)
            if (!TIME_BEFORE(USEC_TIMER, deadline))
                return false;
        LCD_WDATA = *data++;
    }

    while (!lcd_bus_idle())
        if (!TIME_BEFORE(USEC_TIMER, deadline))
            return false;
    return true;
}

/* LCD type 1's idle mode leaves GRAM visible at a lower scan rate.
 * Normal scan couples a tone near 8.7 kHz into the jack microphone. */
void lcd_set_recording_idle(bool idle)
{
    if (!lcd_te_supported())
        return;

    mutex_lock(&lcd_mutex);
    if (idle != lcd_recording_idle)
    {
        displaylcd_wait_dma();
        if (!lcd_ispowered || lcd_hwscroll_send(idle ? 0x39 : 0x38, NULL, 0))
            lcd_recording_idle = idle;
    }
    mutex_unlock(&lcd_mutex);
}

bool lcd_stock_set(unsigned int mask, struct lcd_stock_readback *readback)
{
    if (mask > LCD_STOCK_ALL || !lcd_te_acquire_bus())
        return false;
    bool idle = lcd_bus_idle();
    if (idle)
        lcd_stock_reconfigure(mask, readback, &lcd_cmd_mode, &lcd_frame_mode);
    lcd_te_release_bus();
    return idle;
}

uint16_t *lcd_hwscroll_stage(void)
{
    if (!lcd_te_supported() || !is_thread_context() || !irq_enabled() ||
        lcd_updates_held())
        return NULL;

    mutex_lock(&lcd_mutex);
    if (lcd_ispowered)
        return displaylcd_stage();
    mutex_unlock(&lcd_mutex);
    return NULL;
}

void lcd_hwscroll_staged(int y, int height, bool queued)
{
    if (queued)
    {
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
        videoout_mirror_rgb565(FBADDR(0, y), 0, y, LCD_WIDTH, height,
                               LCD_WIDTH);
#endif
#ifdef HAVE_PODLINK_PLUGIN_TEST
        podlink_plugin_test_lcd_present(FBADDR(0, y), 0, y, LCD_WIDTH,
                                        height);
#endif
        if (!lcd_te_async_enabled())
            displaylcd_wait_dma();
    }
    mutex_unlock(&lcd_mutex);
}

void lcd_experiment_present(int y, int height,
                            void (*draw)(uint16_t *, int, unsigned int),
                            unsigned int frame)
{
    uint16_t *stage = displaylcd_stage();
    uint32_t start = USEC_TIMER;
    draw(stage, height, frame);
    commit_dcache_range(stage, height * LCD_WIDTH * sizeof(*stage));
    displaylcd_submit(stage, 0, y, LCD_WIDTH, height, USEC_TIMER - start);
    displaylcd_wait_dma();
}
#endif

#ifdef HAVE_PODLINK_PLUGIN_TEST
void lcd_copy_presented_for_test(uint16_t *pixels)
{
    mutex_lock(&lcd_mutex);
    displaylcd_wait_dma();
    podlink_plugin_test_lcd_copy(pixels);
    mutex_unlock(&lcd_mutex);
}
#endif

/* Update a fraction of the display. */
void lcd_update_rect(int, int, int, int) ICODE_ATTR;
void lcd_update_rect(int x, int y, int width, int height)
{
    if (lcd_updates_held() && is_thread_context() && irq_enabled())
        return;

    if (x < 0 || y < 0 || width <= 0 || height <= 0 ||
        width > LCD_WIDTH - x || height > LCD_HEIGHT - y)
        return;

    int pixels = width * height;
#if (defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)) || defined(HAVE_PODLINK_PLUGIN_TEST)
    int original_height = height;
#endif
    fb_data* p = FBADDR(x,y);
    /* the lock's holder cannot run with interrupts off */
    bool lock = is_thread_context() && irq_enabled();
#ifdef HAVE_CRUMBS
    static uint32_t lcd_count;
    uint32_t count = ++lcd_count << 1;
    crumb_status(CS_LCD, count | 1);
#endif

    if (lock)
        mutex_lock(&lcd_mutex);
    if (lcd_ispowered)
    {
        uint16_t *stage = lcd_dblbuf[0];
#ifdef HAVE_LCD_TE_QUEUE
        bool queue = lock && lcd_te_supported() && !lcd_recording_idle;
        if (queue)
            stage = displaylcd_stage();
        else
#endif
            displaylcd_wait_dma();

        uint16_t *out = stage;
#ifdef HAVE_LCD_TE_QUEUE
        uint32_t copy_start = USEC_TIMER;
#endif
        /* Copy display bitmap to hardware */
        if (LCD_WIDTH == width) {
            /* Write all lines at once */
            memcpy(out, p, pixels * 2);
        } else {
            int lines = height;
            do {
                /* Write a single line */
                memcpy(out, p, width * 2);
                p += LCD_WIDTH;
                out += width;
            } while (--lines);
        }

#ifdef HAVE_LCD_TE_QUEUE
        uint32_t copy = 0;
        if (queue)
        {
            commit_dcache_range(stage, pixels * sizeof(*stage));
            copy = USEC_TIMER - copy_start;
        }
#endif
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
        videoout_mirror_rgb565(stage, x, y, width, original_height, width);
#endif
#ifdef HAVE_PODLINK_PLUGIN_TEST
        if (lock)
            podlink_plugin_test_lcd_present(stage, x, y, width,
                                            original_height);
#endif
#ifdef HAVE_LCD_TE_QUEUE
        if (queue)
        {
            displaylcd_submit(stage, x, y, width, height, copy);
            if (!lcd_te_async_enabled())
                displaylcd_wait_dma();
        }
        else
#endif
        {
            displaylcd_setup(x, y, width, height);
            displaylcd_dma(width, height);
        }
    }
    if (lock)
        mutex_unlock(&lcd_mutex);
#ifdef HAVE_CRUMBS
    crumb_status(CS_LCD, count);
#endif
}

bool lcd_present_scene(const fb_data *pixels)
{
    if (!lcd_ispowered || lcd_mutex.blocker.thread)
        return false;

    mutex_lock(&lcd_mutex);
    bool ready = lcd_ispowered && !dmac_ch_running(&lcd_dma_ch);
#ifdef HAVE_LCD_TE_QUEUE
    bool queue = lcd_te_supported();
    if (queue)
        ready = lcd_ispowered && !lcd_te_pending();
#endif
    if (ready)
    {
        uint16_t *stage = lcd_dblbuf[0];
#ifdef HAVE_LCD_TE_QUEUE
        if (queue)
            stage = displaylcd_stage();
        uint32_t copy_start = USEC_TIMER;
#endif
        memcpy(stage, pixels, FRAMEBUFFER_SIZE);
#ifdef HAVE_LCD_TE_QUEUE
        uint32_t copy = 0;
        if (queue)
        {
            commit_dcache_range(stage, FRAMEBUFFER_SIZE);
            copy = USEC_TIMER - copy_start;
        }
#endif
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
        videoout_mirror_rgb565(stage, 0, 0, LCD_WIDTH, LCD_HEIGHT, LCD_WIDTH);
#endif
#ifdef HAVE_PODLINK_PLUGIN_TEST
        podlink_plugin_test_lcd_present(stage, 0, 0, LCD_WIDTH, LCD_HEIGHT);
#endif
#ifdef HAVE_LCD_TE_QUEUE
        if (queue)
        {
            displaylcd_submit(stage, 0, 0, LCD_WIDTH, LCD_HEIGHT, copy);
            if (!lcd_te_async_enabled())
                displaylcd_wait_dma();
        }
        else
#endif
        {
            displaylcd_setup(0, 0, LCD_WIDTH, LCD_HEIGHT);
            displaylcd_dma(LCD_WIDTH, LCD_HEIGHT);
        }
    }
    mutex_unlock(&lcd_mutex);
    return ready;
}

/* Line write helper function for lcd_yuv_blit. Writes two lines of yuv420. */
extern void lcd_write_yuv420_lines(unsigned char const * const src[3],
                                   uint16_t* outbuf,
                                   int width,
                                   int stride);

/* Blit a YUV bitmap directly to the LCD. */
static void lcd_blit_yuv_internal(unsigned char *const src[3],
                                  int src_x, int src_y, int stride,
                                  int x, int y, int width, int height,
                                  int top_rows, int bottom_rows, bool allow_async,
                                  struct h264_lcd_timing *timing) ICODE_ATTR;
static void lcd_blit_yuv_internal(unsigned char *const src[3],
                                  int src_x, int src_y, int stride,
                                  int x, int y, int width, int height,
                                  int top_rows, int bottom_rows, bool allow_async,
                                  struct h264_lcd_timing *timing)
{
    unsigned int z;
    unsigned char const * yuv_src[3];

    width = (width + 1) & ~1;       /* ensure width is even */

#if (defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)) || defined(HAVE_PODLINK_PLUGIN_TEST)
    int original_height = height;
#endif
    uint16_t* out = lcd_dblbuf[0];
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
    bool videoout_yuv_mirrored = false;
#endif

    z = stride * (src_y + top_rows);
    yuv_src[0] = src[0] + z + src_x;
    yuv_src[1] = src[1] + (z >> 2) + (src_x >> 1);
    yuv_src[2] = src[2] + (yuv_src[1] - src[1]);

    bool async = false;
    uint16_t *stage = lcd_dblbuf[0];
    /* TODO: ISR()->panicf()->lcd_update() blocks forever */
    mutex_lock(&lcd_mutex);
    if (lcd_ispowered)
    {
#ifdef HAVE_LCD_TE_QUEUE
        async = allow_async && lcd_te_async_enabled();
        if (async)
            stage = displaylcd_stage();
        else
#else
        (void)allow_async;
#endif
            displaylcd_wait_dma();
        out = stage;

#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
        /* MPEG playback already supplies planar YUV420. Send those planes
         * directly to the qualified VP path instead of converting twice. */
        if (!top_rows && !bottom_rows)
            videoout_yuv_mirrored = videoout_mirror_yuv420(
                yuv_src[0], yuv_src[1], yuv_src[2], 0, 0, stride,
                x, y, width, height);
#endif

        for (int row = 0; row < top_rows; row++, out += width)
            memcpy(out, FBADDR(0, row), width * sizeof(*out));

        int lines = (height - top_rows - bottom_rows) >> 1;

        do {
            lcd_write_yuv420_lines(yuv_src, out, width, stride);
            yuv_src[0] += stride << 1;
            yuv_src[1] += stride >> 1; /* Skip down one chroma line */
            yuv_src[2] += stride >> 1;
            out += width << 1;
        } while (--lines);

        for (int row = height - bottom_rows; row < height; row++, out += width)
            memcpy(out, FBADDR(0, row), width * sizeof(*out));

#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
        if (!videoout_yuv_mirrored)
            videoout_mirror_rgb565(stage, x, y, width, original_height, width);
#endif

#ifdef HAVE_PODLINK_PLUGIN_TEST
        podlink_plugin_test_lcd_present(stage, x, y, width, original_height);
#endif
#ifdef HAVE_LCD_TE_QUEUE
        if (lcd_te_supported())
        {
            commit_dcache_range(stage, width * height * 2);
            if (timing)
                timing->submit_us = USEC_TIMER;
            displaylcd_submit(stage, x, y, width, height, 0);
            if (!async)
                displaylcd_wait_dma();
        }
        else
#endif
        {
            displaylcd_setup(x, y, width, height);
            if (timing)
                timing->submit_us = USEC_TIMER;
            displaylcd_dma(width, height);
            if (timing)
                displaylcd_wait_dma();
        }
        /* A queued frame can outlive the caller's timing record. */
        if (timing && !async)
        {
#ifdef HAVE_LCD_TE_QUEUE
            timing->complete_us = lcd_dma_complete_usec;
#else
            timing->complete_us = USEC_TIMER;
#endif
            timing->submitted = true;
        }
    }
    mutex_unlock(&lcd_mutex);
}


void lcd_blit_yuv(unsigned char *const src[3], int src_x, int src_y,
                  int stride, int x, int y, int width, int height)
{
    lcd_blit_yuv_internal(src, src_x, src_y, stride, x, y, width, height,
                          0, 0, false, NULL);
}

#ifdef HAVE_LCD_TE_QUEUE
void lcd_blit_video_timed(unsigned char *const planes[3],
                          struct h264_lcd_timing *timing)
{
    lcd_blit_yuv_internal(planes, 0, 0, LCD_WIDTH, 0, 0,
                          LCD_WIDTH, LCD_HEIGHT, 0, 0, false, timing);
}

void lcd_blit_video_bands_timed(unsigned char *const planes[3],
                                int first, int end,
                                struct h264_lcd_timing *timing)
{
    lcd_blit_yuv_internal(planes, 0, 0, LCD_WIDTH, 0, 0,
                          LCD_WIDTH, LCD_HEIGHT, first, LCD_HEIGHT - end,
                          true, timing);
}
#endif

/*** hardware configuration ***/

int lcd_default_contrast(void)
{
    return 0x1f;
}

void lcd_set_contrast(int val)
{
    (void)val;
}

void lcd_set_invert_display(bool yesno)
{
    (void)yesno;
}

void lcd_set_flip(bool yesno)
{
    (void)yesno;
}

#if defined(HAVE_LCD_ENABLE) || defined(HAVE_LCD_SLEEP)
bool lcd_active(void)
{
    return lcd_ispowered;
}
#endif

#if defined(HAVE_LCD_SHUTDOWN) || defined(HAVE_LCD_SLEEP)
static void lcd_powersave(void)
{
    mutex_lock(&lcd_mutex);

    /* Shutdown can follow automatic LCD sleep. Its clock is already
     * gated, so do not poll the controller or send another sleep sequence. */
    if (!lcd_ispowered)
    {
        mutex_unlock(&lcd_mutex);
        return;
    }

    displaylcd_wait_dma();
#ifdef HAVE_LCD_TE_QUEUE
    lcd_te_stop();
#endif
                                   // XXX: Do not change modes while data is being sent
    s5l_lcd_set_command_mode();
    lcd_run_seq(lcd_info->seq_sleep);

    lcd_target_enable_clocks(false);

    lcd_ispowered = false;
#ifdef HAVE_LCD_TE_QUEUE
    lcd_hwscroll_forget();
#endif

    mutex_unlock(&lcd_mutex);
}
#endif /* HAVE_LCD_SHUTDOWN || HAVE_LCD_SLEEP */

#ifdef HAVE_LCD_SHUTDOWN
void lcd_shutdown(void)
{
    backlight_hw_kill();  /* Kill the backlight, instantly. */
    lcd_powersave();
}
#endif

#ifdef HAVE_LCD_SLEEP
void lcd_sleep(void)
{
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
    if (videoout_lcd_clock_required())
        return;
#endif
    lcd_powersave();
}

void lcd_awake(void)
{
    mutex_lock(&lcd_mutex);

    lcd_target_enable_clocks(true);
#ifdef HAVE_LCD_TE_QUEUE
    if (!lcd_ispowered)
        lcd_stock_restore_active();
#endif
                                 // XXX: Do not change modes while data is being sent
    s5l_lcd_set_command_mode();
    lcd_run_seq(lcd_info->seq_awake);
#ifdef HAVE_LCD_TE_QUEUE
    if (lcd_recording_idle)
        lcd_hwscroll_send(0x39, NULL, 0);
#endif
    lcd_ispowered = true;       // XXX: we have to put the lcd_ispowered before the lcd_update()

#ifdef HAVE_LCD_TE_QUEUE
    lcd_hwscroll_reset();
    lcd_te_probe();
#endif

    lcd_update();               // XXX: update the display and wait for the update to finish before returning,

    displaylcd_wait_dma();      //      we should really do sleep_out + lcd_update + display_on,
                                //      we can put a command in the sequence to do it

    mutex_unlock(&lcd_mutex);
    send_event(LCD_EVENT_ACTIVATION, NULL);
}
#endif

#ifdef S5L_LCD_WITH_READID
// TODO: protect it with mutex and while(dma) if you want to call it from other places (e.g. DEBUG)
void lcd_read_display_id(int mpuiface, uint8_t *lcd_id)
{
    s5l_lcd_write_config(
            (mpuiface == LCD_MPUIFACE_SERIAL) ? LCD_MODE_S8 : LCD_MODE_P8);
    s5l_lcd_recv_cmd8(4, 4, lcd_id);
}
#endif

/* LCD init */
void lcd_init_device(void)
{
    mutex_init(&lcd_mutex);
#ifdef HAVE_LCD_TE_QUEUE
    semaphore_init(&lcd_progress, 1, 0);
#endif

    lcd_target_enable_clocks(true);
#if defined(IPOD_6G) || defined(IPOD_NANO3G)
    LCD_PHTIME = LCD_PHTIME_CLASSIC_DEFAULT;
#elif defined(IPOD_NANO4G) && defined(BOOTLOADER)
    cg16_config(&CG16_LCD, true, CG16_SEL_PLL0, 16, 1, 0x0);
    s5l_lcd_write_config(LCD_MODE_S9);
    cg16_config(&CG16_LCD, false, CG16_SEL_PLL0, 16, 1, 0x0);
    LCD_PHTIME = 0x11;
#endif

    lcd_info = lcd_target_get_info();
    lcd_type = lcd_info->lcd_type;

    /* select mode to send commands */
#ifdef S5L_LCD_WITH_CMDSET16
    if (lcd_info->cmdset == LCD_CMDSET_16BIT)
    {
        lcd_cmd_mode = LCD_MODE_P18;
        lcd_run_seq = s5l_lcd_run_seq16;
    }
    else /* LCD_CMDSET_8BIT */
#endif
    {
        if (lcd_info->mpuiface == LCD_MPUIFACE_SERIAL)
            lcd_cmd_mode = LCD_MODE_S8;
        else
            lcd_cmd_mode = LCD_MODE_P8;
        lcd_run_seq = s5l_lcd_run_seq8;
    }

    /* select mode to send RGB565 data */
    if (lcd_info->mpuiface == LCD_MPUIFACE_PAR9)
        lcd_frame_mode = LCD_MODE_P9;
    else if (lcd_info->mpuiface == LCD_MPUIFACE_PAR18)
        lcd_frame_mode = LCD_MODE_P16;
    else /* LCD_MPUIFACE_SERIAL */
        lcd_frame_mode = LCD_MODE_S9;

    s5l_lcd_set_command_mode();

    /* Configure DMA channel */                             // TODO: this right after mutex_init()
    dmac_ch_init(&lcd_dma_ch, &lcd_dma_ch_cfg);

#ifdef BOOTLOADER
    lcd_run_seq(lcd_info->seq_init);
#endif

    lcd_ispowered = true;
#ifdef HAVE_LCD_TE_QUEUE
    lcd_hwscroll_reset();
    lcd_te_probe();
#endif
#ifdef HAVE_PODLINK_PLUGIN_TEST
    podlink_plugin_test_lcd_init();
#endif
}
