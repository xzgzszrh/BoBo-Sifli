// bobo-sifli SF-NET (step 8): console checks of the network stack on the board, through BoBo's own code paths -
// NetworkStartup's lease (src/NetworkStartup.cpp, unchanged), SecureNet's SecureHttpClient (unchanged) on the SiFli
// TLS client, TrustedTime's SNTP. Each test runs on its own task (TLS wants more stack than the console's) and
// prints one result line. Nothing here logs an SSID, a password, a URL query or a payload.
//   bobo_net status            radio, link, SNTP, TLS memory, leases (NetworkStartup::logStatus)
//   bobo_net scan              radio on (no lease: NetworkStartup turns it off again after its 5 s linger), scan,
//                              count of networks
//   bobo_net pick              the Wi-Fi picker's flow through NetworkStartup (selection, scan); its linger then powers off
//   bobo_net join [s]          a user's lease on the saved network (entered on the board in 设置 > 网络 > Wi-Fi):
//                              wait up to s seconds (30), report, release (the link then lingers and goes off)
//   bobo_net hold <s>          hold a joined lease s seconds (idle observation), then release
//   bobo_net tls [host]        TLS handshake to the configured cloud host/port with pinned roots, or another host:443
//   bobo_net get [path]        lease + BoBo Cloud GET (support-interface rules: pinned roots, no redirect, no reuse),
//                              status and byte count (default: the public store catalog query)
//   bobo_net dl <url> [file]   lease + streaming GET (bundle trust), throughput; optional file on the card
//   bobo_net dl cat [n] | big | big2   the same with a named URL (namedUrl: msh's line is too short for URLs)
//   bobo_net range <url> <a> <b>  lease + GET with Range: bytes=a-b, expects 206 and b-a+1 bytes
//   bobo_net time [s]          lease + TrustedTime::syncNow (SNTP), clock before/after
//   bobo_net tlsself           offline: the certificate decisions of the TLS client on test certificates (no network)
//   bobo_net ui settings|picker   open the WLAN settings page / the Wi-Fi picker (UI loop)
//   bobo_net ui autopicker        the Wi-Fi picker with autoConnect (as BoBo Account / clock sync / OTA open it)
//   bobo_net off               NetworkStartup::shutdown()
#include <finsh.h>
#include <rtthread.h>

#include <Logging.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <bobo/mem.h>
#include <bobo/os.h>
#include <bobo/storage.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <new>
#include <string>

#include "net/cloud_diagnostic.h"
#include "NetworkStartup.h"
#include "WifiCredentialStore.h"
#include <GfxRenderer.h>

#include "MappedInputManager.h"
#include "activities/ActivityManager.h"
#include <Memory.h>

#include "CrossPointSettings.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/settings/AboutActivity.h"
#include "activities/settings/FontDownloadActivity.h"
#include "activities/settings/OtaUpdateActivity.h"
#include "activities/settings/SdFirmwareUpdateActivity.h"
#include "activities/settings/SettingsActivity.h"
#include "activities/settings/SystemFontActivity.h"

extern GfxRenderer renderer;  // app/bobo_app_sifli.cpp
extern MappedInputManager mappedInputManager;
extern ActivityManager activityManager;
#include "diagnostics/SupportTrustRoots.h"

extern "C" void bobo_wifi_report(void);
extern "C" void bobo_tls_report(void);
extern "C" void bobo_sntp_report(void);
extern "C" size_t bobo_tls_peak(void);
extern "C" void bobo_tls_peak_reset(void);
extern "C" int bobo_tls_selftest(void);

