// bobo-sifli SF-NET (step 8): arduino-esp32's WiFi + the esp_wifi calls BoBo makes (shim/m6/WiFi.h, esp_wifi.h)
// on the SF32LB57's AIC8800D40-N: RT-Thread WLAN (wlan0, netdev "w0") through the platform's RT-WLAN adapter and
// radio power component (third_party/sifli-epd-platform/wlan), lwIP 2.1.2.
//
// What BoBo's NetworkStartup (src/NetworkStartup.cpp, compiled unchanged) gets, as on ESP32:
//   mode(WIFI_STA)   blocks while the radio comes up (power, SDIO, firmware: rt_wlan_set_mode(wlan0, STATION));
//   mode(WIFI_OFF)   leaves the AP, closes the host driver (rt_wlan_set_mode(wlan0, NONE)) and powers the module
//                    down (WLAN_CTRL_PREPARE_DEEP: SDIO clock off, enable pin PA9 low) - the link is off, not idle;
//   begin()          returns at once; the join runs on this file's worker task ("wifi");
//   status()         an atomic read (WL_CONNECTED once the station has its address: rt_wlan_is_ready());
//   scanNetworks(true) scans on the worker; scanComplete() reports;
//   onEvent()        callbacks run on the worker, never on the WLAN thread.
// The radio policy (who needs the link, how long it lingers, retries) is NetworkStartup's, not the platform's:
// RT-WLAN's own auto-reconnect stays off. Logs carry no SSID, password or BSSID (BoBo rule, STEP8-NET section 3
// item 9): scans log a count. RT-WLAN's own "connect success ssid:%s" line is compiled out (wlan group at warning
// level, third_party/sifli-epd-platform/wlan/SConscript), and its other SSID lines are never reached (lengths are
// checked here first, the AP is looked up here before rt_wlan_connect()).
//
// Boot: the board's bsp_wifi.c starts the SDK driver on its own thread at INIT_APP (aic_wifi_demo_test: SDIO probe,
// firmware download, wlan0 bound as STATION). It is wrapped (--wrap=aic_wifi_demo_test, project-ab/SConstruct):
// when it finishes and nothing asked for the radio meanwhile, the module is powered down at once.
#include <Logging.h>
#include <WiFi.h>
#include <esp_wifi.h>

#include <rthw.h>
#include <rtthread.h>

// lwIP first: netdev.h uses lwIP's ip_addr_t.
#include <lwip/dns.h>
#include <lwip/ip4_addr.h>
#include <lwip/ip_addr.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>
#include "lwip_sockets.h"

#include <netdev.h>
#include <wlan_dev.h>
#include <wlan_mgnt.h>
#include <drivers/mmcsd_core.h>

#include <atomic>
#include <strings.h>
#include <cstdio>
#include <cstring>
#include <new>

#include "wlan_control.h"
#include "wlan_log.h"
#include "wlan_trace.h"
#include "wifi_trace.h"
#include <WifiCredentialStore.h>
#include <lwip/dhcp.h>
#include <lwip/prot/dhcp.h>  // DHCP_STATE_* (lwip/dhcp.h does not include it in this SDK)
#include <lwip/tcpip.h>
#include <bobo/mem.h>

WiFiClass WiFi;

// RT-Thread (scheduler.c): threads that ended and wait for the idle thread to free their stack and object.
extern "C" rt_list_t rt_thread_defunct;

namespace {

constexpr const char* kSta = RT_WLAN_DEVICE_STA_NAME;
constexpr int kMaxScan = 64;  // = RT_WLAN_SCAN_CACHE_NUM (SConstruct) and the driver's 64: the page list never drops an AP the scan heard (11-23: up to 45 seen here)
constexpr int kMaxListeners = 8;
constexpr int kEventRing = 8;

struct ScanItem {
  char ssid[33];
  uint8_t bssid[6];
  int16_t rssi;
  int16_t channel;
  wifi_auth_mode_t auth;
};

struct Listener {
  int id;
  arduino_event_id_t event;
  WiFiEventCb cb;
  WiFiEventFuncCb* fcb;
};

struct PendingEvent {
  arduino_event_id_t id;
  arduino_event_info_t info;
};

enum Job : rt_ubase_t { kJobJoin = 1, kJobScan, kJobEvents, kJobBootDone, kJobRadioUp };
std::atomic<uint32_t> g_lastScanAt{0};  // ms (| 1) when a scan last filled RT-WLAN's cache, 0 = none

// --- state (atomics: read on every main-loop pass without a lock) ---
std::atomic<int> g_mode{WIFI_MODE_NULL};       // what WiFi.mode() set (station or off)
std::atomic<int> g_link{WL_STOPPED};           // status() when not WL_CONNECTED
std::atomic<int> g_boot{0};                    // driver start at boot: 0 running, 1 done, -1 failed
std::atomic<int> g_bootStage{0};               // where the boot start is (diagnostics; see WiFiClass::mode)
std::atomic<bool> g_powered{true};             // module powered (until the boot start is undone)
std::atomic<uint32_t> g_assocAt{0};            // ms of the last association (| 1), 0 = not associated
std::atomic<int> g_scanState{WIFI_SCAN_FAILED};  // WIFI_SCAN_RUNNING, the count, or WIFI_SCAN_FAILED
std::atomic<bool> g_scanCancel{false};
std::atomic<bool> g_autoReconnect{false};
std::atomic<int> g_ps{WIFI_PS_NONE};
std::atomic<uint32_t> g_joinGen{0};
std::atomic<uint32_t> g_powerOns{0}, g_powerOffs{0};
std::atomic<uint32_t> g_lastOnMs{0}, g_lastOffMs{0};
std::atomic<int> g_lastDeep{1};               // last WLAN_CTRL_PREPARE_DEEP result (0 = module powered down)

struct rt_mutex g_lock;   // the fields below
struct rt_mutex g_radio;  // one driver user at a time: mode changes and the worker's jobs
struct rt_mailbox g_jobs;
rt_ubase_t g_jobPool[16];
bool g_ready = false;

char g_ssid[33] = {};
char g_pass[65] = {};
uint8_t g_joinBssid[6] = {};
int g_joinChannel = 0;
uint8_t g_mac[6] = {};
bool g_macKnown = false;
char g_hostname[32] = "BoBo-Reader";
bool g_showHidden = false;

ScanItem* g_scan = nullptr;  // kMaxScan entries (PSRAM via operator new)
int g_scanCount = 0;
Listener g_listeners[kMaxListeners] = {};
int g_nextListener = 1;
PendingEvent g_events[kEventRing];
int g_evHead = 0, g_evCount = 0;

uint32_t nowMs() { return static_cast<uint32_t>(rt_tick_get_millisecond()); }

struct Lock {
  rt_mutex_t m;
  explicit Lock(struct rt_mutex& mx) : m(&mx) { rt_mutex_take(m, RT_WAITING_FOREVER); }
  ~Lock() { rt_mutex_release(m); }
};

rt_device_t staDevice() { return rt_device_find(kSta); }

wifi_auth_mode_t authOf(rt_wlan_security_t s) {
  const uint32_t v = static_cast<uint32_t>(s);
  if (s == SECURITY_OPEN) return WIFI_AUTH_OPEN;
  if (v == static_cast<uint32_t>(WLAN_SECURITY_WPA2_WPA3_PSK)) return WIFI_AUTH_WPA2_WPA3_PSK;
  if (v == static_cast<uint32_t>(WLAN_SECURITY_WPA3_SAE)) return WIFI_AUTH_WPA3_PSK;
  if (s == SECURITY_UNKNOWN) return WIFI_AUTH_WPA2_PSK;
  if ((v & WPA2_SECURITY) && (v & WPA_SECURITY)) return WIFI_AUTH_WPA_WPA2_PSK;
  if (v & WPA2_SECURITY) return WIFI_AUTH_WPA2_PSK;
  if (v & WPA_SECURITY) return WIFI_AUTH_WPA_PSK;
  if (v & WEP_ENABLED) return WIFI_AUTH_WEP;
  return WIFI_AUTH_WPA2_PSK;
}

// Arduino events: queued here, delivered by the worker.
void pushEvent(arduino_event_id_t id, const arduino_event_info_t* info = nullptr) {
  {
    Lock l(g_lock);
    if (g_evCount == kEventRing) {  // drop the oldest
      g_evHead = (g_evHead + 1) % kEventRing;
      --g_evCount;
    }
    PendingEvent& e = g_events[(g_evHead + g_evCount) % kEventRing];
    e.id = id;
    if (info)
      e.info = *info;
    else
      memset(&e.info, 0, sizeof(e.info));
    ++g_evCount;
  }
  if (g_ready) rt_mb_send(&g_jobs, kJobEvents);
}

// removeEvent() parks a functor here; the worker frees it before its next delivery (a copy of the listener
// table taken for the current delivery may still point at it).
WiFiEventFuncCb* g_zombies[kMaxListeners] = {};

void deliverEvents() {
  {
    Lock l(g_lock);
    for (WiFiEventFuncCb*& z : g_zombies) {
      delete z;
      z = nullptr;
    }
  }
  for (;;) {
    PendingEvent e;
    Listener copy[kMaxListeners];
    {
      Lock l(g_lock);
      if (!g_evCount) return;
      e = g_events[g_evHead];
      g_evHead = (g_evHead + 1) % kEventRing;
      --g_evCount;
      memcpy(copy, g_listeners, sizeof(copy));
    }
    for (const Listener& li : copy) {
      if (!li.id || (li.event != ARDUINO_EVENT_MAX && li.event != e.id)) continue;
      if (li.cb) li.cb(e.id);
      if (li.fcb && *li.fcb) (*li.fcb)(e.id, e.info);
    }
  }
}

void fillSsid(uint8_t* dst, uint8_t& len, const char* ssid) {
  const size_t n = ssid ? strnlen(ssid, 32) : 0;
  memcpy(dst, ssid, n);
  len = static_cast<uint8_t>(n);
}

// v1717: when this side ended the link (a disconnect or power-down it asked for), | 1; read by onWlanEvent.
std::atomic<uint32_t> g_ownStopAt{0};
void ownDisconnect() {
  g_ownStopAt.store(nowMs() | 1);
  rt_wlan_disconnect();
}

void joinFailed(wl_status_t status, uint8_t reason) {
  g_assocAt.store(0);
  g_link.store(status);
  arduino_event_info_t info{};
  {
    Lock l(g_lock);
    fillSsid(info.wifi_sta_disconnected.ssid, info.wifi_sta_disconnected.ssid_len, g_ssid);
  }
  info.wifi_sta_disconnected.reason = reason;
  pushEvent(ARDUINO_EVENT_WIFI_STA_DISCONNECTED, &info);
}

// --- RT-WLAN events (WLAN workqueue thread): record, queue for the worker ---
void onWlanEvent(int event, struct rt_wlan_buff*, void*) {
  switch (event) {
    case RT_WLAN_EVT_READY: {
      arduino_event_info_t info{};
      struct netdev* nd = netdev_get_by_name("w0");
      if (nd) {
        info.got_ip.ip_info.ip = ip4_addr_get_u32(ip_2_ip4(&nd->ip_addr));
        info.got_ip.ip_info.netmask = ip4_addr_get_u32(ip_2_ip4(&nd->netmask));
        info.got_ip.ip_info.gw = ip4_addr_get_u32(ip_2_ip4(&nd->gw));
        // The station is the uplink: default route and DNS through it (the platform's network.c does this for
        // its WLAN/PAN pair; BoBo has one link).
        if (nd->user_data) {
          tcpip_callback([](void* n) { netif_set_default(static_cast<struct netif*>(n)); }, nd->user_data);
        }
        netdev_set_default(nd);
      }
      pushEvent(ARDUINO_EVENT_WIFI_STA_GOT_IP, &info);
      {
        const uint32_t at = g_assocAt.load();
        const ip_addr_t* dns0 = dns_getserver(0);
        char how[96];
        snprintf(how, sizeof(how), "RT-WLAN ready (address) %lu ms after association, dns %s",
                 static_cast<unsigned long>(at ? nowMs() - at : 0), dns0 && !ip_addr_isany(dns0) ? "set" : "none");
        wifitrace::end(true, how);
      }
      break;
    }
    case RT_WLAN_EVT_STA_DISCONNECTED: {
      const uint32_t assocAt = g_assocAt.load();
      const bool was = g_assocAt.exchange(0) != 0;
      wifitrace::line("RT-WLAN: station disconnected (%s, %lu ms after association, mode %d)",
                      was ? "was associated" : "not associated",
                      static_cast<unsigned long>(assocAt ? nowMs() - assocAt : 0), g_mode.load());
      if (was && wifitrace::active()) wifitrace::failure("link dropped before the address");
      if (g_mode.load() == WIFI_MODE_STA && g_link.load() != WL_CONNECT_FAILED &&
          g_link.load() != WL_NO_SSID_AVAIL)
        g_link.store(was ? WL_CONNECTION_LOST : WL_DISCONNECTED);
      arduino_event_info_t info{};
      {
        Lock l(g_lock);
        fillSsid(info.wifi_sta_disconnected.ssid, info.wifi_sta_disconnected.ssid_len, g_ssid);
      }
      // RT-WLAN gives no 802.11 reason. v1717 (the user's Wi-Fi page joins failed, 11-23 08:2x): only the loss of a
      // link we had and did not end ourselves is a link loss (beacon timeout). A disconnect without an association -
      // the radio going down (NetworkStartup::connect stops the station, i.e. powers the module down, before every
      // picker join while the list's scan left it on), or a refused attempt the worker still retries - or one we
      // asked for is our own leave, reason 8 as ESP-IDF reports it, which the Wi-Fi page ignores; the join's verdict
      // comes from joinFailed() with its real reason. Before, reason 200 carrying the joined name made the page's
      // join tracking fail the new join DISCONNECT_GRACE_MS (4 s) later, while the module was still powering up.
      const uint32_t ownAt = g_ownStopAt.load();
      const bool ours = ownAt && nowMs() - ownAt < 3000;
      info.wifi_sta_disconnected.reason = was && !ours ? WIFI_REASON_BEACON_TIMEOUT : WIFI_REASON_ASSOC_LEAVE;
      wifitrace::line("RT-WLAN disconnect reported as %s", was && !ours ? "link lost (200)" : "own leave (8)");
      pushEvent(ARDUINO_EVENT_WIFI_STA_DISCONNECTED, &info);
      break;
    }
    default:
      break;
  }
}

extern "C" void bobo_wifi_boot_release(void);
// v1716: WiFi.mode(STA) callers waiting for the boot's driver start. The boot start's end (kJobBootDone) powered the
// module down when no mode was set yet - also with NetworkStartup's boot join already waiting here, which then
// powered it up again 0.2 s later (3 s more, and the following scans heard no AP for ~5.6 s). Now kept on.
std::atomic<int> g_staWaiting{0};

bool waitBoot(uint32_t ms) {
  bobo_wifi_boot_release();  // a radio request starts the held-back driver start at once
  const uint32_t t0 = nowMs();
  while (g_boot.load() == 0) {
    if (nowMs() - t0 >= ms) return false;
    rt_thread_mdelay(20);
  }
  return g_boot.load() > 0;
}

void readMacLocked() {
  if (g_macKnown) return;
  uint8_t mac[6] = {};
  if (rt_wlan_get_mac(mac) == RT_EOK && (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5])) {
    Lock l(g_lock);
    memcpy(g_mac, mac, 6);
    g_macKnown = true;
  }
}

