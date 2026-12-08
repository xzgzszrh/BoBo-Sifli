// SF-M4 part B spike: BoBo's language picker on the SiFli panel, drawn by BoBo's own portable code
// (compiled unchanged from the feature/26-hal snapshot):
//   FreeInkUI   header + list components, layoutText (CJK line breaking), interaction routing
//   I18n        the generated string tables (zh-CN / zh-TW / en), I18N.setLanguage()
//   Utf8        codepoint decoding
//   EpdFont / TtfEpdFont + FreeInkFont/FreeType: the UI faces from BoBoSerifSC-Base.ttf
// Same screen as src/activities/settings/LanguageSelectActivity.cpp (+ LanguagePickerUi.cpp):
// title STR_LANGUAGE, the three-language prompt STR_GUIDE_LANGUAGE_PROMPT, the languages in the
// order zh-CN, zh-TW, en; choosing one switches the language at once (the page redraws in it);
// keys Up/Down move the choice, a tap picks a row, the power key leaves. That activity itself
// needs GfxRenderer/UITheme/MappedInputManager (not portable yet), so this file is the glue that
// stands in for it - the layout and strings are BoBo's, the drawing goes through ink_target.
#include <EpdFontFamily.h>
#include <FreeInkUI.h>
#include <I18n.h>
#include <TtfEpdFont.h>

#include <algorithm>
#include <cstdio>
#include <new>

#include "bobo/log.h"
#include "bobo/mem.h"
#include "bobo/os.h"
#include "gray4_canvas.h"
#include "ink_target.h"
#include "ui/dirty.h"
#include "ui_spike.h"

extern "C" {
extern const uint8_t bobo_ui_font_ttf[], bobo_ui_font_ttf_end[];
extern const uint8_t bobo_cjk_font_ttf[], bobo_cjk_font_ttf_end[];
}