namespace {

constexpr const char* kDefaultGet =
    "/api/store/v2/catalog?board=metalio_eink4plus&build=260&api=7&lua=1&arch=riscv-esp32s31&limit=1";
constexpr uint32_t kTestStack = 12 * 1024;

std::atomic<bool> g_busy{false};
// The test's arguments (URLs): allocated on first use (PSRAM by the heap policy), not static SRAM.
char (*g_args)[160] = nullptr;
int g_argc = 0;

uint32_t nowMs() { return bobo::os::now_ms(); }

void mem(const char* tag) {
  rt_kprintf("[NETT] %s: sram free %u (largest %u) psram free %u, tls peak %u\n", tag,
             static_cast<unsigned>(bobo::mem::free_size(bobo::mem::Internal)),
             static_cast<unsigned>(bobo::mem::largest_free_block(bobo::mem::Internal)),
             static_cast<unsigned>(bobo::mem::free_size(bobo::mem::Psram)), static_cast<unsigned>(bobo_tls_peak()));
}

const char* resultName(NetworkStartup::ConnectResult r) {
  using R = NetworkStartup::ConnectResult;
  switch (r) {
    case R::Connected: return "Connected";
    case R::Connecting: return "Connecting";
    case R::Started: return "Started";
    case R::Backoff: return "Backoff";
    case R::Unavailable: return "Unavailable";
    default: return "Failed";
  }
}

// A user's lease, joined within timeoutMs; prints why not.
bool joined(NetworkStartup::WifiLease& lease, uint32_t timeoutMs) {
  const uint32_t t0 = nowMs();
  const auto first = lease.connect();
  if (first == NetworkStartup::ConnectResult::Connected) {
    rt_kprintf("[NETT] lease: already connected\n");
    return true;
  }
  if (!lease.wait(timeoutMs)) {
    rt_kprintf("[NETT] lease: not connected after %lu ms (first answer %s, status %d) - is a network saved? "
               "(设置 > 网络 > Wi-Fi on the board)\n",
               static_cast<unsigned long>(nowMs() - t0), resultName(first), static_cast<int>(WiFi.status()));
    return false;
  }
  const IPAddress ip = WiFi.localIP();
  rt_kprintf("[NETT] lease: connected in %lu ms (first answer %s), rssi %d dBm, channel %ld, ip %u.%u.%u.%u\n",
             static_cast<unsigned long>(nowMs() - t0), resultName(first), static_cast<int>(WiFi.RSSI()),
             static_cast<long>(WiFi.channel()), ip[0], ip[1], ip[2], ip[3]);
  return true;
}

void runScan() {
  const uint32_t t0 = nowMs();
  if (!WiFi.mode(WIFI_STA)) {
    rt_kprintf("[NETT] scan: radio did not come up\n");
    return;
  }
  const uint32_t up = nowMs() - t0;
  const int n = WiFi.scanNetworks(false);
  int open = 0, strong = 0;
  for (int i = 0; i < n; ++i) {
    if (WiFi.encryptionType(i) == WIFI_AUTH_OPEN) ++open;
    if (WiFi.RSSI(i) >= -67) ++strong;
  }
  rt_kprintf("[NETT] scan: %d networks (%d open, %d at >= -67 dBm), radio up %lu ms, scan %lu ms\n", n, open, strong,
             static_cast<unsigned long>(up), static_cast<unsigned long>(nowMs() - t0 - up));
  WiFi.scanDelete();
  rt_kprintf("[NETT] scan: no lease held - NetworkStartup turns the radio off after its linger\n");
}

// The Wi-Fi picker's flow (WifiSelectionActivity): NetworkStartup::beginSelection, setMode(STA), scan,
// endSelection. No lease afterwards: NetworkStartup lingers (a user's session: 30 s, or 2 min after recent input)
// and then takes the radio down - the module is powered off ("[WIFI] radio off ... module powered down").
void runPick() {
  const uint32_t t0 = nowMs();
  NetworkStartup::beginSelection();
  const bool up = NetworkStartup::setMode(renderer, WIFI_STA);
  const uint32_t upMs = nowMs() - t0;
  const int n = up ? WiFi.scanNetworks(false) : -2;
  WiFi.scanDelete();
  NetworkStartup::endSelection();
  rt_kprintf("[NETT] pick: radio up %d in %lu ms, %d networks, scan %lu ms; selection ended at %lu ms - "
             "NetworkStartup now lingers, then powers the radio off\n",
             up ? 1 : 0, static_cast<unsigned long>(upMs), n, static_cast<unsigned long>(nowMs() - t0 - upMs),
             static_cast<unsigned long>(nowMs()));
}

void runJoin(uint32_t seconds, uint32_t holdSeconds) {
  NetworkStartup::WifiLease lease(true, true);
  if (!joined(lease, seconds * 1000) || !holdSeconds) return;
  rt_kprintf("[NETT] hold: lease held %lu s\n", static_cast<unsigned long>(holdSeconds));
  for (uint32_t i = 0; i < holdSeconds; ++i) bobo::os::sleep_ms(1000);
  rt_kprintf("[NETT] hold: released (status %d)\n", static_cast<int>(WiFi.status()));
}

void configureCloud(freeink::SecureHttpClient& http) {
  // The BoBo Cloud support-interface rules (src/network/BoBoCloud.cpp): 4 pinned roots, no redirects, no
  // downgrade, a fresh connection per request.
  http.setCACert(support::TRUST_ROOTS);
  http.setFollowRedirects(0);
  http.setAllowRedirectDowngrade(false);
  http.setReuse(false);
  http.setTimeout(15000);
  http.setUserAgent("BoBo/" CROSSPOINT_VERSION " (SiFli)");
}

void runTls(const char* host) {
  if (!host[0]) {
    rt_kprintf("[NETT] tls: cloud disabled; specify a host\n");
    return;
  }
  NetworkStartup::WifiLease lease(true, true);
  if (!joined(lease, 30000)) return;
  bobo_tls_peak_reset();
  mem("before tls");
  freeink::SecureClient c;
  const bool cloud = cloud_diagnostic::isCloudHost(host);
  if (cloud) c.setCACert(support::TRUST_ROOTS);
  c.setTimeout(15000);
  const uint32_t t0 = nowMs();
  const int ok = c.connect(host, cloud ? BOBO_CLOUD_PORT : 443);
  rt_kprintf("[NETT] tls: %s in %lu ms (%s)\n", ok ? "OK" : "FAILED", static_cast<unsigned long>(nowMs() - t0),
             cloud ? "4 pinned roots" : "bundle");
  mem("tls up");
  c.stop();
}

void runGet(const char* path) {
  const std::string url = cloud_diagnostic::urlForPath(path);
  if (url.empty()) {
    rt_kprintf("[NETT] get: cloud disabled or invalid path\n");
    return;
  }
  NetworkStartup::WifiLease lease(true, true);
  if (!joined(lease, 30000)) return;
  NetworkStartup::Transfer transfer;
  bobo_tls_peak_reset();
  freeink::SecureHttpClient http;
  configureCloud(http);
  if (!http.begin(url)) {
    rt_kprintf("[NETT] get: bad url\n");
    return;
  }
  const uint32_t t0 = nowMs();
  const int status = http.GET();
  const uint32_t ms = nowMs() - t0;
  // The body is a public catalog; print its size and whether it parses as JSON-ish, not its content.
  const std::string& body = http.getString();
  rt_kprintf("[NETT] get: BoBo Cloud %s -> HTTP %d, %u bytes in %lu ms, complete %d, json %d\n",
             path[0] == '/' ? "(path given)" : "", status, static_cast<unsigned>(body.size()),
             static_cast<unsigned long>(ms), http.responseComplete() ? 1 : 0,
             (!body.empty() && (body[0] == '{' || body[0] == '[')) ? 1 : 0);
  http.end();
  mem("after get");
}

void runDownload(const char* url, const char* file, long from, long to) {
  if (!url[0]) {
    rt_kprintf("[NETT] dl: cloud disabled or empty URL\n");
    return;
  }
  NetworkStartup::WifiLease lease(true, true);
  if (!joined(lease, 30000)) return;
  NetworkStartup::Transfer transfer;
  bobo_tls_peak_reset();
  freeink::SecureHttpClient http;
  if (cloud_diagnostic::isCloudUrl(url)) {
    configureCloud(http);  // BoBo Cloud: its pinned roots, no redirects
  } else {
    http.setFollowRedirects(5);  // https only: setAllowRedirectDowngrade stays false (the default)
    http.setUserAgent("BoBo/" CROSSPOINT_VERSION " (SiFli)");
  }
  http.setTimeout(20000);
  if (!http.begin(url)) {
    rt_kprintf("[NETT] dl: bad url\n");
    return;
  }
  char range[64];
  if (from >= 0) {
    snprintf(range, sizeof(range), "bytes=%ld-%ld", from, to);
    http.addHeader("Range", range);
  }
  bobo::storage::File out;
  if (file && *file) {
    out = bobo::storage::open(file, O_WRONLY | O_CREAT | O_TRUNC);
    if (!out) {
      rt_kprintf("[NETT] dl: cannot create the file\n");
      return;
    }
  }
  size_t bytes = 0, chunks = 0;
  uint32_t firstByte = 0;
  const uint32_t t0 = nowMs();
  const int status = http.GET([&](const uint8_t* data, size_t len) {
    if (!firstByte) firstByte = nowMs() - t0;
    bytes += len;
    ++chunks;
    if (out && out.write(data, len) != len) return false;
    return true;
  });
  const uint32_t ms = nowMs() - t0;
  if (out) out.close();
  const uint32_t bodyMs = ms > firstByte ? ms - firstByte : 1;
  rt_kprintf("[NETT] dl: HTTP %d, %u bytes in %lu ms (first byte %lu ms), %lu KiB/s body, %u chunks, complete %d, "
             "content-length %u%s\n",
             status, static_cast<unsigned>(bytes), static_cast<unsigned long>(ms),
             static_cast<unsigned long>(firstByte),
             static_cast<unsigned long>(static_cast<uint64_t>(bytes) * 1000 / 1024 / bodyMs),
             static_cast<unsigned>(chunks), http.responseComplete() ? 1 : 0,
             static_cast<unsigned>(http.getContentLength()), out ? ", written to the card" : "");
  if (from >= 0)
    rt_kprintf("[NETT] range: asked %ld-%ld (%ld bytes): %s\n", from, to, to - from + 1,
               status == 206 && static_cast<long>(bytes) == to - from + 1 ? "PASS" : "FAIL");
  http.end();
  mem("after dl");
}

void runTime(uint32_t seconds) {
  NetworkStartup::WifiLease lease(true, true);
  if (!joined(lease, 30000)) return;
  const time_t before = time(nullptr);
  const uint32_t t0 = nowMs();
  const bool ok = trustedtime::syncNow(seconds * 1000);
  const time_t after = time(nullptr);
  char buf[32], ubuf[32];
  struct tm tmv;
  localtime_r(&after, &tmv);
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmv);
  gmtime_r(&after, &tmv);
  strftime(ubuf, sizeof(ubuf), "%H:%M:%S", &tmv);
  // rt_kprintf has no %lld: the epoch values fit a long until 2038
  rt_kprintf("[NETT] time: sync %s in %lu ms, clock %ld -> %ld (%s local, %s UTC, TZ %s), trusted %ld\n",
             ok ? "OK" : "FAILED", static_cast<unsigned long>(nowMs() - t0), static_cast<long>(before),
             static_cast<long>(after), buf, ubuf, getenv("TZ") ? getenv("TZ") : "-",
             static_cast<long>(trustedtime::trustedNow()));
  bobo_sntp_report();
}

