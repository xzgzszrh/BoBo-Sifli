// bobo-sifli SF-M6/SF-M7: can the SF32LB57's 2D engine (ePicasso / EPIC, SDK drv_epic + HAL_EPIC)
// take pixel work off the CPU in the bobo::display backend? Console micro-benchmark on the real frames:
//   bobo_epic [rounds]
//     cpu  g4->8    : the Gray4 native frame (1216 x 684, 4 bpp) expanded to one byte per pixel by the CPU
//     cpu  m1->8    : the Mono1 frame (1 bpp) the same way
//     epic A4->A8   : the Gray4 frame by EPIC into one byte per pixel (A8 output; the SDK HAL asserts on GRAY8/4/2
//                     outputs - EPIC_GetColorBitMask has no grey modes under EPIC_SUPPORT_DITHER, bf0_hal_epic.c:670)
//     epic MONO->A8 : the Mono1 frame the same way, checked against the CPU result
//     epic L4->565  : Gray4 through a 16-entry lookup table into RGB565 (2 B/px)
//     epic rot90    : a 90 degree rotation of the Gray4 frame (what M5's A4 transpose did on the CPU)
//     clean/inval   : the cache maintenance EPIC needs on the write-back-cached PSRAM (source clean, result invalidate)
// One byte per pixel is the shape of the driver's scan buffer; the driver's own per-pixel step (keep the current
// nibble, write the target nibble, mark dirty blocks, count changes) is a read-modify-write EPIC cannot express, so
// these numbers bound what an EPIC pre-pass could save.
#include <bobo/display.h>
#include <bobo/mem.h>
#include <bobo/os.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdlib>
#include <cstring>

#include "sifli_hal.h"

extern "C" {
#include "bf0_hal.h"
#include "drv_epic.h"
#include "mem_map.h"
}

