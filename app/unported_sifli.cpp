// bobo-sifli SF-M6: what the generated stubs of libbobo_unported.a call (tools/m6_stubs.py, app/gen/unported_stubs.S).
// BoBo's linked screens reference functions from sources that do not compile on SiFli yet (network, audio, ...);
// each such function is a stub that lands here: it logs its (mangled) name once and returns 0. An unported
// screen (a constructor of a class named ...Activity) becomes UnportedActivity in place: a message, Back leaves.
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <bobo/os.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>

#include "MappedInputManager.h"
#include "activities/Activity.h"
#include "components/UITheme.h"

extern GfxRenderer renderer;
extern MappedInputManager mappedInputManager;

namespace {

uint32_t g_seen[32];  // 24 call stubs + the virtual one today (gen/unported_stubs.S); past 32 a stub just logs again
unsigned g_seenCount = 0;
uint32_t g_calls = 0;

uint32_t hashOf(const char* s) {
  uint32_t h = 2166136261u;
  while (*s) h = (h ^ static_cast<uint8_t>(*s++)) * 16777619u;
  return h;
}

bool firstTime(const char* name) {
  const uint32_t h = hashOf(name);
  for (unsigned i = 0; i < g_seenCount; ++i)
    if (g_seen[i] == h) return false;
  if (g_seenCount < sizeof(g_seen) / sizeof(g_seen[0])) g_seen[g_seenCount++] = h;
  return true;
}

// "_ZN4apps17AppDetailActivityC1E..." -> "AppDetailActivity" (the last name before the constructor tag).
std::string className(const char* mangled) {
  std::string last;
  const char* p = strncmp(mangled, "_ZN", 3) == 0 ? mangled + 3 : mangled;
  while (*p >= '0' && *p <= '9') {
    int n = 0;
    while (*p >= '0' && *p <= '9') n = n * 10 + (*p++ - '0');
    if (static_cast<int>(strnlen(p, n)) < n) break;
    last.assign(p, n);
    p += n;
  }
  return last.empty() ? std::string(mangled) : last;
}

// The screen's name for the message, outside the object (the object must stay exactly an Activity in size).
char g_unportedName[64];
uint32_t g_unportedSince = 0;

class UnportedActivity final : public Activity {
 public:
  // ::renderer, not renderer: inside a mem-initializer an unqualified name is looked up in the class first, and
  // Activity has a member `renderer` (GfxRenderer&) - SF-M6's `Activity(..., renderer, ...)` bound the base's reference
  // to that member itself, i.e. to whatever the fresh storage held. render() then ran GfxRenderer::clearScreen() with
  // this = garbage: v802 (LuaAppActivity, still a stub there; r0 = 0x00006b31) and v808 (AboutActivity; r0 = 0x00004a6d,
  // pc in GfxRenderer::clearScreen, main.elf addr2line) both died with "BOBO_FAULT exception on Activity" on the first
  // frame of any unported screen. (mappedInputManager has no member of that name: Activity's is mappedInput.)
  explicit UnportedActivity(std::string what) : Activity(std::move(what), ::renderer, ::mappedInputManager) {}
  void onEnter() override {
    Activity::onEnter();
    g_unportedSince = bobo::os::now_ms();
    requestUpdate();
  }
  void loop() override {
    // The tap / key that opened this screen may still be in flight: ignore input briefly.
    if (bobo::os::now_ms() - g_unportedSince < 600) return;
    if (mappedInput.wasBackGesture() || mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Power) ||
        mappedInput.wasPressed(MappedInputManager::Button::Up) || mappedInput.wasPressed(MappedInputManager::Button::Down)) {
      finish();
      return;
    }
    int x, y;
    if (mappedInput.wasScreenTapped(x, y)) finish();
  }
  void render(RenderLock&&) override {
    renderer.clearScreen();
    // "思澈版尚未移植: <screen>" - not ported to SiFli yet.
    char msg[112];
    snprintf(msg, sizeof(msg), "\xE6\x80\x9D\xE6\xBE\x88\xE7\x89\x88\xE5\xB0\x9A\xE6\x9C\xAA\xE7\xA7\xBB\xE6\xA4\x8D: %s",
             g_unportedName);
    GUI.drawPopup(renderer, msg);
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }
};

}  // namespace

extern "C" uint64_t bobo_unported_call(const char* name) {
  ++g_calls;
  if (firstTime(name)) rt_kprintf("BOBO_UNPORTED call %s\n", name);
  return 0;
}

extern "C" uint64_t bobo_unported_virtual() {
  ++g_calls;
  if (firstTime("<virtual>")) rt_kprintf("BOBO_UNPORTED virtual call through a stub vtable\n");
  return 0;
}

// A constructor of an unported screen: the storage new() made for it (>= sizeof(Activity)) gets an
// UnportedActivity, which adds no members to Activity.
extern "C" void* bobo_unported_activity(void* self, const char* name) {
  static_assert(sizeof(UnportedActivity) == sizeof(Activity), "UnportedActivity must fit any Activity's storage");
  const std::string cls = className(name);
  snprintf(g_unportedName, sizeof(g_unportedName), "%s", cls.c_str());
  rt_kprintf("BOBO_UNPORTED screen %s at %p (Activity %u B)\n", name, self, static_cast<unsigned>(sizeof(Activity)));
  new (self) UnportedActivity(cls);
  return self;
}

static void bobo_unported(int, char**) {
  rt_kprintf("BOBO_UNPORTED calls=%lu distinct=%u\n", static_cast<unsigned long>(g_calls), g_seenCount);
}
MSH_CMD_EXPORT(bobo_unported, calls into stubs of unported BoBo code);
