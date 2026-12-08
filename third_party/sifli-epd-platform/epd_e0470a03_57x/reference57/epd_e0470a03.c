#include "platform/epd_render_profile.h"
/*
 * SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 * SPDX-License-Identifier: Apache-2.0
 */
#include <rtthread.h>
#include <rtdevice.h>
#include <rthw.h>
#include <string.h>
#ifdef RT_USING_FINSH
#include <finsh.h>
#endif
#include "board.h"
#include "drv_io.h"
#include "drv_lcd.h"
#include "mem_section.h"
#include "epd_memory.h"
#include "epd_e0470a03_timing.h"
#include "epd_tps.h"
#include "epd_waveform.h"
#include "gyd7n6/reference_waveform.h"
#include "../epd_display_chunks.h"
#include "../epd_gray_pixels.h"
#include "../epd_panel_pm.h"
#include "../epd_panel_stats.h" /* bobo-sifli M2 */
#ifdef RT_USING_PM
#include "platform/epd_power.h"
#endif

#define DBG_LEVEL DBG_ERROR
#define LOG_TAG "epd.reference57"
#include "log.h"
#define THE_LCD_ID 0x19357
#define PANEL_WIDTH 1216
#define PANEL_HEIGHT 684
static LCDC_InitTypeDef lcdc_config;
L2_NON_RET_BSS_SECT_BEGIN(reference57_pixels)
L2_NON_RET_BSS_SECT(reference57_pixels, ALIGN(64) static uint8_t mixed[PANEL_WIDTH * PANEL_HEIGHT]);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t frame_dirty);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t sync_dirty);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t prepared_dirty);
L2_NON_RET_BSS_SECT(reference57_pixels, static epd_gray_dirty_t coverage_dirty);
L2_NON_RET_BSS_SECT(reference57_pixels, static uint8_t frame_coverage[EPD_GRAY_COVERAGE_BYTES]);
L2_NON_RET_BSS_SECT_END
static uint32_t lut[HAL_LCDC_LOOKUP_TABLE_SIZE >> 2];
static struct rt_semaphore finished;
static rt_thread_t finish_thread;
static LCDC_HandleTypeDef *active_lcdc;
static void (*sdk_complete)(LCDC_HandleTypeDef *);
static void (*sdk_error)(LCDC_HandleTypeDef *);
static HAL_LCDC_PixelFormat input_format;
static uint32_t frame_count, next_frame;
static uint32_t scan_first; /* bobo-sifli SF-DISP: first waveform frame of the scan (idle-frame trim) */
static volatile bool drawing, powered, collecting, pending, finishing;
static volatile bool resume_pending;
static volatile bool frame_succeeded;
static bool initialized, failed;
/* Low nibbles retain the desired image even when a request fails. */
static bool shadow_known, scan_started, recovery_init, init_only;
static int32_t changed;
static uint8_t *prepared_pixels;
static rt_device_t prepared_lcd;
ALIGN(4) static uint16_t prepared_token;
static volatile bool prepared_busy, prepared_in_flight;
static EpdDrawMode prepared_mode;
static struct { const void *pixels; uint32_t stride; bool first, last, mono, gray4n; } chunk;
extern void BSP_EPD_BusIdle(void);

/* bobo-sifli change (SF-M5): the bobo::display latency path (epd_panel_stats.h):
 *  - visible signal: bobo_visible_seq advances when the last waveform frame of a request has been
 *    scanned (or nothing needed scanning), so the caller can return before the 160 ms power-down;
 *  - early power-up: epd_panel_power_prepare() powers the panel from the UI thread while it renders;
 *  - 1-bit chunks: epd_display_queue_chunk_mono1() takes a panel-layout 1 bpp frame (GfxRenderer's
 *    physical frame, MSB = leftmost column) and writes the scan buffer rows directly (no transpose);
 *  - phase timestamps (ticks = ms) for the latency breakdown. */
static struct rt_semaphore bobo_visible_sem;
static volatile uint32_t bobo_visible_seq;
static volatile rt_tick_t bobo_t_poweron_start, bobo_t_poweron_done, bobo_t_scan_start, bobo_t_visible;
static volatile rt_tick_t bobo_t_early_power;
static volatile rt_tick_t bobo_t_last_chunk, bobo_t_copied, bobo_t_prepared;
static volatile bool bobo_early_power, bobo_power_request;
static LCDC_HandleTypeDef *bobo_lcdc;
/* power_on()/power_off() may now run in two threads (the early power-up in epd_pwr, a request in
 * lcd_task): one at a time; a request that finds the early power-up running waits for it. */
static struct rt_semaphore bobo_power_lock;

/* bobo-sifli SF-DISP: power hold. After a successful request the rails stay up for bobo_hold_ms instead of
 * powering down inside the request (vendor / SF-M5: a 160 ms power-down before the SDK completion), so back-to-back
 * requests - the reader's cleanup GC16 and its grey pass, a book's first page, INIT + GC16 - neither wait for the
 * power-down nor wake the TPS65185 right after it went to sleep. That wake failed on ~40 % of those grey passes in
 * the 11-22 logs ('register 0x09 verify failed' / 'power failed: PG=0x00'): the page stayed without its greys and
 * the next refresh was a forced GC16. The held state is the early power-up state (epd_panel_power_prepare, up to
 * 1 s before a scan): timing stopped, GMODE low, OE under the LCDC, rails and VCOM up. The power-down runs in
 * epd_pwr when the hold expires, or at once after epd_panel_power_off_now() (waitIdle / sleep). 0 = the old way. */
volatile uint32_t bobo_hold_ms = 250;
static volatile bool bobo_holding, bobo_off_now;
static volatile bool bobo_hold_rearm; /* bobo-sifli ANIM: finish_entry recomputes its wait (a hold armed elsewhere) */
static struct rt_semaphore anim_done; /* bobo-sifli ANIM: the animation scan stopped */
static volatile rt_tick_t bobo_hold_until;
static volatile uint32_t bobo_hold_hits, bobo_hold_expired;
static void bobo_signal_visible(void)
{
    bobo_t_visible = rt_tick_get();
    ++bobo_visible_seq;
    rt_sem_release(&bobo_visible_sem);
}

typedef struct {
    rt_tick_t prepare, poweron, scan, poweroff, commit, eof;
} request_timing_t;
typedef struct {
    int last_mode;
    uint32_t frame_count, elapsed_ms, input_pixels;
    uint32_t completed, input, gl, gc, init, other, errors;
    request_timing_t timing;
} panel_stats_t;
static panel_stats_t panel_stats = {.last_mode = -1};
static request_timing_t request_timing;
static rt_tick_t request_started, scan_started_at;
static uint32_t request_frames, request_input_pixels;
static bool scan_timing_active;

static uint32_t stats_ms(rt_tick_t ticks)
{
    return (uint32_t)((uint64_t)ticks * 1000u / RT_TICK_PER_SECOND);
}

/* Count committed requests, including all scans of INIT + GC recovery.
 * Unchanged requests do not drive the panel and do not enter these counters. */
static void stats_finish_request(bool success)
{
    int mode = ref57_wave_get_selected_mode();
    rt_tick_t elapsed = rt_tick_get() - request_started;
    uint32_t elapsed_ms = stats_ms(elapsed);
    rt_base_t level = rt_hw_interrupt_disable();
    if (success)
    {
        panel_stats.last_mode = mode;
        panel_stats.frame_count = request_frames;
        panel_stats.elapsed_ms = elapsed_ms;
        panel_stats.input_pixels = request_input_pixels;
        panel_stats.timing = request_timing;
        ++panel_stats.completed;
        if (mode == 1) ++panel_stats.input;
        else if (mode == EPD_WAVE_GL16_FAST || mode == 5) ++panel_stats.gl;
        else if (mode == 0) ++panel_stats.gc;
        else if (mode == 3) ++panel_stats.init;
        else ++panel_stats.other;
    }
    else ++panel_stats.errors;
    rt_hw_interrupt_enable(level);
}

#ifdef RT_USING_FINSH
static const char *stats_mode_name(int mode)
{
    switch (mode)
    {
    case -1: return "NONE";
    case 0: return "GC";
    case 1: return "INPUT_DU";
    case 3: return "INIT";
    case EPD_WAVE_GL16_FAST: return "GL_FAST";
    case 5: return "GL";
    case EPD_WAVE_TEXT: return "TEXT";
    default: return "OTHER";
    }
}

static void epd_stats(int argc, char **argv)
{
    bool reset = argc == 2 && !strcmp(argv[1], "reset");
    if (argc != 1 && !reset)
    {
        rt_kprintf("usage: epd_stats [reset]\n");
        return;
    }
    rt_base_t level = rt_hw_interrupt_disable();
    if (reset)
    {
        /* In-flight requests count when they finish, even after a reset. */
        memset(&panel_stats, 0, sizeof(panel_stats));
        panel_stats.last_mode = -1;
    }
    panel_stats_t snapshot = panel_stats;
    rt_hw_interrupt_enable(level);
    rt_kprintf("epd_stats last_mode=%s mode=%d frame_count=%lu elapsed_ms=%lu\n",
               stats_mode_name(snapshot.last_mode), snapshot.last_mode,
               (unsigned long)snapshot.frame_count, (unsigned long)snapshot.elapsed_ms);
    rt_kprintf("epd_stats completed=%lu input=%lu gl=%lu gc=%lu init=%lu other=%lu errors=%lu\n",
               (unsigned long)snapshot.completed, (unsigned long)snapshot.input,
               (unsigned long)snapshot.gl, (unsigned long)snapshot.gc,
               (unsigned long)snapshot.init, (unsigned long)snapshot.other,
               (unsigned long)snapshot.errors);
    rt_kprintf("epd_stats prepare_ms=%lu poweron_ms=%lu scan_ms=%lu poweroff_ms=%lu commit_ms=%lu eof_ms=%lu input_pixels=%lu\n",
               (unsigned long)stats_ms(snapshot.timing.prepare),
               (unsigned long)stats_ms(snapshot.timing.poweron),
               (unsigned long)stats_ms(snapshot.timing.scan),
               (unsigned long)stats_ms(snapshot.timing.poweroff),
               (unsigned long)stats_ms(snapshot.timing.commit),
               (unsigned long)stats_ms(snapshot.timing.eof),
               (unsigned long)snapshot.input_pixels);
}
MSH_CMD_EXPORT(epd_stats, read or reset panel completion statistics);
#endif

