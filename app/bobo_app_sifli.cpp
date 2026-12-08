// bobo-sifli SF-M6: BoBo's entry on the SF32LB57 - what src/main.cpp's globals, setup() and loop() are on ESP32,
// for the parts that exist on SiFli today (no Wi-Fi/cloud, audio, camera, deep sleep yet: those calls are left
// out here, the screens that need them come from libbobo_unported.a). Everything it drives is BoBo's shared
// code from the feature/port snapshot, unchanged: CrossPointSettings/State, RecentBooks, I18n, GfxRenderer,
// fonts, MappedInputManager, ActivityManager, HomeActivity ...
//
// Loop: event-driven (BOBO_EVENT_LOOP's intent, step 5): one loop() pass, then bobo::input::poll() until the next
// deadline - an input event ends the wait at once, else <= 50 ms (10 ms while the screen asks for speed).
// SiFli policy on the event path: a raw key press / touch-down powers the panel up (bobo::display::prepare) so the
// ~50 ms TPS65185 start overlaps BoBo's own input handling and rendering.
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalPowerManager.h>
#include <HalSystem.h>
#include <HalTiltSensor.h>
#include <I18n.h>
#include <Logging.h>
#include <bobo/display.h>
#include <bobo/input.h>
#include <bobo/mem.h>
#include <bobo/os.h>
#include <bobo/storage.h>
#include <finsh.h>
#include <rthw.h>
#include <rtthread.h>

#include "epd_memory.h"  // epd_app_psram_heap() (bobo_appstat reset)

#include "BuiltinFonts.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "NetworkStartup.h"
#include "WifiCredentialStore.h"
#include <TrustedTime.h>
#include "RecentBooksStore.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "sifli_hal.h"
#include <BoardConfig.h>
#include "SdCardFontSystem.h"
#include "activities/RenderLock.h"
#include "bobo_app.h"
#include "bobo_app_sifli.h"
#include "edge_nav_sifli.h"
#include "power_sifli.h"
#include "util/ButtonNavigator.h"
#include "util/Timezones.h"
#include "fonts/FontDownloadTask.h"
#include "activities/reader/EpubReaderActivity.h"
#include <SdPaths.h>

#include <string>
#include <vector>
// SF-INT: main.cpp loop()'s background work (see bobo_app_tick)
#include "activities/weread/WeReadDownloads.h"
#include "activities/weread/WeReadReadingSync.h"
#include "activities/weread/WeReadSession.h"
#include "ai/CapsuleQueue.h"
#include "network/BoBoCloud.h"
#include "activities/ai/CapsuleAskNotice.h"
#include "activities/settings/PowerSaverPromptActivity.h"
#include "activities/settings/UpdatePromptActivity.h"
#include "apps/InstallTaskRunner.h"
#include "pet/PetBridge.h"
#include "power/PowerSaver.h"
#include "planner/PlannerTable.h"
#include "poster/PosterSync.h"
#include "reading/ReadingStats.h"
#include "app/SharedApp.h"  // bobo-firmware src/app: the app-level steps both entries run

#include <cstring>

void bobo_app_sifli_poll_console();  // bobo_read (below): runs on the UI loop
extern "C" void bobo_wifi_boot_release(void);  // app/net/wifi_sifli.cpp

GfxRenderer renderer(display);
MappedInputManager mappedInputManager(bobo::input::device(), renderer);
ActivityManager activityManager(renderer, mappedInputManager);
FontDecompressor fontDecompressor;
SdCardFontSystem sdFontSystem;
FontCacheManager fontCacheManager(renderer.getFontMap(), renderer.getSdCardFonts(), renderer.getTtfFonts());

// main.cpp's restart helpers (SilentRestart.h): the RTC_NOINIT routing across a reboot is not on SiFli yet; the
// screens that ask for a heap-defragmenting restart (Wi-Fi ones) are not ported either. Logged, no reboot.
void silentRestart() { LOG_INF("MAIN", "silentRestart: not on SiFli (no reboot)"); }
void silentRestartToReader() { silentRestart(); }
void silentRestartToApps() { silentRestart(); }
void silentRestartToWeRead() { silentRestart(); }
void silentRestartToJoinNetwork() {}
// main.cpp's toggleFrontlight (the home button's double tap), unchanged.
void toggleFrontlight() {
  if (!Frontlight.present()) return;
  const bool lightOn = !Frontlight.isOn();
  Frontlight.setOn(lightOn);
  SETTINGS.frontlightOn = lightOn ? 1 : 0;
  SETTINGS.saveToFile();
  LOG_INF("LIGHT", "Frontlight toggled %s", lightOn ? "on" : "off");
}

