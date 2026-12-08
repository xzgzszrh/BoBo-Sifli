// bobo::fs on RT-Thread DFS (M2 API, SF-M6 mount layout):
//   "/"    internal LittleFS on the 128 KiB "settings" partition (0x12FC0000, M4 layout v2):
//          Volume::Internal. KV store (/kv, bobo::storage::kv), small BoBo state.
//   "/sd"  the TF card (SDMMC2, ELM FAT): Volume::Sd / bobo::storage Card. Card paths stay card-rooted
//          ("/.bobo/...", "/Books/...") - the backend puts "/sd" in front (dfsPath()).
// If the internal file system cannot be mounted (or formatted) the card falls back to "/" as in M2, so a
// bad settings partition never hides the user's library.
#include "bobo/fs.h"

#include <dfs_fs.h>
#include <dfs_posix.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>

#include "bobo/log.h"
#include "bobo/os.h"
#include "sifli_hal.h"

#if __has_include(<ptab.h>)
#include <ptab.h>
#endif
#ifndef BOBO_SETTINGS_START_ADDR
#define BOBO_SETTINGS_START_ADDR 0x12FC0000
#define BOBO_SETTINGS_SIZE 0x00020000
#endif

extern "C" void register_mtd_device(uint32_t address, uint32_t size, char* name);