static void power_off_locked(void);
static void power_off(void)
{
    rt_sem_take(&bobo_power_lock, RT_WAITING_FOREVER); /* bobo-sifli SF-M5 */
    bobo_holding = false; /* bobo-sifli SF-DISP: any power-down ends a hold */
    power_off_locked();
    rt_sem_release(&bobo_power_lock);
}

static void power_off_locked(void)
{
    if (!powered) return;
    epd_e0470a03_timing_stop();
    /* Reference panel sequence: OE low before the TPS starts discharging. */
    HAL_PIN_Set(PAD_PA26, GPIO_A26, PIN_NOPULL, 1);
    BSP_GPIO_Set(26, 0, 1);
    BSP_LCD_GMODE_Set(0);
    HAL_Delay_us(20);
    tps_enter_sleep();
    BSP_EPD_BusIdle();
    epd_e0470a03_timing_release();
    powered = false;
#ifdef RT_USING_PM
    rt_pm_release(PM_SLEEP_MODE_IDLE);
#endif
}

static int power_on_locked(LCDC_HandleTypeDef *lcdc);
static int power_on(LCDC_HandleTypeDef *lcdc)
{
    rt_sem_take(&bobo_power_lock, RT_WAITING_FOREVER); /* bobo-sifli SF-M5 */
    int r = power_on_locked(lcdc);
    rt_sem_release(&bobo_power_lock);
    return r;
}