namespace {
constexpr const char* kTag = "BOBO";
bool g_started = false;
uint32_t g_lastActivity = 0;

void logMem(const char* when);

// 2.5.5: a font download or upload cut short (power off, a reset, a crash during the install) leaves its staging
// folder (_dl_<family> / _up_<family>) on the card for good: only a later download of the same family removed it.
// At boot no font job runs, so every such folder is a leftover. An interrupted swap (FontInstaller::commitStaging:
// live -> _old_, _dl_ -> live, then _old_ removed) is settled the safe way: when the live folder is missing the
// previous, verified family comes back from _old_; otherwise _old_ is the old copy and goes. Live family folders
// (no prefix) are never touched.
void cleanFontStaging() {
  namespace st = bobo::storage;
  for (const char* root : {BOBO_SD_FONTS_HIDDEN, BOBO_SD_FONTS_VISIBLE}) {
    std::vector<std::string> names;
    {
      st::File d = st::open(root);
      if (!d || !d.isDirectory()) continue;
      for (st::File f = d.openNextFile(); f && names.size() < 64; f = d.openNextFile()) {
        if (!f.isDirectory()) continue;
        char name[64];
        f.getName(name, sizeof(name));
        if (!strncmp(name, "_old_", 5) || !strncmp(name, "_dl_", 4) || !strncmp(name, "_up_", 4)) names.emplace_back(name);
      }
    }
    for (const bool retiredPass : {true, false}) {  // _old_ first: it may still be the only copy of a family
      for (const auto& n : names) {
        const bool retired = n.compare(0, 5, "_old_") == 0;
        if (retired != retiredPass) continue;
        const std::string path = std::string(root) + "/" + n;
        if (retired) {
          const std::string live = std::string(root) + "/" + n.substr(5);
          if (!st::exists(live.c_str())) {
            const bool ok = st::rename(path.c_str(), live.c_str());
            rt_kprintf("BOBO_FONTS boot: %s restored as %s (interrupted install): %s\n", path.c_str(), live.c_str(),
                       ok ? "ok" : "FAILED");
            continue;
          }
        }
        const bool ok = st::removeDir(path.c_str());
        rt_kprintf("BOBO_FONTS boot: removed leftover %s: %s\n", path.c_str(), ok ? "ok" : "FAILED");
      }
    }
  }
}

void setupDisplayAndFonts() {
  display.begin(false);
  renderer.begin();
  // 2.5.5 MEM4: the fixed display memory - the grey page copy, its 1-bit page, the merge base, the layer scratch
  // (hal_display_sifli.cpp) and the reader's 4 bpp ink canvas (MEM3) - is taken now, while PSRAM is one block and
  // before the fonts load. Taken lazily, it lost to a large system font (the 完整版) and to a fragmented heap.
  bobo::app_sifli::reserveDisplayMemory();
  EpubReaderActivity::reserveInkCanvas(renderer);
  logMem("display reserved");
  activityManager.begin();
  if (!fontDecompressor.init()) LOG_ERR("MAIN", "Font decompressor init failed");
  fontCacheManager.setFontDecompressor(&fontDecompressor);
  renderer.setFontCacheManager(&fontCacheManager);
  registerBuiltinFonts(renderer);
  sdFontSystem.begin(renderer);
}

void logMem(const char* when) {
  const auto in = bobo::mem::stats(bobo::mem::Internal), ps = bobo::mem::stats(bobo::mem::Psram);
  rt_kprintf("BOBO_APP_MEM %s sram free=%u min=%u largest=%u | psram free=%u min=%u largest=%u\n", when,
             static_cast<unsigned>(in.free), static_cast<unsigned>(in.minFree),
             static_cast<unsigned>(bobo::mem::largest_free_block(bobo::mem::Internal)), static_cast<unsigned>(ps.free),
             static_cast<unsigned>(ps.minFree), static_cast<unsigned>(bobo::mem::largest_free_block(bobo::mem::Psram)));
}
}  // namespace

