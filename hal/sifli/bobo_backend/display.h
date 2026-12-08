// bobo-hal SiFli backend for <bobo/display.h>: one-line forwarders (always inlined) to the
// out-of-line implementation in hal/sifli/display.cpp (SiFli-EPD-Platform E0470A03 driver, LCDC +
// hardware TCON). Included at the end of <bobo/display.h>.
//
// What this backend offers:
//   frame(Gray4)  portrait 684 x 1216 A4 (even x in the low nibble, 0 black), PSRAM - the platform's
//                 native input; the Lua canvas and the SiFli prototype screens draw here.
//   frame(Mono1)  landscape 1216 x 684, 152 B/row, MSB first, 1 = white, PSRAM - the same physical
//                 layout as the 4.7" EPDiy frame GfxRenderer draws into (Portrait = rotated), and the
//                 same layout as the driver's scan buffer, so a 1-bit row goes in without a transpose.
//   submit()      dirty == nullptr: the backend finds the changed area itself (row diff against the
//                 last submitted frame, ~1-2 ms for Mono1); only those boxes reach the driver.
//                 wait = true returns when the last waveform frame is on the glass ("visible"); the
//                 driver's 160 ms power-down runs after that, off the caller's path.
//                 Fast on a Mono1 frame runs DU (the content is 1-bit, so DU is lossless and ~3x
//                 shorter than GL16_FAST); Fast on Gray4 runs GL16_FAST.
//   prepare()     powers the panel (TPS65185) up now, so the ~50 ms rail start overlaps rendering.
//   lastStats()   driver phases (power on, scan, power off, frames) + this backend's diff/copy.
#pragma once

namespace bobo::display {

namespace sifli {
bool begin(bool seamless);
Caps caps();
FrameInfo frame(Format format);
bool prepare(Waveform mode);
bool submit(Waveform mode, const Rect* dirty, size_t count, bool wait, bool powerOffAfter);
void waitIdle();
void sleep();
RefreshStats lastStats();
}  // namespace sifli

BOBO_INLINE bool begin(bool seamless) { return sifli::begin(seamless); }
BOBO_INLINE Caps caps() { return sifli::caps(); }
BOBO_INLINE FrameInfo frame(Format format) { return sifli::frame(format); }
BOBO_INLINE bool prepare(Waveform mode) { return sifli::prepare(mode); }
BOBO_INLINE bool submit(Waveform mode, const Rect* dirty, size_t count, bool wait, bool powerOffAfter) {
  return sifli::submit(mode, dirty, count, wait, powerOffAfter);
}
BOBO_INLINE void waitIdle() { sifli::waitIdle(); }
BOBO_INLINE void sleep() { sifli::sleep(); }
BOBO_INLINE RefreshStats lastStats() { return sifli::lastStats(); }

}  // namespace bobo::display
