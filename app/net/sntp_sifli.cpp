// bobo-sifli SF-NET (step 8): the ESP-IDF SNTP API (shim/m6/esp_sntp.h) BoBo's TrustedTime / NetworkStartup use.
// A small SNTP client (RFC 4330, unicast, mode 3) over an lwIP UDP socket on its own task, started by
// configTzTime() -> esp_sntp_init(): the configured servers in turn until one answers (5 s each, every 15 s while
// none does), then every hour (ESP-IDF's default sync interval); each answer sets the clock (settimeofday, also the
// RTC through newlib) and calls the notification callback - TrustedTime notes the trusted floor there.
// esp_sntp_stop() ends it (NetworkStartup stops SNTP when the link goes down).
#include <esp_sntp.h>

#include <Logging.h>

#include "lwip_sockets.h"

#include <rtthread.h>

#include <atomic>
#include <cstring>
#include <ctime>
#include <sys/time.h>

// hal/sifli/os_backend.cpp (R-23): a thread on a PSRAM stack, nullptr when PSRAM stacks are off or PSRAM is short.
extern "C" rt_thread_t bobo_thread_create_psram(const char* name, void (*entry)(void*), void* arg,
                                                rt_uint32_t stackBytes, rt_uint8_t prio, rt_uint32_t tick);

namespace {
constexpr uint32_t kNtpEpochDelta = 2208988800UL;  // 1900 -> 1970
constexpr uint32_t kInterval = 3600 * 1000;
constexpr uint32_t kRetry = 15 * 1000;
constexpr int kTimeoutMs = 5000;

std::atomic<bool> g_enabled{false};
std::atomic<int> g_status{SNTP_SYNC_STATUS_RESET};
std::atomic<uint32_t> g_epoch{0};  // a stop/start ends the running task's loop
std::atomic<uint32_t> g_lastSyncMs{0}, g_lastRttMs{0}, g_syncs{0};
sntp_sync_time_cb_t g_cb = nullptr;
char g_servers[3][48] = {};
struct rt_mutex g_lock;
bool g_lockReady = false;

uint32_t nowMs() { return static_cast<uint32_t>(rt_tick_get_millisecond()); }

void ensureLock() {
  if (g_lockReady) return;
  rt_enter_critical();
  if (!g_lockReady) {
    rt_mutex_init(&g_lock, "sntp", RT_IPC_FLAG_PRIO);
    g_lockReady = true;
  }
  rt_exit_critical();
}

bool cancelled(uint32_t epoch) { return !g_enabled.load() || g_epoch.load() != epoch; }

// One request to one server: true with the server's transmit time.
bool query(const char* server, struct timeval& out, uint32_t& rttMs) {
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  struct addrinfo* res = nullptr;
  if (lwip_getaddrinfo(server, "123", &hints, &res) != 0 || !res) return false;
  struct sockaddr_in to;
  memcpy(&to, res->ai_addr, sizeof(to));
  lwip_freeaddrinfo(res);
  const int fd = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) return false;
  struct timeval tv = {kTimeoutMs / 1000, (kTimeoutMs % 1000) * 1000};
  lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  uint8_t pkt[48];
  memset(pkt, 0, sizeof(pkt));
  pkt[0] = 0x23;  // LI 0, version 4, mode 3 (client)
  // Our transmit timestamp (any unpredictable value works as the origin check; the tick is fine).
  const uint32_t token = nowMs() ^ 0x5A5AA5A5u;
  memcpy(pkt + 40, &token, 4);
  const uint32_t t0 = nowMs();
  bool ok = false;
  if (lwip_sendto(fd, pkt, sizeof(pkt), 0, reinterpret_cast<struct sockaddr*>(&to), sizeof(to)) == sizeof(pkt)) {
    uint8_t in[48];
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    const int n = lwip_recvfrom(fd, in, sizeof(in), 0, reinterpret_cast<struct sockaddr*>(&from), &fl);
    rttMs = nowMs() - t0;
    const uint8_t mode = in[0] & 7, stratum = in[1], li = in[0] >> 6;
    // Origin timestamp = what we sent; a server answer (mode 4), synchronised (stratum 1..15, LI != 3).
    if (n == 48 && mode == 4 && stratum >= 1 && stratum <= 15 && li != 3 && memcmp(in + 24, &token, 4) == 0) {
      const uint32_t sec = (static_cast<uint32_t>(in[40]) << 24) | (in[41] << 16) | (in[42] << 8) | in[43];
      const uint32_t frac = (static_cast<uint32_t>(in[44]) << 24) | (in[45] << 16) | (in[46] << 8) | in[47];
      if (sec > kNtpEpochDelta) {
        // Era 0 (to 2036); half the round trip added.
        uint64_t us = static_cast<uint64_t>(frac) * 1000000ULL >> 32;
        us += static_cast<uint64_t>(rttMs) * 500ULL;
        out.tv_sec = static_cast<time_t>(sec - kNtpEpochDelta) + static_cast<time_t>(us / 1000000ULL);
        out.tv_usec = static_cast<suseconds_t>(us % 1000000ULL);
        ok = true;
      }
    }
  }
  lwip_close(fd);
  return ok;
}