// Power (step 6, SF-PWR's rt_pm policy in branch sifli-pwr): while the module is powered the system may idle and
// LIGHT-sleep but not go DEEP (STEP8-NET section 9: a lease or its linger keeps a constraint that blocks DEEP; the
// module is only safe across DEEP after WLAN_CTRL_PREPARE_DEEP). Released when the module is powered down. Without
// RT_USING_PM (this branch's image) there is no rt_pm and this does nothing.
// SF-WIFI experiment (a): `bobo_wifi pm idle` holds IDLE instead (no LIGHT sleep while the module is powered).
bool g_pmHeld = false;
rt_uint8_t g_pmMode = 0;
void pmHold(bool on) {
#ifdef RT_USING_PM
  const rt_uint8_t want = wifitrace::pmIdleWhileOn() ? PM_SLEEP_MODE_IDLE : PM_SLEEP_MODE_LIGHT;
  if (on && g_pmHeld && g_pmMode == want) return;
  if (!on && !g_pmHeld) return;
  if (g_pmHeld) rt_pm_release(g_pmMode);
  g_pmHeld = false;
  if (on) {
    rt_pm_request(want);
    g_pmMode = want;
    g_pmHeld = true;
  }
#else
  (void)on;
#endif
}

// Under g_radio. The module powered, the host driver open, wlan0 a station.
// v1718 (internal SRAM drained by interrupted joins, SF-USERFIX bobo_lockt): closing the AIC driver
// (radio off) ends its eight threads - fhost_wp/tx/rx/cn, apm_task, rwnx_tim, cli_cmd, aicwf_sd: ~15 KB of stacks plus
// their objects in internal SRAM - and RT-Thread frees an ended thread only in the idle thread (idle.c
// rt_thread_idle_excute). With the CPU busy (lock / wake cycles every ~5 s) idle did not run between the power cycles:
// at the 4th join start 25 ended threads (3 driver instances + one 12 KB BoBoCloud) were still held, internal SRAM
// free 56,164 -> 43,300 -> 21,764 -> 8,976 -> 5,808 B, and the last joins were refused (fhost_tx_task_init failed).
// A thread on that list has been taken off the scheduler before it was listed and never runs again, so freeing it
// from here is what idle would do, only at once. After every radio off and before every radio on.
unsigned closedThreads() {
  unsigned n = 0;
  const rt_base_t level = rt_hw_interrupt_disable();
  for (rt_list_t* p = rt_thread_defunct.next; p != &rt_thread_defunct && n < 200; p = p->next) ++n;
  rt_hw_interrupt_enable(level);
  return n;
}

void reapClosedThreads(const char* when) {
  if (!wifitrace::reapThreads()) return;
  unsigned n = closedThreads();
  if (!n) return;
  const unsigned before = static_cast<unsigned>(bobo::mem::stats(bobo::mem::Internal).free);
  // rt_thread_idle_excute returns early after a statically allocated (system object) thread: call again while it
  // still makes progress.
  for (unsigned left = n, k = 0; left && k < 8; ++k) {
    rt_thread_idle_excute();
    const unsigned now = closedThreads();
    if (now >= left) break;
    left = now;
  }
  rt_kprintf("[WJ] %s: %u ended threads freed now (%u left), internal SRAM free %u -> %u\n", when, n - closedThreads(),
             closedThreads(), before, static_cast<unsigned>(bobo::mem::stats(bobo::mem::Internal).free));
}

bool radioUpLocked() {
  reapClosedThreads("before radio on");
  if (rt_wlan_get_mode(kSta) != RT_WLAN_STATION) {
    const uint32_t t0 = nowMs();
    const rt_err_t r = rt_wlan_set_mode(kSta, RT_WLAN_STATION);
    if (r != RT_EOK) {
      LOG_ERR("WIFI", "radio on failed: %d", static_cast<int>(r));
      return false;
    }
    g_lastOnMs.store(nowMs() - t0);
    g_powerOns.fetch_add(1);
    LOG_INF("WIFI", "radio on in %lu ms", static_cast<unsigned long>(nowMs() - t0));
    wifitrace::noteRadioUp(true);
  } else if (!wifitrace::radioUpAtMs()) {
    wifitrace::noteRadioUp(true);
  }
  g_powered.store(true);
  pmHold(true);
  rt_wlan_config_autoreconnect(RT_FALSE);  // NetworkStartup owns retries
  // Modem power save off: the platform's policy for this polling-SDIO board (wlan_boot_policy.c) and the S31's.
  rt_wlan_set_powersave(g_ps.load() == WIFI_PS_NONE ? 0 : 1);
  readMacLocked();
  return true;
}

// Under g_radio. Station left, host driver closed, module powered down.
bool radioDownLocked(const char* why) {
  const uint32_t t0 = nowMs();
  g_ownStopAt.store(t0 | 1);
  if (rt_wlan_is_connected()) ownDisconnect();
  if (rt_wlan_get_mode(kSta) != RT_WLAN_NONE) {
    const rt_err_t r = rt_wlan_set_mode(kSta, RT_WLAN_NONE);
    if (r != RT_EOK) {
      LOG_ERR("WIFI", "radio off failed: %d", static_cast<int>(r));
      return false;
    }
  }
  rt_device_t dev = staDevice();
  const rt_err_t deep = dev ? rt_device_control(dev, WLAN_CTRL_PREPARE_DEEP, RT_NULL) : -RT_ENOSYS;
  g_lastDeep.store(static_cast<int>(deep));
  g_powered.store(deep != RT_EOK);
  if (deep == RT_EOK) pmHold(false);
  g_assocAt.store(0);
  wifitrace::noteRadioUp(false);
  g_lastOffMs.store(nowMs() - t0);
  g_powerOffs.fetch_add(1);
  LOG_INF("WIFI", "radio off (%s) in %lu ms, module %s (%d)", why, static_cast<unsigned long>(nowMs() - t0),
          deep == RT_EOK ? "powered down" : "still powered", static_cast<int>(deep));
  reapClosedThreads("radio off");
  return true;
}

