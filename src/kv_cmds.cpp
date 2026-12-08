// SF-M6 console: the KV store (bobo/kv.h, bobo/kv_store.h) and the internal volume on SiFli.
//   bobo_kv selftest            the host suite's kv cases (test/bobo_hal_host) + Store + reload-from-flash +
//                               bobo::storage Volume::Internal checks, in namespace "m6test" (removed after)
//   bobo_kv persist write <tag> writes known values into namespace "m6persist" (commit) - then reboot and
//   bobo_kv persist check <tag> reads them back from flash (PASS/FAIL)
//   bobo_kv persist clear       erases "m6persist" (its file stays, empty)
//   bobo_kv dump <ns>           every key of a namespace
//   bobo_kv ls                  /kv on the internal LittleFS (one file per namespace) + free space
#include <rtconfig.h>

#ifdef BOBO_AB_LAYOUT

#include <dfs_fs.h>
#include <dfs_posix.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "bobo/kv.h"
#include "bobo/kv_store.h"
#include "bobo/storage.h"

namespace bobo::storage::kv::sifli {
void dropCache();
void dump(const char* ns, void (*line)(const char*));
}  // namespace bobo::storage::kv::sifli

namespace {
namespace kv = bobo::storage::kv;
namespace st = bobo::storage;

int g_fails = 0;
#define CHECK(c)                                                    \
  do {                                                              \
    if (!(c)) {                                                     \
      ++g_fails;                                                    \
      rt_kprintf("BOBO_KV   check failed (line %d): %s\n", __LINE__, #c); \
    }                                                               \
  } while (0)

void line(const char* s) { rt_kprintf("BOBO_KV %s\n", s); }

void selftest() {
  g_fails = 0;
  const uint32_t t0 = rt_tick_get();
  kv::Handle h = 0;
  uint8_t u8 = 0;
  uint32_t u32 = 0;
  size_t n = 0;
  char buf[16] = {};
  const uint8_t blob[3] = {1, 2, 3};
  // Start clean (a previous failed run may have left the namespace).
  if (kv::open("m6test", kv::ReadWrite, &h) == kv::kOk) {
    kv::erase_all(h);
    kv::commit(h);
    kv::close(h);
    kv::sifli::dropCache();
    ::unlink("/kv/m6test.kv");
  }
  // --- the cases of test/bobo_hal_host/HostBackendTest.cpp (kv section), in the same order ---
  CHECK(kv::open("m6test", kv::ReadOnly, &h) == kv::kNotFound);  // no such namespace yet
  CHECK(kv::open("m6test", kv::ReadWrite, &h) == kv::kOk);
  CHECK(kv::get_u8(h, "a", &u8) == kv::kNotFound);
  CHECK(kv::set_u8(h, "a", 5) == kv::kOk && kv::commit(h) == kv::kOk);
  CHECK(kv::get_u8(h, "a", &u8) == kv::kOk && u8 == 5);
  CHECK(kv::get_u32(h, "a", &u32) != kv::kOk);  // stored as u8
  CHECK(kv::set_str(h, "s", "hi") == kv::kOk);
  CHECK(kv::get_str(h, "s", nullptr, &n) == kv::kOk && n == 3);
  CHECK(kv::get_str(h, "s", buf, &n) == kv::kOk && std::strcmp(buf, "hi") == 0);
  CHECK(kv::set_blob(h, "b", blob, sizeof(blob)) == kv::kOk);
  n = 2;
  CHECK(kv::get_blob(h, "b", buf, &n) != kv::kOk);  // too small
  n = sizeof(buf);
  CHECK(kv::get_blob(h, "b", buf, &n) == kv::kOk && n == 3 && buf[2] == 3);
  CHECK(kv::erase_key(h, "a") == kv::kOk && kv::get_u8(h, "a", &u8) == kv::kNotFound);
  kv::close(h);
  CHECK(kv::open("m6test", kv::ReadOnly, &h) == kv::kOk);
  CHECK(kv::set_u8(h, "a", 1) != kv::kOk);  // read-only handle
  CHECK(kv::get_blob(h, "b", nullptr, &n) == kv::kOk && n == 3);
  kv::close(h);
  CHECK(kv::open("m6test", kv::ReadWrite, &h) == kv::kOk && kv::erase_all(h) == kv::kOk);
  CHECK(kv::get_str(h, "s", nullptr, &n) == kv::kNotFound);
  kv::close(h);
  CHECK(std::strcmp(kv::errName(kv::kNotFound), "ESP_ERR_NVS_NOT_FOUND") == 0);
  // --- beyond the host suite: names, every scalar type, commit + reload from flash ---
  CHECK(kv::open("m6test", kv::ReadWrite, &h) == kv::kOk);
  CHECK(kv::set_u8(h, "0123456789abcdef", 1) != kv::kOk);  // key > 15 chars
  CHECK(kv::set_i8(h, "i8", -5) == kv::kOk && kv::set_u16(h, "u16", 65000) == kv::kOk);
  CHECK(kv::set_i16(h, "i16", -30000) == kv::kOk && kv::set_u32(h, "u32", 0xDEADBEEFu) == kv::kOk);
  CHECK(kv::set_i32(h, "i32", -123456789) == kv::kOk && kv::set_u64(h, "u64", 0x0123456789ABCDEFull) == kv::kOk);
  CHECK(kv::set_i64(h, "i64", -0x0123456789ABCDEll) == kv::kOk);
  CHECK(kv::set_str(h, "zh", "中文设置") == kv::kOk);
  const uint32_t tc = rt_tick_get();
  CHECK(kv::commit(h) == kv::kOk);
  const uint32_t commitMs = rt_tick_get() - tc;
  kv::close(h);
  kv::sifli::dropCache();  // as after a reboot: everything below comes from /kv/m6test.kv
  CHECK(kv::open("m6test", kv::ReadOnly, &h) == kv::kOk);
  int8_t i8 = 0;
  uint16_t u16 = 0;
  int16_t i16 = 0;
  int32_t i32 = 0;
  uint64_t u64 = 0;
  int64_t i64 = 0;
  char zh[32] = {};
  n = sizeof(zh);
  CHECK(kv::get_i8(h, "i8", &i8) == kv::kOk && i8 == -5);
  CHECK(kv::get_u16(h, "u16", &u16) == kv::kOk && u16 == 65000);
  CHECK(kv::get_i16(h, "i16", &i16) == kv::kOk && i16 == -30000);
  CHECK(kv::get_u32(h, "u32", &u32) == kv::kOk && u32 == 0xDEADBEEFu);
  CHECK(kv::get_i32(h, "i32", &i32) == kv::kOk && i32 == -123456789);
  CHECK(kv::get_u64(h, "u64", &u64) == kv::kOk && u64 == 0x0123456789ABCDEFull);
  CHECK(kv::get_i64(h, "i64", &i64) == kv::kOk && i64 == -0x0123456789ABCDEll);
  CHECK(kv::get_str(h, "zh", zh, &n) == kv::kOk && !std::strcmp(zh, "中文设置"));
  kv::close(h);
  // --- Store (the Preferences shape) on the same entries ---
  {
    kv::Store p;
    CHECK(!p.begin("m6none", true));  // read-only, missing namespace
    CHECK(p.begin("m6test", false));
    CHECK(p.putBool("flag", true) == 1 && p.getBool("flag") && p.isKey("flag"));
    CHECK(p.putUChar("uc", 7) == 1 && p.getUChar("uc") == 7);
    CHECK(p.putULong("ul", 42u) == 4 && p.getULong("ul") == 42u);
    CHECK(p.putLong("l", -42) == 4 && p.getLong("l") == -42);
    CHECK(p.putLong64("l64", -1234567890123ll) == 8 && p.getLong64("l64") == -1234567890123ll);
    CHECK(p.putString("name", "BoBo") == 4 && p.getString("name", "x") == "BoBo");
    CHECK(p.getString("nokey", "dflt") == "dflt" && p.getULong("nokey", 9) == 9);
    CHECK(p.getULong("uc", 99) == 99);  // stored as u8: typed read misses -> default
    CHECK(p.remove("flag") && !p.isKey("flag"));
    p.end();
    uint8_t raw = 0;
    CHECK(kv::open("m6test", kv::ReadOnly, &h) == kv::kOk && kv::get_u8(h, "uc", &raw) == kv::kOk && raw == 7);
    kv::close(h);
    CHECK(p.begin("m6test", true));
    CHECK(p.putUChar("uc", 1) == 0);  // read-only Store
    CHECK(p.clear() == false);
    p.end();
  }
  // --- bobo::storage Volume::Internal (the same LittleFS) ---
  {
    using st::Volume;
    CHECK(st::mounted(Volume::Internal));
    CHECK(st::mkdir(Volume::Internal, "/m6t/a/b", true));
    {
      st::File f = st::open(Volume::Internal, "/m6t/a/b/x.txt", O_WRONLY | O_CREAT | O_TRUNC);
      CHECK(f && f.write(reinterpret_cast<const uint8_t*>("int"), 3) == 3 && f.close());
      st::File g = st::open(Volume::Internal, "/m6t/a/b/y.txt", O_WRONLY | O_CREAT | O_TRUNC);
      CHECK(g && g.write(reinterpret_cast<const uint8_t*>("y"), 1) == 1 && g.close());
    }
    CHECK(st::exists(Volume::Internal, "/m6t/a/b/x.txt"));
    CHECK(!st::rename(Volume::Internal, "/m6t/a/b/y.txt", "/m6t/a/b/x.txt"));  // never replaces (LittleFS would)
    CHECK(st::remove(Volume::Internal, "/m6t/a/b/y.txt"));
    CHECK(!st::exists(Volume::Internal, "/sd"));  // the card's mount point is not an internal path
    CHECK(st::remove(Volume::Internal, "/m6t/a/b/x.txt") && st::rmdir(Volume::Internal, "/m6t/a/b"));
    CHECK(st::rmdir(Volume::Internal, "/m6t/a") && st::rmdir(Volume::Internal, "/m6t"));
    CHECK(!st::exists(Volume::Internal, "/m6t"));
  }
  // Clean up: the namespace's file goes too.
  kv::sifli::dropCache();
  ::unlink("/kv/m6test.kv");
  struct stat sst;
  const bool gone = ::stat("/kv/m6test.kv", &sst) != 0;
  rt_kprintf("BOBO_KV selftest %s (%d failed checks), commit of 8 values %lu ms, total %lu ms, m6test removed: %s\n",
             g_fails ? "FAIL" : "PASS", g_fails, static_cast<unsigned long>(commitMs),
             static_cast<unsigned long>(rt_tick_get() - t0), gone ? "yes" : "no");
}

void persist(const char* op, const char* tag) {
  kv::Handle h = 0;
  const std::string sv = std::string("persist-") + (tag ? tag : "");
  const uint8_t blob[5] = {0xB0, 0xB0, 0x5F, 0x11, 0x57};
  if (!strcmp(op, "write")) {
    kv::Store p;
    bool ok = p.begin("m6persist", false);
    ok = ok && p.putString("tag", sv.c_str()) == sv.size() && p.putULong("u32", 0xC0FFEE00u) == 4 &&
         p.putLong64("i64", -987654321012ll) == 8;
    p.end();
    ok = ok && kv::open("m6persist", kv::ReadWrite, &h) == kv::kOk && kv::set_blob(h, "blob", blob, 5) == kv::kOk &&
         kv::commit(h) == kv::kOk;
    kv::close(h);
    rt_kprintf("BOBO_KV persist write %s: %s\n", sv.c_str(), ok ? "ok" : "FAILED");
  } else if (!strcmp(op, "check")) {
    kv::Store p;
    const bool open = p.begin("m6persist", true);
    const std::string got = open ? p.getString("tag", "") : std::string();
    const bool ok1 = open && got == sv && p.getULong("u32") == 0xC0FFEE00u && p.getLong64("i64") == -987654321012ll;
    p.end();
    uint8_t b[8] = {};
    size_t n = sizeof(b);
    const bool ok2 = kv::open("m6persist", kv::ReadOnly, &h) == kv::kOk && kv::get_blob(h, "blob", b, &n) == kv::kOk &&
                     n == 5 && !memcmp(b, blob, 5);
    kv::close(h);
    rt_kprintf("BOBO_KV persist check %s: %s (tag read '%s')\n", sv.c_str(), ok1 && ok2 ? "PASS" : "FAIL", got.c_str());
  } else if (!strcmp(op, "clear")) {
    kv::Store p;
    rt_kprintf("BOBO_KV persist clear: %s\n", p.begin("m6persist", false) && p.clear() ? "ok" : "FAILED");
  }
}

void ls() {
  struct statfs s;
  if (dfs_statfs("/", &s) == 0)
    rt_kprintf("BOBO_KV internal: %lu of %lu KiB free (block %lu)\n", static_cast<unsigned long>(s.f_bfree * s.f_bsize / 1024),
               static_cast<unsigned long>(s.f_blocks * s.f_bsize / 1024), static_cast<unsigned long>(s.f_bsize));
  DIR* d = ::opendir("/kv");
  if (!d) {
    rt_kprintf("BOBO_KV /kv: none\n");
    return;
  }
  char p[64];
  for (struct dirent* e = ::readdir(d); e; e = ::readdir(d)) {
    if (e->d_name[0] == '.') continue;
    snprintf(p, sizeof(p), "/kv/%s", e->d_name);
    struct stat st;
    rt_kprintf("BOBO_KV  %s %ld\n", e->d_name, ::stat(p, &st) == 0 ? static_cast<long>(st.st_size) : -1L);
  }
  ::closedir(d);
}

}  // namespace

void bobo_kv(int argc, char** argv) {
  const char* op = argc > 1 ? argv[1] : "ls";
  if (!strcmp(op, "selftest")) {
    selftest();
  } else if (!strcmp(op, "persist") && argc > 2) {
    persist(argv[2], argc > 3 ? argv[3] : "");
  } else if (!strcmp(op, "dump") && argc > 2) {
    kv::sifli::dump(argv[2], line);
  } else {
    ls();
  }
}
MSH_CMD_EXPORT(bobo_kv, KV store: selftest | persist write/check/clear <tag> | dump <ns> | ls);

#endif  // BOBO_AB_LAYOUT