void taskMain(void* arg) {
  const uint32_t epoch = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));
  while (!cancelled(epoch)) {
    bool synced = false;
    for (int i = 0; i < 3 && !synced && !cancelled(epoch); ++i) {
      char server[48];
      {
        rt_mutex_take(&g_lock, RT_WAITING_FOREVER);
        memcpy(server, g_servers[i], sizeof(server));
        rt_mutex_release(&g_lock);
      }
      if (!server[0]) continue;
      struct timeval tv;
      uint32_t rtt = 0;
      if (!query(server, tv, rtt) || cancelled(epoch)) continue;
      const time_t before = time(nullptr);
      settimeofday(&tv, nullptr);
      g_status.store(SNTP_SYNC_STATUS_COMPLETED);
      g_lastSyncMs.store(nowMs());
      g_lastRttMs.store(rtt);
      g_syncs.fetch_add(1);
      LOG_INF("SNTP", "time set from server %d: %ld (was %ld), rtt %lu ms", i, static_cast<long>(tv.tv_sec),
              static_cast<long>(before), static_cast<unsigned long>(rtt));
      sntp_sync_time_cb_t cb = g_cb;
      if (cb) cb(&tv);
      synced = true;
    }
    const uint32_t wait = synced ? kInterval : kRetry;
    for (uint32_t waited = 0; waited < wait && !cancelled(epoch); waited += 200) rt_thread_mdelay(200);
  }
}
}  // namespace

sntp_sync_status_t sntp_get_sync_status() { return static_cast<sntp_sync_status_t>(g_status.load()); }
void sntp_set_sync_status(const sntp_sync_status_t s) { g_status.store(s); }
bool esp_sntp_enabled() { return g_enabled.load(); }

void esp_sntp_setservername(const int index, const char* server) {
  if (index < 0 || index > 2) return;
  ensureLock();
  rt_mutex_take(&g_lock, RT_WAITING_FOREVER);
  if (server)
    snprintf(g_servers[index], sizeof(g_servers[index]), "%s", server);
  else
    g_servers[index][0] = 0;
  rt_mutex_release(&g_lock);
}

void esp_sntp_init() {
  ensureLock();
  if (g_enabled.load()) return;
  const uint32_t epoch = g_epoch.fetch_add(1) + 1;
  g_enabled.store(true);
  g_status.store(SNTP_SYNC_STATUS_RESET);  // ESP-IDF: a (re)start resets the status until the next answer
  // R-23: a PSRAM stack (it comes and goes with every network session; UDP socket I/O only, no DMA on its stack),
  // SRAM when PSRAM is short.
  void* const arg = reinterpret_cast<void*>(static_cast<uintptr_t>(epoch));
  rt_thread_t t = bobo_thread_create_psram("sntp", taskMain, arg, 3072, 22, 10);
  if (!t) t = rt_thread_create("sntp", taskMain, arg, 3072, 22, 10);
  if (!t) {
    g_enabled.store(false);
    LOG_ERR("SNTP", "task: out of memory");
    return;
  }
  rt_thread_startup(t);
}

void esp_sntp_stop() {
  if (!g_enabled.exchange(false)) return;
  g_epoch.fetch_add(1);  // the task ends at its next check (<= 200 ms, or after a pending 5 s query)
}

void sntp_set_time_sync_notification_cb(const sntp_sync_time_cb_t cb) { g_cb = cb; }
uint32_t sntp_get_sync_interval() { return kInterval; }

extern "C" void bobo_sntp_report(void) {
  const uint32_t last = g_lastSyncMs.load();
  rt_kprintf("[SNTP] enabled=%d status=%d syncs=%lu last=%lus ago rtt=%lu ms now=%ld\n", g_enabled.load() ? 1 : 0,
             g_status.load(), static_cast<unsigned long>(g_syncs.load()),
             static_cast<unsigned long>(last ? (nowMs() - last) / 1000 : 0),
             static_cast<unsigned long>(g_lastRttMs.load()), static_cast<long>(time(nullptr)));
}
