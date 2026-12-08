// bobo-sifli SF-M6: 16-level text consoles.
//   bobo_aa [curve <0|1|2|auto>]   counters of the two grey paths (hal_display_sifli.cpp) / ink->grey curve
//   bobo_ink4 [rounds]             the ink4 page (E-B) against today's 1-bit page on the same text, through
//                                  BoBo's own GfxRenderer and reader font: render ms, refresh ms, compose us.
// bobo_ink4 draws over whatever screen is up (under the render lock), then asks that screen to repaint.
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <bobo/mem.h>
#include <bobo/os.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdlib>
#include <cstring>

#include "CrossPointSettings.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "bobo_app_sifli.h"

extern GfxRenderer renderer;
extern ActivityManager activityManager;

namespace {
// 《红楼梦》第一回 (public domain), the book the user reads.
const char* const kText[] = {
    "此开卷第一回也。作者自云：因曾历过一番梦幻之后，",
    "故将真事隐去，而借通灵之说，撰此《石头记》一书也。",
    "故曰甄士隐云云。但书中所记何事何人？自又云：",
    "今风尘碌碌，一事无成，忽念及当日所有之女子，",
    "一一细考较去，觉其行止见识，皆出于我之上。",
    "何我堂堂须眉，诚不若彼裙钗哉？实愧则有余，",
    "悔又无益之大无可如何之日也！当此，则自欲将",
    "已往所赖天恩祖德，锦衣纨绔之时，饫甘餍肥之日，",
    "背父兄教育之恩，负师友规谈之德，以至今日一技无成、",
    "半生潦倒之罪，编述一集，以告天下人：我之罪固不免，",
    "然闺阁中本自历历有人，万不可因我之不肖，",
    "自护己短，一并使其泯灭也。虽今日之茅椽蓬牖，",
    "瓦灶绳床，其晨夕风露，阶柳庭花，亦未有妨我之襟怀笔墨者。",
    "虽我未学，下笔无文，又何妨用假语村言，敷演出一段故事来，",
    "亦可使闺阁昭传，复可悦世之目，破人愁闷，不亦宜乎？",
    "故曰贾雨村云云。满纸荒唐言，一把辛酸泪！",
    "都云作者痴，谁解其中味？",
};
constexpr int kLines = sizeof(kText) / sizeof(kText[0]);

uint8_t* g_ink = nullptr;
volatile bool g_benchHold = false;  // bobo_ink4 <n> hold: leave the last ink4 page up (screenshots)
volatile bool g_repaint = false;    // bobo_aa repaint: the current screen again, full GC16 (UI loop)

void drawPage(int fontId, int shift) {
  renderer.clearScreen();
  const int lh = renderer.getLineHeight(fontId);
  int y = 48 + shift;
  for (int rep = 0; rep < 2; ++rep)
    for (int i = 0; i < kLines && y + lh < renderer.getScreenHeight() - 40; ++i, y += lh)
      renderer.drawText(fontId, 32 + shift, y, kText[i], true);
  renderer.drawRect(16, 16, renderer.getScreenWidth() - 32, renderer.getScreenHeight() - 32, true);
}

uint32_t us(uint64_t a, uint64_t b) { return static_cast<uint32_t>(b - a); }
}  // namespace

static void bobo_aa(int argc, char** argv) {
  if (argc >= 3 && strcmp(argv[1], "curve") == 0) {
    bobo::app_sifli::setInkCurve(strcmp(argv[2], "auto") == 0 ? 0xFF : static_cast<uint8_t>(atoi(argv[2])));
  } else if (argc >= 3 && strcmp(argv[1], "text") == 0) {
    // A/B measurements: the reader's 文字抗锯齿 setting in RAM only (not saved; the next page uses it).
    SETTINGS.textAntiAliasing = static_cast<uint8_t>(atoi(argv[2]) ? 1 : 0);
  } else if (argc >= 2 && strcmp(argv[1], "repaint") == 0) {
    g_repaint = true;  // on the UI loop (pollAaConsole)
  }
  const auto s = bobo::app_sifli::aaStats();
  rt_kprintf("BOBO_AA overlay_pages=%lu ink4_pages=%lu merged=%lu (last %lu us) orphans=%lu last: compose_us=%lu "
             "submit_ms=%lu grey8=%lu ev->visible=%lu curve=%u text_aa=%u\n",
             static_cast<unsigned long>(s.overlayPages), static_cast<unsigned long>(s.ink4Pages),
             static_cast<unsigned long>(s.mergedRefreshes), static_cast<unsigned long>(s.lastMergeUs),
             static_cast<unsigned long>(s.orphans), static_cast<unsigned long>(s.lastComposeUs),
             static_cast<unsigned long>(s.lastSubmitMs), static_cast<unsigned long>(s.lastGreyGroups),
             static_cast<unsigned long>(s.lastVisibleFromEv), static_cast<unsigned>(bobo::app_sifli::inkCurve()),
             static_cast<unsigned>(SETTINGS.textAntiAliasing));
}
MSH_CMD_EXPORT(bobo_aa, 16-level text: counters / bobo_aa curve 0|1|2|auto / bobo_aa text 0|1);

