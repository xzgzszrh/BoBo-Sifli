// bobo-sifli STEP9 (port step 9, apps on SiFli): console for BoBo's app platform on the SF32LB57.
//
//   bobo_apps install        copy the test apps linked into the image (apps_blob_sifli.cpp) to the TF card's
//                            side-load folder /apps/<id>/ - BoBo's AppRegistry imports them into /.bobo/apps on its
//                            next scan, exactly as for folders copied there over USB (AppRegistry.cpp importSideloaded)
//   bobo_apps ls             the registry as the 应用 tab sees it (rescans: imports side-loaded folders)
//   bobo_apps run <id>       open the app as the 应用 tab does (apps::makeAppActivity -> LuaAppActivity / ElfAppActivity)
//                            on the UI loop; the launch counts as an input edge, so the first refresh after it prints
//                            BOBO_LAT ... ev->visible = launch -> first app frame on the glass
//   bobo_apps stat           SRAM / PSRAM heap levels + the light-app VM arena (rt_memheap, incl. block headers)
//   bobo_apps home           back to BoBo Home (activityManager.goHome)
// Everything that touches BoBo's objects runs on the UI loop (pollAppsConsole, called from bobo_app_sifli.cpp).
#include <HalDisplay.h>
#include <bobo/input.h>
#include <bobo/mem.h>
#include <bobo/os.h>
#include <bobo/storage.h>
#include <finsh.h>
#include <multi_heap.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "MappedInputManager.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "apps/AppLauncher.h"
#include "apps/AppRegistry.h"
#include "bobo_app_sifli.h"
#include "multi_heap_sifli.h"

extern GfxRenderer renderer;
extern MappedInputManager mappedInputManager;
extern "C" const uint8_t bobo_step9_apps[];
extern "C" const uint8_t bobo_step9_apps_end[];

namespace bobo::app_sifli {
extern volatile sifli_multi_heap* g_lastArena;
extern volatile size_t g_lastArenaPool;
extern volatile size_t g_luaSplitTestMax;
}  // namespace bobo::app_sifli

