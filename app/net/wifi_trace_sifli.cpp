// bobo-sifli SF-WIFI: join instrumentation (app/net/wifi_trace.h) and the bobo_wifi console.
// Nothing here prints an SSID, a passphrase or a BSSID: networks appear as a 16-bit hash, the passphrase never.
#include "wifi_trace.h"

#include <Logging.h>
#include <WiFi.h>
#include <WifiCredentialStore.h>
#include <bobo/mem.h>
#include <bobo/power.h>

#include <finsh.h>
#include <rtthread.h>

extern "C" void finsh_set_echo(rt_uint32_t echo);   // components/finsh/shell.c
extern "C" rt_uint32_t finsh_get_echo(void);

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "wlan_log.h"
#include "wlan_trace.h"

#include <NetworkStartup.h>
#include <wlan_mgnt.h>
#include <cctype>
#include <new>

extern "C" long list_thread(void);
extern "C" void bobo_wifi_report(void);
extern "C" void bobo_wifi_fastdhcp(int on, int delayMs);
extern "C" bool bobo_wifi_module_powered(void);
extern "C" unsigned bobo_wifi_closed_threads(void);
extern "C" uint32_t bobo_wifi_associated_ms(void);

namespace wifitrace {
namespace {
std::atomic<uint32_t> g_id{0};
std::atomic<uint32_t> g_t0{0};
std::atomic<bool> g_active{false};
std::atomic<int> g_level{1};
std::atomic<bool> g_pmIdle{false};
std::atomic<bool> g_keep{false};
std::atomic<uint32_t> g_preScan{0};
std::atomic<bool> g_direct{false};
std::atomic<int> g_rescans{1};
std::atomic<bool> g_reuse{true};
std::atomic<bool> g_reap{true};
std::atomic<bool> g_casefb{true};
std::atomic<int> g_cretry{1};
std::atomic<bool> g_async{true};
std::atomic<bool> g_probe{true};
std::atomic<int> g_m1abort{3};
std::atomic<bool> g_fallback{false};
std::atomic<uint32_t> g_radioUp{0};
wlan_trace_counters g_c0{};
bobo::power::sifli::Residency g_r0{};
unsigned g_logPass0 = 0, g_logDeny0 = 0;

uint32_t nowMs() { return static_cast<uint32_t>(rt_tick_get_millisecond()); }

void printMem(const char* tag) {
  const auto in = bobo::mem::stats(bobo::mem::Internal), ps = bobo::mem::stats(bobo::mem::Psram);
  const auto bat = bobo::power::battery();
  const auto r = bobo::power::sifli::residency();
  rt_kprintf("[WJ #%lu +%lu @%lu] %s: sram free=%u min=%u largest=%u | psram free=%u largest=%u | bat %u mV usb=%d "
             "pm auto=%u light n=%lu (+%lu) deep n=%lu (+%lu) | wifi pm=%s keep=%d\n",
             static_cast<unsigned long>(g_id.load()), static_cast<unsigned long>(sinceMs()),
             static_cast<unsigned long>(nowMs()), tag, static_cast<unsigned>(in.free),
             static_cast<unsigned>(in.minFree),
             static_cast<unsigned>(bobo::mem::largest_free_block(bobo::mem::Internal)),
             static_cast<unsigned>(ps.free), static_cast<unsigned>(bobo::mem::largest_free_block(bobo::mem::Psram)),
             static_cast<unsigned>(bat.mv), bat.usb ? 1 : 0, static_cast<unsigned>(bobo::power::sifli::autoMode()),
             static_cast<unsigned long>(r.lightCount), static_cast<unsigned long>(r.lightCount - g_r0.lightCount),
             static_cast<unsigned long>(r.deepCount), static_cast<unsigned long>(r.deepCount - g_r0.deepCount),
             g_pmIdle.load() ? "idle" : "light", g_keep.load() ? 1 : 0);
  wlan_trace_counters c{};
  wlan_trace_get(&c);
  unsigned pass = 0, deny = 0;
  wlan_log_counters(&pass, &deny);
  rt_kprintf("[WJ #%lu +%lu] %s: sdio req +%lu failed +%lu retried +%lu blocked +%lu | aic events +%lu sta drops +%lu "
             "| scans +%lu joins +%lu | aic log lines +%u, withheld +%u\n",
             static_cast<unsigned long>(g_id.load()), static_cast<unsigned long>(sinceMs()), tag,
             static_cast<unsigned long>(c.sdio_requests - g_c0.sdio_requests),
             static_cast<unsigned long>(c.sdio_failed - g_c0.sdio_failed),
             static_cast<unsigned long>(c.sdio_retried - g_c0.sdio_retried),
             static_cast<unsigned long>(c.sdio_blocked - g_c0.sdio_blocked),
             static_cast<unsigned long>(c.aic_events - g_c0.aic_events),
             static_cast<unsigned long>(c.sta_disconnects - g_c0.sta_disconnects),
             static_cast<unsigned long>(c.scans - g_c0.scans), static_cast<unsigned long>(c.joins - g_c0.joins),
             pass - g_logPass0, deny - g_logDeny0);
}
}  // namespace

uint16_t hash(const void* p, unsigned n) {
  uint32_t h = 2166136261u;
  const auto* b = static_cast<const uint8_t*>(p);
  for (unsigned i = 0; i < n; ++i) h = (h ^ b[i]) * 16777619u;
  return static_cast<uint16_t>(h ^ (h >> 16));
}

void begin(const char* what) {
  g_id.fetch_add(1);
  g_t0.store(nowMs());
  wlan_trace_get(&g_c0);
  g_r0 = bobo::power::sifli::residency();
  wlan_log_counters(&g_logPass0, &g_logDeny0);
  g_active.store(true);
  const rt_thread_t self = rt_thread_self();
  rt_kprintf("[WJ #%lu +0 @%lu] ---- %s (caller thread %.8s prio %d) radio %s, up for %lu ms, trace level %d\n",
             static_cast<unsigned long>(g_id.load()), static_cast<unsigned long>(nowMs()), what,
             self ? self->name : "?", self ? static_cast<int>(self->current_priority) : -1,
             bobo_wifi_module_powered() ? "powered" : "off",
             static_cast<unsigned long>(g_radioUp.load() ? nowMs() - g_radioUp.load() : 0), g_level.load());
  printMem("start");
  wlan_log_join_window(g_level.load() > 0);
}

uint32_t id() { return g_id.load(); }
uint32_t sinceMs() { return g_active.load() ? nowMs() - g_t0.load() : 0; }
bool active() { return g_active.load(); }

void line(const char* fmt, ...) {
  char buf[200];
  va_list ap;
  va_start(ap, fmt);
  rt_vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  rt_kprintf("[WJ #%lu +%lu @%lu] %s\n", static_cast<unsigned long>(g_id.load()), static_cast<unsigned long>(sinceMs()),
             static_cast<unsigned long>(nowMs()), buf);
}

void snapshot(const char* tag) { printMem(tag); }

void failure(const char* why) {
  line("FAILURE: %s", why);
  printMem("at failure");
  bobo_wifi_report();
  list_thread();
}

void end(bool ok, const char* how) {
  if (!g_active.load()) return;
  line("==== %s: %s", ok ? "OK" : "FAILED", how);
  printMem("end");
  wlan_log_join_window(false);
  g_active.store(false);
}

int level() { return g_level.load(); }
bool pmIdleWhileOn() { return g_pmIdle.load(); }
bool keepPowered() { return g_keep.load(); }
uint32_t preScanDelayMs() { return g_preScan.load(); }
bool directJoin() { return g_direct.load(); }
int rescans() { return g_rescans.load(); }
bool fallbackDirect() { return g_fallback.load(); }
bool reuseScan() { return g_reuse.load(); }
bool reapThreads() { return g_reap.load(); }
bool caseFallback() { return g_casefb.load(); }
int connectRetries() { return g_cretry.load(); }
bool asyncRadio() { return g_async.load(); }
bool probeSaved() { return g_probe.load(); }
int m1Abort() { return g_m1abort.load(); }
uint32_t radioUpAtMs() { return g_radioUp.load(); }
void noteRadioUp(bool up) { g_radioUp.store(up ? (nowMs() | 1) : 0); }

}  // namespace wifitrace