void cancelOps() {
  rt_device_t dev = staDevice();
  if (!dev) return;
  rt_uint32_t mask = WLAN_CANCEL_ALL;
  rt_device_control(dev, WLAN_CTRL_CANCEL, &mask);
}

// v1709: the name a wildcard scan probes for as well (wlan_scan_probe_ssid): an AP that answers only probes for its
// own name (network A on the board 11-23: absent from most wildcard scans, found by every directed probe) then appears
// in the list and the cache. v1711: a second name (wlan_scan_probe_ssid2); both and the wildcard go out in one scan
// request (bobo_wifi probe 2, default; 1 = v1709's one name without the wildcard; 0 = off).
struct ProbeName {
  explicit ProbeName(const char* name, const char* second = nullptr) {
    clear();
    if (!wifitrace::probeSaved()) return;
    if (name) strncpy(wlan_scan_probe_ssid, name, 32);
    if (second) strncpy(wlan_scan_probe_ssid2, second, 32);
  }
  ~ProbeName() { clear(); }
  static void clear() {
    memset(wlan_scan_probe_ssid, 0, sizeof(wlan_scan_probe_ssid));
    memset(wlan_scan_probe_ssid2, 0, sizeof(wlan_scan_probe_ssid2));
  }
};

// The Wi-Fi page's list probes for the last-connected (else the first) saved network and one more saved network,
// the others taken in turn from one scan to the next.
void savedProbeNames(std::string& first, std::string& second) {
  static size_t turn = 0;
  first = WIFI_STORE.getLastConnectedSsid();
  second.clear();
  const size_t n = WIFI_STORE.getCredentialCount();
  if (first.empty() && n) {
    const auto s = WIFI_STORE.getSsidAt(0);
    if (s) first = *s;
  }
  for (size_t k = 0; k < n; ++k) {
    const auto s = WIFI_STORE.getSsidAt((turn + k) % n);
    if (s && *s != first) {
      second = *s;
      turn = (turn + k + 1) % n;
      break;
    }
  }
}

void doScan() {
  Lock radio(g_radio);
  std::string probe, probe2;
  savedProbeNames(probe, probe2);
  ProbeName probeName(probe.empty() ? nullptr : probe.c_str(), probe2.empty() ? nullptr : probe2.c_str());
  if (g_mode.load() != WIFI_MODE_STA || g_scanCancel.load()) {
    g_scanState.store(WIFI_SCAN_FAILED);
    return;
  }
  const uint32_t t0 = nowMs();
  rt_wlan_scan_result_clean();
  struct rt_wlan_scan_result* res = rt_wlan_scan_sync();
  if (res) g_lastScanAt.store(nowMs() | 1);
  int n = rt_wlan_scan_get_info_num();
  if (g_scanCancel.load() || !res) {
    g_scanState.store(WIFI_SCAN_FAILED);
    LOG_INF("WIFI", "scan %s after %lu ms", g_scanCancel.load() ? "cancelled" : "failed",
            static_cast<unsigned long>(nowMs() - t0));
    return;
  }
  if (n > kMaxScan) n = kMaxScan;
  struct rt_wlan_info* infos = n > 0 ? new (std::nothrow) rt_wlan_info[n] : nullptr;
  const int got = infos ? rt_wlan_scan_get_info(infos, n) : 0;
  int kept = 0;
  {
    Lock l(g_lock);
    if (!g_scan) g_scan = new (std::nothrow) ScanItem[kMaxScan];
    for (int i = 0; g_scan && i < got; ++i) {
      const rt_wlan_info& in = infos[i];
      if ((!in.ssid.len || in.hidden) && !g_showHidden) continue;
      ScanItem& s = g_scan[kept++];
      const size_t len = in.ssid.len > 32 ? 32 : in.ssid.len;
      memcpy(s.ssid, in.ssid.val, len);
      s.ssid[len] = 0;
      memcpy(s.bssid, in.bssid, 6);
      s.rssi = in.rssi;
      s.channel = in.channel;
      s.auth = authOf(in.security);
    }
    g_scanCount = kept;
  }
  delete[] infos;
  g_scanState.store(kept);
  // Counts only: SSIDs and BSSIDs stay out of the log.
  LOG_INF("WIFI", "scan: %d networks (%d reported) in %lu ms", kept, got, static_cast<unsigned long>(nowMs() - t0));
  // v1711: whether each saved network made the list (name hashes only, as `bobo_wifi scanlist` prints them).
  for (size_t k = 0, nSaved = WIFI_STORE.getCredentialCount(); k < nSaved && k < 8; ++k) {
    const auto s = WIFI_STORE.getSsidAt(k);
    if (!s) continue;
    int rssi = 0, ch = 0;
    bool seen = false;
    {
      Lock l(g_lock);
      for (int i = 0; g_scan && i < g_scanCount && !seen; ++i)
        if (*s == g_scan[i].ssid) {
          seen = true;
          rssi = g_scan[i].rssi;
          ch = g_scan[i].channel;
        }
    }
    const bool probed = wifitrace::probeSaved() && ((!probe.empty() && *s == probe) || (!probe2.empty() && *s == probe2));
    wifitrace::line("scan list: saved %u (%04x) %s%s, %d dBm ch %d", static_cast<unsigned>(k),
                    wifitrace::hash(s->data(), static_cast<unsigned>(s->size())), seen ? "listed" : "MISSING",
                    probed ? " (probed)" : "", rssi, ch);
  }
  pushEvent(ARDUINO_EVENT_WIFI_SCAN_DONE);
}

// SF-WIFI: what the scan put into RT-WLAN's cache, without names: totals, and every entry carrying our SSID (BSSID
// as a hash, channel, RSSI, security, band).
void traceCache(const char* ssid, int channel) {
  int n = rt_wlan_scan_get_info_num();
  if (n > kMaxScan) n = kMaxScan;
  struct rt_wlan_info* infos = n > 0 ? new (std::nothrow) rt_wlan_info[n] : nullptr;
  const int got = infos ? rt_wlan_scan_get_info(infos, n) : 0;
  const size_t sl = strlen(ssid);
  int ours = 0, hidden = 0, g24 = 0, g5 = 0, onCh = 0, best = -127;
  for (int i = 0; i < got; ++i) {
    const rt_wlan_info& in = infos[i];
    if (in.band == RT_802_11_BAND_5GHZ) ++g5; else ++g24;
    if (!in.ssid.len || in.hidden) ++hidden;
    if (channel > 0 && in.channel == channel) ++onCh;
    if (in.rssi > best) best = in.rssi;
    if (in.ssid.len == sl && !memcmp(in.ssid.val, ssid, sl)) {
      if (++ours <= 6)
        wifitrace::line("  our network: bss=%04x ch=%d %d dBm security=0x%lx band=%s",
                        wifitrace::hash(in.bssid, 6), static_cast<int>(in.channel), static_cast<int>(in.rssi),
                        static_cast<unsigned long>(in.security), in.band == RT_802_11_BAND_5GHZ ? "5G" : "2.4G");
    }
  }
  wifitrace::line("scan cache: %d entries (2.4G %d, 5G %d, hidden %d, on ch %d: %d, strongest %d dBm), ours %d", got,
                  g24, g5, hidden, channel, onCh, best, ours);
  delete[] infos;
}

// SF-WIFI: DHCP progress after an association (sampled by the worker every 100 ms until the address or 30 s).
std::atomic<uint32_t> g_watchAt{0};
uint8_t g_dhcpState = 255, g_dhcpTries = 255;
bool g_dhcpLink = false;

// Fast reconnect (SF-PWR 11-24): the last lease, asked for again on the next association with the same AP - DHCP
// INIT-REBOOT (RFC 2131 4.3.2): one REQUEST carrying the address instead of DISCOVER/OFFER/REQUEST, and lwIP binds a
// REBOOTING ack without the ARP probe (dhcp.c dhcp_recv). Board, 11-24 boot join: DISCOVER..BOUND 3.8 s (the router's
// OFFER came ~2.7 s after the first DISCOVER, the ARP check took ~0.9 s). A NAK (other network, lease gone) or no
// answer falls back to lwIP's own DISCOVER (dhcp_timeout: REBOOT_TRIES, then dhcp_discover). Only within the first
// half of the lease (T1) and only for the AP (BSSID) that granted it. RAM only: a reset starts over.
// `bobo_wifi fastdhcp 0|1` switches it (default on).
struct LastLease {
  bool valid = false;
  uint8_t bssid[6] = {};
  ip4_addr_t ip{};
  uint32_t gotAtMs = 0;
  uint32_t leaseS = 0;
  bool noReboot = false;  // this AP left an INIT-REBOOT unanswered: not asked again (this boot)
};
// An unanswered INIT-REBOOT costs lwIP's REBOOT_TRIES (1 s + 2 s) before its DISCOVER; we go back to DISCOVER
// ourselves after this. Board 11-24, home router: 3 of 3 INIT-REBOOT REQUESTs unanswered (no ACK, no NAK), while
// its DISCOVER..BOUND took 2.0-5.0 s (OFFER after 1-2.8 s, then ~0.9 s ARP probe).
constexpr uint32_t kFastBudgetMs = 600;
uint32_t g_fastAskedAt = 0;
bool g_fastAborted = false;
LastLease g_lease;
bool g_fastDhcp = true;
// How long after the association the request goes out. Board 11-24 (v1932, home router): every DHCP packet of the
// first ~2 s after an association went unanswered (the first DISCOVER at +0.1 s on each boot, both INIT-REBOOT
// REQUESTs at +0.2 s and +1.0 s), the DISCOVER at +2.0 s was answered.
uint32_t g_fastDelayMs = 0;
bool g_fastFell = false;          // asked, but lwIP went back to DISCOVER (no answer) - not a hit
uint32_t g_fastFor = 0;           // the association (g_watchAt value) the fast path was considered for
ip4_addr_t g_fastIp{};            // the address the tcpip thread asks for
std::atomic<int> g_fastResult{0};  // 1 asked, -1 lwIP had already moved on (nothing changed)
uint32_t g_fastHits = 0, g_fastTries = 0;

// On the tcpip thread: lwIP is still discovering (the port's dhcp_start sent the first DISCOVER) - switch to
// REBOOTING with the remembered address; dhcp_network_changed() sends the REQUEST (dhcp_reboot).
void fastDhcpOnTcpip(void* arg) {
  struct netif* ni = static_cast<struct netif*>(arg);
  struct dhcp* d = ni ? netif_dhcp_data(ni) : nullptr;
  if (!d || !netif_is_link_up(ni) || d->state != DHCP_STATE_SELECTING) {
    g_fastResult.store(-1);
    return;
  }
  ip4_addr_copy(d->offered_ip_addr, g_fastIp);
  d->state = DHCP_STATE_REBOOTING;
  dhcp_network_changed(ni);
  g_fastResult.store(1);
}

