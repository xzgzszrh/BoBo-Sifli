// bobo-sifli SF-M6: SiFli-only hooks between the BoBo entry (bobo_app_sifli.cpp) and SiFli's HalDisplay
// (hal_display_sifli.cpp): latency instrumentation, the full repaint after the dev screens, 16-level text.
#pragma once

#include <HalDisplay.h>
#include <bobo/input.h>

#include <cstdint>

namespace bobo::app_sifli {
// A raw input edge (key press/release, touch down/up) the loop dispatched: the next refresh reports
// BOBO_LAT relative to the latest one (event -> visible).
void noteInputEdge(const input::Event& e);
// The next HalDisplay refresh repaints every pixel with GC16 (after bobo_ui / bobo_gfx / the launcher).
void forceFullNextRefresh();

// 16-level text (hal_display_sifli.cpp). The ink4 page (the HalDisplay ink4 contract): what
// HalDisplay::displayInk4() does, callable before the snapshot's HalDisplay.h declares that member.
void displayInk4(const uint8_t* ink, HalDisplay::RefreshMode mode = HalDisplay::FAST_REFRESH, uint8_t wave = 0x12);
// Ink -> grey curve for both paths: 0 linear, 1 this panel's (linear until measured), 2 the 4.7" glass curve;
// 0xFF = the caller's (wave >> 4).
void setInkCurve(uint8_t curve);
uint8_t inkCurve();
struct AaStats {
  uint32_t overlayPages = 0;  // grey-plane overlay pages shown (reader AA flow, path a)
  uint32_t ink4Pages = 0;
  uint32_t orphans = 0;       // stashed bases whose grey pass never came
  uint32_t lastComposeUs = 0;
  uint32_t lastSubmitMs = 0;  // submit -> visible (wait)
  uint32_t lastGreyGroups = 0;
  uint32_t lastVisibleFromEv = 0;
  uint32_t mergedRefreshes = 0;  // 1-bit FAST refreshes merged over a grey page (menu/toolbar over the page)
  uint32_t lastMergeUs = 0;
};
AaStats aaStats();
// SF-DISP (bobo_disp): fused compose/merge + diff passes on/off (A/B), the reader's one-pass ink4 page on/off.
void setFusedPasses(bool on);
bool fusedPasses();
void setInk4Pages(bool on);
bool ink4Pages();
// U-08 (hal_display_sifli.cpp, bobo_disp ghost 0|1): once a screen put greys on the glass (ink4 / overlay /
// merged page), the first refresh drawn by a different activity (a screen pushed over the reader, the control
// center, Home ...) is upgraded to one whole-frame GC16 instead of DU / the merge over the grey page. On by default.
void setGhostClean(bool on);
bool ghostClean();
// U-09 (hal_display_sifli.cpp + app/ghost_layers.h): the reader's own chrome (toolbar, panels, dialogs, the arc menu)
// over its grey page is a layer: inside the chrome's rectangles the glass shows the 1-bit frame, nothing of the page
// (bobo_disp layer 0|1; 0 = the U-08 pixel merge). layerdu 1: DU even where a changed pixel was grey (faster open,
// residue). ovclean 0|1: the grey page brought back over chrome / another screen's frames goes out ONCE as GC16
// (over the chrome's rectangles, else the whole frame) instead of GL16_FAST. Log: BOBO_GHOST overlay= / overlay_close.
// 2.5.5 MEM4: the display's fixed working memory (grey page copy, its 1-bit page, the merge base, the layer scratch)
// taken once at boot, before the fonts load (hal_display_sifli.cpp). false: something was not available.
bool reserveDisplayMemory();
void setLayeredMerge(bool on);
bool layeredMerge();
void setLayerDu(bool on);
bool layerDu();
void setOverlayClean(bool on);
bool overlayClean();
// What the next grey page has to clear ("-", "whole" or portrait rectangles, and why).
void overlayDirty(char* out, unsigned cap);
// The activity in front (disp_sifli.cpp): the activity stack's depth (current one included) and its name.
// false when another task holds the render lock (the activity may be changing): unknown.
bool currentScreen(unsigned* depth, char* name, unsigned nameSize);
// From the UI loop while no render runs: shows a stashed grey base whose grey pass never came.
void flushOrphanGrayBase(uint32_t nowMs);
// From the UI loop: console requests that need its stack (bobo_ink4 renders through FreeType).
void pollAaConsole();
// STEP9: bobo_apps requests (install / ls / run <id> / home), app/apps/apps_sifli.cpp.
void pollAppsConsole();
// SF-INT: the per-chip identity's one-time card migration (app/identity_sifli.cpp). Right after the card is
// mounted, before any store that holds obfuscated values loads.
void migrateIdentity();
// SF-USERFIX: the TF card's dialogs (no card / unreadable / removed) and hot-plug reloads (app/card_ui_sifli.cpp).
void cardNoticeAtStart();  // after the first Home paint
void pollCardEvents();     // every UI loop pass
}  // namespace bobo::app_sifli