bool bobo_app_begin() {
  const uint32_t t0 = bobo::os::now_ms();
  logMem("before");
  bobo::input::begin();
  // 2.5.5 API 8 (ESP32 9035c6a9): the keys apps may borrow, once the input device has started (main.cpp).
  // On SiFli BoardButtonMap's Gyd7n6 entry: KEY2 = up (taps; its 0.5 s hold stays the AI key's capsule), KEY3 = down;
  // KEY1 (power, shared with Confirm) is never lent.
  mappedInputManager.configureAppLending(bobo::input::caps());
  bobo::app_sifli::edgeNavBegin();  // SF-INPUT (U13): the official firmware's edge gestures + release hint
  powerManager.begin();
  halTiltSensor.begin();
  halClock.begin();
  LOG_INF("MAIN", "Device: %s", BoardConfig::ACTIVE.name);
  HalSystem::begin();  // SF-GAPS: the crash record kept across a panic reset (app/gaps/hal_system_sifli.cpp)
  const bool rebootedFromPanic = HalSystem::isRebootFromPanic();
  bobo::storage::begin();
  // Shared (bobo-firmware app/SharedApp.h): a pending 恢复出厂 / 格式化 asked for before this restart, before anything
  // opens a file (until the unified build the job was stored, the device restarted and nothing ran it).
  bobo::app::runPendingCardJobs();
  if (!bobo::storage::ready()) LOG_ERR("MAIN", "SD card not ready: settings and library off the card are missing");
  // SF-INT: per-chip identity - the card's obfuscated values move from the old fixed key once, before any store
  // (wifi.json, settings.json, app state ...) reads them (app/identity_sifli.cpp).
  if (bobo::storage::ready()) bobo::app_sifli::migrateIdentity();
  if (bobo::storage::ready()) HalSystem::checkPanic();  // main.cpp: /crash_report.txt + .json on the card
  if (bobo::storage::ready()) cleanFontStaging();       // 2.5.5: leftovers of cut-short font installs
  APP_STATE.loadFromFile();
  SETTINGS.loadFromFile();
  timezones::applyToClock();
  RECENT_BOOKS.loadFromFile();
  I18N.setLanguage(static_cast<Language>(SETTINGS.language));
  WIFI_STORE.loadFromFile();  // SF-NET: saved networks (the card, as on ESP32)
  ButtonNavigator::setMappedInputManager(mappedInputManager);
  // Shared: 微信读书's install state and account (weread::installed() gates its screens), the trusted clock floor and
  // its seed from the RTC (the clock right after a power-off, before SNTP).
  bobo::app::afterStoresLoaded();
  // main.cpp setup(): the light comes back on at boot when it was on and "restore light on wake" is set.
  Frontlight.begin(SETTINGS.frontlightBrightness, SETTINGS.frontlightWarmth,
                   SETTINGS.frontlightOn != 0 && SETTINGS.frontlightRestoreOnWake != 0);
  const uint32_t t1 = bobo::os::now_ms();
  setupDisplayAndFonts();
  const uint32_t t2 = bobo::os::now_ms();
  LOG_INF("MAIN", "Starting BoBo version " CROSSPOINT_VERSION " on SiFli (settings %lu ms, display+fonts %lu ms)",
          static_cast<unsigned long>(t1 - t0), static_cast<unsigned long>(t2 - t1));
  bobo::app::beforeFirstScreen();
  if (rebootedFromPanic) {
    activityManager.goToCrashReport();  // main.cpp: after a panic the crash report opens instead of Home
  } else {
    // Shared first screen: the first-boot guide, the system-font gate, the book that was open at power-off, else
    // Home with a clean first refresh (as before).
    bobo::app::FirstScreen first;
    first.wakeRefresh = true;
    bobo::app::routeFirstScreen(mappedInputManager, renderer, first);
  }
  // The first paint lands before the image is confirmed (markValid): Home on the glass = a healthy start.
  activityManager.requestUpdateAndWait();
  bobo::input::update();
  g_started = true;
  g_lastActivity = bobo::os::now_ms();
  rt_kprintf("BOBO_APP home_on_glass_ms=%lu (from bobo_app_begin)\n",
             static_cast<unsigned long>(bobo::os::now_ms() - t0));
  logMem("home");
  bobo::app_sifli::cardNoticeAtStart();  // SF-USERFIX: no card / unreadable card -> a dialog over Home
  bobo_wifi_boot_release();  // SF-NET: the Wi-Fi module's probe and driver start were held back until now
  return true;
}

// Wait for input (or the deadline); hand every event to the frame layer for the next pass.
static void waitForInput(uint32_t wait) {
  const uint32_t sample = bobo::input::nextSampleMs();
  if (sample < wait) wait = sample;
  bobo::input::Event e;
  if (bobo::input::poll(e, wait)) {
    do {
      if (!(e.flags & bobo::input::kDerived)) {
        const bool edge = e.action == bobo::input::Action::Press || e.action == bobo::input::Action::Release ||
                          e.action == bobo::input::Action::Down || e.action == bobo::input::Action::Up;
        if (edge) bobo::app_sifli::noteInputEdge(e);
        if (edge) bobo::app_sifli::powerNoteEdge(e);  // SF-PWR: KEY1 wake -> key event latency
        if (e.action == bobo::input::Action::Press || e.action == bobo::input::Action::Down)
          bobo::display::prepare(bobo::display::Waveform::Ui);
      }
      bobo::input::dispatch(e);
    } while (bobo::input::poll(e, 0));
  }
}