// On the tcpip thread: no answer within kFastBudgetMs - back to DISCOVER with lwIP's short first timeouts
// (dhcp_network_changed: any state but BOUND/RENEWING/REBINDING/REBOOTING/OFF resets tries and discovers).
void fastDhcpAbortOnTcpip(void* arg) {
  struct netif* ni = static_cast<struct netif*>(arg);
  struct dhcp* d = ni ? netif_dhcp_data(ni) : nullptr;
  if (!d || d->state != DHCP_STATE_REBOOTING) return;
  d->state = DHCP_STATE_INIT;
  dhcp_network_changed(ni);
}

void watchDhcp() {
  const uint32_t at = g_watchAt.load();
  if (!at) return;
  struct netdev* nd = netdev_get_by_name("w0");
  struct netif* ni = nd ? static_cast<struct netif*>(nd->user_data) : nullptr;
  struct dhcp* d = ni ? netif_dhcp_data(ni) : nullptr;
  const uint8_t st = d ? d->state : 254, tries = d ? d->tries : 0;
  const bool link = ni && netif_is_link_up(ni);
  const bool ip = ni && !ip4_addr_isany_val(*netif_ip4_addr(ni));
  if (st != g_dhcpState || tries != g_dhcpTries || link != g_dhcpLink) {
    wifitrace::line("dhcp: state %u tries %u link %s ip %s (%lu ms after association)", st, tries, link ? "up" : "down",
                    ip ? "yes" : "no", static_cast<unsigned long>(nowMs() - at));
    g_dhcpState = st;
    g_dhcpTries = tries;
    g_dhcpLink = link;
  }
  if (g_fastFor == at && g_fastResult.load() == 1 &&
      (st == DHCP_STATE_SELECTING || st == DHCP_STATE_REQUESTING || st == DHCP_STATE_CHECKING))
    g_fastFell = true;
  if (g_fastFor == at && g_fastResult.load() == 1 && !g_fastAborted && !ip && st == DHCP_STATE_REBOOTING &&
      nowMs() - g_fastAskedAt >= kFastBudgetMs) {
    g_fastAborted = true;
    g_fastFell = true;
    g_lease.noReboot = true;
    tcpip_callback(fastDhcpAbortOnTcpip, ni);
    wifitrace::line("dhcp: fast path not answered in %lu ms - normal DHCP; this AP is not asked again",
                    static_cast<unsigned long>(kFastBudgetMs));
  }
  if (g_fastFor != at && !ip && link && st == DHCP_STATE_SELECTING && nowMs() - at >= g_fastDelayMs &&
      !g_lease.noReboot) {
    g_fastFor = at;
    g_fastFell = false;
    g_fastAborted = false;
    struct rt_wlan_info cur;
    INVALID_INFO(&cur);
    rt_wlan_get_info(&cur);
    const uint32_t age = nowMs() - g_lease.gotAtMs;
    const uint32_t t1 = g_lease.leaseS >= 0xFFFFFFFFu / 500u ? 12u * 3600u * 1000u : g_lease.leaseS * 500u;
    if (g_fastDhcp && g_lease.valid && !memcmp(cur.bssid, g_lease.bssid, 6) && age < t1) {
      g_fastIp = g_lease.ip;
      g_fastResult.store(0);
      g_fastAskedAt = nowMs();
      ++g_fastTries;
      const err_t e = tcpip_callback(fastDhcpOnTcpip, ni);
      wifitrace::line("dhcp: fast path - asking for the last address again (lease %lus, got %lus ago)%s",
                      static_cast<unsigned long>(g_lease.leaseS), static_cast<unsigned long>(age / 1000),
                      e == ERR_OK ? "" : " - could not queue it");
    }
  }
  if (ip) {
    const int fast = g_fastFor == at ? g_fastResult.load() : 0;
    const bool hit = fast == 1 && !g_fastFell;
    if (hit) ++g_fastHits;
    const char* how = hit ? ", fast path" : fast == 1 ? ", fast path not answered - normal DHCP" : fast == -1 ? ", fast path too late" : "";
    wifitrace::line("dhcp: address %lu ms after association (tries %u%s)", static_cast<unsigned long>(nowMs() - at), tries,
                    how);
    LOG_INF("WIFI", "address %lu ms after association%s", static_cast<unsigned long>(nowMs() - at), how);
    // Remember this lease for the next association with this AP.
    struct rt_wlan_info cur;
    INVALID_INFO(&cur);
    rt_wlan_get_info(&cur);
    const bool sameAp = g_lease.valid && !memcmp(g_lease.bssid, cur.bssid, 6);
    g_lease.noReboot = (sameAp && g_lease.noReboot) || (fast == 1 && !hit);
    g_lease.valid = d != nullptr;
    memcpy(g_lease.bssid, cur.bssid, 6);
    g_lease.ip = *netif_ip4_addr(ni);
    g_lease.gotAtMs = nowMs();
    g_lease.leaseS = d ? d->offered_t0_lease : 0;
    g_watchAt.store(0);
  } else if (nowMs() - at > 30000) {
    wifitrace::failure("no DHCP address 30 s after association");
    g_watchAt.store(0);
  } else if (!g_assocAt.load()) {
    wifitrace::line("dhcp watch stopped: association gone after %lu ms", static_cast<unsigned long>(nowMs() - at));
    g_watchAt.store(0);
  }
}

