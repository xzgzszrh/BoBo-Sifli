// bobo-sifli SF-NET (step 8): an update of the inactive slot streamed from the network into bobo::ota::Update -
// the same path a card update takes (bobo_ab ota <file>), fed by SecureNet's SecureHttpClient instead of a file.
//   bobo_ota url <url> [sha256|sha] [noreboot]   lease + Transfer, GET, every body chunk -> slot-level writeData (OtaUpdater
//                                   order), SHA-256 of the stream printed; with sha256 (64 hex) a mismatch is refused
//                                   before endWrite/setBootPartition (U-12); finish() -> reboot into the new slot
//   bobo_ota status | confirm | rollback
// BoBo's own cloud OTA (src/network/OtaUpdater.cpp, compiled on SiFli since SF-OTA; its SiFli part OTA1 - server
// SHA-256, slot-image vector table instead of the ESP chip id, board tag) uses the same slot-level calls; this console
// path stays for direct URL tests.
#include <finsh.h>
#include <rtthread.h>

#include <SecureHttpClient.h>
#include <bobo/mem.h>
#include <bobo/ota.h>
#include <bobo/os.h>
#include <bobo/storage.h>

#include <fcntl.h>

#include <mbedtls/sha256.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "NetworkStartup.h"
#include "network/FirmwareFlasher.h"

