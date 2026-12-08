// bobo-hal SiFli backend for <bobo/display.h> (feature/port @ 0d8c57b1 interface): the refresh modes.
// Values are this backend's own (no other code depends on them) except that Full/Half/Fast equal
// GfxRenderer's HalDisplay::RefreshMode FULL/HALF/FAST_REFRESH (0/1/2): GfxRenderer.cpp casts that
// enum to Waveform (static_asserts in shim/port/HalDisplay.h). Driver mapping: hal/sifli/display.cpp.
#pragma once

#include <cstdint>

namespace bobo::display {

enum class Waveform : uint8_t {
  Full = 0,     // GC16 (EPD_DRAW_MODE_FULL), 44 frames, ghost-clearing
  Half = 1,     // GC16 too (the reader's periodic cleanup; no separate balanced mode on E0470A03)
  Fast = 2,     // 1-bit frame: DU (lossless for 1-bit content); Gray4 frame: GL16_FAST 29 frames
  Auto = 3,     // the platform policy: GL16_FAST with a GC16 every 10 refreshes
  Partial = 4,  // GL16_FAST, not counted toward the periodic GC16
  Text = 5,     // DU (EPD_DRAW_MODE_INPUT): black/white, fastest; grey targets quantized
  Init = 6,     // GC16 from an unknown image (driver INIT + GC16 when needed)
  Ui = 7,       // 06c52b11: interaction feedback - DU on the changed rows; on a Gray4 frame followed by one
                // GL16_FAST settle pass over the same area once input pauses (display::sifli::settle())
};

}  // namespace bobo::display
