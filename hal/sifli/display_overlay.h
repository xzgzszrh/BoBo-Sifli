// SF-INPUT (U13): a small black/white picture put straight on the glass over what was last shown (the edge-gesture
// hint), and taken off again - BoBo's frames and the backend's diff shadows are not touched, so BoBo's own next
// refresh is unaffected. Implemented at the end of hal/sifli/display.cpp. Call from the UI loop with the render lock
// held (no submit() in flight from the render task); both return at once (the refresh runs in the driver).
#pragma once

#include <cstdint>

namespace bobo::display::sifli {

// Panel-native rectangle (the Mono1 frame's 1216 x 684 coordinates). ink / mask: w * h bytes, row-major in native
// orientation; ink 1 = black, 0 = white; mask 0 = leave the shown pixel. Fast waveform (DU) for the box only.
bool overlayShow(int x, int y, int w, int h, const uint8_t* ink, const uint8_t* mask);
// Put the box back to what BoBo last showed there (DU on a 1-bit page, GL16 on a grey page).
bool overlayHide();
bool overlayVisible();
// Diagnostics: the last overlay refresh (submit -> visible not waited; the drive mode and pixel count).
struct OverlayStats {
  uint32_t shows = 0, hides = 0, lastPixels = 0;
  bool grey = false;
  uint32_t greyBandBytes = 0;  // 2.5.5: PSRAM held for the Gray4 hint (its row band, not a 415,872 B frame)
  uint32_t greyAllocFails = 0;  // the band could not be allocated (the hint was not drawn)
};
OverlayStats overlayStats();

}  // namespace bobo::display::sifli
