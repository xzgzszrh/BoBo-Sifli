/* SPDX-License-Identifier: Apache-2.0
 * bobo-sifli addition (M2): the driver's epd_stats counters as a C API, so
 * bobo::display::Panel::lastStats() can read what the MSH command prints.
 * Implemented in reference57/epd_e0470a03.c. */
#ifndef EPD_PANEL_STATS_H
#define EPD_PANEL_STATS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    int last_mode; /* -1 none, 0 GC, 1 INPUT_DU, 3 INIT, 4 GL_FAST, 5 GL, 16 TEXT */
    uint32_t frame_count, elapsed_ms, input_pixels;
    uint32_t completed, gl, gc, init, input, other, errors;
    uint32_t prepare_ms, poweron_ms, scan_ms, poweroff_ms, commit_ms, eof_ms;
} epd_panel_stats_snapshot_t;

void epd_panel_stats_snapshot(epd_panel_stats_snapshot_t *out);

/* true: the original per-pixel A4 copy loop (for before/after measurements). */
extern volatile bool bobo_epd_a4_legacy;

/* bobo-sifli addition (SF-M5): latency path for bobo::display (reference57/epd_e0470a03.c). */
typedef struct
{
    uint32_t early_power, poweron_start, poweron_done, scan_start, visible; /* rt_tick_get() (1 ms) */
    uint32_t visible_seq;
    uint32_t last_chunk, copied, prepared; /* last chunk entered the driver, its pixels copied, frames chosen */
} epd_panel_bobo_times_t;
/* 1 bpp chunk: panel-layout frame (row = panel row, MSB = leftmost column, 1 = white). */
void epd_display_queue_chunk_mono1(const void *bits, uint32_t stride, bool first, bool last);
/* Advances once per request when its last frame has been scanned (or nothing needed a scan). */
uint32_t epd_panel_visible_seq(void);
int epd_panel_wait_visible(uint32_t after_seq, uint32_t timeout_ms);
/* Early power-up while the caller renders: 1 powered, 0 driver busy, < 0 error. */
int epd_panel_power_prepare(void);
void epd_panel_power_release_early(void);
bool epd_panel_early_powered(void);
void epd_panel_bobo_times(epd_panel_bobo_times_t *out);
bool epd_panel_idle(void);

/* bobo-sifli SF-DISP (reference57/epd_e0470a03.c, epd_tps.c): power hold after a request (0 = power down at once),
 * ending it now, its counters; TPS65185 wake retries; diagnostics for the bobo_disp console. */
extern volatile uint32_t bobo_hold_ms;
void epd_panel_power_off_now(void);
bool epd_panel_holding(void);
void epd_panel_hold_counts(uint32_t *hits, uint32_t *expired);
int epd_panel_tps_cycle_test(uint32_t gap_ms, uint32_t cycles);
int epd_panel_wave_activity(int mode, uint8_t *all, uint8_t *binary, uint32_t max_frames);
extern volatile uint32_t bobo_tps_min_sleep_ms, bobo_tps_retries, bobo_tps_retry_sleep_ms;
extern volatile uint32_t bobo_tps_wakes, bobo_tps_retried, bobo_tps_failed;
extern volatile bool bobo_copy_fast; /* Gray4 chunk copy: block-wise (true) or the SF-M6 word loop */
int epd_panel_copy_selftest(uint32_t rounds, uint32_t seed);
/* idle-frame trim (off by default) and the computed range per mode slot (0 GC16, 1 DU, 2 INIT, 3 GL16_FAST, 4 GL16,
 * 5 TEXT): scanned waveform frames first..end-1; 0/0 = not computed yet */
extern volatile bool bobo_trim;
void epd_panel_trim_info(int slot, uint32_t *first, uint32_t *end);

/* bobo-sifli ANIM (reference57/epd_e0470a03.c): pipelined black / white animation. Each presented picture's changed
 * pixels start their DU transition on the next scan frame (11.7 ms) in a slot of their own, while earlier ones are
 * still landing. Pictures are panel-layout 1 bpp (1 = white), `stride` bytes a row; begin's is what the glass shows.
 * The caller owns the panel from begin to end (no request in between) and repaints greys afterwards. */
int epd_panel_anim_begin(const uint8_t *bits, uint32_t stride);
int epd_panel_anim_frame(const uint8_t *bits, uint32_t stride); /* pixels started; -RT_EBUSY: every slot running */
int epd_panel_anim_end(void);                                   /* waits until every transition landed */
bool epd_panel_anim_active(void);
typedef struct
{
    bool active;
    uint32_t frame, len, commits, pixels, busy, last_frames, total_frames;
} epd_panel_anim_stats_t;
void epd_panel_anim_stats(epd_panel_anim_stats_t *out);
extern volatile uint32_t bobo_anim_pulse; /* > 0: transitions cut to this many frames (A2-like) */

#ifdef __cplusplus
}
#endif

#endif