void bobo_app_tick() {
  if (!g_started) {
    bobo::os::sleep_ms(50);
    return;
  }
  if (bobo::app_sifli::powerLockedTick()) return;  // SF-PWR: T2 - waits for the wake key (DEEP meanwhile)
  // SF-INPUT (U11): KEY1 short = lock on this board (power_sifli.cpp effectiveShortPwrBtn: 忽略 acts as 锁屏).
  bobo::input::setSharedConfirmPowerShortPressEmitsPower(bobo::app_sifli::powerShortPressLocks());
  mappedInputManager.updateWithPlaybackButtons(0, false);
  if (activityManager.requiresExclusiveStorageLoop()) {
    // USB 磁盘 handed the raw SD card to the host: only the activity runs - no background service, sleep decision or
    // shortcut may touch the card's filesystem meanwhile (main.cpp loop() on ESP32). The activity times the handoff
    // out; the device stays awake (it is on USB power).
    bobo::app_sifli::powerNoteActivity();
    activityManager.loop();
    bobo::display::sifli::tick(rt_tick_get());  // a key's early panel power-up is released when no refresh follows
    waitForInput(activityManager.preventAutoSleep() ? 10 : 50);
    return;
  }
  bobo::app::tickMedia();  // shared: media focus back after a voice chat or a capsule recording
  const bool userInput =
      bobo::input::wasAnyPressed() || bobo::input::wasAnyReleased() || bobo::input::wasTouchActivity();
  if (userInput) {
    HalDisplay::noteInput();
    g_lastActivity = bobo::os::now_ms();
  }
  // Shared: 番茄钟 (a phase that just ended keeps the device up a full timeout) and 最近应用, before the sleep decision.
  if (bobo::app::tickServices(renderer)) bobo::app_sifli::powerNoteActivity();
  // SF-PWR: main.cpp loop()'s sleep part (power_sifli.cpp); false = one of its early returns (wake-press release,
  // screenshot chord, lock / power-off) - the queue is still drained so the frame layer sees the key go up.
  if (!bobo::app_sifli::powerBeforeActivity(userInput)) {
    bobo::input::Event ev;
    if (!bobo::app_sifli::powerLocked() && bobo::input::poll(ev, 10)) {
      do bobo::input::dispatch(ev);
      while (bobo::input::poll(ev, 0));
    }
    return;
  }
  bobo::app_sifli::edgeNavService();  // SF-INPUT (U13): the edge hint on / off the glass, a released Back / Home
  timezones::tick();
  // main.cpp loop(): font downloads run on a worker (fonts/FontDownloadTask); their install step - the family's open
  // handles released, the staged files moved into place, the registry and the system-font fallback refreshed - runs
  // HERE on the main task, as do the system font's background styles. Without this call (until 2.5.5) a download
  // ended in Committing and the 字体库 page stayed on 正在安装 for good (Back is ignored while installing).
  fontdl::tick(renderer);
  bobo_app_sifli_poll_console();
  bobo::app_sifli::pollCardEvents();  // SF-USERFIX: TF hot-plug (app/card_ui_sifli.cpp)
  // Shared (bobo-firmware app/SharedApp.h, ESP32's order): capsule uploads, the planner table, the BoBo Cloud check-in
  // window (both held while the 微信读书 app has the network), the 画报 sync, the notices and prompts over the page in
  // front (apps to install again, a new release, 超省电模式, BoBo's capsule question, an old WeRead Skill key), the
  // pet's signals. A capsule question keeps the device up.
  if (bobo::app::tickBeforeActivity(renderer, mappedInputManager)) bobo::app_sifli::powerNoteActivity();
  activityManager.loop();
  // onEnter() may have handed the card to the USB host during this very pass (main.cpp: the same return).
  if (activityManager.requiresExclusiveStorageLoop()) return;
  // Shared: 微信读书's downloads and position sync, 阅读统计, the app install task, the status caption.
  bobo::app::tickAfterActivity(renderer, userInput);
  bobo::display::sifli::tick(rt_tick_get());
  // Shared (app/SharedApp.h): Wi-Fi on demand - 超省电模式, the radio (leases bring it up, it lingers after the last
  // one, then the module is powered down: app/net/wifi_sifli.cpp), 微信读书's pages lease in online mode, 一直连接.
  bobo::app::tickNetwork();

  bool fast = false;
  {
    RenderLock lock(RenderLock::Mode::Try);
    fast = !lock.ownsLock() || activityManager.skipLoopDelay();
    if (lock.ownsLock()) bobo::app_sifli::flushOrphanGrayBase(rt_tick_get());
  }
  waitForInput(fast ? 10 : bobo::app_sifli::powerIdleWait(50));  // SF-PWR: longer once idle (LIGHT sleep)
}