static int power_on_locked(LCDC_HandleTypeDef *lcdc)
{
    if (powered) return RT_EOK;
    bobo_t_poweron_start = rt_tick_get(); /* bobo-sifli SF-M5 */
#ifdef RT_USING_PM
    rt_pm_request(PM_SLEEP_MODE_IDLE);
#endif
    BSP_LCD_PowerUp();
    /* SDK DEEP sleep stops the clocks without issuing LCD CTRL_RESUME.
     * Restore the TCON after the board selects its active clock and before
     * enabling panel power. Keep the framebuffer and SDK callback intact. */
    if (resume_pending)
    {
        if (HAL_LCDC_Resume(lcdc) != HAL_OK) goto fail;
        HAL_LCDC_SetROIArea(lcdc, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
        resume_pending = false;
    }
    GPIO_InitTypeDef oe = {.Pin = 26, .Mode = GPIO_MODE_INPUT, .Pull = GPIO_NOPULL};
    HAL_GPIO_Init(hwp_gpio1, &oe);
    HAL_PIN_Set(PAD_PA26, LCDC1_TCON_SDOE, PIN_NOPULL, 1);
    if (!epd_e0470a03_timing_prepare(lcdc)) goto fail;
    if (tps_exit_sleep() != RT_EOK) goto fail;
    powered = true;
    bobo_t_poweron_done = rt_tick_get(); /* bobo-sifli SF-M5 */
    return RT_EOK;

fail:
    BSP_EPD_BusIdle();
    epd_e0470a03_timing_release();
#ifdef RT_USING_PM
    rt_pm_release(PM_SLEEP_MODE_IDLE);
#endif
    return -RT_ERROR;
}

static void launch_scan(LCDC_HandleTypeDef *lcdc, int frames);

static void commit_pixels(void)
{
    unsigned next = 0, offset, length;
    while (epd_gray_next_span(&frame_dirty, &next, &offset, &length))
        epd_gray_settle_span(mixed + offset, length);
    for (unsigned i = 0; i < EPD_GRAY_DIRTY_WORDS; ++i)
        sync_dirty.blocks[i] |= frame_dirty.blocks[i];
    memset(&frame_dirty, 0, sizeof(frame_dirty));
}

/* Finish the scan and power-down before releasing the SDK LCD request. */
static void finish_request(void)
{
    LCDC_HandleTypeDef *lcdc = active_lcdc;
    rt_tick_t started = rt_tick_get();
    /* bobo-sifli SF-DISP: a successful request keeps the rails up for bobo_hold_ms; a failed one powers down. */
    const bool hold = bobo_hold_ms && !failed && powered;
    if (hold) BSP_LCD_GMODE_Set(0); /* the early power-up state: gate outputs off, rails up */
    else power_off();
    request_timing.poweroff += rt_tick_get() - started;
    started = rt_tick_get();
    if (!failed && recovery_init)
    {
        /* Only a completed INIT establishes white independently of the unknown
         * physical source. Retain every desired target for the following GC16. */
        for (size_t i = 0; i < sizeof(mixed); ++i) mixed[i] |= 0xf0u;
        memset(&frame_dirty, 0xff, sizeof(frame_dirty));
        shadow_known = true;
        recovery_init = scan_started = false;
        finishing = false;
        int frames = ref57_wave_prepare_mode(0) == 0 ? (int)ref57_wave_get_frames() : -RT_ERROR;
        request_timing.prepare += rt_tick_get() - started;
        launch_scan(lcdc, frames);
        return;
    }
    if (!failed)
    {
        if (init_only)
        {
            memset(mixed, 0xff, sizeof(mixed));
            memset(&frame_dirty, 0xff, sizeof(frame_dirty));
        }
        commit_pixels();
        shadow_known = true;
    }
    else if (scan_started) shadow_known = false;
    epd_wave_finish_frame(mixed, sizeof(mixed), !failed);
    HAL_LCDC_LayerSetFormat(lcdc, HAL_LCDC_LAYER_DEFAULT, input_format);
    void (*callback)(LCDC_HandleTypeDef *) = sdk_complete;
    sdk_complete = RT_NULL;
    lcdc->XferCpltCallback = callback;
    lcdc->XferErrorCallback = sdk_error;
    frame_succeeded = !failed;
    request_timing.commit += rt_tick_get() - started;
    stats_finish_request(frame_succeeded);
    drawing = finishing = false;
    if (hold) /* bobo-sifli SF-DISP: before the completion, so the next request finds it armed */
    {
        rt_base_t level = rt_hw_interrupt_disable();
        bobo_hold_until = rt_tick_get() + rt_tick_from_millisecond(bobo_hold_ms);
        bobo_holding = true;
        rt_hw_interrupt_enable(level);
    }
    if (callback) callback(lcdc);
#ifdef RT_USING_PM
    epd_power_notify();
#endif
}

/* bobo-sifli SF-DISP: the hold ran out (or epd_panel_power_off_now): power down unless a request owns the rails. */
static void bobo_hold_expire(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool busy = drawing || collecting || finishing || chunk.pixels || prepared_in_flight || bobo_early_power;
    bool off = bobo_holding && !busy;
    bobo_holding = false; /* busy: the request owns the rails and re-arms a hold when it ends */
    rt_hw_interrupt_enable(level);
    if (!off) return;
    ++bobo_hold_expired;
    power_off();
}

static void finish_entry(void *parameter)
{
    (void)parameter;
    for (;;)
    {
        /* bobo-sifli SF-DISP: while the rails are held, wake up when the hold expires. Each release of `finished`
         * is one event: off-now (flag), an early power-up (flag), else a finished scan. */
        rt_int32_t wait = RT_WAITING_FOREVER;
        if (bobo_holding)
        {
            rt_int32_t left = (rt_int32_t)(bobo_hold_until - rt_tick_get());
            wait = left > 0 ? left : 0;
        }
        if (rt_sem_take(&finished, wait) != RT_EOK)
        {
            bobo_hold_expire();
            continue;
        }
        if (bobo_off_now)
        {
            bobo_off_now = false;
            bobo_hold_expire();
            continue;
        }
        /* bobo-sifli ANIM: an animation ended and armed a hold - wait for it anew (no request ended). */
        if (bobo_hold_rearm)
        {
            bobo_hold_rearm = false;
            continue;
        }
        /* bobo-sifli SF-M5: an early power-up request (epd_panel_power_prepare) shares this thread. */
        if (bobo_power_request)
        {
            bobo_power_request = false;
            if (bobo_early_power && power_on(bobo_lcdc) != RT_EOK) bobo_early_power = false;
            continue;
        }
        finish_request();
    }
}

static void finish_scan(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool signal = !finishing;
    finishing = true;
    if (signal && scan_timing_active)
    {
        rt_tick_t now = rt_tick_get();
        request_timing.scan += now - scan_started_at;
        /* Offset from request start, not another additive phase. Recovery
         * replaces the INIT endpoint with the final successful GC endpoint. */
        if (!failed) request_timing.eof = now - request_started;
        scan_timing_active = false;
    }
    rt_hw_interrupt_enable(level);
    /* bobo-sifli SF-M5: the end of an INIT that a GC16 follows (recovery) is not the visible end. */
    if (signal && !(recovery_init && !failed)) bobo_signal_visible();
    if (signal) rt_sem_release(&finished);
}

static bool start_frame(LCDC_HandleTypeDef *lcdc, uint32_t index)
{
    if (index >= frame_count) return false;
    epd_wave_table_fill_lut(lut, index + scan_first); /* bobo-sifli SF-DISP: + leading idle frames skipped */
    BSP_LCD_GMODE_Set(0);
    HAL_Delay_us(1);
    BSP_LCD_GMODE_Set(1);
    if (!epd_e0470a03_timing_arm()) { failed = true; return false; }
    if (HAL_LCDC_SendLayerData_IT(lcdc) == HAL_OK) return true;
    failed = true;
    LOG_E("frame %u failed", index);
    return false;
}

static void frame_complete(LCDC_HandleTypeDef *lcdc)
{
    bool timing_ok = epd_e0470a03_timing_complete();
    /* The HAL records ICB overflow but still dispatches the EOF callback. */
    if (!timing_ok || (lcdc->ErrorCode & HAL_LCDC_ERROR_OVERFLOW))
    {
        failed = true;
        finish_scan();
        return;
    }
    if (!start_frame(lcdc, next_frame++)) finish_scan();
}

static void frame_error(LCDC_HandleTypeDef *lcdc)
{
    (void)lcdc;
    failed = true;
    finish_scan();
}

void epd_display_queue_chunk(const void *pixels, uint32_t stride, bool first, bool last)
{
    rt_base_t level = rt_hw_interrupt_disable();
    RT_ASSERT(pixels && !chunk.pixels);
    chunk.stride = stride;
    chunk.first = first;
    chunk.last = last;
    chunk.mono = false;
    chunk.gray4n = false;
    chunk.pixels = pixels;
    rt_hw_interrupt_enable(level);
}

/* bobo-sifli SF-M5: a 1 bpp chunk. `bits` = the whole panel-layout frame (row r = panel row,
 * stride bytes per row, MSB = leftmost column, 1 = white); the draw_rect area is the portrait
 * area as for A4 chunks, with y0 % 8 == 0 and (y1 + 1) % 8 == 0. */
void epd_display_queue_chunk_mono1(const void *bits, uint32_t stride, bool first, bool last)
{
    rt_base_t level = rt_hw_interrupt_disable();
    RT_ASSERT(bits && !chunk.pixels);
    chunk.stride = stride;
    chunk.first = first;
    chunk.last = last;
    chunk.mono = true;
    chunk.gray4n = false;
    chunk.pixels = bits;
    rt_hw_interrupt_enable(level);
}

/* bobo-sifli SF-M6: a 4 bpp chunk in the panel's native orientation (bobo::display Format::Gray4 since
 * feature/port 06c52b11: row r = panel row, stride bytes per row, two pixels per byte, even column in the
 * low nibble, 0 = black). The draw_rect area is the portrait area as for the other chunks, with
 * y0 % 4 == 0 and (y1 + 1) % 4 == 0 (whole 4-pixel words of the scan buffer). No transpose. */
void epd_display_queue_chunk_gray4n(const void *pixels, uint32_t stride, bool first, bool last)
{
    rt_base_t level = rt_hw_interrupt_disable();
    RT_ASSERT(pixels && !chunk.pixels);
    chunk.stride = stride;
    chunk.first = first;
    chunk.last = last;
    chunk.mono = false;
    chunk.gray4n = true;
    chunk.pixels = pixels;
    rt_hw_interrupt_enable(level);
}

uint32_t epd_panel_visible_seq(void) { return bobo_visible_seq; }

int epd_panel_wait_visible(uint32_t after_seq, uint32_t timeout_ms)
{
    rt_tick_t end = rt_tick_get() + rt_tick_from_millisecond(timeout_ms);
    while (bobo_visible_seq == after_seq)
    {
        rt_int32_t left = (rt_int32_t)(end - rt_tick_get());
        if (left <= 0) return -RT_ETIMEOUT;
        rt_sem_take(&bobo_visible_sem, left);
    }
    return RT_EOK;
}

/* Powers the panel up ahead of the next request (bobo::display::prepare). Only when the driver
 * is idle; 1 = powered (now or already), 0 = busy (a refresh is running / powering down), < 0 error.
 * Called from the thread that submits, so no request can start concurrently. */
int epd_panel_power_prepare(void)
{
    if (!initialized || !bobo_lcdc) return -RT_ERROR;
    rt_base_t level = rt_hw_interrupt_disable();
    bool idle = !drawing && !collecting && !finishing && !chunk.pixels && !prepared_in_flight;
    bool already = powered;
    rt_hw_interrupt_enable(level);
    if (!idle) return 0;
    /* bobo-sifli SF-DISP: a prepare during a hold keeps the held rails as an early power-up (dropped by
     * epd_panel_power_release_early after 1 s without a submit, like any early power-up). */
    level = rt_hw_interrupt_disable();
    bool held = already && bobo_holding;
    if (held)
    {
        bobo_holding = false;
        bobo_early_power = true;
        bobo_t_early_power = rt_tick_get();
    }
    rt_hw_interrupt_enable(level);
    if (held) return 1;
    if (already || bobo_early_power) return 1; /* powered, or the power-up is already under way */
    /* The supply start (~50 ms, mostly waiting for the TPS65185 rails) runs in the driver's epd_pwr
     * thread, so the caller renders meanwhile; the request's power_on() waits for it if needed. */
    bobo_t_early_power = rt_tick_get();
    bobo_early_power = true;
    bobo_power_request = true;
    rt_sem_release(&finished);
    return 1;
}

/* Drops an early power-up that no request used. Same thread as the submits. */
void epd_panel_power_release_early(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool drop = bobo_early_power && !drawing && !collecting && !finishing && !chunk.pixels;
    if (drop) bobo_early_power = false;
    rt_hw_interrupt_enable(level);
    if (drop) power_off();
}

bool epd_panel_early_powered(void) { return bobo_early_power; }

/* bobo-sifli SF-DISP: ends a power hold now (the power-down runs in epd_pwr); waitIdle()/sleep() call it so they do
 * not wait out the hold. */
void epd_panel_power_off_now(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool post = bobo_holding && !bobo_off_now;
    if (post) bobo_off_now = true;
    rt_hw_interrupt_enable(level);
    if (post) rt_sem_release(&finished);
}

bool epd_panel_holding(void) { return bobo_holding; }

void epd_panel_hold_counts(uint32_t *hits, uint32_t *expired)
{
    *hits = bobo_hold_hits;
    *expired = bobo_hold_expired;
}

/* bobo-sifli SF-DISP diagnostics (bobo_disp console), only while the driver is idle and nothing submits:
 * `cycles` power-ups of the panel supply as a request does them, each followed by the request's power-down and
 * `gap_ms` of sleep - the wake that follows a power-down is what failed in the logs. Returns the failed wakes. */
int epd_panel_tps_cycle_test(uint32_t gap_ms, uint32_t cycles)
{
    if (!initialized || !bobo_lcdc || !epd_panel_idle()) return -RT_EBUSY;
    int fails = 0;
    for (uint32_t i = 0; i < cycles; ++i)
    {
        if (power_on(bobo_lcdc) != RT_EOK) ++fails;
        power_off();
        if (gap_ms) rt_thread_mdelay(gap_ms);
    }
    return fails;
}

/* Per waveform frame of `mode` (0 GC16, 1 DU, 4 GL16_FAST, 5 GL16, 16 TEXT): how many of the 256 (old, new) LUT
 * entries drive the pixel (code != 0), over all entries (`all`) and over entries with a black/white target
 * (`binary`). Exactly the LUT the scan loads (epd_wave_table_fill_lut). Returns the frame count. */
int epd_panel_wave_activity(int mode, uint8_t *all, uint8_t *binary, uint32_t max_frames)
{
    if (!epd_panel_idle()) return -RT_EBUSY;
    uint32_t *probe = epd_app_alloc(HAL_LCDC_LOOKUP_TABLE_SIZE, EPD_APP_PSRAM); /* not in SRAM: diagnostics */
    if (!probe) return -RT_ENOMEM;
    if (ref57_wave_prepare_mode(mode) != 0)
    {
        epd_app_free(probe);
        return -RT_ERROR;
    }
    uint32_t frames = ref57_wave_get_frames();
    if (frames > max_frames) frames = max_frames;
    for (uint32_t f = 0; f < frames; ++f)
    {
        epd_wave_table_fill_lut(probe, f);
        unsigned a = 0, b = 0;
        for (unsigned i = 0; i < 256u; ++i)
        {
            if (!(probe[i] & 3u)) continue;
            ++a;
            if ((i & 15u) == 0u || (i & 15u) == 15u) ++b;
        }
        all[f] = (uint8_t)(a > 255u ? 255u : a);
        binary[f] = (uint8_t)b;
    }
    epd_app_free(probe);
    return (int)frames;
}

void epd_panel_bobo_times(epd_panel_bobo_times_t *out)
{
    rt_base_t level = rt_hw_interrupt_disable();
    out->early_power = bobo_t_early_power;
    out->poweron_start = bobo_t_poweron_start;
    out->poweron_done = bobo_t_poweron_done;
    out->scan_start = bobo_t_scan_start;
    out->visible = bobo_t_visible;
    out->last_chunk = bobo_t_last_chunk;
    out->copied = bobo_t_copied;
    out->prepared = bobo_t_prepared;
    out->visible_seq = bobo_visible_seq;
    rt_hw_interrupt_enable(level);
}

static const uint32_t bobo_mono_lut[16] = {
    0x00000000u, 0x0F000000u, 0x000F0000u, 0x0F0F0000u, 0x00000F00u, 0x0F000F00u, 0x000F0F00u, 0x0F0F0F00u,
    0x0000000Fu, 0x0F00000Fu, 0x000F000Fu, 0x0F0F000Fu, 0x00000F0Fu, 0x0F000F0Fu, 0x000F0F0Fu, 0x0F0F0F0Fu,
};

/* Portrait area x -> panel row PANEL_HEIGHT-1-x, y -> column: the 1 bpp source row is that panel row
 * (no transpose); 8 columns = one source byte = two 4-byte stores into the scan buffer. */
static EPD_GRAY_HOT int32_t bobo_copy_mono1(const uint8_t *bits, uint32_t stride, const epd_gray_area_t *area)
{
    int32_t delta = 0;
    const unsigned width = area->y1 - area->y0 + 1u;
    for (unsigned x = area->x0; x <= area->x1; ++x)
    {
        const unsigned row = PANEL_HEIGHT - 1u - x;
        unsigned base = row * PANEL_WIDTH + area->y0;
        epd_gray_cover_span(frame_coverage, &coverage_dirty, base, width);
        const uint8_t *src = bits + row * stride + area->y0 / 8u;
        for (unsigned n = 0; n < width; n += 8u, base += 8u)
        {
            const uint8_t b = *src++;
            delta += epd_gray_store_word(mixed, &frame_dirty, base, bobo_mono_lut[b >> 4]);
            delta += epd_gray_store_word(mixed, &frame_dirty, base + 4u, bobo_mono_lut[b & 15u]);
        }
    }
    return delta;
}

/* bobo-sifli SF-M6: native 4 bpp rows straight into the scan buffer (same row as the source); two source
 * bytes = four pixels = one 4-byte store. SF-DISP: the store loop on any scan buffer (self-test below). */
static EPD_GRAY_HOT int32_t gray4n_store_ref(uint8_t *mx, epd_gray_dirty_t *dirty, const uint8_t *pixels,
                                             uint32_t stride, const epd_gray_area_t *area)
{
    int32_t delta = 0;
    const unsigned width = area->y1 - area->y0 + 1u;
    for (unsigned x = area->x0; x <= area->x1; ++x)
    {
        const unsigned row = PANEL_HEIGHT - 1u - x;
        unsigned base = row * PANEL_WIDTH + area->y0;
        const uint8_t *src = pixels + row * stride + area->y0 / 2u;
        for (unsigned n = 0; n < width; n += 4u, base += 4u, src += 2u)
        {
            const uint32_t v = (uint32_t)src[0] | ((uint32_t)src[1] << 8);
            const uint32_t gray = (v & 0x000Fu) | ((v & 0x00F0u) << 4) | ((v & 0x0F00u) << 8) | ((v & 0xF000u) << 12);
            delta += epd_gray_store_word(mx, dirty, base, gray);
        }
    }
    return delta;
}

/* bobo-sifli SF-DISP: the same stores one 64-byte dirty block at a time - one dirty mark per block instead of per
 * word, the changed-pixel counts summed in byte lanes (<= 16 words per block, so a lane never carries) and folded
 * once per block. Same scan buffer, same dirty blocks, same delta as gray4n_store_ref (bobo_disp copytest). */
static EPD_GRAY_HOT int32_t gray4n_store_fast(uint8_t *mx, epd_gray_dirty_t *dirty, const uint8_t *pixels,
                                              uint32_t stride, const epd_gray_area_t *area)
{
    int32_t delta = 0;
    const unsigned width = area->y1 - area->y0 + 1u;
    for (unsigned x = area->x0; x <= area->x1; ++x)
    {
        const unsigned row = PANEL_HEIGHT - 1u - x;
        unsigned off = row * PANEL_WIDTH + area->y0;
        const unsigned end = off + width;
        const uint8_t *src = pixels + row * stride + area->y0 / 2u;
        while (off < end)
        {
            const unsigned stop = (off / EPD_GRAY_BLOCK_BYTES + 1u) * EPD_GRAY_BLOCK_BYTES;
            const unsigned lim = stop < end ? stop : end;
            const unsigned block_at = off;
            uint32_t up = 0, down = 0, any = 0;
            for (; off < lim; off += 4u, src += 2u)
            {
                uint16_t pair;
                memcpy(&pair, src, sizeof(pair));
                uint32_t gray = pair;
                gray = (gray | (gray << 8)) & 0x00ff00ffu;
                gray = (gray | (gray << 4)) & 0x0f0f0f0fu;
                uint32_t old;
                memcpy(&old, mx + off, sizeof(old));
                const uint32_t target = old & 0x0f0f0f0fu;
                if (gray == target) continue;
                const uint32_t previous = (old >> 4) & 0x0f0f0f0fu;
                old = (old & 0xf0f0f0f0u) | gray;
                memcpy(mx + off, &old, sizeof(old));
                any = 1;
                up += (((gray ^ previous) + 0x0f0f0f0fu) & 0x10101010u) >> 4;
                down += (((target ^ previous) + 0x0f0f0f0fu) & 0x10101010u) >> 4;
            }
            if (any)
            {
                epd_gray_mark(dirty, block_at);
                delta += (int32_t)((up * 0x01010101u) >> 24) - (int32_t)((down * 0x01010101u) >> 24);
            }
        }
    }
    return delta;
}

volatile bool bobo_copy_fast = true; /* bobo-sifli SF-DISP: bobo_disp copy 0|1 (A/B) */

static EPD_GRAY_HOT int32_t bobo_copy_gray4n(const uint8_t *pixels, uint32_t stride, const epd_gray_area_t *area)
{
    const unsigned width = area->y1 - area->y0 + 1u;
    for (unsigned x = area->x0; x <= area->x1; ++x)
        epd_gray_cover_span(frame_coverage, &coverage_dirty, (PANEL_HEIGHT - 1u - x) * PANEL_WIDTH + area->y0, width);
    return bobo_copy_fast ? gray4n_store_fast(mixed, &frame_dirty, pixels, stride, area)
                          : gray4n_store_ref(mixed, &frame_dirty, pixels, stride, area);
}

/* bobo-sifli SF-DISP: gray4n_store_fast against gray4n_store_ref on random scan buffers (the last `rows` panel rows,
 * scratch in PSRAM; nothing of the live driver is touched). Returns the number of mismatching rounds. */
int epd_panel_copy_selftest(uint32_t rounds, uint32_t seed)
{
    enum { ROWS = 24 }; /* panel rows 0..23 = portrait x 683..660: the offsets stay inside the scratch */
    const uint32_t stride = PANEL_WIDTH / 2u;
    uint8_t *m1 = epd_app_alloc(ROWS * PANEL_WIDTH, EPD_APP_PSRAM);
    uint8_t *m2 = epd_app_alloc(ROWS * PANEL_WIDTH, EPD_APP_PSRAM);
    uint8_t *src = epd_app_alloc(ROWS * stride, EPD_APP_PSRAM);
    epd_gray_dirty_t *dd = epd_app_alloc(2u * sizeof(epd_gray_dirty_t), EPD_APP_PSRAM); /* not in SRAM */
    int bad = -RT_ENOMEM;
    if (m1 && m2 && src && dd)
    {
        epd_gray_dirty_t *d1 = &dd[0], *d2 = &dd[1];
        bad = 0;
        uint32_t s = seed ? seed : 1u;
#define BOBO_RND() (s ^= s << 13, s ^= s >> 17, s ^= s << 5, s)
        for (uint32_t r = 0; r < rounds; ++r)
        {
            for (unsigned i = 0; i < ROWS * PANEL_WIDTH; ++i) m1[i] = (uint8_t)BOBO_RND();
            /* about half the source words equal the current targets (unchanged words, whole unchanged blocks) */
            const uint32_t keep = BOBO_RND() & 3u;
            for (unsigned row = 0; row < ROWS; ++row)
                for (unsigned p = 0; p < PANEL_WIDTH; p += 2u)
                {
                    uint8_t v;
                    if ((BOBO_RND() & 3u) <= keep)
                        v = (uint8_t)((m1[row * PANEL_WIDTH + p] & 15u) | ((m1[row * PANEL_WIDTH + p + 1u] & 15u) << 4));
                    else
                        v = (uint8_t)BOBO_RND();
                    src[row * stride + p / 2u] = v;
                }
            memcpy(m2, m1, ROWS * PANEL_WIDTH);
            memset(d1, 0, sizeof(*d1));
            memset(d2, 0, sizeof(*d2));
            epd_gray_area_t area;
            unsigned a = BOBO_RND() % ROWS, b = BOBO_RND() % ROWS;
            area.x0 = (uint16_t)(PANEL_HEIGHT - 1u - (a > b ? a : b));
            area.x1 = (uint16_t)(PANEL_HEIGHT - 1u - (a > b ? b : a));
            unsigned y0 = (BOBO_RND() % (PANEL_WIDTH / 4u)) * 4u, y1 = (BOBO_RND() % (PANEL_WIDTH / 4u)) * 4u;
            if (y0 > y1) { unsigned t = y0; y0 = y1; y1 = t; }
            area.y0 = (uint16_t)y0;
            area.y1 = (uint16_t)(y1 + 3u);
            int32_t e1 = gray4n_store_ref(m1, d1, src, stride, &area);
            int32_t e2 = gray4n_store_fast(m2, d2, src, stride, &area);
            if (e1 != e2 || memcmp(m1, m2, ROWS * PANEL_WIDTH) || memcmp(d1, d2, sizeof(*d1)))
            {
                if (bad < 8)
                    rt_kprintf("BOBO_DISP copytest round %lu MISMATCH x=%u..%u y=%u..%u delta %ld/%ld mem %d dirty %d\n",
                               (unsigned long)r, area.x0, area.x1, area.y0, area.y1, (long)e1, (long)e2,
                               memcmp(m1, m2, ROWS * PANEL_WIDTH) != 0, memcmp(d1, d2, sizeof(*d1)) != 0);
                ++bad;
            }
        }
#undef BOBO_RND
    }
    if (m1) epd_app_free(m1);
    if (m2) epd_app_free(m2);
    if (src) epd_app_free(src);
    if (dd) epd_app_free(dd);
    return bad;
}

void epd_display_set_pending(bool value) { pending = value; }
void epd_panel_resume(void) { resume_pending = true; }
bool epd_panel_last_frame_succeeded(void) { return frame_succeeded; }
bool epd_panel_idle(void)
{
    rt_base_t level = rt_hw_interrupt_disable();
    bool idle = !drawing && !powered && !collecting && !chunk.pixels && !pending &&
                !prepared_in_flight;
    rt_hw_interrupt_enable(level);
    return idle;
}

bool epd_display_prepare_init(void)
{
    prepared_lcd = rt_device_find("lcd");
    if (!prepared_lcd) return false;
    prepared_pixels = epd_app_alloc(EPD_GRAY_PREPARE_BYTES, EPD_APP_PSRAM);
    if (!prepared_pixels) return false;
    memset(prepared_pixels, 0, EPD_GRAY_PREPARE_BYTES);
    return true;
}

bool epd_display_can_prepare(void) { return prepared_pixels && !prepared_busy; }
bool epd_display_prepared_in_flight(void) { return prepared_in_flight; }

EPD_GRAY_HOT void epd_display_prepare_chunk(const uint8_t *pixels, uint32_t stride,
                               uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    RT_ASSERT(epd_display_can_prepare() && x0 <= x1 && y0 <= y1 &&
              x1 < PANEL_HEIGHT && y1 < PANEL_WIDTH);
    for (unsigned x = x0; x <= x1; ++x)
    {
        unsigned offset = (PANEL_HEIGHT - 1u - x) * PANEL_WIDTH;
        unsigned last = (offset + y1) / EPD_GRAY_BLOCK_BYTES;
        for (unsigned block = (offset + y0) / EPD_GRAY_BLOCK_BYTES; block <= last; ++block)
            epd_gray_mark(&prepared_dirty, block * EPD_GRAY_BLOCK_BYTES);
    }
    if (!(y0 & 7u) && !((y1 - y0 + 1u) & 7u))
    {
        const epd_gray_area_t area = {x0, y0, x1, y1};
        epd_gray_prepare_rgb565_packed(prepared_pixels, pixels, stride, &area);
        return;
    }
    uint8_t tile[EPD_GRAY_TILE_W][EPD_GRAY_TILE_H];
    for (unsigned y = y0; y <= y1; y += EPD_GRAY_TILE_H)
    {
        unsigned height = y1 - y + 1u;
        if (height > EPD_GRAY_TILE_H) height = EPD_GRAY_TILE_H;
        for (unsigned x = x0; x <= x1; x += EPD_GRAY_TILE_W)
        {
            unsigned width = x1 - x + 1u;
            if (width > EPD_GRAY_TILE_W) width = EPD_GRAY_TILE_W;
            epd_gray_rgb565_tile(pixels + (y - y0) * stride + (x - x0) * 2u,
                                 stride, width, height, tile);
            for (unsigned col = 0; col < width; ++col)
            {
                unsigned offset = (PANEL_HEIGHT - 1u - x - col) * PANEL_WIDTH + y;
                epd_gray_prepare_span(prepared_pixels, offset, tile[col], height);
            }
        }
    }
}

static EPD_GRAY_HOT void consume_prepared(bool apply)
{
    unsigned next = 0, offset, length;
    if (apply) coverage_dirty = prepared_dirty;
    while (epd_gray_next_span(&prepared_dirty, &next, &offset, &length))
    {
        uint8_t *coverage = prepared_pixels + EPD_GRAY_BYTES / 2u + offset / 8u;
        if (apply)
        {
            changed += epd_gray_apply_prepared(mixed, &frame_dirty, prepared_pixels, offset, length);
            memcpy(frame_coverage + offset / 8u, coverage, length / 8u);
        }
        memset(coverage, 0, length / 8u);
    }
    memset(&prepared_dirty, 0, sizeof(prepared_dirty));
}

void epd_display_discard_prepared(void)
{
    RT_ASSERT(epd_display_can_prepare());
    consume_prepared(false);
}

static rt_err_t prepared_complete(rt_device_t lcd, void *pixels)
{
    (void)lcd;
    if (pixels == &prepared_token)
    {
        if (prepared_busy)
        {
            consume_prepared(false);
            prepared_busy = false;
        }
        prepared_in_flight = false;
    }
    return RT_EOK;
}

void epd_display_submit_prepared(EpdDrawMode mode)
{
    RT_ASSERT(epd_display_can_prepare() && !prepared_in_flight);
    prepared_mode = mode;
    prepared_busy = prepared_in_flight = true;
    frame_succeeded = false;
    rt_device_set_tx_complete(prepared_lcd, prepared_complete);
    const struct rt_device_graphic_ops *ops = rt_graphix_ops(prepared_lcd);
    /* The SDK serializes this request with its LCD controls. The board driver
     * recognizes the token and consumes the already prepared pixels. */
    ops->set_window(0, 0, 0, 0);
    ops->draw_rect_async((const char *)&prepared_token, 0, 0, 0, 0);
}

static void begin_pixels(void)
{
    frame_succeeded = false;
    uint32_t trace = epd_render_profile_begin(EPD_RENDER_SETTLE);
    /* A failed pre-scan request still has a trustworthy old image. Preserve
     * its targets and differences, including pixels outside the next chunk. */
    changed = 0;
    unsigned next = 0, offset, length;
    while (epd_gray_next_span(&frame_dirty, &next, &offset, &length))
        for (unsigned i = offset; i < offset + length; ++i)
            changed += (mixed[i] >> 4) != (mixed[i] & 15u);
    next = 0;
    while (epd_gray_next_span(&coverage_dirty, &next, &offset, &length))
        memset(frame_coverage + offset / 8u, 0, length / 8u);
    memset(&coverage_dirty, 0, sizeof(coverage_dirty));
    epd_render_profile_end(EPD_RENDER_SETTLE, trace);
}

static void sync_pixels(void)
{
    for (unsigned i = 0; i < EPD_GRAY_DIRTY_WORDS; ++i)
        sync_dirty.blocks[i] |= frame_dirty.blocks[i];
    unsigned next = 0, offset, length;
    while (epd_gray_next_span(&sync_dirty, &next, &offset, &length))
        mpu_dcache_clean(mixed + offset, length);
    memset(&sync_dirty, 0, sizeof(sync_dirty));
}

/* bobo-sifli change (2026-11-21, M2): A4 (GRAY4) input through the same
 * tile transpose the RGB565 path uses. The original per-pixel loop below
 * walks portrait rows, i.e. one PSRAM cache line of `mixed` per pixel
 * (~330 ms for a full 684x1216 frame); the tile path writes 4-byte column
 * spans. bobo_epd_a4_legacy = true restores the original loop (used only to
 * measure the "before" numbers). */
volatile bool bobo_epd_a4_legacy;

static EPD_GRAY_HOT int32_t bobo_copy_a4(const uint8_t *pixels, uint32_t stride,
                                         const epd_gray_area_t *area,
                                         uint8_t tile[EPD_GRAY_TILE_W][EPD_GRAY_TILE_H])
{
    int32_t delta = 0;
    for (uint32_t ty = area->y0; ty <= area->y1; ty += EPD_GRAY_TILE_H)
    {
        uint32_t height = area->y1 - ty + 1u;
        if (height > EPD_GRAY_TILE_H) height = EPD_GRAY_TILE_H;
        for (uint32_t tx = area->x0; tx <= area->x1; tx += EPD_GRAY_TILE_W)
        {
            uint32_t width = area->x1 - tx + 1u;
            if (width > EPD_GRAY_TILE_W) width = EPD_GRAY_TILE_W;
            for (uint32_t y = 0; y < height; ++y)
            {
                const uint8_t *row = pixels + (ty - area->y0 + y) * stride;
                for (uint32_t x = 0; x < width; ++x)
                {
                    uint32_t sx = tx - area->x0 + x;
                    tile[x][y] = (row[sx >> 1] >> ((sx & 1u) * 4u)) & 15u;
                }
            }
            for (uint32_t x = 0; x < width; ++x)
            {
                unsigned base = (PANEL_HEIGHT - 1u - tx - x) * PANEL_WIDTH + ty;
                uint32_t y = 0;
                while (y < height && ((base + y) & 3u))
                {
                    delta += epd_gray_store(mixed, &frame_dirty, base + y, tile[x][y]);
                    ++y;
                }
                for (; y + 4u <= height; y += 4u)
                {
                    uint32_t gray;
                    memcpy(&gray, &tile[x][y], sizeof(gray));
                    delta += epd_gray_store_word(mixed, &frame_dirty, base + y, gray);
                }
                for (; y < height; ++y)
                    delta += epd_gray_store(mixed, &frame_dirty, base + y, tile[x][y]);
            }
        }
    }
    return delta;
}

/* bobo-sifli change (M2): the epd_stats numbers as an API (bobo::display
 * Panel::lastStats()). Same snapshot the MSH command prints. */
void epd_panel_stats_snapshot(epd_panel_stats_snapshot_t *out)
{
    rt_base_t level = rt_hw_interrupt_disable();
    panel_stats_t s = panel_stats;
    rt_hw_interrupt_enable(level);
    out->last_mode = s.last_mode;
    out->frame_count = s.frame_count;
    out->elapsed_ms = s.elapsed_ms;
    out->input_pixels = s.input_pixels;
    out->completed = s.completed;
    out->gl = s.gl;
    out->gc = s.gc;
    out->init = s.init;
    out->input = s.input;
    out->other = s.other;
    out->errors = s.errors;
    out->prepare_ms = stats_ms(s.timing.prepare);
    out->poweron_ms = stats_ms(s.timing.poweron);
    out->scan_ms = stats_ms(s.timing.scan);
    out->poweroff_ms = stats_ms(s.timing.poweroff);
    out->commit_ms = stats_ms(s.timing.commit);
    out->eof_ms = stats_ms(s.timing.eof);
}

static void copy_pixels(const uint8_t *pixels, uint32_t stride,
                        const epd_gray_area_t *area, HAL_LCDC_PixelFormat format)
{
    for (unsigned x = area->x0; x <= area->x1; ++x)
        epd_gray_cover_span(frame_coverage, &coverage_dirty,
            (PANEL_HEIGHT - 1u - x) * PANEL_WIDTH + area->y0, area->y1 - area->y0 + 1u);
    if (format == LCDC_PIXEL_FORMAT_RGB565)
    {
        uint8_t tile[EPD_GRAY_TILE_W][EPD_GRAY_TILE_H];
        changed += epd_gray_copy_rgb565(mixed, &frame_dirty, pixels, stride, area, area, tile);
    }
    else if (!bobo_epd_a4_legacy)
    {
        RT_ASSERT(format == LCDC_PIXEL_FORMAT_A4);
        uint8_t tile[EPD_GRAY_TILE_W][EPD_GRAY_TILE_H];
        changed += bobo_copy_a4(pixels, stride, area, tile);
    }
    else
    {
        RT_ASSERT(format == LCDC_PIXEL_FORMAT_A4);
        for (uint32_t y = area->y0; y <= area->y1; ++y)
            for (uint32_t x = area->x0; x <= area->x1; ++x)
            {
                uint32_t sx = x - area->x0;
                uint8_t value = (pixels[(y - area->y0) * stride + sx / 2] >> ((sx & 1) * 4)) & 15;
                changed += epd_gray_store(mixed, &frame_dirty,
                                          (PANEL_HEIGHT - 1u - x) * PANEL_WIDTH + y, value);
            }
    }
}

static void LCD_Init(LCDC_HandleTypeDef *lcdc)
{
    if (!finish_thread)
    {
        rt_err_t result = rt_sem_init(&bobo_power_lock, "epd_pwl", 1, RT_IPC_FLAG_FIFO); /* bobo-sifli SF-M5 */
        RT_ASSERT(result == RT_EOK);
        result = rt_sem_init(&finished, "epd_end", 0, RT_IPC_FLAG_FIFO);
        RT_ASSERT(result == RT_EOK);
        finish_thread = rt_thread_create("epd_pwr", finish_entry, RT_NULL,
                                         /* bobo-sifli SF-M5: above the UI thread (main, 10) so the early
                                          * power-up runs while the UI renders; it mostly sleeps. */
                                         1536, RT_MAIN_THREAD_PRIORITY - 1, 10);
        RT_ASSERT(finish_thread);
        result = rt_thread_startup(finish_thread);
        RT_ASSERT(result == RT_EOK);
        result = rt_sem_init(&bobo_visible_sem, "epd_vis", 0, RT_IPC_FLAG_FIFO); /* bobo-sifli SF-M5 */
        RT_ASSERT(result == RT_EOK);
        result = rt_sem_init(&anim_done, "epd_anm", 0, RT_IPC_FLAG_FIFO); /* bobo-sifli ANIM */
        RT_ASSERT(result == RT_EOK);
        (void)result;
    }
    bobo_lcdc = lcdc; /* bobo-sifli SF-M5 */
    power_off();
    lcdc_config = epd_e0470a03_gyd7n6_config;
    lcdc->Init = lcdc_config;
    HAL_LCDC_Init(lcdc);
    HAL_LCDC_SetROIArea(lcdc, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
    resume_pending = false;
    memset(mixed, 0xff, sizeof(mixed));
    memset(&frame_dirty, 0, sizeof(frame_dirty));
    memset(&sync_dirty, 0xff, sizeof(sync_dirty));
    memset(&coverage_dirty, 0, sizeof(coverage_dirty));
    memset(frame_coverage, 0, sizeof(frame_coverage));
    memset(&chunk, 0, sizeof(chunk));
    collecting = drawing = pending = finishing = false;
    frame_succeeded = false;
    shadow_known = scan_started = recovery_init = init_only = false;
    epd_wave_table();
    initialized = tps_init(EPD_VCOM_MV) == RT_EOK;
    tps_enter_sleep();
    BSP_EPD_BusIdle();
}

static void LCD_WriteMultiplePixels(LCDC_HandleTypeDef *lcdc, const uint8_t *pixels,
                                    uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    const epd_gray_area_t area = {x0, y0, x1, y1};
    bool is_prepared = pixels == (const uint8_t *)&prepared_token;
    bool is_chunk = chunk.pixels == pixels;
    bool first = !is_chunk || chunk.first;
    bool last = !is_chunk || chunk.last;
    bool mono = is_chunk && chunk.mono; /* bobo-sifli SF-M5 */
    bool gray4n = is_chunk && chunk.gray4n; /* bobo-sifli SF-M6 */
    if (last) bobo_t_last_chunk = rt_tick_get();
    uint32_t stride = is_chunk ? chunk.stride :
        (lcdc->Layer[HAL_LCDC_LAYER_DEFAULT].data_format == LCDC_PIXEL_FORMAT_A4 ?
         (x1 - x0 + 2u) / 2u : (x1 - x0 + 1u) * 2u);
    RT_ASSERT(!drawing && x0 <= x1 && y0 <= y1 && x1 < PANEL_HEIGHT && y1 < PANEL_WIDTH);
    if (first)
    {
        RT_ASSERT(!collecting);
        if (is_prepared) epd_wave_submit_frame(prepared_mode);
        epd_wave_begin_frame();
        begin_pixels();
        collecting = true;
    }
    RT_ASSERT(collecting);
    if (is_chunk) chunk.pixels = RT_NULL;
    uint32_t trace = epd_render_profile_begin(EPD_RENDER_COPY);
    if (is_prepared)
    {
        consume_prepared(true);
        prepared_busy = false;
    }
    else if (mono) changed += bobo_copy_mono1(pixels, stride, &area); /* bobo-sifli SF-M5 */
    else if (gray4n) changed += bobo_copy_gray4n(pixels, stride, &area); /* bobo-sifli SF-M6 */
    else copy_pixels(pixels, stride, &area, lcdc->Layer[HAL_LCDC_LAYER_DEFAULT].data_format);
    epd_render_profile_end(EPD_RENDER_COPY, trace);
    if (!last)
    {
        if (lcdc->XferCpltCallback) lcdc->XferCpltCallback(lcdc);
        return;
    }
    if (!shadow_known && epd_wave_get_mode() != 3) epd_wave_request_full();
    request_started = rt_tick_get();
    bobo_t_copied = request_started; /* bobo-sifli SF-M5 */
    request_frames = request_input_pixels = 0;
    memset(&request_timing, 0, sizeof(request_timing));
    scan_timing_active = false;
    if (epd_wave_binary_target())
    {
        /* frame_dirty also retains targets from failed requests. Quantization
         * must cover those spans without replacing their physical source. */
        changed = 0;
        unsigned next = 0, offset, length;
        while (epd_gray_next_span(&frame_dirty, &next, &offset, &length))
        {
            changed |= epd_wave_quantize_input(mixed + offset, length);
            request_input_pixels += length;
        }
    }
    int frames = epd_wave_prepare_frame(changed != 0);
    if (frames == 0)
    {
        collecting = false;
        commit_pixels();
        frame_succeeded = true;
        bobo_signal_visible(); /* bobo-sifli SF-M5: nothing to scan */
        if (lcdc->XferCpltCallback) lcdc->XferCpltCallback(lcdc);
        return;
    }
    active_lcdc = lcdc;
    sdk_complete = lcdc->XferCpltCallback;
    sdk_error = lcdc->XferErrorCallback;
    input_format = lcdc->Layer[HAL_LCDC_LAYER_DEFAULT].data_format;
    drawing = true;
    collecting = false;
    failed = scan_started = recovery_init = false;
    init_only = frames > 0 && ref57_wave_get_selected_mode() == 3;
    if (frames > 0 && !shadow_known && !init_only)
    {
        recovery_init = true;
        frames = ref57_wave_prepare_mode(3) == 0 ? (int)ref57_wave_get_frames() : -RT_ERROR;
    }
    request_timing.prepare += rt_tick_get() - request_started;
    bobo_t_prepared = rt_tick_get(); /* bobo-sifli SF-M5 */
    launch_scan(lcdc, frames);
}

/* bobo-sifli SF-DISP: idle-frame trim (bobo_trim, off by default; bobo_disp trim 0|1). A waveform frame in which no
 * (old, new) LUT entry drives (code 0 everywhere) leaves every pixel at 0 V: leading ones are skipped, and of the
 * trailing ones exactly one is kept (it discharges the pixels after the last driving frame). The drive sequence of
 * every pixel is unchanged. Per mode, computed once from the LUTs the scan loads (into `lut` before the scan uses it). */
volatile bool bobo_trim;
static uint16_t trim_range[6]; /* per mode slot: first | (end << 8); 0 = not computed */

static void trim_frames(uint32_t *first, uint32_t *count)
{
    const int mode = ref57_wave_get_selected_mode();
    const int slot = mode == 0 ? 0 : mode == 1 ? 1 : mode == 3 ? 2 : mode == EPD_WAVE_GL16_FAST ? 3 :
                     mode == 5 ? 4 : mode == EPD_WAVE_TEXT ? 5 : -1;
    if (slot < 0 || *count > 255u) return;
    if (!trim_range[slot])
    {
        int lo = -1, hi = -1;
        for (uint32_t f = 0; f < *count; ++f)
        {
            epd_wave_table_fill_lut(lut, f);
            for (unsigned i = 0; i < 256u; ++i)
                if (lut[i] & 3u)
                {
                    if (lo < 0) lo = (int)f;
                    hi = (int)f;
                    break;
                }
        }
        uint32_t b = lo < 0 ? 0u : (uint32_t)lo;
        uint32_t e = hi < 0 ? *count : ((uint32_t)hi + 2u < *count ? (uint32_t)hi + 2u : *count);
        trim_range[slot] = (uint16_t)(b | (e << 8) | 0x8000u);
    }
    const uint32_t b = trim_range[slot] & 0xffu, e = (trim_range[slot] >> 8) & 0x7fu;
    if (e > b && e <= *count)
    {
        *first = b;
        *count = e - b;
    }
}

void epd_panel_trim_info(int slot, uint32_t *first, uint32_t *end)
{
    *first = slot >= 0 && slot < 6 ? (trim_range[slot] & 0xffu) : 0u;
    *end = slot >= 0 && slot < 6 ? ((trim_range[slot] >> 8) & 0x7fu) : 0u;
}

static void launch_scan(LCDC_HandleTypeDef *lcdc, int frames)
{
    if (!initialized || frames <= 0)
    {
        failed = true;
        finish_scan();
        return;
    }
    /* bobo-sifli SF-DISP: this request owns the rails now; count the ones a hold kept up. */
    rt_base_t level = rt_hw_interrupt_disable();
    if (bobo_holding && powered) ++bobo_hold_hits;
    bobo_holding = false;
    rt_hw_interrupt_enable(level);
    rt_tick_t started = rt_tick_get();
    int result = power_on(lcdc);
    request_timing.poweron += rt_tick_get() - started;
    if (result != RT_EOK)
    {
        failed = true;
        finish_scan();
        return;
    }
    started = rt_tick_get();
    frame_count = (uint32_t)frames;
    scan_first = 0;
    if (bobo_trim) trim_frames(&scan_first, &frame_count); /* bobo-sifli SF-DISP */
    request_frames += frame_count;
    /* Once scan preparation starts, errors are conservatively treated as an
     * unknown physical image, including ambiguous HAL transfer failures. */
    scan_started = true;
    const uint8_t *indices = epd_wave_gray_repaint_indices();
    if (indices)
    {
        unsigned next = 0, offset, length;
        while (epd_gray_next_span(&coverage_dirty, &next, &offset, &length))
            epd_gray_repaint_span(mixed, &frame_dirty, frame_coverage, indices, offset, length);
    }
    sync_pixels();
    HAL_LCDC_LayerSetData(lcdc, HAL_LCDC_LAYER_DEFAULT, mixed, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
    HAL_LCDC_LayerSetFormat(lcdc, HAL_LCDC_LAYER_DEFAULT, LCDC_PIXEL_FORMAT_L8);
    HAL_LCDC_LayerSetLTab(lcdc, HAL_LCDC_LAYER_DEFAULT, (LCDC_AColorDef *)lut);
    lcdc->XferCpltCallback = frame_complete;
    lcdc->XferErrorCallback = frame_error;
    /* ErrorCode is sticky across transfers; this scan owns new overflow errors. */
    lcdc->ErrorCode &= ~HAL_LCDC_ERROR_OVERFLOW;
    next_frame = 1;
    scan_started_at = rt_tick_get();
    bobo_t_scan_start = scan_started_at; /* bobo-sifli SF-M5 */
    bobo_early_power = false;
    request_timing.prepare += scan_started_at - started;
    scan_timing_active = true;
    if (!start_frame(lcdc, 0)) finish_scan();
}

/* ---- bobo-sifli ANIM: pipelined black/white animation -----------------------------------------------------------
 * A request drives every pixel through one waveform: one frame counter for the whole panel, so the next picture waits
 * until the last frame of this one (DU: 20 frames x 11.7 ms). Here each change starts on the next scan frame instead,
 * in a slot of its own: a changed pixel's byte in `mixed` becomes anim_code[slot][to white], and before every scan
 * frame the CLUT maps each slot's two codes to the DU drive of that slot's phase (frame - start) - 120 entries, no
 * per-pixel work per frame. The panel scans without a break while the animation runs (rails up), so a picture
 * presented now starts on the glass ~12 ms later and lands one DU length later; a new one can follow at once.
 * The codes are bytes with old != new (the 240 that no settled pixel holds: an animation starts only on a settled
 * panel); a slot's pixels go back to settled bytes (0x00 black, 0xff white) before the slot is used again and when the
 * animation ends, so the normal requests find (on glass << 4 | target) bytes as always. Black and white only: the
 * caller repaints greys afterwards (a normal request on the final picture). */
#define ANIM_SLOTS 60u
#define ANIM_MAX_FRAMES 64u
#define ANIM_FREE INT32_MIN
/* The tables (1.3 KB) live in PSRAM, taken at the first animation and kept: SRAM .bss has no room. */
typedef struct
{
    uint8_t code[ANIM_SLOTS][2];         /* [slot][0 = to black, 1 = to white] */
    uint32_t seq[2][ANIM_MAX_FRAMES];    /* CLUT entry of each DU frame: [0] white -> black, [1] black -> white */
    volatile int32_t start[ANIM_SLOTS];  /* scan frame of phase 0; ANIM_FREE: the slot holds no pixels */
    uint16_t box[ANIM_SLOTS][4];         /* panel rows r0..r1, columns c0..c1 the slot's pixels are in */
} anim_tables_t;
static anim_tables_t *anim_t;
#define anim_code (anim_t->code)
#define anim_seq (anim_t->seq)
#define anim_start (anim_t->start)
#define anim_box (anim_t->box)
static uint32_t anim_idle;                      /* a CLUT entry that drives nothing */
static uint32_t anim_len;                       /* frames of one transition */
static volatile uint32_t anim_frame;            /* scan frames since the animation began */
static volatile bool anim_on, anim_stop, anim_scanning, anim_failed;
static uint8_t *anim_shadow;                    /* 1 bpp picture the glass is heading to (panel layout, 1 = white) */
static uint32_t anim_next;
static void (*anim_sdk_complete)(LCDC_HandleTypeDef *);
static void (*anim_sdk_error)(LCDC_HandleTypeDef *);
static HAL_LCDC_PixelFormat anim_input_format;
static uint32_t anim_commits, anim_pixels, anim_busy, anim_frames_total, anim_last_frames;
static bool anim_lp;               /* the SDK had the LCDC in its low-power state (drv_lcd enable_low_power) */
static const char *anim_why;       /* why the last scan frame was refused */
volatile uint32_t bobo_anim_pulse; /* > 0: transitions this many frames long (cut DU: a faster, paler A2-like change) */

static void anim_build_codes(void)
{
    unsigned n = 0;
    for (unsigned v = 0; v < 256u && n < 2u * ANIM_SLOTS; ++v)
    {
        if ((v >> 4) == (v & 15u)) continue; /* a settled pixel's byte */
        anim_code[n / 2u][n % 2u] = (uint8_t)v;
        ++n;
    }
}

/* The DU drive of white -> black and black -> white per frame, at the panel's temperature, leading idle frames dropped
 * and one trailing kept (as bobo_trim). The LCDC still holds `lut` only while no scan runs: called while idle. */
static bool anim_load_waveform(void)
{
    if (ref57_wave_prepare_mode(1) != 0) return false;
    uint32_t n = ref57_wave_get_frames();
    if (!n) return false;
    if (n > ANIM_MAX_FRAMES) n = ANIM_MAX_FRAMES;
    bool idle_found = false;
    uint32_t first = n, last = 0;
    for (uint32_t f = 0; f < n; ++f)
    {
        epd_wave_table_fill_lut(lut, f);
        anim_seq[0][f] = lut[0xf0];
        anim_seq[1][f] = lut[0x0f];
        if (!idle_found && !(lut[0x00] & 3u))
        {
            anim_idle = lut[0x00];
            idle_found = true;
        }
        if ((lut[0xf0] & 3u) || (lut[0x0f] & 3u))
        {
            if (first == n) first = f;
            last = f;
        }
    }
    if (first == n) return false;
    if (!idle_found) anim_idle = lut[0x00] & ~3u;
    const uint32_t end = last + 2u < n ? last + 2u : n;
    anim_len = end - first;
    memmove(anim_seq[0], anim_seq[0] + first, anim_len * sizeof(uint32_t));
    memmove(anim_seq[1], anim_seq[1] + first, anim_len * sizeof(uint32_t));
    if (bobo_anim_pulse && bobo_anim_pulse < anim_len) anim_len = bobo_anim_pulse;
    return true;
}

static void anim_fill(uint32_t f)
{
    for (unsigned s = 0; s < ANIM_SLOTS; ++s)
    {
        const int32_t st = anim_start[s];
        uint32_t b = anim_idle, w = anim_idle;
        if (st != ANIM_FREE)
        {
            const int32_t p = (int32_t)f - st;
            if (p >= 0 && p < (int32_t)anim_len)
            {
                b = anim_seq[0][p];
                w = anim_seq[1][p];
            }
        }
        lut[anim_code[s][0]] = b;
        lut[anim_code[s][1]] = w;
    }
}

static bool anim_running(uint32_t f)
{
    for (unsigned s = 0; s < ANIM_SLOTS; ++s)
    {
        const int32_t st = anim_start[s];
        if (st != ANIM_FREE && (int32_t)f - st < (int32_t)anim_len) return true;
    }
    return false;
}

static bool anim_send(LCDC_HandleTypeDef *lcdc)
{
    anim_fill(anim_frame);
    BSP_LCD_GMODE_Set(0);
    HAL_Delay_us(1);
    BSP_LCD_GMODE_Set(1);
    if (!epd_e0470a03_timing_arm())
    {
        anim_why = "timing not armed";
        return false;
    }
    const HAL_StatusTypeDef r = HAL_LCDC_SendLayerData_IT(lcdc);
    if (r == HAL_OK) return true;
    anim_why = r == HAL_BUSY ? "lcdc busy" : r == HAL_TIMEOUT ? "lcdc timeout" : "lcdc error";
    return false;
}

static void anim_scan_end(bool failed_now)
{
    if (failed_now) anim_failed = true;
    anim_scanning = false;
    rt_sem_release(&anim_done);
}

static void anim_complete(LCDC_HandleTypeDef *lcdc)
{
    const bool ok = epd_e0470a03_timing_complete() && !(lcdc->ErrorCode & HAL_LCDC_ERROR_OVERFLOW);
    ++anim_frame;
    if (!ok)
    {
        anim_scan_end(true);
        return;
    }
    if (anim_stop && !anim_running(anim_frame))
    {
        anim_scan_end(false);
        return;
    }
    if (!anim_send(lcdc)) anim_scan_end(true);
}

static void anim_error(LCDC_HandleTypeDef *lcdc)
{
    (void)lcdc;
    anim_scan_end(true);
}

/* A slot whose transition is over: its pixels back to settled bytes. Never for a running slot. */
static void anim_clean(unsigned s)
{
    if (anim_start[s] == ANIM_FREE) return;
    const uint8_t b = anim_code[s][0], w = anim_code[s][1];
    const unsigned c0 = anim_box[s][2], c1 = anim_box[s][3];
    for (unsigned r = anim_box[s][0]; r <= anim_box[s][1]; ++r)
    {
        uint8_t *p = mixed + r * PANEL_WIDTH;
        for (unsigned c = c0; c <= c1; ++c)
        {
            if (p[c] == b) p[c] = 0x00u;
            else if (p[c] == w) p[c] = 0xffu;
        }
        mpu_dcache_clean(p + c0, c1 - c0 + 1u);
    }
    anim_start[s] = ANIM_FREE;
}

/* Takes the panel for an animation: `bits` (panel-layout 1 bpp, `stride` bytes a row, 1 = white) is the picture the
 * glass shows now. Busy while a request runs; refused while a failed request left targets unsettled. */
int epd_panel_anim_begin(const uint8_t *bits, uint32_t stride)
{
    if (!initialized || !bobo_lcdc || anim_on || !bits) return -RT_EINVAL;
    rt_base_t level = rt_hw_interrupt_disable();
    /* An early power-up (the touch-down's epd_panel_power_prepare) is not busy: the animation uses those rails as
     * the request would have (launch_scan). Only the UI thread drops an unused one, and that thread is here. */
    const bool busy = drawing || collecting || finishing || chunk.pixels || pending || prepared_in_flight;
    if (!busy) drawing = true; /* no request while the animation owns the panel */
    rt_hw_interrupt_enable(level);
    if (busy) return -RT_EBUSY;
    for (unsigned i = 0; i < EPD_GRAY_DIRTY_WORDS; ++i)
        if (frame_dirty.blocks[i])
        {
            drawing = false;
            return -RT_EBUSY;
        }
    if (!anim_t)
    {
        anim_t = epd_app_alloc(sizeof(*anim_t), EPD_APP_PSRAM);
        if (!anim_t)
        {
            drawing = false;
            return -RT_ENOMEM;
        }
        memset(anim_t, 0, sizeof(*anim_t));
        anim_build_codes();
    }
    const uint32_t bytes = PANEL_WIDTH / 8u;
    anim_shadow = epd_app_alloc(PANEL_HEIGHT * bytes, EPD_APP_PSRAM);
    if (!anim_shadow || !anim_load_waveform())
    {
        if (anim_shadow) epd_app_free(anim_shadow);
        anim_shadow = RT_NULL;
        drawing = false;
        return -RT_ENOMEM;
    }
    for (unsigned r = 0; r < PANEL_HEIGHT; ++r) memcpy(anim_shadow + r * bytes, bits + r * stride, bytes);
    for (unsigned i = 0; i < 256u; ++i) lut[i] = anim_idle;
    for (unsigned s = 0; s < ANIM_SLOTS; ++s) anim_start[s] = ANIM_FREE;
    anim_frame = 0;
    anim_next = 0;
    anim_stop = anim_failed = false;
    anim_commits = anim_pixels = anim_busy = 0;
    while (rt_sem_trytake(&anim_done) == RT_EOK) {}
    level = rt_hw_interrupt_disable();
    if (bobo_holding && powered) ++bobo_hold_hits;
    bobo_holding = false; /* the animation owns the rails now */
    rt_hw_interrupt_enable(level);
    LCDC_HandleTypeDef *lcdc = bobo_lcdc;
    if (power_on(lcdc) != RT_EOK)
    {
        epd_app_free(anim_shadow);
        anim_shadow = RT_NULL;
        bobo_early_power = false;
        drawing = false;
        return -RT_ERROR;
    }
    bobo_early_power = false; /* taken over, as launch_scan does */
    sync_pixels();
    /* drv_lcd keeps the handle in HAL_LCDC_STATE_LOWPOWER between its draws (enable_low_power) and takes it out
     * before the next (disable_low_power); HAL_LCDC_SendLayerData_IT refuses any state but READY (v1972: HAL_BUSY on
     * the first frame). Out of it for the animation, back in at the end, as a draw does. */
    anim_lp = lcdc->State == HAL_LCDC_STATE_LOWPOWER;
    if (anim_lp) HAL_LCDC_Exit_LP(lcdc);
#ifdef RT_USING_PM
    rt_pm_hw_device_start();
#endif
    HAL_LCDC_SetROIArea(lcdc, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
    anim_sdk_complete = lcdc->XferCpltCallback;
    anim_sdk_error = lcdc->XferErrorCallback;
    anim_input_format = lcdc->Layer[HAL_LCDC_LAYER_DEFAULT].data_format;
    HAL_LCDC_LayerSetData(lcdc, HAL_LCDC_LAYER_DEFAULT, mixed, 0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);
    HAL_LCDC_LayerSetFormat(lcdc, HAL_LCDC_LAYER_DEFAULT, LCDC_PIXEL_FORMAT_L8);
    HAL_LCDC_LayerSetLTab(lcdc, HAL_LCDC_LAYER_DEFAULT, (LCDC_AColorDef *)lut);
    lcdc->XferCpltCallback = anim_complete;
    lcdc->XferErrorCallback = anim_error;
    lcdc->ErrorCode &= ~HAL_LCDC_ERROR_OVERFLOW;
    anim_on = anim_scanning = true;
    if (anim_send(lcdc)) return RT_EOK;
    /* Refused before a frame went out (the HAL's error path may already have run anim_error): the glass did not
     * change, so the panel goes back to the requests as it was. */
    LOG_E("anim: first frame refused (%s, lcdc state %d)", anim_why ? anim_why : "?", (int)lcdc->State);
    anim_scanning = false;
    anim_failed = false;
    epd_panel_anim_end();
    return -RT_ERROR;
}

/* One picture of the animation (same layout as epd_panel_anim_begin): every pixel it changes against the last one
 * starts its transition on the next scan frame. Returns the pixels started, -RT_EBUSY when every slot is still
 * running (the picture is dropped: present less often). */
int epd_panel_anim_frame(const uint8_t *bits, uint32_t stride)
{
    if (!anim_on || !anim_scanning || !bits) return -RT_ERROR;
    unsigned s = anim_next, tries = 0;
    for (;;)
    {
        const int32_t st = anim_start[s];
        if (st == ANIM_FREE || (int32_t)(anim_frame + 1u) - st >= (int32_t)anim_len) break;
        s = (s + 1u) % ANIM_SLOTS;
        if (++tries == ANIM_SLOTS)
        {
            ++anim_busy;
            return -RT_EBUSY;
        }
    }
    anim_clean(s);
    const uint8_t cb = anim_code[s][0], cw = anim_code[s][1];
    const uint32_t bytes = PANEL_WIDTH / 8u;
    unsigned r0 = PANEL_HEIGHT, r1 = 0, c0 = PANEL_WIDTH, c1 = 0;
    uint32_t n = 0;
    for (unsigned r = 0; r < PANEL_HEIGHT; ++r)
    {
        const uint32_t *src32 = (const uint32_t *)(bits + r * stride);
        uint32_t *sh32 = (uint32_t *)(anim_shadow + r * bytes);
        unsigned lo = PANEL_WIDTH, hi = 0;
        for (unsigned k = 0; k < bytes / 4u; ++k)
        {
            if (src32[k] == sh32[k]) continue;
            const uint8_t *src = (const uint8_t *)&src32[k];
            uint8_t *sh = (uint8_t *)&sh32[k];
            uint8_t *row = mixed + r * PANEL_WIDTH + k * 32u;
            for (unsigned j = 0; j < 4u; ++j)
            {
                const uint8_t x = src[j] ^ sh[j];
                if (!x) continue;
                for (unsigned b = 0; b < 8u; ++b)
                {
                    const uint8_t m = (uint8_t)(0x80u >> b);
                    if (x & m)
                    {
                        row[j * 8u + b] = (src[j] & m) ? cw : cb;
                        ++n;
                    }
                }
                sh[j] = src[j];
            }
            if (k * 32u < lo) lo = k * 32u;
            hi = k * 32u + 31u;
        }
        if (lo <= hi && lo < PANEL_WIDTH)
        {
            mpu_dcache_clean(mixed + r * PANEL_WIDTH + lo, hi - lo + 1u);
            if (r < r0) r0 = r;
            r1 = r;
            if (lo < c0) c0 = lo;
            if (hi > c1) c1 = hi;
        }
    }
    if (!n) return 0;
    anim_box[s][0] = (uint16_t)r0;
    anim_box[s][1] = (uint16_t)r1;
    anim_box[s][2] = (uint16_t)c0;
    anim_box[s][3] = (uint16_t)c1;
    rt_base_t level = rt_hw_interrupt_disable();
    anim_start[s] = (int32_t)anim_frame + 1;
    rt_hw_interrupt_enable(level);
    anim_next = (s + 1u) % ANIM_SLOTS;
    ++anim_commits;
    anim_pixels += n;
    return (int)n;
}

/* Waits until every transition has landed, gives the panel back to the requests (rails held as after a request).
 * Every pixel the animation touched is settled at its last black / white target. */
int epd_panel_anim_end(void)
{
    if (!anim_on) return -RT_EINVAL;
    anim_stop = true;
    if (anim_scanning &&
        rt_sem_take(&anim_done, rt_tick_from_millisecond((anim_len + 8u) * 15u + 1000u)) != RT_EOK)
    {
        anim_failed = true; /* the scan did not stop: treat the glass as unknown */
        LOG_E("anim: the scan did not stop");
    }
    LCDC_HandleTypeDef *lcdc = bobo_lcdc;
    for (unsigned s = 0; s < ANIM_SLOTS; ++s) anim_clean(s);
    HAL_LCDC_LayerSetFormat(lcdc, HAL_LCDC_LAYER_DEFAULT, anim_input_format);
    lcdc->XferCpltCallback = anim_sdk_complete;
    lcdc->XferErrorCallback = anim_sdk_error;
#ifdef RT_USING_PM
    rt_pm_hw_device_stop();
#endif
    if (anim_lp) HAL_LCDC_Enter_LP(lcdc);
    epd_app_free(anim_shadow);
    anim_shadow = RT_NULL;
    anim_last_frames = anim_frame;
    anim_frames_total += anim_frame;
    const bool ok = !anim_failed;
    if (!ok) shadow_known = false; /* the next request recovers (INIT + GC16) */
    anim_on = false;
    rt_base_t level = rt_hw_interrupt_disable();
    if (bobo_hold_ms && ok && powered)
    {
        BSP_LCD_GMODE_Set(0);
        bobo_hold_until = rt_tick_get() + rt_tick_from_millisecond(bobo_hold_ms);
        bobo_holding = true;
    }
    drawing = false;
    rt_hw_interrupt_enable(level);
    if (!bobo_holding) power_off();
    bobo_hold_rearm = true;
    rt_sem_release(&finished);
    return ok ? RT_EOK : -RT_ERROR;
}

bool epd_panel_anim_active(void) { return anim_on; }

void epd_panel_anim_stats(epd_panel_anim_stats_t *out)
{
    out->active = anim_on;
    out->frame = anim_frame;
    out->len = anim_len;
    out->commits = anim_commits;
    out->pixels = anim_pixels;
    out->busy = anim_busy;
    out->last_frames = anim_last_frames;
    out->total_frames = anim_frames_total;
}

static uint32_t LCD_ReadID(LCDC_HandleTypeDef *lcdc) { (void)lcdc; return THE_LCD_ID; }
static void LCD_DisplayOn(LCDC_HandleTypeDef *lcdc) { (void)lcdc; }
static void LCD_DisplayOff(LCDC_HandleTypeDef *lcdc) { (void)lcdc; }
static void LCD_SetRegion(LCDC_HandleTypeDef *lcdc, uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{ (void)lcdc; (void)x0; (void)y0; (void)x1; (void)y1; }
static void LCD_WritePixel(LCDC_HandleTypeDef *lcdc, uint16_t x, uint16_t y, const uint8_t *pixel)
{ (void)lcdc; (void)x; (void)y; (void)pixel; }
static void LCD_SetColorMode(LCDC_HandleTypeDef *lcdc, uint16_t mode) { (void)lcdc; (void)mode; }
static void LCD_SetBrightness(LCDC_HandleTypeDef *lcdc, uint8_t brightness)
{
    /* bobo-sifli SF-USERFIX: BoBo's HalFrontlight (app/hal_frontlight_sifli.cpp) owns the AW99703. The SDK's LCD
     * framework calls this at "Auto turn on display" ("set brightness 50" about 3.8 s after every boot), and through
     * the board's "lcdlight" device that drove HWEN (PA53) high and lit the front light at 50 % behind BoBo's back:
     * SF-LIGHT's open item (PA53 read 1 after boot although begin() had written 0) and the user's "the light cannot
     * be adjusted" (11-23). The e-paper panel has no backlight of its own, so nothing is done here. */
    (void)lcdc;
    (void)brightness;
}
static void IdleModeOn(LCDC_HandleTypeDef *lcdc)
{
    (void)lcdc;
    if (!anim_on) power_off(); /* bobo-sifli ANIM: an animation's end powers down or holds */
}
static void IdleModeOff(LCDC_HandleTypeDef *lcdc) { (void)lcdc; }
static const LCD_DrvOpsDef operations = {
    LCD_Init, LCD_ReadID, LCD_DisplayOn, LCD_DisplayOff,
    LCD_SetRegion, LCD_WritePixel, LCD_WriteMultiplePixels, NULL,
    LCD_SetColorMode, LCD_SetBrightness, IdleModeOn, IdleModeOff,
    NULL, NULL, NULL, NULL,
};
LCD_DRIVER_EXPORT2(epd_e0470a03_57, THE_LCD_ID, &lcdc_config, &operations, 1);