void doJoin(uint32_t gen) {
  Lock radio(g_radio);
  char ssid[33], pass[65];
  int channel;
  {
    Lock l(g_lock);
    memcpy(ssid, g_ssid, sizeof(ssid));
    memcpy(pass, g_pass, sizeof(pass));
    channel = g_joinChannel;
  }
  auto superseded = [gen] { return gen != g_joinGen.load() || g_mode.load() != WIFI_MODE_STA; };
  if (superseded()) {
    wifitrace::line("join superseded before it started");
    return;
  }
  if (!wifitrace::active()) wifitrace::begin("join (reconnect)");
  {
    const uint32_t up = wifitrace::radioUpAtMs();
    const uint32_t age = up ? nowMs() - up : 0;
    const uint32_t pre = wifitrace::preScanDelayMs();
    // v1718 (boot, board logs): the scans of the first ~3 s after the boot's driver start
    // hear 0-3 APs (later ones 30+), so the stored-channel attempt missed every time and the join fell back to two
    // full scans (address at ~20 s after reset). In the first 30 s after reset the first scan waits until the radio
    // has been up 3.5 s.
    const uint32_t bootQuiet = nowMs() < 30000 && age < 3500 ? 3500 - age : 0;
    const uint32_t preWait = pre && age < pre ? pre - age : 0;
    const uint32_t wait = bootQuiet > preWait ? bootQuiet : preWait;
    if (wait) {
      wifitrace::line("%s: waiting %lu ms before the first scan",
                      bootQuiet >= preWait ? "boot (the radio hears no APs yet)" : "experiment",
                      static_cast<unsigned long>(wait));
      rt_thread_mdelay(static_cast<rt_int32_t>(wait));
    }
    wifitrace::line("join on worker: %s scan (ch %d), radio up for %lu ms, link %s", channel > 0 ? "channel" : "full",
                    channel, static_cast<unsigned long>(up ? nowMs() - up : 0),
                    rt_wlan_is_connected() ? "connected (dropping it)" : "idle");
  }
  const uint32_t t0 = nowMs();
  if (rt_wlan_is_connected()) ownDisconnect();
  auto directConnect = [&]() {
    // Experiment: the vendor service's join (src/services/net/wlan_service.c: rt_wlan_connect_adv with the SSID).
    struct rt_wlan_info dinfo;
    INVALID_INFO(&dinfo);
    dinfo.ssid.len = static_cast<rt_uint8_t>(strlen(ssid));
    memcpy(dinfo.ssid.val, ssid, dinfo.ssid.len);
    dinfo.security = pass[0] ? SECURITY_UNKNOWN : SECURITY_OPEN;
    wifitrace::line("experiment: direct join, no scan of ours (vendor wlan_service way)");
    const rt_err_t dr = rt_wlan_connect_adv(&dinfo, pass);
    memset(pass, 0, sizeof(pass));
    wifitrace::line("rt_wlan_connect_adv = %d after %lu ms", static_cast<int>(dr), static_cast<unsigned long>(nowMs() - t0));
    if (gen != g_joinGen.load()) {
      if (dr == RT_EOK) ownDisconnect();
      wifitrace::end(false, "superseded during connect (caller stopped this join)");
      return;
    }
    if (dr != RT_EOK) {
      LOG_INF("WIFI", "join (direct) failed: %d after %lu ms", static_cast<int>(dr),
              static_cast<unsigned long>(nowMs() - t0));
      joinFailed(WL_CONNECT_FAILED, WIFI_REASON_CONNECTION_FAIL);
      wifitrace::failure("direct connect refused");
      wifitrace::end(false, "direct connect refused");
      return;
    }
    struct rt_wlan_info cur;
    INVALID_INFO(&cur);
    rt_wlan_get_info(&cur);
    g_assocAt.store(nowMs() | 1);
    g_dhcpState = g_dhcpTries = 255;
    g_dhcpLink = false;
    g_watchAt.store(nowMs() | 1);
    wifitrace::line("associated (direct) in %lu ms; waiting for DHCP", static_cast<unsigned long>(nowMs() - t0));
    g_link.store(WL_DISCONNECTED);
    LOG_INF("WIFI", "associated (direct) in %lu ms (channel %d, %d dBm)", static_cast<unsigned long>(nowMs() - t0),
            static_cast<int>(cur.channel), static_cast<int>(rt_wlan_get_rssi()));
    arduino_event_info_t dev{};
    fillSsid(dev.wifi_sta_connected.ssid, dev.wifi_sta_connected.ssid_len, ssid);
    memcpy(dev.wifi_sta_connected.bssid, cur.bssid, 6);
    dev.wifi_sta_connected.channel = static_cast<uint8_t>(cur.channel > 0 ? cur.channel : 0);
    dev.wifi_sta_connected.authmode = authOf(cur.security);
    pushEvent(ARDUINO_EVENT_WIFI_STA_CONNECTED, &dev);
  };
  if (wifitrace::directJoin()) {
    directConnect();
    return;
  }
  // SF-WIFI v1708 (from the board test matrix):
  //  - no second scan: a scan of the last 15 s that has the AP (the Wi-Fi page's list, NetworkStartup's) is reused;
  //  - the saved name differs from the AP's only in letter case and exactly one AP matches: the AP's spelling is used;
  //  - the AP missing from the scan: one directed scan with the name (probe requests carry the SSID, finds a hidden
  //    AP too) before "not found";
  //  - a refused connect is tried once more; only two refusals after the AP started the 4-way handshake (EAPOL seen)
  //    are reported as a wrong passphrase, anything else as "no response".
  struct rt_wlan_info info;
  INVALID_INFO(&info);
  auto lookup = [&]() -> bool {
    if (rt_wlan_find_best_by_cache(ssid, &info) == RT_TRUE) return true;
    if (!wifitrace::caseFallback()) return false;
    int n = rt_wlan_scan_get_info_num();
    if (n > kMaxScan) n = kMaxScan;
    struct rt_wlan_info* all = n > 0 ? new (std::nothrow) rt_wlan_info[n] : nullptr;
    const int got = all ? rt_wlan_scan_get_info(all, n) : 0;
    const size_t sl = strlen(ssid);
    char spelling[33] = {};
    int spellings = 0;
    for (int i = 0; i < got; ++i) {
      if (all[i].ssid.len != sl || strncasecmp(reinterpret_cast<const char*>(all[i].ssid.val), ssid, sl)) continue;
      if (spellings && !memcmp(spelling, all[i].ssid.val, sl)) continue;
      memcpy(spelling, all[i].ssid.val, sl);
      ++spellings;
    }
    delete[] all;
    if (spellings != 1) return false;
    memcpy(ssid, spelling, sl);  // same length; the AP's spelling from here on
    wifitrace::line("saved name differs from the AP's only in letter case: joining with the AP's spelling (net=%04x)",
                    wifitrace::hash(ssid, static_cast<unsigned>(sl)));
    return rt_wlan_find_best_by_cache(ssid, &info) == RT_TRUE;
  };
  bool found = false;
  const uint32_t lastScan = g_lastScanAt.load();
  if (wifitrace::reuseScan() && lastScan && nowMs() - lastScan < 15000) {
    found = lookup();
    if (found)
      wifitrace::line("reusing the scan of %lu ms ago (no second scan)", static_cast<unsigned long>(nowMs() - lastScan));
  }
  // v1716 (boot, board log +13.992 / +16.807): a scan in which the driver heard no AP at all is not "not found" -
  // the radio was not hearing yet. Within 20 s of a power-up it is repeated after 1 s, at most twice.
  auto heardNothing = []() {
    wlan_trace_counters c;
    wlan_trace_get(&c);
    const uint32_t up = wifitrace::radioUpAtMs();
    return c.scan_last_rc == 0 && c.scan_last_raw == 0 && up && nowMs() - up < 20000;
  };
  if (!found) {
    auto scanOnce = [&]() {
      if (channel > 0) {
        // v1716: the adapter scans this one channel only (name + wildcard), ~0.1 s instead of 2.8 s.
        struct rt_wlan_info filter;
        INVALID_INFO(&filter);
        filter.ssid.len = static_cast<rt_uint8_t>(strlen(ssid));
        memcpy(filter.ssid.val, ssid, filter.ssid.len);
        filter.channel = static_cast<rt_int16_t>(channel);
        rt_wlan_scan_result_clean();
        rt_wlan_scan_with_info(&filter);
      } else {
        ProbeName probeName(ssid);  // v1709: the wildcard scan probes for the target too
        rt_wlan_scan_result_clean();
        rt_wlan_scan_sync();
      }
      g_lastScanAt.store(nowMs() | 1);
    };
    scanOnce();
    if (superseded()) {
      wifitrace::line("join superseded during the scan (%lu ms)", static_cast<unsigned long>(nowMs() - t0));
      return;
    }
    found = lookup();
    for (int k = 0; !found && k < 2 && heardNothing() && !superseded(); ++k) {
      wifitrace::line("the scan heard no AP at all (radio up for %lu ms): scanning again in 1 s",
                      static_cast<unsigned long>(nowMs() - wifitrace::radioUpAtMs()));
      rt_thread_mdelay(1000);
      scanOnce();
      found = lookup();
    }
    if (superseded()) {
      wifitrace::line("join superseded during the scan (%lu ms)", static_cast<unsigned long>(nowMs() - t0));
      return;
    }
  }
  const uint32_t scanned = nowMs() - t0;
  wifitrace::line("scan for the join took %lu ms", static_cast<unsigned long>(scanned));
  traceCache(ssid, channel);
  for (int k = 0; !found && k < wifitrace::rescans() && !superseded(); ++k) {
    wifitrace::line("rescan %d of %d (directed, with the name)", k + 1, wifitrace::rescans());
    struct rt_wlan_info filter;
    INVALID_INFO(&filter);
    filter.ssid.len = static_cast<rt_uint8_t>(strlen(ssid));
    memcpy(filter.ssid.val, ssid, filter.ssid.len);
    rt_wlan_scan_result_clean();
    rt_wlan_scan_with_info(&filter);
    g_lastScanAt.store(nowMs() | 1);
    found = lookup();
    traceCache(ssid, 0);
  }
  if (!found && wifitrace::fallbackDirect() && !superseded()) {
    wifitrace::line("experiment: not in the scan - direct join instead");
    directConnect();
    return;
  }
  if (!found) {
    LOG_INF("WIFI", "join: network not found (%s scan, %lu ms)", channel > 0 ? "channel" : "full",
            static_cast<unsigned long>(scanned));
    joinFailed(WL_NO_SSID_AVAIL, WIFI_REASON_NO_AP_FOUND);
    wifitrace::failure("network not found in the scan");
    wifitrace::end(false, "not found");
    return;
  }
  wifitrace::line("connect to bss=%04x ch=%d %d dBm security=0x%lx", wifitrace::hash(info.bssid, 6),
                  static_cast<int>(info.channel), static_cast<int>(info.rssi), static_cast<unsigned long>(info.security));
  const uint32_t tc = nowMs();
  const bool secured = info.security != SECURITY_OPEN;
  rt_err_t r = -RT_ERROR;
  int refusedAfterEapol = 0, attempts = 0;
  bool handshakeTimeout = false;
  for (int attempt = 0; attempt <= wifitrace::connectRetries(); ++attempt) {
    const unsigned e0 = wlan_log_eapol_rx(), k0 = wlan_wpa_eapol_key_rx(), w0 = wlan_wpa_wrong_key();
    const unsigned c0 = wlan_wpa_join_cuts();
    const uint32_t ta = nowMs();
    wlan_wpa_join_begin(wifitrace::m1Abort());  // v1716: message 1 sent again and again -> the attempt ends there
    r = rt_wlan_connect(ssid, pass);
    wlan_wpa_join_end();
    const bool cut = wlan_wpa_join_cuts() != c0;
    ++attempts;
    // v1713: counted where the supplicant gets the frames and gives its verdict (wlan_log.c), not from its log; the
    // log's own count (trace >= 1) is printed only. Without a WRONG_KEY verdict there is no fast "wrong password":
    // the join is retried as in v1711 - a missing signal never turns into a false one.
    const unsigned frames = wlan_wpa_eapol_key_rx() - k0, logged = wlan_log_eapol_rx() - e0;
    const bool wrongKey = wlan_wpa_wrong_key() != w0;
    const bool eapol = frames != 0;
    // Board 11-23 (v1708): a wrong passphrase = the AP's EAPOL arrives, then the driver gives up after ~11.9 s
    // (4-way handshake timeouts); a transient refusal ended after ~4.2 s. The first kind is not retried: the Wi-Fi
    // page (15 s) can still show "wrong password".
    // v1712 (board 11-23 06:47, network A, board log +279.710): A's AP ends the handshake after 7.0 s (fw reason 15)
    // - under the 9 s above, so v1711 retried and took 20.1 s. Its signature: the AP sent message 1 of the 4-way
    // handshake 4 times (our message 2 never passed its MIC check); a good handshake brings 2 frames (1 and 3) and
    // succeeds. A refusal after 3 or more EAPOL frames is the passphrase too, without the retry.
    // v1713: and only with the supplicant's WRONG_KEY verdict for this attempt.
    if (r != RT_EOK && wrongKey && (frames >= 3 || nowMs() - ta >= 9000)) handshakeTimeout = true;
    wifitrace::line("rt_wlan_connect = %d after %lu ms (attempt %d, EAPOL-Key frames %u, log lines %u, supplicant %s, "
                    "message 1 x%u%s)",
                    static_cast<int>(r), static_cast<unsigned long>(nowMs() - tc), attempt + 1, frames, logged,
                    wrongKey ? "WRONG_KEY" : "-", wlan_wpa_join_m1(), cut ? ", cut by us" : "");
    if (r == RT_EOK || gen != g_joinGen.load() || superseded() || handshakeTimeout) break;
    if (eapol) ++refusedAfterEapol;
  }
  memset(pass, 0, sizeof(pass));
  if (gen != g_joinGen.load()) {
    if (r == RT_EOK) ownDisconnect();
    wifitrace::end(false, "superseded during connect (caller stopped this join)");
    return;
  }
  if (r != RT_EOK) {
    LOG_INF("WIFI", "join failed: %d after %lu ms (scan %lu ms)", static_cast<int>(r),
            static_cast<unsigned long>(nowMs() - t0), static_cast<unsigned long>(scanned));
    // RT-WLAN reports no 802.11 reason. Wrong passphrase only when every attempt got as far as the AP's EAPOL.
    const bool passphrase = secured && (handshakeTimeout || (refusedAfterEapol >= attempts && attempts >= 2));
    joinFailed(WL_CONNECT_FAILED, passphrase ? WIFI_REASON_AUTH_FAIL : WIFI_REASON_CONNECTION_FAIL);
    wifitrace::failure(passphrase ? "connect refused after the 4-way handshake began, every attempt: passphrase"
                                  : "connect refused (no response / handshake did not start)");
    wifitrace::end(false, "connect refused");
    return;
  }
  g_assocAt.store(nowMs() | 1);
  g_dhcpState = g_dhcpTries = 255;
  g_dhcpLink = false;
  g_watchAt.store(nowMs() | 1);
  wifitrace::line("associated: scan %lu + connect %lu ms; waiting for DHCP", static_cast<unsigned long>(scanned),
                  static_cast<unsigned long>(nowMs() - tc));
  g_link.store(WL_DISCONNECTED);  // WL_CONNECTED once the address arrives (rt_wlan_is_ready)
  LOG_INF("WIFI", "associated in %lu ms (scan %lu ms, channel %d, %d dBm)", static_cast<unsigned long>(nowMs() - t0),
          static_cast<unsigned long>(scanned), static_cast<int>(info.channel), static_cast<int>(info.rssi));
  arduino_event_info_t ev{};
  fillSsid(ev.wifi_sta_connected.ssid, ev.wifi_sta_connected.ssid_len, ssid);
  memcpy(ev.wifi_sta_connected.bssid, info.bssid, 6);
  ev.wifi_sta_connected.channel = static_cast<uint8_t>(info.channel);
  ev.wifi_sta_connected.authmode = authOf(info.security);
  pushEvent(ARDUINO_EVENT_WIFI_STA_CONNECTED, &ev);
}