namespace bobo::fs {
namespace {

constexpr const char* kTag = "fs";
bool g_sdMounted = false;
bool g_intMounted = false;
const char* g_cardRoot = "";  // "/sd" when the internal FS is the root, "" when the card is

bool usable(Volume v) { return v == Volume::Sd ? g_sdMounted : g_intMounted; }

}  // namespace

bool dfsPath(Volume v, const char* path, char* out, size_t cap) {
  if (!path || !out || path[0] != '/') return false;
  if (v == Volume::Internal) {
    // Internal paths must not reach into the card's mount point.
    if (g_sdMounted && *g_cardRoot && !strncmp(path, g_cardRoot, 3) && (path[3] == '/' || path[3] == 0)) return false;
    return snprintf(out, cap, "%s", path) < static_cast<int>(cap);
  }
  const bool root = path[1] == 0;
  return snprintf(out, cap, "%s%s", g_cardRoot, root && *g_cardRoot ? "" : path) < static_cast<int>(cap);
}

const char* cardRoot() { return *g_cardRoot ? g_cardRoot : "/"; }

// Board start-up, before anything opens a file: LittleFS on the settings partition at "/". A blank or
// unreadable partition is formatted (it only ever holds BoBo's own settings; the user's data is on the card).
bool mountInternal() {
  if (g_intMounted) return true;
  const uint32_t t0 = os::now_ms();
  static char name[] = "settings";
  register_mtd_device(BOBO_SETTINGS_START_ADDR, BOBO_SETTINGS_SIZE, name);
  if (dfs_mount(name, "/", "lfs", 0, nullptr) != 0) {
    BOBO_LOGW(kTag, "settings LittleFS: mount failed (errno %d) - formatting the 128 KiB partition", rt_get_errno());
    if (dfs_mkfs("lfs", name) != 0 || dfs_mount(name, "/", "lfs", 0, nullptr) != 0) {
      BOBO_LOGE(kTag, "settings LittleFS: format/mount failed (errno %d); no internal volume", rt_get_errno());
      return false;
    }
  }
  struct stat st;
  if (::stat("/sd", &st) != 0 && ::mkdir("/sd", 0) != 0) {
    BOBO_LOGE(kTag, "settings LittleFS: cannot create /sd (errno %d)", rt_get_errno());
  }
  g_intMounted = true;
  struct statfs s;
  const bool sOk = dfs_statfs("/", &s) == 0;
  BOBO_LOGI(kTag, "settings LittleFS mounted on / in %lu ms (%lu of %lu KiB free)",
            static_cast<unsigned long>(os::now_ms() - t0),
            sOk ? static_cast<unsigned long>(s.f_bfree * s.f_bsize / 1024) : 0ul,
            sOk ? static_cast<unsigned long>(s.f_blocks * s.f_bsize / 1024) : 0ul);
  return true;
}

// Called once from board start-up: waits for the SDK's card probe to register the block device, then
// mounts FAT on /sd (or on / when there is no internal file system). Returns false without a card.
bool mountSd(const char* device, uint32_t waitMs) {
  if (g_sdMounted) return true;
  const uint32_t t0 = os::now_ms();
  while (!rt_device_find(device)) {
    if (os::now_ms() - t0 >= waitMs) {
      BOBO_LOGW(kTag, "no %s block device after %lu ms (no card?)", device, static_cast<unsigned long>(waitMs));
      noteNoCard(cardDetected() ? "a card is in the slot but did not answer" : "no card");
      return false;
    }
    os::sleep_ms(20);
  }
  struct stat st;
  const bool onSd = g_intMounted && ::stat("/sd", &st) == 0 && S_ISDIR(st.st_mode);
  const char* at = onSd ? "/sd" : "/";
  // SF-USERFIX: the card's sectors decide what is mounted - the raw card (as before) or the card view
  // (hal/sifli/sd_mount.cpp, sd_volume.h); nothing when it holds no readable volume (never formatted).
  const char* dev = chooseCardDevice(device);
  if (!dev) {
    printCardProbe();
    return false;
  }
  if (dfs_mount(dev, at, "elm", 0, nullptr) != 0) {
    BOBO_LOGE(kTag, "mount %s on %s (elm) failed, errno %d", dev, at, rt_get_errno());
    const char* again = retryCardDevice();
    if (!again || dfs_mount(again, at, "elm", 0, nullptr) != 0) {
      if (again) BOBO_LOGE(kTag, "mount %s on %s (elm, bounce) failed, errno %d", again, at, rt_get_errno());
      noteCardMountFailed();
      printCardProbe();
      return false;
    }
    dev = again;
  }
  g_cardRoot = onSd ? "/sd" : "";
  g_sdMounted = true;
  noteCardMounted(dev);
  BOBO_LOGI(kTag, "TF card %s mounted on %s after %lu ms", dev, at, static_cast<unsigned long>(os::now_ms() - t0));
  return true;
}

// SF-BTUSB: the card's FAT off DFS while the USB drive exports the raw block device (mountSd() puts it back).
bool unmountSd() {
  if (!g_sdMounted) return true;
  const char* at = *g_cardRoot ? g_cardRoot : "/";
  if (dfs_unmount(at) != 0) {
    BOBO_LOGE(kTag, "unmount %s failed, errno %d", at, rt_get_errno());
    return false;
  }
  g_sdMounted = false;
  noteCardUnmounted();
  BOBO_LOGI(kTag, "TF card unmounted from %s", at);
  return true;
}

bool mounted(Volume v) { return usable(v); }

#define BOBO_FS_MAP(v, path, out)                                              \
  char out[256];                                                               \
  if (!usable(v) || !dfsPath(v, path, out, sizeof(out))) return false

bool File::open(Volume v, const char* path, uint32_t flags) {
  close();
  failed_ = false;
  BOBO_FS_MAP(v, path, p);
  int oflag = O_RDONLY;
  if (flags & Write) oflag = O_WRONLY | O_CREAT | O_TRUNC;
  if (flags & Append) oflag = O_WRONLY | O_CREAT | O_APPEND;
  if ((flags & Read) && (flags & (Write | Append))) oflag = (oflag & ~O_WRONLY) | O_RDWR;
  fd_ = ::open(p, oflag, 0);
  return fd_ >= 0;
}

int File::read(void* buf, size_t len) {
  if (fd_ < 0) return -1;
  const int n = ::read(fd_, buf, len);
  if (n < 0) failed_ = true;
  return n;
}

int File::write(const void* buf, size_t len) {
  if (fd_ < 0) return -1;
  const int n = ::write(fd_, buf, len);
  if (n < 0 || static_cast<size_t>(n) != len) failed_ = true;
  return n;
}

bool File::seek(int64_t offset) { return fd_ >= 0 && ::lseek(fd_, static_cast<off_t>(offset), SEEK_SET) >= 0; }

int64_t File::size() {
  if (fd_ < 0) return -1;
  struct stat st;
  if (::fstat(fd_, &st) != 0) return -1;
  return static_cast<int64_t>(st.st_size);
}

bool File::sync() { return fd_ >= 0 && ::fsync(fd_) == 0; }

bool File::close() {
  if (fd_ < 0) return !failed_;
  const bool ok = ::close(fd_) == 0 && !failed_;
  fd_ = -1;
  return ok;
}

bool exists(Volume v, const char* path) {
  BOBO_FS_MAP(v, path, p);
  struct stat st;
  return ::stat(p, &st) == 0;
}

bool isDirectory(Volume v, const char* path) {
  BOBO_FS_MAP(v, path, p);
  struct stat st;
  return ::stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

bool makeDirs(Volume v, const char* path) {
  if (!usable(v) || !path || !*path) return false;
  char buf[256];
  const size_t n = strlen(path);
  if (n >= sizeof(buf)) return false;
  memcpy(buf, path, n + 1);
  for (size_t i = 1; i <= n; ++i) {
    if (buf[i] != '/' && buf[i] != '\0') continue;
    const char saved = buf[i];
    buf[i] = '\0';
    char p[256];
    if (!isDirectory(v, buf) && (!dfsPath(v, buf, p, sizeof(p)) || ::mkdir(p, 0) != 0) && !isDirectory(v, buf)) {
      BOBO_LOGE(kTag, "mkdir %s failed", buf);
      return false;
    }
    buf[i] = saved;
  }
  return true;
}

bool remove(Volume v, const char* path) {
  BOBO_FS_MAP(v, path, p);
  return ::unlink(p) == 0;  // DFS unlink removes empty directories too
}

bool removeTree(Volume v, const char* path) {
  if (!usable(v) || !path) return false;
  if (!isDirectory(v, path)) return !exists(v, path) || remove(v, path);
  char p[256];
  if (!dfsPath(v, path, p, sizeof(p))) return false;
  DIR* dir = ::opendir(p);
  if (!dir) return false;
  bool ok = true;
  char child[256];
  for (struct dirent* e = ::readdir(dir); e; e = ::readdir(dir)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    if (snprintf(child, sizeof(child), "%s/%s", path, e->d_name) >= static_cast<int>(sizeof(child))) {
      ok = false;
      continue;
    }
    ok = removeTree(v, child) && ok;
  }
  ::closedir(dir);
  return remove(v, path) && ok;
}

bool replace(Volume v, const char* from, const char* to) {
  if (!usable(v)) return false;
  char f[256], t[256];
  if (!dfsPath(v, from, f, sizeof(f)) || !dfsPath(v, to, t, sizeof(t))) return false;
  // LittleFS renames over an existing file atomically; FAT cannot, so the old file goes first there.
  if (v == Volume::Sd && exists(v, to) && ::unlink(t) != 0) return false;
  return ::rename(f, t) == 0;
}

ReadResult readAll(Volume v, const char* path, void* buf, size_t cap, size_t& len) {
  len = 0;
  if (!exists(v, path)) return ReadResult::Missing;
  File f;
  if (!f.open(v, path, Read)) return ReadResult::Error;
  const int64_t size = f.size();
  if (size < 0) return ReadResult::Error;
  if (static_cast<uint64_t>(size) > cap) return ReadResult::TooBig;
  auto* p = static_cast<uint8_t*>(buf);
  while (len < static_cast<size_t>(size)) {
    const int n = f.read(p + len, static_cast<size_t>(size) - len);
    if (n <= 0) break;
    len += static_cast<size_t>(n);
  }
  return len == static_cast<size_t>(size) ? ReadResult::Ok : ReadResult::Error;
}

bool writeAll(Volume v, const char* path, const void* data, size_t len) {
  char tmp[256];
  if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= static_cast<int>(sizeof(tmp))) return false;
  File f;
  if (!f.open(v, tmp, Write)) return false;
  const bool wrote = len == 0 || f.write(data, len) == static_cast<int>(len);
  const bool synced = f.sync();
  const bool closed = f.close();
  return wrote && synced && closed && replace(v, tmp, path);
}

int list(Volume v, const char* path, void (*fn)(const DirEntry&, void*), void* ctx) {
  char p[256];
  if (!usable(v) || !path || !dfsPath(v, path, p, sizeof(p))) return -1;
  DIR* dir = ::opendir(p);
  if (!dir) return -1;
  int count = 0;
  char child[256];
  for (struct dirent* e = ::readdir(dir); e; e = ::readdir(dir)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    DirEntry de{};
    snprintf(de.name, sizeof(de.name), "%s", e->d_name);
    snprintf(child, sizeof(child), "%s/%s", strcmp(p, "/") ? p : "", e->d_name);
    struct stat st;
    if (::stat(child, &st) == 0) {
      de.directory = S_ISDIR(st.st_mode);
      de.size = static_cast<uint32_t>(st.st_size);
    }
    if (fn) fn(de, ctx);
    ++count;
  }
  ::closedir(dir);
  return count;
}

}  // namespace bobo::fs