// ---- console -------------------------------------------------------------------------------------------------------
// bobo_wifi                       status (driver report, counters, switches)
// bobo_wifi trace 0|1|2           [WJ] only / + filtered AIC INFO during joins (default) / + AIC VERBOSE (filtered)
// bobo_wifi pm light|idle         while the module is powered: LIGHT sleep allowed (default, v1214) / IDLE only
// bobo_wifi keep 0|1              WiFi.mode(OFF) powers the module down (default) / leaves it on (driver open)
// bobo_wifi prescan <ms>          wait after power-up before the first scan of a join (default 0)
// bobo_wifi echo 0|1              console echo off/on (finsh): `save` is refused while echo is on
// bobo_wifi save <ssid> <pass>    store a network in WIFI_STORE (wifi.json, this chip's key) - echo must be off;
//                                 prints only the network's slot and hash
// bobo_wifi join <slot|missing|badpw> [timeout_s] [warm]
//                                 one timed join outside NetworkStartup: the radio powered down and up first
//                                 (cold, default) or left as it is (warm), WiFi.begin with saved network <slot>
//                                 (missing: a name no AP has; badpw: slot 0's name, a wrong passphrase), wait for
//                                 the address or a failure, one "[WJT]" result line, radio off again (cold)
// bobo_wifi off                   WiFi.mode(OFF)
namespace {

struct JoinArgs {
  int slot;  // -1 missing, -2 badpw (name of slot badSlot)
  int badSlot;
  uint32_t timeoutMs;
  bool warm;
};
JoinArgs g_join;
std::atomic<bool> g_joinBusy{false};

// One join's outcome (for `bobo_wifi loop`).
struct JoinResult {
  bool ok = false;
  char stage[20] = {};
  uint32_t radioMs = 0, assocMs = 0, joinMs = 0, totalMs = 0;
};

void runJoin(const JoinArgs& a, JoinResult* out = nullptr) {
  std::string ssid, pass;
  char rnd[16];
  snprintf(rnd, sizeof(rnd), "%08lx", static_cast<unsigned long>(rt_tick_get() * 2654435761u));
  if (a.slot >= 0) {
    auto c = WIFI_STORE.getCredentialAt(static_cast<size_t>(a.slot));
    if (!c) {
      rt_kprintf("[WJT] result fail stage=setup reason=no-saved-network-%d\n", a.slot);
      return;
    }
    ssid = c->ssid;
    pass = c->password;
    std::fill(c->password.begin(), c->password.end(), '\0');
  } else if (a.slot == -1) {
    ssid = std::string("bobo-missing-") + rnd;
    pass = "";
  } else {
    auto c = WIFI_STORE.getCredentialAt(static_cast<size_t>(a.badSlot));
    if (!c) {
      rt_kprintf("[WJT] result fail stage=setup reason=no-saved-network-%d\n", a.badSlot);
      return;
    }
    ssid = c->ssid;
    std::fill(c->password.begin(), c->password.end(), '\0');
    pass = std::string("wrong-") + rnd;
  }
  const uint16_t h = wifitrace::hash(ssid.data(), static_cast<unsigned>(ssid.size()));
  const uint32_t t0 = static_cast<uint32_t>(rt_tick_get_millisecond());
  if (!a.warm) {
    WiFi.mode(WIFI_OFF);
    rt_thread_mdelay(200);
  }
  const uint32_t tOn0 = static_cast<uint32_t>(rt_tick_get_millisecond());
  const bool up = WiFi.mode(WIFI_STA);
  const uint32_t radioMs = static_cast<uint32_t>(rt_tick_get_millisecond()) - tOn0;
  if (!up) {
    rt_kprintf("[WJT] result fail net=%04x stage=radio radio_ms=%lu\n", h, static_cast<unsigned long>(radioMs));
    return;
  }
  const uint32_t tJ = static_cast<uint32_t>(rt_tick_get_millisecond());
  WiFi.begin(ssid.c_str(), pass.empty() ? nullptr : pass.c_str());
  std::fill(pass.begin(), pass.end(), '\0');
  wl_status_t st = WL_IDLE_STATUS;
  uint32_t assocMs = 0;
  for (;;) {
    st = WiFi.status();
    const uint32_t el = static_cast<uint32_t>(rt_tick_get_millisecond()) - tJ;
    const uint32_t since = bobo_wifi_associated_ms();
    if (!assocMs && since) assocMs = el > since ? el - since : 1;
    if (st == WL_CONNECTED || st == WL_CONNECT_FAILED || st == WL_NO_SSID_AVAIL || el >= a.timeoutMs) break;
    rt_thread_mdelay(50);
  }
  const uint32_t joinMs = static_cast<uint32_t>(rt_tick_get_millisecond()) - tJ;
  const char* res = st == WL_CONNECTED ? "ok" : "fail";
  const char* stage = st == WL_CONNECTED          ? "done"
                      : st == WL_NO_SSID_AVAIL    ? "scan(not-found)"
                      : st == WL_CONNECT_FAILED   ? "connect(refused)"
                      : assocMs                   ? "dhcp(timeout)"
                                                  : "join(timeout)";
  rt_kprintf("[WJT] result %s net=%04x kind=%s mode=%s stage=%s status=%d radio_ms=%lu assoc_ms=%lu join_ms=%lu "
             "total_ms=%lu rssi=%d ch=%ld\n",
             res, h, a.slot >= 0 ? "saved" : a.slot == -1 ? "missing" : "badpw", a.warm ? "warm" : "cold", stage,
             static_cast<int>(st), static_cast<unsigned long>(radioMs), static_cast<unsigned long>(assocMs),
             static_cast<unsigned long>(joinMs),
             static_cast<unsigned long>(static_cast<uint32_t>(rt_tick_get_millisecond()) - t0),
             st == WL_CONNECTED ? static_cast<int>(WiFi.RSSI()) : 0,
             st == WL_CONNECTED ? static_cast<long>(WiFi.channel()) : 0L);
  if (out) {
    out->ok = st == WL_CONNECTED;
    snprintf(out->stage, sizeof(out->stage), "%s", stage);
    out->radioMs = radioMs;
    out->assocMs = assocMs;
    out->joinMs = joinMs;
    out->totalMs = static_cast<uint32_t>(rt_tick_get_millisecond()) - t0;
  }
  if (st != WL_CONNECTED) WiFi.disconnect(false);
  if (!a.warm) WiFi.mode(WIFI_OFF);
}

// `bobo_wifi scanlist`: one full scan, then every entry of RT-WLAN's cache without its name: SSID length, hash of the
// SSID and of its lower-case form, channel, RSSI, security, band; and for every saved network whether an entry
// matches exactly / only ignoring case. Tells a missing network from a name that differs (case, suffix) - no SSID
// is printed.
// `bobo_wifi loop <slot> <n> [warm] [sleep]`: N timed joins on the board itself, no console input needed while it runs
// (LIGHT sleep drops console bytes) - background joins held off, 2 s between joins; `sleep` turns the automatic
// LIGHT/DEEP policy on even on USB (bobo_pwr auto on) and the console hold off for the run, and restores both after.
// Every join prints its "[WJT] result" line; the end prints "[WJL] summary ...".
struct LoopArgs {
  int slot, n;
  bool warm, sleep;
};
LoopArgs g_loop;

uint32_t median(uint32_t* v, int n) {
  std::sort(v, v + n);
  return n ? v[n / 2] : 0;
}

// `bobo_wifi churn <slot> <n> [spin]` (v1718, SRAM drain): n interrupted joins, as a lock or radio-off in the middle
// of a background join makes them (SF-USERFIX bobo_lockt): radio on, WiFi.begin with saved network
// <slot>, 1.5 s later radio off. Each cycle prints internal SRAM free / low-water and the ended threads RT-Thread has
// not freed yet ([WJC] lines). spin: a busy thread just above idle for the run, so the idle thread - RT-Thread's only
// reclaimer of ended threads - gets no CPU, as during the lock / wake cycles. `bobo_wifi reap 0|1`: the v1718 reclaim.
struct ChurnArgs {
  int slot = 0, n = 1;
  bool spin = false;
};
ChurnArgs g_churn;
std::atomic<bool> g_spinning{false};

void runChurn(const ChurnArgs& a) {
  auto c = WIFI_STORE.getCredentialAt(static_cast<size_t>(a.slot < 0 ? 0 : a.slot));
  if (!c) {
    rt_kprintf("[WJC] no saved network %d\n", a.slot);
    return;
  }
  std::string ssid = c->ssid, pass = c->password;
  std::fill(c->password.begin(), c->password.end(), '\0');
  NetworkStartup::beginSelection();  // no background join while the test owns the radio
  rt_thread_t spinner = nullptr;
  if (a.spin) {
    g_spinning.store(true);
    spinner = rt_thread_create(
        "wjspin",
        [](void*) {
          while (g_spinning.load()) {
          }
        },
        nullptr, 512, RT_THREAD_PRIORITY_MAX - 2, 10);
    if (spinner) rt_thread_startup(spinner);
  }
  const auto in0 = bobo::mem::stats(bobo::mem::Internal);
  unsigned lowest = static_cast<unsigned>(in0.free);
  for (int i = 0; i < a.n; ++i) {
    const auto in = bobo::mem::stats(bobo::mem::Internal);
    if (in.free < lowest) lowest = static_cast<unsigned>(in.free);
    rt_kprintf("[WJC] cycle %d/%d start: sram free=%u min=%u, ended threads not freed %u (reap=%d spin=%d)\n", i + 1,
               a.n, static_cast<unsigned>(in.free), static_cast<unsigned>(in.minFree), bobo_wifi_closed_threads(),
               wifitrace::reapThreads() ? 1 : 0, a.spin ? 1 : 0);
    if (in.free < 12 * 1024) {
      rt_kprintf("[WJC] stopped: internal SRAM below 12 KiB\n");
      break;
    }
    if (!WiFi.mode(WIFI_STA)) {
      rt_kprintf("[WJC] cycle %d: radio on failed\n", i + 1);
      break;
    }
    WiFi.begin(ssid.c_str(), pass.empty() ? nullptr : pass.c_str());
    rt_thread_mdelay(1500);
    WiFi.mode(WIFI_OFF);
    rt_thread_mdelay(300);
  }
  std::fill(pass.begin(), pass.end(), '\0');
  if (spinner) {
    g_spinning.store(false);
    rt_thread_mdelay(50);
  }
  const auto in1 = bobo::mem::stats(bobo::mem::Internal);
  rt_kprintf("[WJC] summary: %d interrupted joins, sram free %u -> %u, lowest at a cycle start %u, low-water %u, "
             "ended threads not freed %u (reap=%d spin=%d)\n",
             a.n, static_cast<unsigned>(in0.free), static_cast<unsigned>(in1.free), lowest,
             static_cast<unsigned>(in1.minFree), bobo_wifi_closed_threads(), wifitrace::reapThreads() ? 1 : 0, a.spin ? 1 : 0);
  NetworkStartup::endSelection();
}

void runLoop(const LoopArgs& a) {
  // SF-USERFIX (SRAM budget, 11-23 06:5x): the 50 results live in PSRAM for the run - as a static array they were
  // 2,000 B of internal .bss for a console test (v1437 static RAM slack 3,300 B -> 5,300 B).
  constexpr int kMaxRuns = 50;
  auto* res = static_cast<JoinResult*>(bobo::mem::alloc(sizeof(JoinResult) * kMaxRuns, bobo::mem::Psram));
  if (!res) {
    rt_kprintf("[WJL] no memory for the results\n");
    return;
  }
  const uint8_t autoBefore = bobo::power::sifli::autoMode();
  if (a.sleep) {
    bobo::power::sifli::setAutoMode(1);
    bobo::power::sifli::quietFor(static_cast<uint32_t>(a.n) * 60 + 60);
  }
  NetworkStartup::beginSelection();
  const auto r0 = bobo::power::sifli::residency();
  const int n = a.n > kMaxRuns ? kMaxRuns : a.n;
  for (int i = 0; i < n; ++i) {
    JoinArgs j{a.slot, 0, 30000, a.warm};
    new (&res[i]) JoinResult{};
    runJoin(j, &res[i]);
    rt_thread_mdelay(2000);
  }
  NetworkStartup::endSelection();
  const auto r1 = bobo::power::sifli::residency();
  if (a.sleep) {
    bobo::power::sifli::quietFor(0);
    bobo::power::sifli::setAutoMode(autoBefore);
  }
  int ok = 0;
  uint32_t tot[50], asc[50], jn[50];
  int k = 0;
  char stages[160] = {};
  for (int i = 0; i < n; ++i) {
    if (res[i].ok) {
      tot[k] = res[i].totalMs;
      asc[k] = res[i].assocMs;
      jn[k] = res[i].joinMs;
      ++k;
      ++ok;
    } else if (strlen(stages) + strlen(res[i].stage) + 2 < sizeof(stages)) {
      strcat(stages, res[i].stage);
      strcat(stages, " ");
    }
  }
  uint32_t tmin = 0, tmax = 0;
  for (int i = 0; i < k; ++i) {
    if (!i || tot[i] < tmin) tmin = tot[i];
    if (tot[i] > tmax) tmax = tot[i];
  }
  rt_kprintf("[WJL] summary slot=%d mode=%s sleep=%d: %d/%d ok; failed stages: %s| total med %lu min %lu max %lu ms; assoc "
             "med %lu; join med %lu; LIGHT entries during the run %lu, DEEP %lu\n",
             a.slot, a.warm ? "warm" : "cold", a.sleep ? 1 : 0, ok, n, stages[0] ? stages : "none ",
             static_cast<unsigned long>(median(tot, k)), static_cast<unsigned long>(tmin),
             static_cast<unsigned long>(tmax), static_cast<unsigned long>(median(asc, k)),
             static_cast<unsigned long>(median(jn, k)), static_cast<unsigned long>(r1.lightCount - r0.lightCount),
             static_cast<unsigned long>(r1.deepCount - r0.deepCount));
  bobo::mem::free(res);
}

uint16_t lowerHash(const char* s, size_t n) {
  char b[33];
  if (n > 32) n = 32;
  for (size_t i = 0; i < n; ++i) b[i] = static_cast<char>(tolower(static_cast<unsigned char>(s[i])));
  return wifitrace::hash(b, static_cast<unsigned>(n));
}

// slot >= 0: a directed scan for that saved network's name (probe requests carry the SSID: finds a hidden AP),
// the platform adapter's "super-scan" path; else a plain scan.
void scanList(int slot) {
  if (WiFi.getMode() != WIFI_MODE_STA && !WiFi.mode(WIFI_STA)) {
    rt_kprintf("[WJS] radio did not come up\n");
    return;
  }
  int16_t n0;
  if (slot >= 0) {
    auto sv = WIFI_STORE.getSsidAt(static_cast<size_t>(slot));
    if (!sv) {
      rt_kprintf("[WJS] no saved slot %d\n", slot);
      return;
    }
    struct rt_wlan_info filter;
    INVALID_INFO(&filter);
    filter.ssid.len = static_cast<rt_uint8_t>(sv->size());
    memcpy(filter.ssid.val, sv->data(), sv->size());
    rt_wlan_scan_result_clean();
    rt_wlan_scan_with_info(&filter);
    n0 = static_cast<int16_t>(rt_wlan_scan_get_info_num());
    rt_kprintf("[WJS] directed scan for slot %d net=%04x\n", slot, wifitrace::hash(sv->data(), sv->size()));
  } else {
    n0 = WiFi.scanNetworks(false, true);
  }
  int n = rt_wlan_scan_get_info_num();
  if (n > 64) n = 64;
  auto* infos = n > 0 ? new (std::nothrow) rt_wlan_info[n] : nullptr;
  const int got = infos ? rt_wlan_scan_get_info(infos, n) : 0;
  rt_kprintf("[WJS] scan %d, cache %d\n", static_cast<int>(n0), got);
  for (int i = 0; i < got; ++i) {
    const auto& in = infos[i];
    const char* s = reinterpret_cast<const char*>(in.ssid.val);
    rt_kprintf("[WJS] %2d len=%2u h=%04x lh=%04x ch=%3d %4d dBm sec=0x%08lx %s%s bss=%04x\n", i,
               static_cast<unsigned>(in.ssid.len), wifitrace::hash(s, in.ssid.len), lowerHash(s, in.ssid.len),
               static_cast<int>(in.channel), static_cast<int>(in.rssi), static_cast<unsigned long>(in.security),
               in.band == RT_802_11_BAND_5GHZ ? "5G" : "2G", in.hidden || !in.ssid.len ? " hidden" : "",
               wifitrace::hash(in.bssid, 6));
  }
  for (size_t k = 0; k < WIFI_STORE.getCredentialCount(); ++k) {
    auto sv = WIFI_STORE.getSsidAt(k);
    if (!sv) continue;
    int exact = 0, ci = 0;
    for (int i = 0; i < got; ++i) {
      const auto& in = infos[i];
      if (in.ssid.len != sv->size()) continue;
      if (!memcmp(in.ssid.val, sv->data(), sv->size())) ++exact;
      else if (!strncasecmp(reinterpret_cast<const char*>(in.ssid.val), sv->c_str(), sv->size())) ++ci;
    }
    rt_kprintf("[WJS] saved slot %u net=%04x lh=%04x len=%u: exact %d, case-only %d\n", static_cast<unsigned>(k),
               wifitrace::hash(sv->data(), static_cast<unsigned>(sv->size())), lowerHash(sv->data(), sv->size()),
               static_cast<unsigned>(sv->size()), exact, ci);
  }
  delete[] infos;
}

// `bobo_wifi fixcase <slot>`: the saved name differs from the AP's only in letter case (a name typed by hand): when
// exactly one AP in the last scan matches ignoring case, the network is saved again under the AP's own spelling
// (same passphrase, read from the store - never printed) and the old spelling removed.
void fixCase(int slot) {
  auto c = WIFI_STORE.getCredentialAt(static_cast<size_t>(slot));
  if (!c) {
    rt_kprintf("[WJS] fixcase: no slot %d\n", slot);
    return;
  }
  int n = rt_wlan_scan_get_info_num();
  if (n > 64) n = 64;
  auto* infos = n > 0 ? new (std::nothrow) rt_wlan_info[n] : nullptr;
  const int got = infos ? rt_wlan_scan_get_info(infos, n) : 0;
  std::string match;
  int count = 0;
  for (int i = 0; i < got; ++i) {
    const auto& in = infos[i];
    if (in.ssid.len != c->ssid.size()) continue;
    if (!strncasecmp(reinterpret_cast<const char*>(in.ssid.val), c->ssid.c_str(), c->ssid.size())) {
      std::string s(reinterpret_cast<const char*>(in.ssid.val), in.ssid.len);
      if (s != match) {
        match = s;
        ++count;
      }
    }
  }
  delete[] infos;
  bool ok = false;
  if (count == 1 && match != c->ssid) {
    ok = WIFI_STORE.addCredential(match, c->password);
    if (ok) WIFI_STORE.removeCredential(c->ssid);
  }
  std::fill(c->password.begin(), c->password.end(), '\0');
  rt_kprintf("[WJS] fixcase slot %d: %d spelling(s) in the scan, %s; now net=%04x\n", slot, count,
             count == 1 ? (ok ? "re-saved" : (match == c->ssid ? "already exact" : "save FAILED")) : "left",
             wifitrace::hash(match.data(), static_cast<unsigned>(match.size())));
}

}  // namespace