void workerMain(void*) {
  for (;;) {
    rt_ubase_t job = 0;
    const rt_int32_t wait = g_watchAt.load() ? rt_tick_from_millisecond(100) : RT_WAITING_FOREVER;
    if (rt_mb_recv(&g_jobs, &job, wait) != RT_EOK) {
      watchDhcp();
      continue;
    }
    watchDhcp();
    switch (job) {
      case kJobJoin:
        doJoin(g_joinGen.load());
        break;
      case kJobScan:
        doScan();
        break;
      case kJobRadioUp: {
        // U7: WiFi.mode(STA) from the UI thread hands the power-up (SDIO reselect + firmware, ~3 s) to this worker;
        // the scan/join jobs it queues next run after it (one mailbox, FIFO).
        const uint32_t t0 = nowMs();
        const bool booted = waitBoot(20000);
        bool ok = false;
        {
          Lock radio(g_radio);
          if (g_mode.load() == WIFI_MODE_STA) ok = booted && radioUpLocked();
          else ok = true;  // switched off again meanwhile
        }
        rt_kprintf("[WJ] radio power-up on the worker %s in %lu ms (for the UI thread)\n", ok ? "done" : "FAILED",
                   static_cast<unsigned long>(nowMs() - t0));
        if (!ok && g_mode.load() == WIFI_MODE_STA) {
          g_mode.store(WIFI_MODE_NULL);
          g_link.store(WL_STOPPED);
          if (g_scanState.load() == WIFI_SCAN_RUNNING) g_scanState.store(WIFI_SCAN_FAILED);
          pushEvent(ARDUINO_EVENT_WIFI_STA_STOP);
        } else if (ok && g_mode.load() == WIFI_MODE_STA) {
          pushEvent(ARDUINO_EVENT_WIFI_STA_START);
        }
        break;
      }
      case kJobBootDone: {
        Lock radio(g_radio);
        if (g_mode.load() == WIFI_MODE_NULL && g_powered.load()) {
          if (g_staWaiting.load() > 0)
            rt_kprintf("[WJ] boot start done: module kept on for the WiFi.mode(STA) waiting for it\n");
          else
            radioDownLocked("boot start done, no user");
        }
        break;
      }
      default:
        break;
    }
    deliverEvents();
  }
}

}  // namespace

// Boot order. The SDMMC1 host (the module, "sd0") registers before the TF card's SDMMC2 host, and the SDK probes them
// one after the other on one thread: the module's probe (~0.6 s, a CMD8 timeout of an SDIO-only card) delayed the
// card, and so BoBo's start, and the driver start (firmware download, ~2.9 s) overlapped BoBo's first screen.
// Both now wait until BoBo's home is on the glass (bobo_wifi_boot_release(), app/bobo_app_sifli.cpp), the first
// radio request, or 10 s: --wrap=mmcsd_change holds back the module host's probe, --wrap=aic_wifi_demo_test the
// driver start (project-ab/SConstruct).
extern "C" void __real_mmcsd_change(struct rt_mmcsd_host* host);
namespace {
struct rt_mmcsd_host* g_sdioHost = nullptr;  // the module's host, its probe held back
std::atomic<bool> g_bootGo{false};
struct rt_semaphore g_bootSem;
bool g_bootSemReady = false;
}  // namespace

// The SDK's host init (drv_sdio.c sdiox_init) then polls mmcsd_get_stat() up to 3 s for the probe it asked for: that
// one poll is answered "done" for the held-back module host (v802 without this stalled the boot 3 s).
std::atomic<bool> g_fakeProbeDone{false};

extern "C" void bobo_sd_note_host(struct rt_mmcsd_host* host);  // SF-USERFIX: TF hot-plug (hal/sifli/sd_mount.cpp)
extern "C" void __wrap_mmcsd_change(struct rt_mmcsd_host* host) {
  bobo_sd_note_host(host);
  if (host && !g_sdioHost && !g_bootGo.load() && strcmp(host->name, "sd0") == 0) {
    g_sdioHost = host;
    g_fakeProbeDone.store(true);
    return;
  }
  __real_mmcsd_change(host);
}

extern "C" uint8_t __real_mmcsd_get_stat(void);
extern "C" uint8_t __wrap_mmcsd_get_stat(void) {
  if (g_fakeProbeDone.exchange(false)) return 1;
  return __real_mmcsd_get_stat();
}

extern "C" void bobo_wifi_boot_release(void) {
  if (g_bootGo.exchange(true)) return;
  if (g_bootSemReady) rt_sem_release(&g_bootSem);
}

// The SDK driver's start on the board's boot thread (bsp_wifi.c), wrapped.
extern "C" void __real_aic_wifi_demo_test(void);
extern "C" void aicwf_sdio_pdn_wifi(void);  // SDK port (plat_port.c): the module's power-enable pin low
extern "C" void __wrap_aic_wifi_demo_test(void) {
  g_bootStage.store(1);
  const uint32_t w0 = nowMs();
  if (g_bootSemReady && !g_bootGo.load()) rt_sem_take(&g_bootSem, rt_tick_from_millisecond(10000));
  g_bootGo.store(true);
  g_bootStage.store(2);
  const uint32_t t0 = nowMs();
  uint32_t seenMs = 0;
  if (g_sdioHost) {
    __real_mmcsd_change(g_sdioHost);  // probe the module now
    for (int i = 0; i < 150 && !g_sdioHost->card; ++i) rt_thread_mdelay(20);
    seenMs = nowMs() - t0;
    // RT-Thread's sdio_init_card() sets host->card FIRST, then reads the CCCR/CIS, switches the clock (24 MHz) and
    // the bus width, initializes the functions and only at the end puts the card on the SDIO card list
    // (sdio_register_card). The detect thread holds the host's bus lock for the whole probe: wait for it to let go.
    // v806 started the SDK as soon as host->card appeared (2 boots of 2): the SDK's own wait (mmcsd_get_stat) is
    // already 1 from the TF card, so it registered the AIC SDIO driver before the card was on the list; the driver's
    // probe - which sets the runtime chip id from the CIS - ran after wifi_open had failed ("runtime chipmatch
    // unmatched") and aic_wifi_demo_test() then polls GetWiFiInitStat() forever with the module powered. v801-v804
    // got the order right by the timing of the 20 ms poll only (v804's one "driver not started" was this).
    if (g_sdioHost->card) {
      mmcsd_host_lock(g_sdioHost);
      mmcsd_host_unlock(g_sdioHost);
    }
  }
  const bool card = g_sdioHost && g_sdioHost->card;  // a failed probe clears host->card again
  LOG_INF("WIFI", "driver start after %lu ms wait (SDIO card %s: seen in %lu ms, probe done in %lu ms)",
          static_cast<unsigned long>(t0 - w0), card ? "ready" : "MISSING", static_cast<unsigned long>(seenMs),
          static_cast<unsigned long>(nowMs() - t0));
  if (g_sdioHost && !card) {
    // The SDK's start would wait for the driver forever: don't start it, power the module down (as
    // wlan_radio_power.c does: card clock off under the bus lock, then the SDK's power pin helper).
    mmcsd_host_lock(g_sdioHost);
    mmcsd_set_clock(g_sdioHost, 0);
    aicwf_sdio_pdn_wifi();
    mmcsd_host_unlock(g_sdioHost);
    g_powered.store(false);
    g_bootStage.store(4);
    g_boot.store(-1);
    LOG_ERR("WIFI", "driver start skipped: the module's SDIO card did not come up; module powered down");
    return;
  }
  g_bootStage.store(3);
  __real_aic_wifi_demo_test();
  g_bootStage.store(4);
  const bool ok = rt_wlan_get_mode(kSta) == RT_WLAN_STATION;
  g_boot.store(ok ? 1 : -1);
  LOG_INF("WIFI", "driver start %s in %lu ms", ok ? "done" : "FAILED", static_cast<unsigned long>(nowMs() - t0));
  if (g_ready) rt_mb_send(&g_jobs, kJobBootDone);
}

extern "C" unsigned bobo_wifi_closed_threads(void) { return closedThreads(); }

extern "C" int bobo_wifi_init(void) {
  if (g_ready) return 0;
  rt_mutex_init(&g_lock, "wifil", RT_IPC_FLAG_PRIO);
  rt_mutex_init(&g_radio, "wifir", RT_IPC_FLAG_PRIO);
  rt_mb_init(&g_jobs, "wifij", g_jobPool, sizeof(g_jobPool) / sizeof(g_jobPool[0]), RT_IPC_FLAG_FIFO);
  rt_sem_init(&g_bootSem, "wifib", 0, RT_IPC_FLAG_FIFO);
  g_bootSemReady = true;
  const rt_wlan_event_t events[] = {RT_WLAN_EVT_READY, RT_WLAN_EVT_STA_DISCONNECTED};
  for (rt_wlan_event_t e : events) rt_wlan_register_event_handler(e, onWlanEvent, RT_NULL);
  rt_thread_t t = rt_thread_create("wifi", workerMain, RT_NULL, 4096, 20, 10);  // 6 KiB: 22% used
  if (!t) return -RT_ENOMEM;
  g_ready = true;
  wlan_log_set_redact(g_ssid, g_pass);  // second line of defence of the AIC log filter (wlan_log.c)
  wlan_log_set_trace(static_cast<unsigned>(wifitrace::level()));
  rt_thread_startup(t);
  if (g_boot.load() != 0) rt_mb_send(&g_jobs, kJobBootDone);
  return 0;
}
// After the WLAN framework (rt_wlan_init) and before the board's driver start (INIT_APP).
INIT_ENV_EXPORT(bobo_wifi_init);

// --- WiFiClass ---

wl_status_t WiFiClass::status() const {
  if (g_mode.load() == WIFI_MODE_NULL) return WL_STOPPED;
  if (rt_wlan_is_ready()) return WL_CONNECTED;
  return static_cast<wl_status_t>(g_link.load());
}

wifi_mode_t WiFiClass::getMode() const { return static_cast<wifi_mode_t>(g_mode.load()); }

