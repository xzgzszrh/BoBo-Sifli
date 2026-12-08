// bobo-sifli SF-USERFIX (11-23): what the user sees of the TF card on SiFli.
//   - At start, after Home is on the glass: no card / a card without a readable file system / a card that does not
//     answer -> one dialog saying so (ESP32 stops at a full-screen "SD card error"; SiFli keeps running so Wi-Fi,
//     settings and the USB drive stay usable). Never offers to format: the card is left exactly as it is.
//   - Hot-plug (hal/sifli/sd_mount.cpp): removed -> Home + a dialog; inserted and mounted -> everything BoBo keeps on
//     the card is read again as at start (identity guard, state, settings, recent books, Wi-Fi list, fonts) and Home
//     redraws its library - no restart; inserted but unreadable -> the same dialog as at start.
#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <I18n.h>
#include <Logging.h>
#include <TrustedTime.h>

#include <memory>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "RecentBooksStore.h"
#include "SdCardFontSystem.h"
#include "WifiCredentialStore.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "activities/util/ConfirmationActivity.h"
#include "reading/LibraryScanner.h"
#include "reading/library/LibraryBuilder.h"
#include "bobo_app_sifli.h"
#include "sifli_hal.h"
#include "util/Timezones.h"

extern GfxRenderer renderer;
extern MappedInputManager mappedInputManager;
extern SdCardFontSystem sdFontSystem;

namespace bobo::app_sifli {
namespace {

enum class Notice : uint8_t { None, NoCard, Unreadable, NoAnswer, Removed };
Notice g_pending = Notice::None;

void texts(Notice n, const char** heading, const char** body) {
  const bool zh = I18N.isChinese();
  switch (n) {
    case Notice::NoCard:
      *heading = zh ? "未检测到 TF 卡" : "No TF card";
      *body = zh ? "书库、设置和字体都在 TF 卡上。插入卡后会自动读取，不用重启。"
                 : "Your library, settings and fonts live on the TF card. Insert it and BoBo reads it at once - no "
                   "restart needed.";
      break;
    case Notice::Unreadable:
      *heading = zh ? "无法读取这张 TF 卡" : "This TF card can't be read";
      *body = zh ? "卡已插入，但没有找到可读取的 FAT32 / exFAT 分区。卡上的文件没有被改动，BoBo 不会格式化它。请在电脑上检查这张卡。"
                 : "A card is inserted, but it has no FAT32 / exFAT volume BoBo can read. Nothing on it was changed "
                   "and BoBo will not format it. Please check the card on a computer.";
      break;
    case Notice::NoAnswer:
      *heading = zh ? "TF 卡没有响应" : "The TF card does not answer";
      *body = zh ? "请取出卡，再重新插好。卡上的文件没有被改动。" : "Take the card out and insert it again. Nothing on it was changed.";
      break;
    default:
      *heading = zh ? "TF 卡已取出" : "TF card removed";
      *body = zh ? "书库和设置在卡上。插回卡后会自动恢复，不用重启。"
                 : "Your library and settings are on the card. Insert it again and BoBo picks them up - no restart "
                   "needed.";
      break;
  }
}

Notice noticeForState() {
  switch (bobo::fs::cardState()) {
    case bobo::fs::CardState::NoCard: return Notice::NoCard;
    case bobo::fs::CardState::Unreadable: return Notice::Unreadable;
    case bobo::fs::CardState::IoError: return Notice::NoAnswer;
    default: return Notice::None;
  }
}

// Everything bobo_app_begin() reads off the card, read again (a card was inserted).
void reloadCardStores() {
  const uint32_t t0 = rt_tick_get();
  migrateIdentity();
  APP_STATE.loadFromFile();
  SETTINGS.loadFromFile();
  timezones::applyToClock();
  RECENT_BOOKS.loadFromFile();
  I18N.setLanguage(static_cast<Language>(SETTINGS.language));
  WIFI_STORE.loadFromFile();
  Frontlight.setWarmth(SETTINGS.frontlightWarmth);
  Frontlight.setBrightness(SETTINGS.frontlightBrightness);
  {
    RenderLock lock;
    sdFontSystem.markRegistryDirty();
    sdFontSystem.refreshIfDirty();
    sdFontSystem.refreshSystemFallback(renderer);
  }
  // U18: the BoBo阅读 library follows the card: the index is marked stale (BoBo阅读 rescans when it opens) and a
  // background walk starts now (reading::LibraryScanner, its own task; false = one is already running).
  library::markLibraryIndexDirty();
  const bool scan = reading::LibraryScanner::instance().start();
  LOG_INF("CARD", "card stores read again in %lu ms; library scan %s", static_cast<unsigned long>(rt_tick_get() - t0),
          scan ? "started" : "already running");
}

}  // namespace

void cardNoticeAtStart() { g_pending = noticeForState(); }

void pollCardEvents() {
  switch (bobo::fs::takeCardEvent()) {
    case bobo::fs::CardEvent::Removed:
      LOG_INF("CARD", "TF card removed: Home");
      g_pending = Notice::Removed;
      activityManager.goHome(true);
      break;
    case bobo::fs::CardEvent::Inserted:
      LOG_INF("CARD", "TF card inserted and mounted: reading it");
      g_pending = Notice::None;
      reloadCardStores();
      activityManager.goHome(true);
      break;
    case bobo::fs::CardEvent::InsertedUnreadable:
      g_pending = noticeForState() == Notice::None ? Notice::Unreadable : noticeForState();
      activityManager.goHome(true);
      break;
    default:
      break;
  }
  // The dialog goes on top of Home once Home is up (a pending goHome replaces the stack first).
  if (g_pending != Notice::None && activityManager.isHomeVisible()) {
    const char* heading = "";
    const char* body = "";
    texts(g_pending, &heading, &body);
    g_pending = Notice::None;
    activityManager.pushActivity(std::make_unique<ConfirmationActivity>(renderer, mappedInputManager, heading, body));
  }
}

}  // namespace bobo::app_sifli