namespace bobo::uispike {
namespace {

using namespace freeink::ui;
constexpr const char* kTag = "uispike";

// BoBo's UI faces on the ~297 PPI 4.7" boards (src/BuiltinFonts.cpp, EINK4PLUS row): SMALL 10 pt,
// UI_10 12 pt, UI_12 15 pt - the SF32LB57 panel (684 x 1216, 4.7") has the same pixel density.
// Bound to FreeInkUI's slots SMALL / BODY / TITLE. 16-level glyphs (the SiFli panel shows them).
struct Face {
  uint8_t pointSize;
  uint32_t cacheBytes;
  uint16_t maxGlyphs;
};
constexpr Face kFaces[3] = {{10, 128 * 1024, 768}, {12, 192 * 1024, 1024}, {15, 192 * 1024, 768}};

constexpr Language kLanguages[3] = {Language::ZH_CN, Language::ZH_TW, Language::EN};  // LanguagePickerUi.cpp
constexpr ActionId kRowAction = 1;

Gray4Canvas* g_canvas = nullptr;
ui::DirtyList* g_dirty = nullptr;
TtfEpdFont* g_fonts[3] = {};
EpdFontFamily* g_families[3] = {};
InkTarget* g_target = nullptr;
InteractionBuffer<16>* g_hits = nullptr;
char g_report[200];

int indexOf(Language l) {
  for (int i = 0; i < 3; ++i)
    if (kLanguages[i] == l) return i;
  return 0;
}

bool loadFonts() {
  const uint32_t uiLen = static_cast<uint32_t>(bobo_ui_font_ttf_end - bobo_ui_font_ttf);
  const uint32_t cjkLen = static_cast<uint32_t>(bobo_cjk_font_ttf_end - bobo_cjk_font_ttf);
  for (int i = 0; i < 3; ++i) {
    auto* f = new (std::nothrow) TtfEpdFont();
    if (!f) return false;
    f->addResidentSource(TtfEpdFont::Regular, bobo_ui_font_ttf, uiLen);
    // bobo_cjk_font_ttf (an alias of BoBoSerifSC-Base) stands in for the SD-card system font (BuiltinFonts.cpp
    // setUiSystemFallback: chain slot 0, same scale, regular only).
    f->addChainResidentSource(0, TtfEpdFont::Regular, bobo_cjk_font_ttf, cjkLen);
    f->setChainSlot(0, 1000, /*latinFirst=*/false, /*regularOnly=*/true);
    const uint64_t t0 = os::now_us();
    if (!f->load(kFaces[i].pointSize, /*twoBit=*/false, kFaces[i].cacheBytes, kFaces[i].maxGlyphs, /*fourBit=*/true)) {
      BOBO_LOGE(kTag, "TtfEpdFont load %u pt failed", static_cast<unsigned>(kFaces[i].pointSize));
      return false;
    }
    g_fonts[i] = f;
    g_families[i] = new (std::nothrow) EpdFontFamily(f->regularFamily());
    BOBO_LOGI(kTag, "UI face %u pt: line %d px, load %lu ms", static_cast<unsigned>(kFaces[i].pointSize),
              g_families[i]->getData()->advanceY, static_cast<unsigned long>((os::now_us() - t0) / 1000));
  }
  return true;
}

DeviceContext device() {
  DeviceContext d;
  d.width = static_cast<int16_t>(g_canvas->width());
  d.height = static_cast<int16_t>(g_canvas->height());
  d.hasTouch = true;
  d.hasButtons = true;
  d.minTouchSize = 64;
  return d;
}

// The whole page, through FreeInkUI. `input` routes a tap through the same interaction table.
ActionEvent layout(const InputSnapshot& input) {
  const DeviceContext dev = device();
  Frame<16> frame(*g_target, dev, input, *g_hits);
  const int16_t W = dev.width;
  g_target->fill(Rect{0, 0, W, dev.height}, Paint::solid(Color::White));

  HeaderProps hp;
  hp.title = tr(STR_LANGUAGE);
  hp.titleText.font = FONT_SLOT_TITLE;
  hp.titleText.align = TextAlign::Center;
  hp.centered = true;
  hp.borderEdges = EdgeBottom;
  hp.sidePadding = 32;
  header(frame, Rect{0, 0, W, 128}, hp);

  TextStyle prompt;
  prompt.font = FONT_SLOT_SMALL;
  prompt.align = TextAlign::Center;
  prompt.color = Color::DarkGray;
  int16_t y = 128 + 28;
  g_target->text(Rect{32, y, static_cast<int16_t>(W - 64), g_target->lineHeight(FONT_SLOT_SMALL)},
                 tr(STR_GUIDE_LANGUAGE_PROMPT), prompt);
  y = static_cast<int16_t>(y + g_target->lineHeight(FONT_SLOT_SMALL) + 28);

  ListItem items[3];
  for (int i = 0; i < 3; ++i) {
    items[i].label = I18N.getLanguageName(kLanguages[i]);
    items[i].actionValue = static_cast<int16_t>(i);
  }
  ListProps lp;
  lp.items = items;
  lp.count = 3;
  lp.selectedIndex = static_cast<int16_t>(indexOf(I18N.getLanguage()));
  lp.action = kRowAction;
  lp.labelText.font = FONT_SLOT_TITLE;
  lp.rowStyles = defaultListRowStyles();
  lp.rowHeight = 120;
  lp.separatorPaint = Paint::solid(Color::LightGray);
  lp.sidePadding = 24;
  lp.selectionMarker = SelectionMarker::Triangle;
  lp.scrollIndicator = false;
  list(frame, Rect{24, y, static_cast<int16_t>(W - 48), 3 * 120}, lp);

  TextStyle foot;
  foot.font = FONT_SLOT_SMALL;
  foot.align = TextAlign::Center;
  foot.color = Color::DarkGray;
  foot.maxLines = 3;
  g_target->text(Rect{32, static_cast<int16_t>(dev.height - 200), static_cast<int16_t>(W - 64), 180},
                 "SF32LB57 · BoBo FreeInkUI + I18n + TtfEpdFont (BoBoSerifSC) · 侧键 ↑/↓ 选择，点一行，电源键返回", foot);
  return frame.finish();
}

void choose(int index) {
  index = std::clamp(index, 0, 2);
  I18N.setLanguage(kLanguages[index]);
}

}  // namespace

bool begin(Gray4Canvas* canvas, ui::DirtyList* dirty) {
  if (g_target) return true;
  g_canvas = canvas;
  g_dirty = dirty;
  const auto ps0 = mem::stats(mem::Psram), sr0 = mem::stats(mem::Internal);
  const uint64_t t0 = os::now_us();
  if (!loadFonts()) return false;
  g_hits = new (std::nothrow) InteractionBuffer<16>();
  g_target = new (std::nothrow) InkTarget(*canvas, *dirty);
  if (!g_hits || !g_target) return false;
  for (int i = 0; i < 3; ++i) g_target->setFont(static_cast<FontId>(i), g_families[i]);
  const auto ps1 = mem::stats(mem::Psram), sr1 = mem::stats(mem::Internal);
  BOBO_LOGI(kTag, "fonts ready in %lu ms: PSRAM -%u B, SRAM -%u B", static_cast<unsigned long>((os::now_us() - t0) / 1000),
            static_cast<unsigned>(ps0.free - ps1.free), static_cast<unsigned>(sr0.free - sr1.free));
  return true;
}

void render() {
  if (!g_target) return;
  const uint32_t g0 = g_target->glyphsDrawn();
  const uint64_t t0 = os::now_us();
  layout(InputSnapshot{});
  const uint32_t ms = static_cast<uint32_t>((os::now_us() - t0) / 1000);
  const auto ps = mem::stats(mem::Psram);
  snprintf(g_report, sizeof(g_report), "lang=%s render_ms=%lu glyphs=%lu psram_free=%u rects=%u",
           I18N.getLanguageName(I18N.getLanguage()), static_cast<unsigned long>(ms),
           static_cast<unsigned long>(g_target->glyphsDrawn() - g0), static_cast<unsigned>(ps.free),
           static_cast<unsigned>(g_dirty->size()));
  BOBO_LOGI(kTag, "%s", g_report);
}

Result onGesture(const shell::Gesture& g) {
  using G = shell::Gesture::Type;
  const int cur = indexOf(I18N.getLanguage());
  switch (g.type) {
    case G::KeyPress:
      if (g.key == shell::Key::Power) return Result::Exit;
      if (g.key == shell::Key::Up || g.key == shell::Key::Down) {
        choose(cur + (g.key == shell::Key::Up ? -1 : 1));
        return indexOf(I18N.getLanguage()) == cur ? Result::None : Result::Redraw;
      }
      return Result::None;
    case G::KeyLong:
    case G::Back:
      return Result::Exit;
    case G::Tap: {
      InputSnapshot in;
      in.touchReleased = true;
      in.touchX = static_cast<int16_t>(g.x);
      in.touchY = static_cast<int16_t>(g.y);
      // Route through FreeInkUI's interaction table of the screen as drawn (same layout pass).
      const ActionEvent ev = layout(in);
      g_dirty->clear();
      if (ev && ev.action == kRowAction) {
        BOBO_LOGI(kTag, "tap %d,%d -> row %d", g.x, g.y, ev.value);
        if (ev.value != cur) {
          choose(ev.value);
          return Result::Redraw;
        }
      }
      return Result::None;
    }
    default:
      return Result::None;
  }
}

const char* lastReport() { return g_report; }

}  // namespace bobo::uispike