static void bobo_wifi(int argc, char** argv) {
  using namespace wifitrace;
  if (argc < 2 || !strcmp(argv[1], "status")) {
    bobo_wifi_report();
    snapshot("status");
    rt_kprintf("[WJ] trace=%d pm=%s keep=%d prescan=%lu ms echo=%lu saved=%u\n", level(),
               pmIdleWhileOn() ? "idle" : "light", keepPowered() ? 1 : 0,
               static_cast<unsigned long>(preScanDelayMs()), static_cast<unsigned long>(finsh_get_echo()),
               static_cast<unsigned>(WIFI_STORE.getCredentialCount()));
    for (size_t i = 0; i < WIFI_STORE.getCredentialCount(); ++i) {
      auto s = WIFI_STORE.getSsidAt(i);
      if (s) rt_kprintf("[WJ] saved slot %u net=%04x\n", static_cast<unsigned>(i), hash(s->data(), s->size()));
    }
    return;
  }
  const char* c = argv[1];
  if (!strcmp(c, "trace") && argc > 2) {
    const int l = atoi(argv[2]);
    g_level.store(l < 0 ? 0 : l > 2 ? 2 : l);
    wlan_log_set_trace(static_cast<unsigned>(g_level.load()));
  } else if (!strcmp(c, "pm") && argc > 2) {
    g_pmIdle.store(!strcmp(argv[2], "idle"));
  } else if (!strcmp(c, "keep") && argc > 2) {
    g_keep.store(atoi(argv[2]) != 0);
  } else if (!strcmp(c, "scanlist")) {
    scanList(argc > 2 ? atoi(argv[2]) : -1);
    return;
  } else if (!strcmp(c, "fixcase") && argc > 2) {
    fixCase(atoi(argv[2]));
    return;
  } else if (!strcmp(c, "hold") && argc > 2) {
    // Background joins (NetworkStartup) wait while held - the Wi-Fi picker's own rule - so a test owns the radio.
    if (atoi(argv[2]))
      NetworkStartup::beginSelection();
    else
      NetworkStartup::endSelection();
  } else if (!strcmp(c, "reap") && argc > 2) {
    g_reap.store(atoi(argv[2]) != 0);
  } else if (!strcmp(c, "churn") && argc > 3) {
    if (g_joinBusy.exchange(true)) {
      rt_kprintf("[WJC] busy\n");
      return;
    }
    g_churn.slot = atoi(argv[2]);
    g_churn.n = atoi(argv[3]) < 1 ? 1 : atoi(argv[3]) > 20 ? 20 : atoi(argv[3]);
    g_churn.spin = argc > 4 && !strcmp(argv[4], "spin");
    rt_thread_t t = rt_thread_create(
        "wjchurn",
        [](void*) {
          runChurn(g_churn);
          g_joinBusy.store(false);
        },
        nullptr, 6 * 1024, 21, 10);
    if (t)
      rt_thread_startup(t);
    else
      g_joinBusy.store(false);
    return;
  } else if (!strcmp(c, "loop") && argc > 3) {
    if (g_joinBusy.exchange(true)) {
      rt_kprintf("[WJL] busy\n");
      return;
    }
    g_loop.slot = atoi(argv[2]);
    g_loop.n = atoi(argv[3]) < 1 ? 1 : atoi(argv[3]);
    g_loop.warm = g_loop.sleep = false;
    for (int i = 4; i < argc; ++i) {
      if (!strcmp(argv[i], "warm")) g_loop.warm = true;
      if (!strcmp(argv[i], "sleep")) g_loop.sleep = true;
    }
    rt_thread_t t = rt_thread_create(
        "wjloop",
        [](void*) {
          runLoop(g_loop);
          g_joinBusy.store(false);
        },
        nullptr, 6 * 1024, 21, 10);
    if (t)
      rt_thread_startup(t);
    else
      g_joinBusy.store(false);
    return;
  } else if (!strcmp(c, "m1abort") && argc > 2) {
    g_m1abort.store(atoi(argv[2]) < 0 ? 0 : atoi(argv[2]));
  } else if (!strcmp(c, "probe") && argc > 2) {
    g_probe.store(atoi(argv[2]) != 0);
    wlan_scan_probe_mode = atoi(argv[2]) < 0 ? 0 : atoi(argv[2]) > 2 ? 2 : atoi(argv[2]);
  } else if (!strcmp(c, "reuse") && argc > 2) {
    g_reuse.store(atoi(argv[2]) != 0);
  } else if (!strcmp(c, "casefb") && argc > 2) {
    g_casefb.store(atoi(argv[2]) != 0);
  } else if (!strcmp(c, "cretry") && argc > 2) {
    g_cretry.store(atoi(argv[2]) < 0 ? 0 : atoi(argv[2]) > 2 ? 2 : atoi(argv[2]));
  } else if (!strcmp(c, "async") && argc > 2) {
    g_async.store(atoi(argv[2]) != 0);
  } else if (!strcmp(c, "chanhint") && argc > 2) {
    wlan_trace_chan_hint = atoi(argv[2]) != 0;
  } else if (!strcmp(c, "rescan") && argc > 2) {
    g_rescans.store(atoi(argv[2]) < 0 ? 0 : atoi(argv[2]) > 3 ? 3 : atoi(argv[2]));
  } else if (!strcmp(c, "fallback") && argc > 2) {
    g_fallback.store(atoi(argv[2]) != 0);
  } else if (!strcmp(c, "direct") && argc > 2) {
    g_direct.store(atoi(argv[2]) != 0);
  } else if (!strcmp(c, "prescan") && argc > 2) {
    g_preScan.store(static_cast<uint32_t>(atol(argv[2])));
  } else if (!strcmp(c, "echo") && argc > 2) {
    finsh_set_echo(atoi(argv[2]) ? 1 : 0);
  } else if (!strcmp(c, "save")) {
    if (finsh_get_echo()) {
      rt_kprintf("[WJ] save refused: console echo is on (bobo_wifi echo 0 first)\n");
      return;
    }
    if (argc != 4 || strlen(argv[2]) == 0 || strlen(argv[2]) > 32 || strlen(argv[3]) < 8 || strlen(argv[3]) > 63) {
      rt_kprintf("[WJ] save: usage bobo_wifi save <ssid> <passphrase 8-63>\n");
      if (argc > 3) memset(argv[3], 0, strlen(argv[3]));
      return;
    }
    const bool ok = WIFI_STORE.addCredential(argv[2], argv[3]);
    memset(argv[3], 0, strlen(argv[3]));  // the msh history (RAM) still has the line: the runner pushes it out
    size_t slot = 0;
    for (; slot < WIFI_STORE.getCredentialCount(); ++slot) {
      auto s = WIFI_STORE.getSsidAt(slot);
      if (s && *s == argv[2]) break;
    }
    rt_kprintf("[WJ] save %s: slot %u net=%04x, %u network(s) saved\n", ok ? "ok" : "FAILED",
               static_cast<unsigned>(slot), hash(argv[2], static_cast<unsigned>(strlen(argv[2]))),
               static_cast<unsigned>(WIFI_STORE.getCredentialCount()));
    return;
  } else if (!strcmp(c, "join") && argc > 2) {
    if (g_joinBusy.exchange(true)) {
      rt_kprintf("[WJT] busy\n");
      return;
    }
    g_join.slot = !strcmp(argv[2], "missing") ? -1 : !strncmp(argv[2], "badpw", 5) ? -2 : atoi(argv[2]);
    g_join.badSlot = !strncmp(argv[2], "badpw", 5) ? atoi(argv[2] + 5) : 0;  // badpw1 = slot 1's name
    g_join.timeoutMs = (argc > 3 ? static_cast<uint32_t>(atol(argv[3])) : 30) * 1000;
    g_join.warm = argc > 4 && !strcmp(argv[4], "warm");
    rt_thread_t t = rt_thread_create(
        "wjtest",
        [](void*) {
          runJoin(g_join);
          g_joinBusy.store(false);
        },
        nullptr, 6 * 1024, 21, 10);
    if (t)
      rt_thread_startup(t);
    else
      g_joinBusy.store(false);
    return;
  } else if (!strcmp(c, "fastdhcp")) {
    bobo_wifi_fastdhcp(argc > 2 ? atoi(argv[2]) : -1, argc > 3 ? atoi(argv[3]) : -1);
    return;
  } else if (!strcmp(c, "off")) {
    WiFi.mode(WIFI_OFF);
  } else {
    rt_kprintf("[WJ] usage: bobo_wifi [status|trace n|pm light|idle|keep 0|1|prescan ms|echo 0|1|save|join|off]\n");
    return;
  }
  rt_kprintf("[WJ] trace=%d pm=%s keep=%d prescan=%lu ms direct=%d rescan=%d fallback=%d chanhint=%d reuse=%d casefb=%d "
             "cretry=%d async=%d probe=%d m1abort=%d\n",
             level(), pmIdleWhileOn() ? "idle" : "light", keepPowered() ? 1 : 0,
             static_cast<unsigned long>(preScanDelayMs()), directJoin() ? 1 : 0, rescans(), fallbackDirect() ? 1 : 0,
             wlan_trace_chan_hint ? 1 : 0, reuseScan() ? 1 : 0, caseFallback() ? 1 : 0, connectRetries(),
             asyncRadio() ? 1 : 0, static_cast<int>(wlan_scan_probe_mode), m1Abort());
}
MSH_CMD_EXPORT(bobo_wifi, Wi-Fi join trace and experiments: status trace pm keep prescan echo save join off);