namespace {
volatile int g_benchRounds = 0;

// On the UI loop (bobo_app_tick): FreeType's rasterizer needs far more stack than the console thread has.
void runInk4Bench(int rounds) {
  const size_t inkBytes = static_cast<size_t>(display.getDisplayWidth() / 2) * display.getDisplayHeight();
  if (!g_ink) g_ink = static_cast<uint8_t*>(bobo::mem::alloc(inkBytes, bobo::mem::Psram));
  if (!g_ink) {
    rt_kprintf("BOBO_INK4 no PSRAM for the %u B canvas\n", static_cast<unsigned>(inkBytes));
    return;
  }
  {
    RenderLock lock;  // no BoBo screen renders meanwhile
    const int fontId = SETTINGS.getReaderFontId();
    if (auto* fcm = renderer.getFontCacheManager()) {  // the reader's batch prewarm (SD font glyphs)
      auto scope = fcm->createPrewarmScope();
      drawPage(fontId, 0);
      scope.endScanAndPrewarm();
    }
    for (int r = 0; r < rounds; ++r) {
      const int shift = (r & 1) ? 6 : 0;
      // Today's reader page: 1-bit render + displayBuffer(FAST) (DU).
      const uint64_t a0 = bobo::os::now_us();
      drawPage(fontId, shift);
      const uint64_t a1 = bobo::os::now_us();
      display.displayBuffer(HalDisplay::FAST_REFRESH);
      const uint64_t a2 = bobo::os::now_us();
      // The ink4 page: glyphs into the 4 bpp canvas, lines in the 1-bit frame, one GL16_FAST.
      const uint64_t b0 = bobo::os::now_us();
      memset(g_ink, 0, inkBytes);
      const uint64_t b1 = bobo::os::now_us();
      renderer.setInkTarget(g_ink);
      drawPage(fontId, 6 - shift);
      renderer.setInkTarget(nullptr);
      const uint64_t b2 = bobo::os::now_us();
      bobo::app_sifli::displayInk4(g_ink, HalDisplay::FAST_REFRESH, 0x12 /* INK4_WAVE_DEFAULT */);
      const uint64_t b3 = bobo::os::now_us();
      const auto s = bobo::app_sifli::aaStats();
      rt_kprintf("BOBO_INK4 r=%d mono: render_ms=%lu display_ms=%lu total_ms=%lu | ink4: clear_ms=%lu render_ms=%lu "
                 "display_ms=%lu (compose_us=%lu submit_ms=%lu grey8=%lu) total_ms=%lu\n",
                 r, us(a0, a1) / 1000, us(a1, a2) / 1000, us(a0, a2) / 1000, us(b0, b1) / 1000, us(b1, b2) / 1000,
                 us(b2, b3) / 1000, static_cast<unsigned long>(s.lastComposeUs),
                 static_cast<unsigned long>(s.lastSubmitMs), static_cast<unsigned long>(s.lastGreyGroups),
                 us(b0, b3) / 1000);
    }
  }
  if (g_benchHold) {
    rt_kprintf("BOBO_INK4 done; the ink4 page stays up (bobo_aa repaint brings the screen back)\n");
    return;
  }
  rt_kprintf("BOBO_INK4 done; the screen repaints\n");
  bobo::app_sifli::forceFullNextRefresh();
  activityManager.requestUpdate(true);
}
}  // namespace

void bobo::app_sifli::pollAaConsole() {
  if (g_repaint) {
    g_repaint = false;
    bobo::app_sifli::forceFullNextRefresh();
    activityManager.requestUpdate(true);
  }
  const int rounds = g_benchRounds;
  if (rounds <= 0) return;
  g_benchRounds = 0;
  runInk4Bench(rounds);
}

static void bobo_ink4(int argc, char** argv) {
  g_benchHold = argc > 2 && strcmp(argv[2], "hold") == 0;
  g_benchRounds = argc > 1 ? atoi(argv[1]) : 3;
  if (g_benchRounds <= 0) g_benchRounds = 1;
  rt_kprintf("BOBO_INK4 queued for the UI loop: %d rounds%s\n", g_benchRounds, g_benchHold ? " (hold)" : "");
}
MSH_CMD_EXPORT(bobo_ink4, ink4 page vs 1-bit page on the same text: bobo_ink4 [rounds]);