bool WiFiClass::mode(const wifi_mode_t m) {
  if (m == WIFI_MODE_AP || m == WIFI_MODE_APSTA) {
    LOG_ERR("WIFI", "access point mode: not on SiFli yet");
    return false;
  }
  if (m == WIFI_MODE_STA) {
    if (g_mode.load() == WIFI_MODE_STA) return true;
    {
      // U7 (v1708): the UI thread ("main": BoBo's loop - the Wi-Fi page calls this from startWifiScan) does not wait
      // ~3 s for the module: the worker powers it up, the page's scan/join queue behind it.
      const rt_thread_t self = rt_thread_self();
      if (wifitrace::asyncRadio() && g_ready && self && !strncmp(self->name, "main", 4)) {
        g_mode.store(WIFI_MODE_STA);
        g_link.store(WL_DISCONNECTED);
        rt_mb_send(&g_jobs, kJobRadioUp);
        rt_kprintf("[WJ] WiFi.mode(STA) from the UI thread: power-up handed to the worker\n");
        return true;
      }
    }
    const uint32_t tCall = nowMs();
    const bool bootPending = g_boot.load() == 0;
    struct ModeLog {
      uint32_t t, bootWait = 0;
      bool pending;
      ~ModeLog() {
        const rt_thread_t self = rt_thread_self();
        rt_kprintf("[WJ] WiFi.mode(STA) blocked thread %.8s (prio %d) for %lu ms%s\n", self ? self->name : "?",
                   self ? static_cast<int>(self->current_priority) : -1, static_cast<unsigned long>(nowMs() - t),
                   pending ? " (incl. the held-back driver start)" : "");
      }
    } modeLog{tCall, 0, bootPending};
    g_staWaiting.fetch_add(1);
    struct StaWaiting {
      ~StaWaiting() { g_staWaiting.fetch_sub(1); }
    } staWaiting;
    if (!waitBoot(20000)) {
      // stage: 0 the board's driver start never ran, 1 waiting for BoBo's release, 2 SDIO probe of the module,
      // 3 inside the SDK's driver start (firmware download), 4 returned (then state -1: STA mode not up)
      LOG_ERR("WIFI", "driver not started (state %d, stage %d, SDIO card %s)", g_boot.load(), g_bootStage.load(),
              g_sdioHost ? (g_sdioHost->card ? "ready" : "missing") : "no host");
      return false;
    }
    {
      Lock radio(g_radio);
      if (!radioUpLocked()) return false;
      g_mode.store(WIFI_MODE_STA);
      g_link.store(WL_DISCONNECTED);
    }
    pushEvent(ARDUINO_EVENT_WIFI_STA_START);
    return true;
  }
  // Off.
  if (g_mode.load() == WIFI_MODE_NULL && !g_powered.load()) return true;
  if (wifitrace::active()) {
    const rt_thread_t self = rt_thread_self();
    char how[64];
    snprintf(how, sizeof(how), "radio switched off by thread %.8s during the join", self ? self->name : "?");
    wifitrace::end(false, how);
  }
  if (wifitrace::keepPowered() && g_boot.load() != 0) {
    // Experiment (b): the module stays powered with its driver open; only the link goes.
    g_mode.store(WIFI_MODE_NULL);
    g_joinGen.fetch_add(1);
    g_scanCancel.store(true);
    cancelOps();
    {
      Lock radio(g_radio);
      g_scanCancel.store(false);
      if (g_scanState.load() == WIFI_SCAN_RUNNING) g_scanState.store(WIFI_SCAN_FAILED);
      if (rt_wlan_is_connected()) ownDisconnect();
      g_assocAt.store(0);
      g_link.store(WL_STOPPED);
    }
    rt_kprintf("[WJ] radio off requested: kept powered (experiment keep=1)\n");
    pushEvent(ARDUINO_EVENT_WIFI_STA_STOP);
    return true;
  }
  g_mode.store(WIFI_MODE_NULL);  // a queued join or scan now finds the radio unwanted
  g_joinGen.fetch_add(1);
  g_scanCancel.store(true);
  cancelOps();
  if (g_boot.load() == 0) return true;  // the boot start powers it down when it ends (kJobBootDone)
  bool ok;
  {
    Lock radio(g_radio);
    g_scanCancel.store(false);
    if (g_scanState.load() == WIFI_SCAN_RUNNING) g_scanState.store(WIFI_SCAN_FAILED);
    ok = radioDownLocked("off");
    g_link.store(WL_STOPPED);
  }
  pushEvent(ARDUINO_EVENT_WIFI_STA_STOP);
  return ok;
}

bool WiFiClass::enableSTA(const bool enable) { return enable ? mode(WIFI_MODE_STA) : mode(WIFI_MODE_NULL); }

wl_status_t WiFiClass::begin(const char* ssid, const char* passphrase, const int32_t channel, const uint8_t* bssid,
                             const bool connect) {
  if (!ssid || !*ssid || strlen(ssid) > 32) return WL_CONNECT_FAILED;
  const size_t pl = passphrase ? strlen(passphrase) : 0;
  if (pl && (pl < 8 || pl > 64)) return WL_CONNECT_FAILED;  // arduino-esp32's check
  if (pl > RT_WLAN_PASSWORD_MAX_LENGTH) {
    LOG_ERR("WIFI", "passphrase of %u bytes: RT-WLAN takes at most %d", static_cast<unsigned>(pl),
            RT_WLAN_PASSWORD_MAX_LENGTH);
    g_link.store(WL_CONNECT_FAILED);
    return WL_CONNECT_FAILED;
  }
  {
    const rt_thread_t self = rt_thread_self();
    char what[96];
    snprintf(what, sizeof(what), "WiFi.begin net=%04x channel hint %d bssid %s %s, radio %s",
             wifitrace::hash(ssid, static_cast<unsigned>(strlen(ssid))), static_cast<int>(channel),
             bssid ? "pinned" : "any", pl ? "secured" : "open", g_mode.load() == WIFI_MODE_STA ? "on" : "off");
    if (wifitrace::active()) wifitrace::end(false, "replaced by a new WiFi.begin");
    wifitrace::begin(what);
    (void)self;
  }
  if (g_mode.load() != WIFI_MODE_STA && !mode(WIFI_MODE_STA)) {
    wifitrace::failure("radio did not come up");
    wifitrace::end(false, "radio");
    return WL_CONNECT_FAILED;
  }
  {
    Lock l(g_lock);
    memset(g_ssid, 0, sizeof(g_ssid));
    memset(g_pass, 0, sizeof(g_pass));
    memcpy(g_ssid, ssid, strlen(ssid));
    if (pl) memcpy(g_pass, passphrase, pl);
    g_joinChannel = channel > 0 && channel <= 14 ? static_cast<int>(channel) : 0;
    if (bssid)
      memcpy(g_joinBssid, bssid, 6);
    else
      memset(g_joinBssid, 0, 6);
  }
  if (!connect) return WL_DISCONNECTED;
  g_joinGen.fetch_add(1);
  g_assocAt.store(0);
  g_link.store(WL_DISCONNECTED);
  rt_mb_send(&g_jobs, kJobJoin);
  return WL_DISCONNECTED;
}

bool WiFiClass::disconnect(const bool wifioff, bool, unsigned long) {
  g_joinGen.fetch_add(1);
  if (g_mode.load() == WIFI_MODE_STA) {
    cancelOps();
    Lock radio(g_radio);
    if (rt_wlan_is_connected()) ownDisconnect();
    g_assocAt.store(0);
    g_link.store(WL_DISCONNECTED);
  }
  if (wifioff) return mode(WIFI_MODE_NULL);
  return true;
}

bool WiFiClass::reconnect() {
  char ssid[33];
  {
    Lock l(g_lock);
    memcpy(ssid, g_ssid, sizeof(ssid));
  }
  if (!ssid[0]) return false;
  g_joinGen.fetch_add(1);
  g_link.store(WL_DISCONNECTED);
  rt_mb_send(&g_jobs, kJobJoin);
  return true;
}

bool WiFiClass::setAutoReconnect(const bool on) {
  g_autoReconnect.store(on);  // recorded for getAutoReconnect(); RT-WLAN's own stays off (no file server yet)
  return true;
}
bool WiFiClass::getAutoReconnect() const { return g_autoReconnect.load(); }

bool WiFiClass::setSleep(const bool on) { return setSleep(on ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE); }
bool WiFiClass::setSleep(const wifi_ps_type_t type) {
  g_ps.store(type);
  if (g_mode.load() == WIFI_MODE_STA) rt_wlan_set_powersave(type == WIFI_PS_NONE ? 0 : 1);
  return true;
}
wifi_ps_type_t WiFiClass::getSleep() const { return static_cast<wifi_ps_type_t>(g_ps.load()); }

bool WiFiClass::setHostname(const char* name) {
  if (!name) return false;
  Lock l(g_lock);
  snprintf(g_hostname, sizeof(g_hostname), "%s", name);
  return true;
}
const char* WiFiClass::getHostname() const { return g_hostname; }

String WiFiClass::SSID() const {
  struct rt_wlan_info info;
  if (!rt_wlan_is_connected() || rt_wlan_get_info(&info) != RT_EOK) return String();
  char s[33];
  const size_t len = info.ssid.len > 32 ? 32 : info.ssid.len;
  memcpy(s, info.ssid.val, len);
  s[len] = 0;
  return String(s);
}

String WiFiClass::psk() const {
  if (!rt_wlan_is_connected()) return String();
  Lock l(g_lock);
  return String(g_pass);
}

int8_t WiFiClass::RSSI() const {
  if (!rt_wlan_is_connected()) return 0;
  return static_cast<int8_t>(rt_wlan_get_rssi());
}

int32_t WiFiClass::channel() const {
  struct rt_wlan_info info;
  if (!rt_wlan_is_connected() || rt_wlan_get_info(&info) != RT_EOK) return 0;
  return info.channel;
}

uint8_t* WiFiClass::BSSID(uint8_t* out) const {
  static uint8_t own[6];
  uint8_t* dst = out ? out : own;
  struct rt_wlan_info info;
  if (!rt_wlan_is_connected() || rt_wlan_get_info(&info) != RT_EOK) {
    memset(dst, 0, 6);
    return out ? out : nullptr;
  }
  memcpy(dst, info.bssid, 6);
  return dst;
}