namespace {
constexpr const char* kSideload = "/apps";

enum class Req : uint8_t { None, Ls, Run, Home, Rescan };
volatile Req g_req = Req::None;
char g_reqId[48];

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

void memLine(const char* when) {
  const auto in = bobo::mem::stats(bobo::mem::Internal), ps = bobo::mem::stats(bobo::mem::Psram);
  rt_kprintf("BOBO_APPS_MEM %s t=%lu sram free=%u min=%u largest=%u | psram free=%u min=%u largest=%u\n", when,
             static_cast<unsigned long>(rt_tick_get()), static_cast<unsigned>(in.free),
             static_cast<unsigned>(in.minFree), static_cast<unsigned>(bobo::mem::largest_free_block(bobo::mem::Internal)),
             static_cast<unsigned>(ps.free), static_cast<unsigned>(ps.minFree),
             static_cast<unsigned>(bobo::mem::largest_free_block(bobo::mem::Psram)));
}

void arenaLine() {
  auto* a = const_cast<sifli_multi_heap*>(bobo::app_sifli::g_lastArena);
  if (!a) {
    rt_kprintf("BOBO_APPS_ARENA none\n");
    return;
  }
  // Valid only while the arena is alive (LuaAppActivity frees it when the app ends): print the numbers taken now.
  // A split arena (multi_heap_create_split) is several pieces: the sums, and the piece count.
  size_t pool = 0, avail = 0, peak = 0;
  int pieces = 0;
  for (const sifli_multi_heap* h = a; h; h = h->next, ++pieces) {
    pool += h->heap.pool_size;
    avail += h->heap.available_size;
    peak += h->heap.max_used_size;
  }
  rt_kprintf("BOBO_APPS_ARENA pool=%u available=%u used=%u peak_used=%u pieces=%d (rt_memheap, block headers incl.)\n",
             static_cast<unsigned>(pool), static_cast<unsigned>(avail), static_cast<unsigned>(pool - avail),
             static_cast<unsigned>(peak), pieces);
}

bool install() {
  const uint8_t* p = bobo_step9_apps;
  const uint8_t* end = bobo_step9_apps_end;
  if (end - p < 8 || memcmp(p, "BAPP", 4) != 0) {
    rt_kprintf("BOBO_APPS install: no app blob in this image\n");
    return false;
  }
  const uint32_t n = rd32(p + 4);
  p += 8;
  uint32_t files = 0, bytes = 0;
  bool ok = true;
  for (uint32_t i = 0; i < n; ++i) {
    char id[48], name[64];
    const uint16_t il = rd16(p);
    if (il >= sizeof(id)) return false;
    memcpy(id, p + 2, il);
    id[il] = 0;
    p += 2 + il;
    const uint16_t nl = rd16(p);
    if (nl >= sizeof(name)) return false;
    memcpy(name, p + 2, nl);
    name[nl] = 0;
    p += 2 + nl;
    const uint32_t size = rd32(p);
    p += 4;
    if (p + size > end) return false;
    const std::string dir = std::string(kSideload) + "/" + id;
    const std::string path = dir + "/" + name;
    bobo::storage::ensureDirectoryExists(dir.c_str());
    bobo::storage::File f;
    bool w = bobo::storage::openFileForWrite("APPS", path.c_str(), f);
    if (w) {
      size_t done = 0;
      while (done < size) {
        const size_t k = f.write(p + done, size - done);
        if (k == 0) break;
        done += k;
      }
      w = done == size;
      w = f.close() && w;
    }
    rt_kprintf("BOBO_APPS install %s %u B %s\n", path.c_str(), static_cast<unsigned>(size), w ? "ok" : "FAILED");
    ok = ok && w;
    ++files;
    bytes += size;
    p += size;
    p += (4 - (reinterpret_cast<uintptr_t>(p) & 3)) & 3;
  }
  rt_kprintf("BOBO_APPS install done files=%lu bytes=%lu %s\n", static_cast<unsigned long>(files),
             static_cast<unsigned long>(bytes), ok ? "ok" : "FAILED");
  return ok;
}

void listApps() {
  apps::registry().invalidate();
  const auto& list = apps::registry().list();
  for (const auto& a : list) {
    if (a.builtin != apps::Builtin::None) continue;
    rt_kprintf("BOBO_APPS app id=%s version=%s lua=%d elf=%d ui=%d icon=%d\n", a.id.c_str(), a.version.c_str(),
               a.hasLua ? 1 : 0, a.hasElf ? 1 : 0, a.hasUi ? 1 : 0, a.hasIcon ? 1 : 0);
  }
  rt_kprintf("BOBO_APPS ls done (%u entries incl. built-ins)\n", static_cast<unsigned>(list.size()));
}

void runApp(const char* id) {
  const uint32_t t0 = rt_tick_get();
  apps::registry().invalidate();
  const apps::AppInfo* info = apps::registry().find(id);
  if (!info) {
    rt_kprintf("BOBO_APPS run %s: not installed (bobo_apps install, then ls)\n", id);
    return;
  }
  memLine("before-launch");
  // The launch is the "input edge" of the next refresh: BOBO_LAT ev->visible = launch -> first frame visible.
  bobo::input::Event e;
  e.tMs = t0;
  e.kind = bobo::input::Kind::Key;
  e.action = bobo::input::Action::Press;
  e.flags = bobo::input::kInjected;
  bobo::app_sifli::noteInputEdge(e);
  auto act = apps::makeAppActivity(*info, renderer, mappedInputManager);
  if (!act) {
    rt_kprintf("BOBO_APPS run %s: no activity\n", id);
    return;
  }
  const uint32_t t1 = rt_tick_get();
  activityManager.pushActivity(std::move(act));
  rt_kprintf("BOBO_APPS run %s lua=%d elf=%d t0=%lu registry+make=%lu ms push=%lu ms\n", id, info->hasLua ? 1 : 0,
             info->hasElf ? 1 : 0, static_cast<unsigned long>(t0), static_cast<unsigned long>(t1 - t0),
             static_cast<unsigned long>(rt_tick_get() - t1));
}

void bobo_apps(int argc, char** argv) {
  const char* cmd = argc > 1 ? argv[1] : "";
  if (!strcmp(cmd, "install")) {
    install();
    g_req = Req::Rescan;
  } else if (!strcmp(cmd, "ls")) {
    g_req = Req::Ls;
  } else if (!strcmp(cmd, "run") && argc > 2 && strlen(argv[2]) < sizeof(g_reqId)) {
    strcpy(g_reqId, argv[2]);
    g_req = Req::Run;
  } else if (!strcmp(cmd, "home")) {
    g_req = Req::Home;
  } else if (!strcmp(cmd, "stat")) {
    memLine("now");
    arenaLine();
  } else if (!strcmp(cmd, "split") && argc > 2) {
    // Test (2.5.5 LUA1): the light-app heap in pieces of at most <KB> (0 = normal: one block when there is one).
    bobo::app_sifli::g_luaSplitTestMax = static_cast<size_t>(strtoul(argv[2], nullptr, 10)) * 1024u;
    rt_kprintf("BOBO_APPS split max=%u B\n", static_cast<unsigned>(bobo::app_sifli::g_luaSplitTestMax));
  } else {
    rt_kprintf("usage: bobo_apps install | ls | run <id> | stat | home | split <KB>\n");
  }
}
MSH_CMD_EXPORT(bobo_apps, STEP9 apps: install | ls | run <id> | stat | home | split <KB>);
}  // namespace

namespace bobo::app_sifli {
void pollAppsConsole() {
  const Req r = g_req;
  if (r == Req::None) return;
  g_req = Req::None;
  switch (r) {
    case Req::Ls:
      listApps();
      break;
    case Req::Run:
      runApp(g_reqId);
      break;
    case Req::Home:
      activityManager.goHome();
      rt_kprintf("BOBO_APPS home\n");
      break;
    case Req::Rescan:
      apps::registry().invalidate();
      break;
    default:
      break;
  }
}
}  // namespace bobo::app_sifli