namespace {

std::atomic<bool> g_busy{false};
char g_url[200];
char g_sha[65];  // url: the expected SHA-256 (64 lower-case hex), empty = none
bool g_shaFromServer = false;  // url ... sha: read the expected SHA-256 from <url>.sha256 first
bool g_reboot = true;

void printStatus(const char* why) {
  const auto s = bobo::ota::status();
  rt_kprintf("[OTA] %s: running=%c next=%c A=%s(%lu B) B=%s(%lu B) seq=%lu rollbacks=%lu%s%s\n", why,
             'A' + static_cast<int>(s.running), 'A' + static_cast<int>(s.next), bobo::ota::stateName(s.state[0]),
             static_cast<unsigned long>(s.length[0]), bobo::ota::stateName(s.state[1]),
             static_cast<unsigned long>(s.length[1]), static_cast<unsigned long>(s.seq),
             static_cast<unsigned long>(s.rollbacks), s.rolledBack ? " ROLLED-BACK" : "",
             s.badImage ? " BAD-IMAGE" : "");
}

void otaTask(void*) {
  namespace ota = bobo::ota;
  NetworkStartup::WifiLease lease(true, true);
  if (!lease.wait(30000)) {
    rt_kprintf("[OTA] no network (is a Wi-Fi network saved on the board?)\n");
    g_busy.store(false);
    return;
  }
  NetworkStartup::Transfer transfer;
  // v808: the slot-level calls in OtaUpdater's order (src/network/OtaUpdater.cpp, port/ota 83f8ca12) - nextPartition,
  // beginWrite(kSizeUnknown), writeData per body chunk, endWrite (verifies), setBootPartition - instead of the
  // bobo::ota::Update class v804 used.
  if (g_shaFromServer) {
    // `sha`: the expected SHA-256 comes from <url>.sha256 (first 64 hex digits; "sha256sum" format works): a 64-hex
    // argument does not fit a console line (FINSH_CMD_SIZE 80) next to a URL. No digest file = no update.
    char shaUrl[sizeof(g_url) + 8];
    snprintf(shaUrl, sizeof(shaUrl), "%s.sha256", g_url);
    char text[160] = {0};
    size_t got = 0;
    freeink::SecureHttpClient side;
    side.setTimeout(20000);
    side.setFollowRedirects(0);
    int st = -1;
    if (side.begin(shaUrl)) {
      st = side.GET([&](const uint8_t* data, size_t len) {
        const size_t n = len < sizeof(text) - 1 - got ? len : sizeof(text) - 1 - got;
        memcpy(text + got, data, n);
        got += n;
        return true;
      });
    }
    side.end();
    if (st != 200 || got < 64 || strspn(text, "0123456789abcdefABCDEF") < 64) {
      rt_kprintf("[OTA] %s: HTTP %d, %u B, no 64-hex SHA-256: refused, nothing written\n", shaUrl, st,
                 static_cast<unsigned>(got));
      g_busy.store(false);
      return;
    }
    for (int k = 0; k < 64; ++k) g_sha[k] = static_cast<char>(text[k] | 0x20);
    g_sha[64] = 0;
    rt_kprintf("[OTA] expecting sha256 %s from %s\n", g_sha, shaUrl);
  }
  const ota::Partition* dest = ota::nextPartition();
  ota::Handle h = 0;
  size_t written = 0;
  freeink::SecureHttpClient http;
  http.setTimeout(20000);
  http.setFollowRedirects(0);
  http.setUserAgent("BoBo/" CROSSPOINT_VERSION " (SiFli OTA)");
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts_ret(&sha, 0);
  ota::Error err = ota::kOk;
  bool begun = false;
  uint32_t nextReport = 1u << 20;
  const uint64_t t0 = bobo::os::now_us();
  uint64_t firstByteUs = 0;
  int status = -1;
  if (!dest) {
    rt_kprintf("[OTA] no next partition\n");
  } else if (!http.begin(g_url)) {
    rt_kprintf("[OTA] bad url\n");
  } else {
    status = http.GET([&](const uint8_t* data, size_t len) {
      if (!begun) {
        firstByteUs = bobo::os::now_us() - t0;
        if (http.getStatus() != 200) return false;
        err = ota::beginWrite(dest, ota::kSizeUnknown, &h);
        rt_kprintf("[OTA] beginWrite(%s, kSizeUnknown) for %u B: %s\n", dest->label,
                   static_cast<unsigned>(http.getContentLength()), ota::errorName(err));
        if (err != ota::kOk) return false;
        begun = true;
      }
      mbedtls_sha256_update_ret(&sha, data, len);
      err = ota::writeData(h, data, len);
      if (err != ota::kOk) return false;
      written += len;
      if (written >= nextReport) {
        rt_kprintf("[OTA] %lu B %lu ms\n", static_cast<unsigned long>(written),
                   static_cast<unsigned long>((bobo::os::now_us() - t0) / 1000));
        nextReport += 1u << 20;
      }
      return true;
    });
  }
  unsigned char digest[32];
  mbedtls_sha256_finish_ret(&sha, digest);
  mbedtls_sha256_free(&sha);
  char hex[65];
  for (int i = 0; i < 32; ++i) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
  const bool complete = status == 200 && begun && err == ota::kOk && http.responseComplete();
  http.end();
  if (!complete) {
    if (begun) ota::abortWrite(h);
    rt_kprintf("[OTA] download failed: HTTP %d, %s, %lu B written\n", status, ota::errorName(err),
               static_cast<unsigned long>(written));
    printStatus("after failure");
    g_busy.store(false);
    return;
  }
  const uint64_t streamUs = bobo::os::now_us() - t0;
  if (g_sha[0] && strcmp(g_sha, hex) != 0) {
    // U-12: as OtaUpdater does with the server's SHA-256 - before endWrite / setBootPartition, the slot stays INVALID.
    ota::abortWrite(h);
    rt_kprintf("[OTA] sha256 mismatch: got %s expected %s: refused, %lu B written, slot stays INVALID\n", hex, g_sha,
               static_cast<unsigned long>(written));
    printStatus("after failure");
    g_busy.store(false);
    return;
  }
  err = ota::endWrite(h);
  const uint64_t endUs = bobo::os::now_us() - t0;
  const ota::Error boot = err == ota::kOk ? ota::setBootPartition(dest) : err;
  const uint64_t totalUs = bobo::os::now_us() - t0;
  char line[240];
  snprintf(line, sizeof(line),
           "[OTA] endWrite: %s, setBootPartition: %s; %lu B in %.2f s (first byte %.2f s, stream %.1f KiB/s, "
           "endWrite %.2f s, setBoot %.3f s) sha256 %s\n",
           ota::errorName(err), ota::errorName(boot), static_cast<unsigned long>(written), totalUs / 1e6,
           firstByteUs / 1e6, written / 1024.0 / (streamUs / 1e6), (endUs - streamUs) / 1e6, (totalUs - endUs) / 1e6,
           hex);
  rt_kprintf("%s", line);
  printStatus("after ota");
  if (boot == ota::kOk && g_reboot) ota::reboot();
  g_busy.store(false);
}

// The slot-level layer (<bobo/ota.h>, port/ota 83f8ca12) fed from a file on the card, in the call order of BoBo's
// two update paths:
//   slot: OtaUpdater          nextPartition, beginWrite(kSizeUnknown), writeData..., endWrite, setBootPartition
//   raw:  FirmwareFlasher     runningPartition + readRaw (header), nextPartition, per 4 KiB: eraseRaw + writeRaw,
//                             switchBoot
char g_file[160];
bool g_raw = false;

void fileTask(void*) {
  namespace ota = bobo::ota;
  bobo::storage::File f = bobo::storage::open(g_file, O_RDONLY);
  constexpr size_t kChunk = 16 * 1024;
  // U-12: PSRAM first - the slot write programs the NOR from SRAM itself (hal/sifli/ota.cpp programSlot), and a
  // 16 KiB SRAM piece is often not there after hours of uptime.
  uint8_t* buf =
      f ? static_cast<uint8_t*>(bobo::mem::alloc_prefer(kChunk, bobo::mem::Psram, bobo::mem::Internal)) : nullptr;
  if (!f || !buf) {
    rt_kprintf("[OTA] %s\n", f ? "no memory" : "cannot open the file");
    if (buf) bobo::mem::free(buf);
    g_busy.store(false);
    return;
  }
  const size_t total = f.size();
  const ota::Partition* run = ota::runningPartition();
  const ota::Partition* dest = ota::nextPartition();
  uint8_t hdr[16] = {};
  const ota::Error hr = ota::readRaw(run, 0, hdr, sizeof(hdr));
  rt_kprintf("[OTA] %s: %u B; running %s @%08lx, target %s @%08lx (%lu B); readRaw(running, 0, 16): %s\n",
             g_raw ? "raw (FirmwareFlasher order)" : "slot (OtaUpdater order)", static_cast<unsigned>(total),
             run->label, static_cast<unsigned long>(run->address), dest->label,
             static_cast<unsigned long>(dest->address), static_cast<unsigned long>(dest->size), ota::errorName(hr));
  const uint64_t t0 = bobo::os::now_us();
  ota::Error err = ota::kOk;
  size_t done = 0;
  ota::Handle h = 0;
  bool ok = false;
  if (!g_raw) {
    err = ota::beginWrite(dest, ota::kSizeUnknown, &h);
    while (err == ota::kOk && done < total) {
      const int n = f.read(buf, kChunk);
      if (n <= 0) break;
      err = ota::writeData(h, buf, static_cast<size_t>(n));
      done += static_cast<size_t>(n);
    }
    if (err == ota::kOk && done == total) err = ota::endWrite(h);
    else ota::abortWrite(h);
    if (err == ota::kOk && done == total) err = ota::setBootPartition(dest);
    ok = err == ota::kOk && done == total;
  } else {
    while (err == ota::kOk && done < total) {
      const int n = f.read(buf, kChunk);
      if (n <= 0) break;
      const size_t eraseLen = (static_cast<size_t>(n) + ota::kEraseUnit - 1) / ota::kEraseUnit * ota::kEraseUnit;
      err = ota::eraseRaw(dest, done, eraseLen);
      if (err == ota::kOk) err = ota::writeRaw(dest, done, buf, static_cast<size_t>(n));
      done += static_cast<size_t>(n);
    }
    ok = err == ota::kOk && done == total && ota::switchBoot(dest);
  }
  bobo::mem::free(buf);
  rt_kprintf("[OTA] %s: %s (%s), %u of %u B in %lu ms\n", g_raw ? "raw" : "slot", ok ? "ok" : "FAILED",
             ota::errorName(err), static_cast<unsigned>(done), static_cast<unsigned>(total),
             static_cast<unsigned long>((bobo::os::now_us() - t0) / 1000));
  printStatus(ok ? "after write" : "after failure");
  if (ok && g_reboot) ota::reboot();
  g_busy.store(false);
}

// sdfw: BoBo's card-update flasher (src/network/FirmwareFlasher.h; SiFli: app/net/firmware_flash_sifli.cpp) with the
// calls SdFirmwareUpdateActivity makes after its file picker and confirmation: validateImageFile(path, next slot
// size), then flashFromSdPath(path, progress, ctx) (it re-validates: TOCTOU), then a restart into the trial boot.
void sdfwTask(void*) {
  const bobo::ota::Partition* dest = bobo::ota::nextPartition();
  const uint64_t t0 = bobo::os::now_us();
  const auto v = firmware_flash::validateImageFile(g_file, dest ? dest->size : 0);
  const uint64_t t1 = bobo::os::now_us();
  rt_kprintf("[OTA] sdfw validate: %s in %lu ms\n", firmware_flash::resultName(v), static_cast<unsigned long>((t1 - t0) / 1000));
  if (v != firmware_flash::Result::OK) {
    g_busy.store(false);
    return;
  }
  static uint32_t s_next;
  s_next = 1u << 20;
  const auto r = firmware_flash::flashFromSdPath(
      g_file,
      +[](size_t written, size_t total, void*) {
        if (written >= s_next || written == total) {
          rt_kprintf("[OTA] sdfw %u / %u B\n", static_cast<unsigned>(written), static_cast<unsigned>(total));
          s_next += 1u << 20;
        }
      },
      nullptr);
  rt_kprintf("[OTA] sdfw flash: %s in %lu ms (validate %lu ms + write)\n", firmware_flash::resultName(r),
             static_cast<unsigned long>((bobo::os::now_us() - t1) / 1000), static_cast<unsigned long>((t1 - t0) / 1000));
  printStatus(r == firmware_flash::Result::OK ? "after sdfw" : "after failure");
  if (r == firmware_flash::Result::OK && g_reboot) bobo::ota::reboot();
  g_busy.store(false);
}

}  // namespace