// Short names for URLs longer than msh's command line: cat [n] = the public store catalog with n items (BoBo Cloud,
// default 50); big / big2 = Ubuntu 24.04's release-pocket package index (dists/noble is frozen since the release) on
// two public mirrors - a fixed file of about 1.4 MB for throughput and Range. Anything else is taken as the URL.
std::string namedUrl(const char* name, const char* arg) {
  if (!strcmp(name, "cat")) {
    const int n = arg && isdigit(static_cast<unsigned char>(arg[0])) ? atoi(arg) : 50;
    std::string path(kDefaultGet);
    const size_t at = path.rfind("limit=1");
    if (at != std::string::npos) path.replace(at, 7, "limit=" + std::to_string(n));
    return cloud_diagnostic::urlForPath(path);
  }
  if (!strcmp(name, "big")) return "https://mirrors.tuna.tsinghua.edu.cn/ubuntu/dists/noble/main/binary-amd64/Packages.gz";
  if (!strcmp(name, "big2")) return "https://mirrors.aliyun.com/ubuntu/dists/noble/main/binary-amd64/Packages.gz";
  return name;
}

void testMain(void*) {
  const char* cmd = g_args[0];
  if (!strcmp(cmd, "scan")) {
    runScan();
  } else if (!strcmp(cmd, "pick")) {
    runPick();
  } else if (!strcmp(cmd, "join")) {
    runJoin(g_argc > 1 ? static_cast<uint32_t>(atoi(g_args[1])) : 30, 0);
  } else if (!strcmp(cmd, "hold")) {
    runJoin(30, g_argc > 1 ? static_cast<uint32_t>(atoi(g_args[1])) : 60);
  } else if (!strcmp(cmd, "tls")) {
    runTls(g_argc > 1 ? g_args[1] : BOBO_CLOUD_HOST);
  } else if (!strcmp(cmd, "get")) {
    runGet(g_argc > 1 ? g_args[1] : kDefaultGet);
  } else if (!strcmp(cmd, "dl") && g_argc > 1) {
    const std::string url = namedUrl(g_args[1], g_argc > 2 ? g_args[2] : "");
    runDownload(url.c_str(), g_argc > 2 && !isdigit(static_cast<unsigned char>(g_args[2][0])) ? g_args[2] : nullptr,
                -1, -1);
  } else if (!strcmp(cmd, "range") && g_argc > 3) {
    runDownload(namedUrl(g_args[1], "").c_str(), nullptr, atol(g_args[2]), atol(g_args[3]));
  } else if (!strcmp(cmd, "tlsself")) {
    bobo_tls_selftest();
  } else if (!strcmp(cmd, "time")) {
    runTime(g_argc > 1 ? static_cast<uint32_t>(atoi(g_args[1])) : 15);
  }
  rt_kprintf("[NETT] done: %s\n", cmd);
  g_busy.store(false);
}

