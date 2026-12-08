// SF-M5: BoBo's GfxRenderer (feature/port lib/GfxRenderer, compiled unchanged) on the SiFli panel.
// A list page like BoBo's settings lists (title, rows, inverted selection bar) drawn the way an Activity
// draws a UI frame - clear, draw everything, displayBuffer(FAST) - into the 1-bit frame of the SiFli
// bobo::display backend (shim/port/HalDisplay.h). FAST on the 1-bit frame runs DU on the changed boxes
// the backend finds by itself. Fonts: BoBoSerifSC-Base through TtfEpdFont (2-bit glyphs, black/white UI
// text as on the ESP32 UI frames); its chained fallback slot is the same face (bobo_cjk_font_ttf alias).
#include <EpdFontFamily.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <TtfEpdFont.h>
#include <rtthread.h>

#include <cstdio>
#include <new>

#include "bobo/display.h"
#include "bobo/log.h"
#include "bobo/os.h"
#include "sifli_hal.h"

extern "C" {
extern const uint8_t bobo_ui_font_ttf[], bobo_ui_font_ttf_end[];
extern const uint8_t bobo_cjk_font_ttf[], bobo_cjk_font_ttf_end[];
}

namespace bobo::gfxspike {
namespace {

constexpr const char* kTag = "gfx";
constexpr int kTitleFont = 101, kBodyFont = 102;
GfxRenderer* g_renderer = nullptr;
TtfEpdFont* g_fonts[2] = {};
int g_sel = 0;
const char* const kRows[] = {"简体中文", "繁體中文", "English", "阅读设置", "屏幕与刷新", "关于本机"};
constexpr int kRowCount = sizeof(kRows) / sizeof(kRows[0]);

bool loadFont(int slot, uint8_t pt) {
  auto* f = new (std::nothrow) TtfEpdFont();
  if (!f) return false;
  f->addResidentSource(TtfEpdFont::Regular, bobo_ui_font_ttf,
                       static_cast<uint32_t>(bobo_ui_font_ttf_end - bobo_ui_font_ttf));
  f->addChainResidentSource(0, TtfEpdFont::Regular, bobo_cjk_font_ttf,
                            static_cast<uint32_t>(bobo_cjk_font_ttf_end - bobo_cjk_font_ttf));
  f->setChainSlot(0, 1000, /*latinFirst=*/false, /*regularOnly=*/true);
  if (!f->load(pt, /*twoBit=*/true, 192 * 1024, 768, /*fourBit=*/false)) return false;
  g_fonts[slot] = f;
  const int id = slot ? kBodyFont : kTitleFont;
  g_renderer->insertFont(id, f->regularFamily());
  g_renderer->registerTtfFont(id, f);
  return true;
}

bool begin() {
  if (g_renderer) return true;
  ::display.begin(/*seamless=*/true);  // the backend is up already; the glass shows the last page
  g_renderer = new (std::nothrow) GfxRenderer(::display);
  if (!g_renderer) return false;
  g_renderer->begin();
  g_renderer->setOrientation(GfxRenderer::Portrait);
  return loadFont(0, 15) && loadFont(1, 12);
}

// The whole page, as an Activity redraws a UI frame.
void draw() {
  GfxRenderer& r = *g_renderer;
  const int W = r.getScreenWidth(), H = r.getScreenHeight();
  r.beginUiFrame(true);
  r.clearScreen(0xFF);
  r.drawCenteredText(kTitleFont, 56, "GfxRenderer · 设置");
  r.drawLine(24, 120, W - 24, 120, 2, true);
  r.drawText(kBodyFont, 32, 150, "BoBo GfxRenderer（feature/port，原样编译）在思澈 SF32LB57 上");
  const int top = 220, rowH = 110;
  for (int i = 0; i < kRowCount; ++i) {
    const int y = top + i * rowH;
    const bool sel = i == g_sel;
    if (sel) r.fillRoundedRect(24, y + 6, W - 48, rowH - 12, 12, Color::Black);
    r.drawText(kTitleFont, 56, y + 30, kRows[i], !sel);
    if (!sel && i + 1 < kRowCount) r.drawLine(40, y + rowH - 1, W - 40, y + rowH - 1, 1, true);
  }
  r.drawText(kBodyFont, 32, H - 120, "侧键 ↑/↓ 移动选中行（DU 只刷变化区域）");
  r.endUiFrame();
}

}  // namespace

// Opens the page (full refresh), then moves the selection `steps` times, 1.2 s apart, measuring each.
void run(int steps) {
  const uint64_t t0 = os::now_us();
  if (!begin()) {
    BOBO_LOGE(kTag, "GfxRenderer page: init failed");
    return;
  }
  rt_kprintf("BOBO_GFX init_ms=%lu\n", static_cast<unsigned long>((os::now_us() - t0) / 1000));
  uint64_t r0 = os::now_us();
  draw();
  uint32_t renderMs = static_cast<uint32_t>((os::now_us() - r0) / 1000);
  g_renderer->displayBuffer(HalDisplay::FULL_REFRESH);
  auto tl = display::sifli::lastTimeline();
  rt_kprintf("BOBO_GFX step=0 render_ms=%lu submit->visible=%ld req=%s boxes=%u px=%lu diff_us=%lu\n",
             static_cast<unsigned long>(renderMs), tl.visible ? static_cast<long>(tl.visible - tl.submitStart) : -1L,
             tl.drawMode, static_cast<unsigned>(tl.boxes), static_cast<unsigned long>(tl.pixels),
             static_cast<unsigned long>(tl.diffUs));
  for (int i = 1; i <= steps; ++i) {
    os::sleep_ms(1200);
    const uint32_t ev = rt_tick_get();  // stands for the key event
    display::prepare(display::Waveform::Fast);  // panel supply up while GfxRenderer draws
    g_sel = (g_sel + 1) % kRowCount;
    r0 = os::now_us();
    draw();
    renderMs = static_cast<uint32_t>((os::now_us() - r0) / 1000);
    g_renderer->displayBuffer(HalDisplay::FAST_REFRESH);
    tl = display::sifli::lastTimeline();
    rt_kprintf("BOBO_GFX step=%d render_ms=%lu ev->submit=%ld ev->scan_start=%ld ev->visible=%ld req=%s boxes=%u "
               "px=%lu diff_us=%lu drv_copy_ms=%ld drv_prep_ms=%ld\n",
               i, static_cast<unsigned long>(renderMs), static_cast<long>(tl.submitStart - ev),
               tl.scanStart ? static_cast<long>(tl.scanStart - ev) : -1L,
               tl.visible ? static_cast<long>(tl.visible - ev) : -1L, tl.drawMode, static_cast<unsigned>(tl.boxes),
               static_cast<unsigned long>(tl.pixels), static_cast<unsigned long>(tl.diffUs),
               tl.copied ? static_cast<long>(tl.copied - tl.lastChunk) : -1L,
               tl.prepared ? static_cast<long>(tl.prepared - tl.copied) : -1L);
  }
  display::waitIdle();
  const auto s = display::lastStats();
  rt_kprintf("BOBO_GFX last drv=%s frames=%u scan=%lu off=%lu\n", display::sifli::lastDriverMode(),
             static_cast<unsigned>(s.frames), static_cast<unsigned long>(s.scanMs),
             static_cast<unsigned long>(s.powerOffMs));
}

}  // namespace bobo::gfxspike