static int bobo_ota(int argc, char** argv) {
  const char* sub = argc > 1 ? argv[1] : "status";
  if (!strcmp(sub, "status")) {
    printStatus("status");
  } else if (!strcmp(sub, "confirm")) {
    rt_kprintf("[OTA] confirmRunning: %s\n", bobo::ota::errorName(bobo::ota::confirmRunning()));
    printStatus("status");
  } else if (!strcmp(sub, "rollback")) {
    rt_kprintf("[OTA] rollback: %s\n", bobo::ota::errorName(bobo::ota::rollback()));
    printStatus("status");
  } else if (!strcmp(sub, "url") && argc > 2) {
    if (g_busy.exchange(true)) {
      rt_kprintf("[OTA] an update is running\n");
      return 1;
    }
    snprintf(g_url, sizeof(g_url), "%s", argv[2]);
    g_reboot = true;
    g_sha[0] = 0;
    g_shaFromServer = false;
    for (int i = 3; i < argc; ++i) {
      if (!strcmp(argv[i], "noreboot")) {
        g_reboot = false;
      } else if (!strcmp(argv[i], "sha")) {
        g_shaFromServer = true;
      } else if (strlen(argv[i]) == 64 && strspn(argv[i], "0123456789abcdefABCDEF") == 64) {
        for (int k = 0; k < 64; ++k) g_sha[k] = static_cast<char>(argv[i][k] | 0x20);  // hex digits: lower case
        g_sha[64] = 0;
      } else {
        rt_kprintf("[OTA] unknown argument '%s' (sha256 = 64 hex digits, sha = from <url>.sha256, or noreboot)\n", argv[i]);
        g_busy.store(false);
        return 1;
      }
    }
    rt_thread_t t = rt_thread_create("ota_net", otaTask, RT_NULL, 12 * 1024, 18, 10);
    if (!t) {
      g_busy.store(false);
      return 1;
    }
    rt_thread_startup(t);
  } else if ((!strcmp(sub, "slot") || !strcmp(sub, "raw") || !strcmp(sub, "sdfw")) && argc > 2) {
    if (g_busy.exchange(true)) {
      rt_kprintf("[OTA] an update is running\n");
      return 1;
    }
    snprintf(g_file, sizeof(g_file), "%s", argv[2]);
    g_raw = !strcmp(sub, "raw");
    g_reboot = !(argc > 3 && !strcmp(argv[3], "noreboot"));
    rt_thread_t t = rt_thread_create("ota_file", !strcmp(sub, "sdfw") ? sdfwTask : fileTask, RT_NULL, 6 * 1024, 18, 10);
    if (!t) {
      g_busy.store(false);
      return 1;
    }
    rt_thread_startup(t);
  } else {
    rt_kprintf("usage: bobo_ota status | confirm | rollback | url <http(s)://...> [sha256|sha] [noreboot] | "
               "slot|raw|sdfw <file> [noreboot]\n");
  }
  return 0;
}
MSH_CMD_EXPORT(bobo_ota, bobo::ota: status / confirm / rollback / url <url> / slot|raw|sdfw <file> [noreboot]);