// bobo_net ui settings|picker: open BoBo's WLAN settings page or the Wi-Fi picker (the page a user enters the
// password on) - on the UI loop (bobo_app_sifli_poll_console), like bobo_read.
std::atomic<int> g_uiRequest{0};

}  // namespace

void bobo_net_poll_ui() {
  const int r = g_uiRequest.exchange(0);
  if (r == 1) activityManager.goToSettings(static_cast<int>(SettingPage::Network));
  if (r == 2) activityManager.replaceActivity(std::make_unique<WifiSelectionActivity>(renderer, mappedInputManager, false));
  // SF-WIFI v1711: the picker as the pages that need a link open it (autoConnect, the default): the last-connected
  // saved network is tried at once, before any scan - with the radio cold, the page's clock includes its power-up.
  if (r == 7) activityManager.replaceActivity(std::make_unique<WifiSelectionActivity>(renderer, mappedInputManager, true));
  // 设置 > 系统 > 关于 (AboutActivity is still an M6 stub on SiFli: its constructor becomes UnportedActivity, the path
  // v802's LuaAppActivity crashed in) and 设置 > 系统 > 从 TF 卡更新 (SdFirmwareUpdateActivity, compiled unchanged over
  // app/net/firmware_flash_sifli.cpp) - opened the way SettingsActivity opens them (makeUniqueNoThrow), without the
  // taps through the System page (its last rows are reset / factory reset / format SD).
  if (r == 3) activityManager.replaceActivity(makeUniqueNoThrow<AboutActivity>(renderer, mappedInputManager));
  if (r == 4) activityManager.replaceActivity(makeUniqueNoThrow<SdFirmwareUpdateActivity>(renderer, mappedInputManager));
  // SF-FONT / SF-OTA board tests: 设置 > 字体 > 字体库, the system-font gate (boot / Home), 设置 > 系统更新.
  if (r == 8) activityManager.replaceActivity(makeUniqueNoThrow<FontDownloadActivity>(renderer, mappedInputManager));
  if (r == 9) SystemFontActivity::openGate(renderer, mappedInputManager);
  if (r == 10) activityManager.replaceActivity(makeUniqueNoThrow<OtaUpdateActivity>(renderer, mappedInputManager));
  // bobo_set autocheck 0|1: one of the user's settings written through BoBo's own CrossPointSettings::saveToFile() (UI
  // loop, as the settings page does); a reboot then shows whether loadFromFile() brings it back. autoCheckUpdates is a
  // no-op on SiFli today (the cloud check-in is an M6 stub), so the test changes nothing the user sees.
  if (r == 5 || r == 6) {
    SETTINGS.autoCheckUpdates = r == 6 ? 1 : 0;
    SETTINGS.saveToFile();
    rt_kprintf("BOBO_SET autocheck=%u saved to %s\n", static_cast<unsigned>(SETTINGS.autoCheckUpdates),
               CrossPointSettings::getFilePath());
  }
}