String WiFiClass::BSSIDstr() const {
  uint8_t b[6];
  if (!BSSID(b)) return String();
  char s[18];
  snprintf(s, sizeof(s), "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
  return String(s);
}

namespace {
IPAddress netdevAddr(int which, uint8_t index = 0) {
  struct netdev* nd = netdev_get_by_name("w0");
  if (!nd || !rt_wlan_is_ready()) return IPAddress();
  const ip_addr_t* a = which == 0 ? &nd->ip_addr : which == 1 ? &nd->gw : which == 2 ? &nd->netmask
                                                                         : &nd->dns_servers[index < NETDEV_DNS_SERVERS_NUM ? index : 0];
  return IPAddress(ip4_addr_get_u32(ip_2_ip4(a)));
}
}  // namespace

IPAddress WiFiClass::localIP() const { return netdevAddr(0); }
IPAddress WiFiClass::gatewayIP() const { return netdevAddr(1); }
IPAddress WiFiClass::subnetMask() const { return netdevAddr(2); }
IPAddress WiFiClass::dnsIP(const uint8_t i) const { return netdevAddr(3, i); }

uint8_t* WiFiClass::macAddress(uint8_t* mac) const {
  if (!mac) return mac;
  Lock l(g_lock);
  if (g_macKnown)
    memcpy(mac, g_mac, 6);
  else
    memset(mac, 0, 6);
  return mac;
}

String WiFiClass::macAddress() const {
  uint8_t m[6];
  macAddress(m);
  char s[18];
  snprintf(s, sizeof(s), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
  return String(s);
}

int16_t WiFiClass::scanNetworks(const bool async, const bool show_hidden, bool, uint32_t, uint8_t, const char*,
                                const uint8_t*) {
  if (g_scanState.load() == WIFI_SCAN_RUNNING) return WIFI_SCAN_RUNNING;
  if (g_mode.load() != WIFI_MODE_STA && !mode(WIFI_MODE_STA)) return WIFI_SCAN_FAILED;
  g_showHidden = show_hidden;
  g_scanCancel.store(false);
  g_scanState.store(WIFI_SCAN_RUNNING);
  rt_mb_send(&g_jobs, kJobScan);
  if (async) return WIFI_SCAN_RUNNING;
  while (g_scanState.load() == WIFI_SCAN_RUNNING) rt_thread_mdelay(50);
  return static_cast<int16_t>(g_scanState.load());
}

int16_t WiFiClass::scanComplete() const { return static_cast<int16_t>(g_scanState.load()); }

void WiFiClass::scanDelete() {
  Lock l(g_lock);
  g_scanCount = 0;
  if (g_scanState.load() >= 0) g_scanState.store(WIFI_SCAN_FAILED);
}

namespace {
const ScanItem* item(uint8_t i) { return g_scan && i < g_scanCount ? &g_scan[i] : nullptr; }
}  // namespace

String WiFiClass::SSID(const uint8_t i) const {
  Lock l(g_lock);
  const ScanItem* s = item(i);
  return s ? String(s->ssid) : String();
}
int32_t WiFiClass::RSSI(const uint8_t i) const {
  Lock l(g_lock);
  const ScanItem* s = item(i);
  return s ? s->rssi : 0;
}
int32_t WiFiClass::channel(const uint8_t i) const {
  Lock l(g_lock);
  const ScanItem* s = item(i);
  return s ? s->channel : 0;
}
wifi_auth_mode_t WiFiClass::encryptionType(const uint8_t i) const {
  Lock l(g_lock);
  const ScanItem* s = item(i);
  return s ? s->auth : WIFI_AUTH_OPEN;
}
uint8_t* WiFiClass::BSSID(const uint8_t i, uint8_t* out) const {
  static uint8_t own[6];
  Lock l(g_lock);
  const ScanItem* s = item(i);
  if (!s) return nullptr;
  uint8_t* dst = out ? out : own;
  memcpy(dst, s->bssid, 6);
  return dst;
}
String WiFiClass::BSSIDstr(const uint8_t i) const {
  uint8_t b[6];
  if (!BSSID(i, b)) return String();
  char s[18];
  snprintf(s, sizeof(s), "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
  return String(s);
}

int WiFiClass::hostByName(const char* host, IPAddress& result) {
  result = IPAddress();
  if (!host || !*host) return 0;
  if (result.fromString(host)) return 1;
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* res = nullptr;
  const uint32_t t0 = nowMs();
  const int rc = lwip_getaddrinfo(host, nullptr, &hints, &res);
  rt_kprintf("[WJ] dns (hostByName) rc=%d in %lu ms\n", rc, static_cast<unsigned long>(nowMs() - t0));
  if (rc != 0 || !res) return 0;
  const auto* sin = reinterpret_cast<const struct sockaddr_in*>(res->ai_addr);
  result = IPAddress(static_cast<uint32_t>(sin->sin_addr.s_addr));
  lwip_freeaddrinfo(res);
  return 1;
}

wifi_event_id_t WiFiClass::onEvent(WiFiEventCb cb, const arduino_event_id_t event) {
  if (!cb) return 0;
  Lock l(g_lock);
  for (Listener& li : g_listeners) {
    if (li.id) continue;
    li = Listener{g_nextListener++, event, cb, nullptr};
    return li.id;
  }
  return 0;
}

wifi_event_id_t WiFiClass::onEvent(WiFiEventFuncCb cb, const arduino_event_id_t event) {
  if (!cb) return 0;
  auto* f = new (std::nothrow) WiFiEventFuncCb(std::move(cb));
  if (!f) return 0;
  Lock l(g_lock);
  for (Listener& li : g_listeners) {
    if (li.id) continue;
    li = Listener{g_nextListener++, event, nullptr, f};
    return li.id;
  }
  delete f;
  return 0;
}

void WiFiClass::removeEvent(const wifi_event_id_t id) {
  bool parked = false;
  {
    Lock l(g_lock);
    for (Listener& li : g_listeners) {
      if (li.id != id || !id) continue;
      for (WiFiEventFuncCb*& z : g_zombies) {
        if (z || !li.fcb) continue;
        z = li.fcb;  // freed by the worker before its next delivery
        li.fcb = nullptr;
        break;
      }
      li = Listener{};
      parked = true;
    }
  }
  if (parked && g_ready) rt_mb_send(&g_jobs, kJobEvents);
}

const char* WiFiClass::disconnectReasonName(const wifi_err_reason_t reason) {
  switch (reason) {
    case WIFI_REASON_ASSOC_LEAVE: return "ASSOC_LEAVE";
    case WIFI_REASON_BEACON_TIMEOUT: return "LINK_LOST";
    case WIFI_REASON_NO_AP_FOUND: return "NO_AP_FOUND";
    case WIFI_REASON_AUTH_FAIL: return "AUTH_FAIL";
    case WIFI_REASON_CONNECTION_FAIL: return "CONNECTION_FAIL";
    default: return "UNSPECIFIED";
  }
}

// --- esp_wifi ---

esp_err_t esp_wifi_set_ps(const wifi_ps_type_t type) { return WiFi.setSleep(type) ? ESP_OK : ESP_FAIL; }

esp_err_t esp_wifi_get_ps(wifi_ps_type_t* type) {
  if (!type) return ESP_ERR_INVALID_ARG;
  *type = WiFi.getSleep();
  return ESP_OK;
}

esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t* ap) {
  if (!ap) return ESP_ERR_INVALID_ARG;
  struct rt_wlan_info info;
  if (!rt_wlan_is_connected() || rt_wlan_get_info(&info) != RT_EOK) return ESP_FAIL;
  memset(ap, 0, sizeof(*ap));
  memcpy(ap->bssid, info.bssid, 6);
  const size_t len = info.ssid.len > 32 ? 32 : info.ssid.len;
  memcpy(ap->ssid, info.ssid.val, len);
  ap->primary = static_cast<uint8_t>(info.channel > 0 ? info.channel : 0);
  ap->rssi = static_cast<int8_t>(rt_wlan_get_rssi());
  ap->authmode = authOf(info.security);
  return ESP_OK;
}

esp_err_t esp_wifi_scan_stop() {
  if (g_scanState.load() != WIFI_SCAN_RUNNING) return ESP_OK;
  g_scanCancel.store(true);
  rt_device_t dev = staDevice();
  if (dev) {
    rt_uint32_t mask = WLAN_CANCEL_SCAN;
    rt_device_control(dev, WLAN_CTRL_CANCEL, &mask);
  }
  return ESP_OK;
}

// --- for bobo::net (active()), the console and the status document ---
extern "C" bool bobo_wifi_module_powered(void) { return g_powered.load(); }
extern "C" bool bobo_wifi_mac(uint8_t mac[6]) {
  Lock l(g_lock);
  if (!g_macKnown) return false;
  memcpy(mac, g_mac, 6);
  return true;
}
// bobo_wifi fastdhcp [0|1]: the fast-reconnect DHCP path (watchDhcp); no argument: show it. No address in the log.
extern "C" void bobo_wifi_fastdhcp(int on, int delayMs) {
  if (on >= 0) g_fastDhcp = on != 0;
  if (delayMs >= 0) g_fastDelayMs = static_cast<uint32_t>(delayMs);
  const uint32_t age = g_lease.valid ? (nowMs() - g_lease.gotAtMs) / 1000 : 0;
  rt_kprintf("[WJ] fastdhcp=%d delay=%lu ms lease=%s (%lus of %lus) tries=%lu hits=%lu\n", g_fastDhcp ? 1 : 0,
             static_cast<unsigned long>(g_fastDelayMs),
             !g_lease.valid ? "none" : g_lease.noReboot ? "known (AP ignores INIT-REBOOT)" : "known",
             static_cast<unsigned long>(age), static_cast<unsigned long>(g_lease.leaseS),
             static_cast<unsigned long>(g_fastTries), static_cast<unsigned long>(g_fastHits));
}

extern "C" void bobo_wifi_report(void) {
  struct netdev* nd = netdev_get_by_name("w0");
  const ip_addr_t* dns0 = dns_getserver(0);
  rt_kprintf("[WIFI] mode=%d status=%d boot=%d powered=%d deep=%d ons=%lu offs=%lu on_ms=%lu off_ms=%lu rt_mode=%d "
             "ready=%d assoc_ms=%lu dns0=%s netdev=%s\n",
             g_mode.load(), static_cast<int>(WiFi.status()), g_boot.load(), g_powered.load() ? 1 : 0,
             g_lastDeep.load(), static_cast<unsigned long>(g_powerOns.load()),
             static_cast<unsigned long>(g_powerOffs.load()), static_cast<unsigned long>(g_lastOnMs.load()),
             static_cast<unsigned long>(g_lastOffMs.load()), static_cast<int>(rt_wlan_get_mode(kSta)),
             rt_wlan_is_ready() ? 1 : 0,
             static_cast<unsigned long>(g_assocAt.load() ? nowMs() - g_assocAt.load() : 0),
             dns0 && !ip_addr_isany(dns0) ? "set" : "none", nd ? (netdev_is_up(nd) ? "up" : "down") : "absent");
}
// Milliseconds since the station associated (0 = not associated now); wifidiag::associatedForMs().
extern "C" uint32_t bobo_wifi_associated_ms(void) {
  const uint32_t at = g_assocAt.load();
  return at && rt_wlan_is_connected() ? nowMs() - at : 0;
}