void bobo_app_suspend() {
  if (!g_started) return;
  bobo::display::waitIdle();
}

bool bobo_app_resume() {
  if (!g_started) return false;
  bobo::app_sifli::forceFullNextRefresh();  // the glass shows the dev screen (Gray4): repaint every pixel
  activityManager.requestUpdate(true);
  return true;
}

// Console (measurements): open a book in BoBo's reader from the UI loop - the last one read by default.
namespace {
char g_openPath[256];
volatile bool g_openPending = false;
}  // namespace

void bobo_net_poll_ui();  // app/net_cmds_sifli.cpp: bobo_net ui (opens the Wi-Fi pages on this loop)
void bobo_voice_poll_ui();  // app/voice_cmds_sifli.cpp: bobo_voice (CMD:VOICE on this loop)
void bobo_btusb_poll_ui();  // app/btusb_sifli.cpp: bobo_usb drive (BoBo's USB drive screen)
void bobo_gaps_poll_ui();   // app/gaps/gaps_cmds_sifli.cpp: bobo_gaps transfer|about (SF-GAPS)
void bobo_arc_poll_ui();  // app/arc_cmds_sifli.cpp: bobo_arcset (ARC-MENU test: the 快捷菜单 settings page)
void bobo_media_poll_ui();  // app/media/media_cmds_sifli.cpp: bobo_media huabao|picker (SF-MEDIA)
void bobo_anim_poll_ui();   // app/anim_sifli.cpp: bobo_anim ball|bars|slide (fast black/white animation demos)
void bobo_app_sifli_poll_console() {
  bobo_anim_poll_ui();
  bobo::app_sifli::pollAaConsole();
  bobo_net_poll_ui();
  bobo_voice_poll_ui();
  bobo_btusb_poll_ui();
  bobo_gaps_poll_ui();
  bobo_arc_poll_ui();
  bobo_media_poll_ui();
  bobo::app_sifli::pollAppsConsole();  // STEP9: bobo_apps (app/apps/apps_sifli.cpp)
  if (!g_openPending) return;
  g_openPending = false;
  activityManager.goToReader(std::string(g_openPath));
}

static void bobo_read(int argc, char** argv) {
  std::string path = argc > 1 ? argv[1] : APP_STATE.openEpubPath;
  if (path.empty() && !RECENT_BOOKS.getBooks().empty()) path = RECENT_BOOKS.getBooks().front().path;
  if (path.empty() || path.size() >= sizeof(g_openPath)) {
    rt_kprintf("usage: bobo_read [path] (no last book)\n");
    return;
  }
  memcpy(g_openPath, path.c_str(), path.size() + 1);
  g_openPending = true;
  rt_kprintf("BOBO_APP open %s\n", g_openPath);
}
MSH_CMD_EXPORT(bobo_read, open a book in the reader: bobo_read [path] (default: the last one));

// Console: memory / where BoBo is. `bobo_appstat reset` (SF-USERFIX, SRAM budget): starts a new low-water window -
// the SRAM system heap's and the PSRAM heap's max_used_size are set to what is used now (memheap only raises it), so
// the `min=` of the next `bobo_appstat` is the peak of the steps in between (Wi-Fi join, a library scan, USB drive).
static void resetLowWater(struct rt_memheap* h) {
  if (!h) return;
  const rt_base_t level = rt_hw_interrupt_disable();
  h->max_used_size = h->pool_size - h->available_size;
  rt_hw_interrupt_enable(level);
}
static void bobo_appstat(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "reset")) {
    resetLowWater(reinterpret_cast<struct rt_memheap*>(rt_object_find("heap", RT_Object_Class_MemHeap)));
    resetLowWater(epd_app_psram_heap());
    rt_kprintf("BOBO_APP_MEM low-water window reset\n");
  }
  logMem("now");
  rt_kprintf("BOBO_APP started=%d home_visible=%d reader=%d\n", g_started ? 1 : 0,
             g_started && activityManager.isHomeVisible() ? 1 : 0, g_started && activityManager.isReaderActivity() ? 1 : 0);
}
MSH_CMD_EXPORT(bobo_appstat, BoBo app memory and state);