static int bobo_set(int argc, char** argv) {
  if (argc >= 2 && !strcmp(argv[1], "autocheck")) {
    if (argc >= 3) {
      g_uiRequest.store(atoi(argv[2]) ? 6 : 5);
      rt_kprintf("BOBO_SET autocheck=%s requested (UI loop)\n", atoi(argv[2]) ? "1" : "0");
    } else {
      rt_kprintf("BOBO_SET autocheck=%u (file %s)\n", static_cast<unsigned>(SETTINGS.autoCheckUpdates),
                 CrossPointSettings::getFilePath());
    }
    return 0;
  }
  rt_kprintf("usage: bobo_set autocheck [0|1]\n");
  return 0;
}
MSH_CMD_EXPORT(bobo_set, settings persistence test: bobo_set autocheck [0|1]);

int bobo_net(int argc, char** argv) {
  if (argc < 2 || !strcmp(argv[1], "status")) {
    bobo_wifi_report();
    bobo_tls_report();
    bobo_sntp_report();
    NetworkStartup::logStatus();
    // A count only: which networks are saved stays out of the log.
    rt_kprintf("[NETT] saved networks: %u, online=%d radioOn=%d busy=%d generation=%lu\n", static_cast<unsigned>(WIFI_STORE.getCredentialCount()),
               NetworkStartup::online() ? 1 : 0, NetworkStartup::radioOn() ? 1 : 0, NetworkStartup::busy() ? 1 : 0,
               static_cast<unsigned long>(NetworkStartup::radioGeneration()));
    mem("now");
    return 0;
  }
  if (!strcmp(argv[1], "ui") && argc > 2) {
    g_uiRequest.store(!strcmp(argv[2], "picker") ? 2 : !strcmp(argv[2], "about") ? 3 : !strcmp(argv[2], "sdfw") ? 4
                      : !strcmp(argv[2], "autopicker") ? 7 : !strcmp(argv[2], "fonts") ? 8
                      : !strcmp(argv[2], "sysfont") ? 9 : !strcmp(argv[2], "ota") ? 10 : 1);
    rt_kprintf("[NETT] ui: %s requested\n", argv[2]);
    return 0;
  }
  if (!strcmp(argv[1], "off")) {
    NetworkStartup::shutdown();
    rt_kprintf("[NETT] shutdown requested\n");
    return 0;
  }
  if (g_busy.exchange(true)) {
    rt_kprintf("[NETT] a test is running\n");
    return 1;
  }
  if (!g_args) g_args = new (std::nothrow) char[4][160];
  if (!g_args) {
    g_busy.store(false);
    return 1;
  }
  g_argc = 0;
  for (int i = 1; i < argc && g_argc < 4; ++i) snprintf(g_args[g_argc++], sizeof(g_args[0]), "%s", argv[i]);
  rt_thread_t t = rt_thread_create("nettest", testMain, RT_NULL, kTestStack, 18, 10);
  if (!t) {
    g_busy.store(false);
    rt_kprintf("[NETT] no memory for the test task\n");
    return 1;
  }
  rt_thread_startup(t);
  return 0;
}
MSH_CMD_EXPORT(bobo_net, network checks: status / scan / join / hold / tls / get / dl / range / time / off);
