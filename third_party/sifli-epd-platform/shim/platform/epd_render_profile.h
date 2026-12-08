/* SPDX-License-Identifier: Apache-2.0
 * bobo-sifli stand-in for SiFli-EPD-Platform src/ui/platform/epd_render_profile.h.
 * Profiling is compiled out; the panel driver only uses begin/end tokens.
 */
#ifndef EPD_RENDER_PROFILE_H
#define EPD_RENDER_PROFILE_H
#include <stdint.h>
enum { EPD_RENDER_DSC, EPD_RENDER_BITMAP, EPD_RENDER_SETTLE, EPD_RENDER_COPY,
       EPD_RENDER_PROFILE_COUNT };
static inline uint32_t epd_render_profile_begin(unsigned stage) { (void)stage; return 0; }
static inline void epd_render_profile_end(unsigned stage, uint32_t token) { (void)stage; (void)token; }
#endif