namespace {

uint32_t us() { return static_cast<uint32_t>(bobo::os::now_us()); }

bool isMask(uint32_t cf) { return cf == EPIC_INPUT_A4 || cf == EPIC_INPUT_A2 || cf == EPIC_INPUT_MONO; }

int epicConvert(const uint8_t* src, uint32_t srcCf, uint16_t w, uint16_t h, uint16_t srcStride, uint8_t* dst,
                uint32_t dstCf, uint8_t* lut) {
  EPIC_HandleTypeDef* epic = drv_get_epic_handle();
  if (!epic) return -100;
  EPIC_LayerConfigTypeDef in;
  HAL_EPIC_LayerConfigInit(&in);
  in.data = const_cast<uint8_t*>(src);
  in.color_mode = srcCf;
  in.width = w;
  in.height = h;
  in.total_width = srcStride;
  in.x_offset = 0;
  in.y_offset = 0;
  in.alpha = 255;
  // Ax / MONO inputs are masks filled with a colour (HAL_ASSERT(color_en) in HAL_EPIC_BlendStartEx): black ink.
  in.color_en = isMask(srcCf);
  in.color_r = in.color_g = in.color_b = 0;
  in.lookup_table = lut;
  in.lookup_table_size = lut ? 16 : 0;
  EPIC_LayerConfigTypeDef out;
  HAL_EPIC_LayerConfigInit(&out);
  out.data = dst;
  out.color_mode = dstCf;
  out.width = w;
  out.height = h;
  out.total_width = w;
  out.x_offset = 0;
  out.y_offset = 0;
  out.alpha = 255;
  return HAL_EPIC_BlendStartEx(epic, &in, 1, &out);
}

int epicRotate90(const uint8_t* src, uint32_t srcCf, uint16_t w, uint16_t h, uint8_t* dst, uint32_t dstCf) {
  EPIC_HandleTypeDef* epic = drv_get_epic_handle();
  if (!epic) return -100;
  EPIC_LayerConfigTypeDef in;
  HAL_EPIC_LayerConfigInit(&in);
  in.data = const_cast<uint8_t*>(src);
  in.color_mode = srcCf;
  in.width = w;
  in.height = h;
  in.total_width = w;
  in.x_offset = 0;
  in.y_offset = 0;
  in.alpha = 255;
  in.color_en = isMask(srcCf);
  in.color_r = in.color_g = in.color_b = 0;
  in.transform_cfg.angle = 900;
  in.transform_cfg.pivot_x = w / 2;
  in.transform_cfg.pivot_y = h / 2;
  in.transform_cfg.scale_x = EPIC_INPUT_SCALE_NONE;
  in.transform_cfg.scale_y = EPIC_INPUT_SCALE_NONE;
  EPIC_LayerConfigTypeDef out;
  HAL_EPIC_LayerConfigInit(&out);
  out.data = dst;
  out.color_mode = dstCf;
  out.width = h;
  out.height = w;
  out.total_width = h;
  out.x_offset = static_cast<int16_t>(w / 2 - h / 2);
  out.y_offset = static_cast<int16_t>(h / 2 - w / 2);
  out.alpha = 255;
  return HAL_EPIC_BlendStartEx(epic, &in, 1, &out);
}

void bobo_epic(int argc, char** argv) {
  const int rounds = argc > 1 ? atoi(argv[1]) : 3;
  namespace d = bobo::display;
  const d::FrameInfo g4 = d::sifli::peek(d::Format::Gray4);
  const d::FrameInfo m1 = d::sifli::peek(d::Format::Mono1);
  if (!g4.pixels || !m1.pixels) {
    rt_kprintf("BOBO_EPIC no frames\n");
    return;
  }
  const uint16_t w = g4.width, h = g4.height;
  const uint32_t n = static_cast<uint32_t>(w) * h;
  auto* dst = static_cast<uint8_t*>(bobo::mem::alloc(2 * n + 64, bobo::mem::Psram));  // CPU 8 bpp / EPIC RGB565
  auto* dst2 = static_cast<uint8_t*>(bobo::mem::alloc(n + 64, bobo::mem::Psram));     // EPIC A8
  if (!dst || !dst2) {
    rt_kprintf("BOBO_EPIC no PSRAM\n");
    bobo::mem::free(dst);
    bobo::mem::free(dst2);
    return;
  }
  static uint8_t lut[16 * 4];  // L4 lookup: 16 grey levels, ARGB8888 entries
  for (int i = 0; i < 16; ++i) {
    lut[4 * i] = lut[4 * i + 1] = lut[4 * i + 2] = static_cast<uint8_t>(i * 17);
    lut[4 * i + 3] = 255;
  }
  d::waitIdle();
  for (int r = 0; r < rounds; ++r) {
    // CPU: Gray4 -> 8 bpp
    uint32_t t0 = us();
    for (uint32_t row = 0; row < h; ++row) {
      const uint8_t* s = g4.pixels + row * g4.stride;
      uint8_t* o = dst + row * w;
      for (uint32_t x = 0; x < w; x += 2) {
        const uint8_t b = s[x >> 1];
        o[x] = b & 15u;
        o[x + 1] = b >> 4;
      }
    }
    const uint32_t cpuG4 = us() - t0;
    // CPU: Mono1 -> 8 bpp (kept in dst for the EPIC MONO check below)
    t0 = us();
    for (uint32_t row = 0; row < m1.height; ++row) {
      const uint8_t* s = m1.pixels + row * m1.stride;
      uint8_t* o = dst + row * m1.width;
      for (uint32_t x = 0; x < m1.width; x += 8) {
        const uint8_t b = s[x >> 3];
        for (int k = 0; k < 8; ++k) o[x + k] = (b >> (7 - k)) & 1u ? 15 : 0;
      }
    }
    const uint32_t cpuM1 = us() - t0;
    if (drv_gpu_take(1000) != RT_EOK) {
      rt_kprintf("BOBO_EPIC gpu busy\n");
      break;
    }
    // Cache maintenance: EPIC reads PSRAM behind the CPU's write-back cache, and writes behind it.
    t0 = us();
    mpu_dcache_clean(g4.pixels, g4.stride * h);
    mpu_dcache_clean(m1.pixels, m1.stride * m1.height);
    const uint32_t clean = us() - t0;
    // EPIC: Mono1 -> A8, checked against the CPU expansion (either polarity)
    t0 = us();
    const int e3 = epicConvert(m1.pixels, EPIC_INPUT_MONO, m1.width, m1.height, m1.width, dst2, EPIC_OUTPUT_A8, nullptr);
    const uint32_t epM1 = us() - t0;
    t0 = us();
    mpu_dcache_invalidate(dst2, n);
    const uint32_t inval = us() - t0;
    uint32_t same = 0, inverse = 0, other = 0;
    for (uint32_t i = 0; i < n; ++i) {
      const bool inkCpu = dst[i] == 15, a = dst2[i] == 0xFF, z = dst2[i] == 0;
      if (!a && !z) ++other;
      else if (a == inkCpu) ++same;
      else ++inverse;
    }
    // EPIC: Gray4 -> A8 (A4 input)
    t0 = us();
    const int e1 = epicConvert(g4.pixels, EPIC_INPUT_A4, w, h, w, dst2, EPIC_OUTPUT_A8, nullptr);
    const uint32_t epA4 = us() - t0;
    // EPIC: Gray4 -> RGB565 through the L4 lookup table
    t0 = us();
    const int e2 = epicConvert(g4.pixels, EPIC_INPUT_L4, w, h, w, dst, EPIC_OUTPUT_RGB565, lut);
    const uint32_t epL4 = us() - t0;
    // EPIC: 90 degree rotation of the Gray4 frame into a portrait A8 buffer
    t0 = us();
    const int e4 = epicRotate90(g4.pixels, EPIC_INPUT_A4, w, h, dst2, EPIC_OUTPUT_A8);
    const uint32_t epRot = us() - t0;
    drv_gpu_release();
    rt_kprintf("BOBO_EPIC r=%d px=%lu | cpu g4->8 %lu us, m1->8 %lu us | epic mono->A8 %lu us (%d; vs cpu: same=%lu "
               "inverse=%lu other=%lu), A4->A8 %lu us (%d), L4->RGB565 %lu us (%d), rot90 A4->A8 %lu us (%d) | clean "
               "src %lu us, invalidate dst %lu us\n",
               r, static_cast<unsigned long>(n), static_cast<unsigned long>(cpuG4), static_cast<unsigned long>(cpuM1),
               static_cast<unsigned long>(epM1), e3, static_cast<unsigned long>(same),
               static_cast<unsigned long>(inverse), static_cast<unsigned long>(other),
               static_cast<unsigned long>(epA4), e1, static_cast<unsigned long>(epL4), e2,
               static_cast<unsigned long>(epRot), e4, static_cast<unsigned long>(clean),
               static_cast<unsigned long>(inval));
  }
  bobo::mem::free(dst);
  bobo::mem::free(dst2);
}
MSH_CMD_EXPORT(bobo_epic, EPIC 2D engine vs CPU on the panel frames);

}  // namespace
