// bobo::storage (feature/port bobo/storage.h, step 4) on RT-Thread DFS. SF-M6 layout: Card = the TF card on
// "/sd" (card-rooted paths get "/sd" in front, bobo::fs::dfsPath), Internal = LittleFS on "/" (settings
// partition). See bobo_backend/storage.h. Semantics kept from the ESP32 HalStorage: one recursive lock (the
// holder yields after its outermost unlock when the lock went to a waiting task), change counter after
// completed card changes (filtered), rename never replaces (LittleFS would: checked first), replaceFile
// does (FAT: remove then rename; LittleFS: atomic rename), mkdir creates parents.
#include <dfs_fs.h>
#include <dfs_posix.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>

#include "bobo/fs.h"
#include "bobo/log.h"
#include "bobo/storage.h"
#include "sifli_hal.h"

namespace bobo::storage {
namespace {

constexpr const char* kTag = "storage";
struct rt_mutex g_lockObj;
bool g_lockReady = false;
volatile uint32_t g_changes = 0;
ChangeFilter g_filter = nullptr;

void lockInit() {
  if (!g_lockReady) {
    rt_enter_critical();
    if (!g_lockReady) {
      rt_mutex_init(&g_lockObj, "bobo_st", RT_IPC_FLAG_PRIO);  // RT-Thread mutexes are recursive
      g_lockReady = true;
    }
    rt_exit_critical();
  }
}

struct Lock {
  Lock() {
    lockInit();
    rt_mutex_take(&g_lockObj, RT_WAITING_FOREVER);
  }
  ~Lock() {
    rt_mutex_release(&g_lockObj);
    // The release handed the lock to a waiter: let it run (ESP32: a page turn waited 18.7 s behind a busy
    // background writer without this yield).
    if (g_lockObj.owner && g_lockObj.owner != rt_thread_self()) rt_thread_yield();
  }
};

bobo::fs::Volume fsVol(Volume v) { return v == Volume::Internal ? bobo::fs::Volume::Internal : bobo::fs::Volume::Sd; }

// Maps a volume path to its DFS path in `out` (false: volume not mounted / path too long).
bool map(Volume v, const char* path, char* out, size_t cap) {
  return path && bobo::fs::mounted(fsVol(v)) && bobo::fs::dfsPath(fsVol(v), path, out, cap);
}
#define BOBO_ST_MAP(v, path, out) \
  char out[256];                  \
  if (!map(v, path, out, sizeof(out))) return false

void changed(Volume v, const char* path) {
  if (v != Volume::Card) return;  // the counter is the card's (library rescans)
  if (!g_filter || !path || g_filter(path)) ++g_changes;
}

bool isDirDfs(const char* p) {
  struct stat st;
  return p && ::stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
bool existsDfs(const char* p) {
  struct stat st;
  return p && ::stat(p, &st) == 0;
}

// The volume a DFS path is on, and the volume path (for the change filter).
Volume volOf(const char* dfs, const char** volPath) {
  const char* root = bobo::fs::cardRoot();
  const size_t n = strlen(root);
  if (n > 1 && !strncmp(dfs, root, n) && (dfs[n] == '/' || dfs[n] == 0)) {
    *volPath = dfs[n] ? dfs + n : "/";
    return Volume::Card;
  }
  *volPath = dfs;
  return n > 1 ? Volume::Internal : Volume::Card;
}

bool removeTreeDfs(const char* p) {
  DIR* d = ::opendir(p);
  if (!d) return false;
  bool ok = true;
  char child[256];
  for (struct dirent* e = ::readdir(d); e; e = ::readdir(d)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    if (snprintf(child, sizeof(child), "%s/%s", p, e->d_name) >= static_cast<int>(sizeof(child))) {
      ok = false;
      continue;
    }
    ok = (isDirDfs(child) ? removeTreeDfs(child) : ::unlink(child) == 0) && ok;
  }
  ::closedir(d);
  return ::unlink(p) == 0 && ok;
}

}  // namespace

// ---- File ----------------------------------------------------------------------------------------------
void File::take(File& o) {
  fd_ = o.fd_;
  dir_ = o.dir_;
  dirIndex_ = o.dirIndex_;
  size_ = o.size_;
  written_ = o.written_;
  memcpy(path_, o.path_, sizeof(path_));
  o.fd_ = -1;
  o.dir_ = nullptr;
  o.dirIndex_ = 0;
  o.size_ = 0;
  o.written_ = false;
  o.path_[0] = 0;
}

File File::openPath(Volume v, const char* path, OpenFlags flags) {
  char p[256];
  if (!map(v, path, p, sizeof(p))) return File();
  return openDfs(p, flags);
}

File File::openDfs(const char* p, OpenFlags flags) {
  File f;
  Lock l;
  snprintf(f.path_, sizeof(f.path_), "%s", p);
  if (isDirDfs(p) && (flags & (O_WRONLY | O_RDWR)) == 0) {
    f.dir_ = ::opendir(p);
    return f;
  }
  f.fd_ = ::open(p, flags, 0);
  if (f.fd_ >= 0) {
    struct stat st;
    if (::fstat(f.fd_, &st) == 0) f.size_ = static_cast<uint64_t>(st.st_size);
    if (flags & O_TRUNC) f.written_ = true;
  }
  return f;
}

int File::read(void* buf, size_t n) {
  if (fd_ < 0) return -1;
  Lock l;
  return ::read(fd_, buf, n);
}

int File::read() {
  uint8_t b;
  return read(&b, 1) == 1 ? b : -1;
}

int File::peek() {
  if (fd_ < 0) return -1;
  Lock l;
  uint8_t b;
  if (::read(fd_, &b, 1) != 1) return -1;
  ::lseek(fd_, -1, SEEK_CUR);
  return b;
}

size_t File::write(const void* buf, size_t n) {
  if (fd_ < 0 || !n) return 0;
  Lock l;
  const int w = ::write(fd_, buf, n);
  if (w <= 0) return 0;
  written_ = true;
  const off_t pos = ::lseek(fd_, 0, SEEK_CUR);
  if (pos >= 0 && static_cast<uint64_t>(pos) > size_) size_ = static_cast<uint64_t>(pos);
  return static_cast<size_t>(w);
}

void File::flush() {
  if (fd_ < 0) return;
  Lock l;
  ::fsync(fd_);
}

bool File::close() {
  if (dir_) {
    Lock l;
    ::closedir(static_cast<DIR*>(dir_));
    dir_ = nullptr;
    return true;
  }
  if (fd_ < 0) return true;
  Lock l;
  const bool ok = ::close(fd_) == 0;
  fd_ = -1;
  if (written_) {
    const char* vp;
    const Volume v = volOf(path_, &vp);
    changed(v, vp);
  }
  written_ = false;
  return ok;
}

size_t File::position() const {
  if (dir_) return dirIndex_;  // SF-USERFIX (U18): see seek64()
  if (fd_ < 0) return 0;
  const off_t p = ::lseek(fd_, 0, SEEK_CUR);
  return p < 0 ? 0 : static_cast<size_t>(p);
}

int File::available() const {
  const size_t p = position();
  return fd_ < 0 || p >= size_ ? 0 : static_cast<int>(size_ - p);
}

bool File::seek64(uint64_t pos) {
  // SF-USERFIX (U18, user 11-23 「bobo阅读 无法扫描我的书库」): on SdFat a directory has a position and seekSet() returns
  // to it; BoBo阅读's library walk (LibraryBuilder.cpp walk(): position() -> close -> walk the subfolder -> reopen ->
  // seekSet()) relies on it. Here a directory was a DIR* with position() 0 and seekSet() false, so every scan of a
  // card with a subfolder failed ("cannot resume directory /metalio/e-ink at 0", "Scan of / failed: books=0";
  // board logs 21-s6-check.log, 17-session-v27.log) and the previous index stayed. A directory's position
  // is the number of entries read (openNextFile counts every readdir, "." and ".." included); seeking rereads that
  // many from the start - the same entries in the same order on an unchanged directory, as SdFat's offset.
  if (dir_) {
    Lock l;
    ::rewinddir(static_cast<DIR*>(dir_));
    dirIndex_ = 0;
    while (dirIndex_ < pos) {
      if (!::readdir(static_cast<DIR*>(dir_))) return false;
      ++dirIndex_;
    }
    return true;
  }
  if (fd_ < 0) return false;
  Lock l;
  return ::lseek(fd_, static_cast<off_t>(pos), SEEK_SET) >= 0;
}

bool File::seekCur(int64_t delta) {
  if (fd_ < 0) return false;
  Lock l;
  return ::lseek(fd_, static_cast<off_t>(delta), SEEK_CUR) >= 0;
}

bool File::truncate(uint64_t length) {
  if (fd_ < 0) return false;
  Lock l;
  // ftruncate = ioctl(RT_FIOFTRUNCATE): ELM FAT implements it; the internal LittleFS port does not (ENOSYS).
  if (::ftruncate(fd_, static_cast<off_t>(length)) != 0) return false;
  size_ = length;
  written_ = true;
  return true;
}

size_t File::getName(char* name, size_t len) {
  if (!name || !len) return 0;
  const char* slash = strrchr(path_, '/');
  snprintf(name, len, "%s", slash ? slash + 1 : path_);
  return strlen(name);
}

uint32_t File::modificationTime() {
  struct stat st;
  Lock l;
  if (!path_[0] || ::stat(path_, &st) != 0 || st.st_mtime <= 0) return 0;
  // DFS/ELM give POSIX seconds (local time, as FAT stores it); pack back into the FAT stamp the interface
  // returns: date << 16 | time.
  const time_t t = st.st_mtime;
  struct tm tm;
  gmtime_r(&t, &tm);
  if (tm.tm_year < 80) return 0;
  const uint32_t date = static_cast<uint32_t>(((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
  const uint32_t tim = static_cast<uint32_t>((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
  return date << 16 | tim;
}

bool File::rename(const char* newPath) {
  if (fd_ < 0 || !newPath) return false;
  Lock l;
  const char* vp;
  const Volume v = volOf(path_, &vp);
  char np[256];
  if (!map(v, newPath, np, sizeof(np))) return false;
  const off_t pos = ::lseek(fd_, 0, SEEK_CUR);
  ::close(fd_);
  fd_ = -1;
  const bool ok = !existsDfs(np) && ::rename(path_, np) == 0;
  if (ok) {
    changed(v, newPath);
    snprintf(path_, sizeof(path_), "%s", np);
  }
  fd_ = ::open(path_, O_RDWR, 0);
  if (fd_ >= 0 && pos >= 0) ::lseek(fd_, pos, SEEK_SET);
  return ok && fd_ >= 0;
}

File File::openNextFile() {
  File f;
  if (!dir_) return f;
  Lock l;
  struct dirent* e;
  do {
    e = ::readdir(static_cast<DIR*>(dir_));
    if (e) ++dirIndex_;
  } while (e && (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")));
  if (!e) return f;
  char child[sizeof(path_)];
  const size_t n = strlen(path_);
  snprintf(child, sizeof(child), "%s%s%s", path_, n && path_[n - 1] == '/' ? "" : "/", e->d_name);
  return openDfs(child, O_RDONLY);
}

void File::rewindDirectory() {
  if (!dir_) return;
  Lock l;
  ::rewinddir(static_cast<DIR*>(dir_));
  dirIndex_ = 0;
}

// ---- functions -------------------------------------------------------------------------------------------
namespace sifli {

bool begin() { return ready(); }

bool ready() { return bobo::fs::mounted(bobo::fs::Volume::Sd); }

bool mounted(Volume v) { return bobo::fs::mounted(fsVol(v)); }

uint64_t freeBytes() {
  if (!ready()) return 0;
  struct statfs s;
  Lock l;
  if (dfs_statfs(bobo::fs::cardRoot(), &s) != 0) return 0;
  return static_cast<uint64_t>(s.f_bfree) * s.f_bsize;
}

uint32_t cardSectors() {
  if (!ready()) return 0;
  struct statfs s;
  Lock l;
  if (dfs_statfs(bobo::fs::cardRoot(), &s) != 0) return 0;
  return static_cast<uint32_t>(static_cast<uint64_t>(s.f_blocks) * s.f_bsize / 512u);
}

// Factory reset's card format: not wired on SiFli yet (no caller runs it here; the user's card is never
// formatted by bobo-sifli). Returns false.
bool format(uint32_t, uint32_t* sectors) {
  if (sectors) *sectors = 0;
  BOBO_LOGW(kTag, "format: not supported on SiFli yet");
  return false;
}

bool exists(Volume v, const char* path) {
  BOBO_ST_MAP(v, path, p);
  Lock l;
  return existsDfs(p);
}

bool mkdir(Volume v, const char* path, bool parents) {
  if (!path || !*path) return false;
  BOBO_ST_MAP(v, path, p);
  Lock l;
  if (isDirDfs(p)) return true;
  if (parents) {
    // p = "<root>/a/b/c": create every prefix that ends at a '/', past the mount root.
    const size_t skip = strlen(p) - strlen(path);
    for (char* q = p + skip + 1; *q; ++q) {
      if (*q != '/') continue;
      *q = 0;
      if (!isDirDfs(p) && ::mkdir(p, 0) != 0 && !isDirDfs(p)) return false;
      *q = '/';
    }
  }
  const bool ok = ::mkdir(p, 0) == 0 || isDirDfs(p);
  if (ok) changed(v, path);
  return ok;
}

bool remove(Volume v, const char* path) {
  BOBO_ST_MAP(v, path, p);
  Lock l;
  if (isDirDfs(p)) return false;
  const bool ok = ::unlink(p) == 0;
  if (ok) changed(v, path);
  return ok;
}

bool rename(Volume v, const char* from, const char* to) {
  BOBO_ST_MAP(v, from, f);
  BOBO_ST_MAP(v, to, t);
  Lock l;
  if (existsDfs(t)) return false;  // never replaces (contract; LittleFS would)
  const bool ok = ::rename(f, t) == 0;
  if (ok) changed(v, to);
  return ok;
}

bool replaceFile(const char* tmpPath, const char* path) {
  BOBO_ST_MAP(Volume::Card, tmpPath, f);
  BOBO_ST_MAP(Volume::Card, path, t);
  Lock l;
  if (existsDfs(t) && ::unlink(t) != 0) return false;
  const bool ok = ::rename(f, t) == 0;
  if (ok) changed(Volume::Card, path);
  return ok;
}

bool rmdir(Volume v, const char* path) {
  BOBO_ST_MAP(v, path, p);
  Lock l;
  if (!isDirDfs(p)) return false;
  const bool ok = ::unlink(p) == 0;  // DFS: unlink removes an empty directory
  if (ok) changed(v, path);
  return ok;
}

bool removeDir(const char* path) {
  BOBO_ST_MAP(Volume::Card, path, p);
  Lock l;
  if (!isDirDfs(p)) return false;
  const bool ok = removeTreeDfs(p);
  if (ok) changed(Volume::Card, path);
  return ok;
}

bool openFor(const char* moduleName, const char* path, File& file, bool write) {
  file = File::openPath(Volume::Card, path, write ? (O_WRONLY | O_CREAT | O_TRUNC) : O_RDONLY);
  if (!file) BOBO_LOGW(kTag, "%s: cannot open %s for %s", moduleName ? moduleName : "?", path ? path : "(null)",
                       write ? "write" : "read");
  return static_cast<bool>(file);
}

bool readFileToString(const char* moduleName, const std::string& path, size_t cap, std::string& out) {
  out.clear();
  File f;
  if (!openFor(moduleName, path.c_str(), f, false)) return false;
  const size_t n = static_cast<size_t>(f.fileSize64() < cap ? f.fileSize64() : cap);
  out.resize(n);
  size_t got = 0;
  while (got < n) {
    const int r = f.read(&out[got], n - got);
    if (r < 0) {
      out.clear();
      return false;
    }
    if (r == 0) break;
    got += static_cast<size_t>(r);
  }
  out.resize(got);
  return true;
}

size_t readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t maxBytes) {
  if (!buffer || !bufferSize) return 0;
  File f = File::openPath(Volume::Card, path, O_RDONLY);
  if (!f) return 0;
  size_t want = bufferSize - 1;
  if (maxBytes && maxBytes < want) want = maxBytes;
  size_t got = 0;
  while (got < want) {
    const int r = f.read(buffer + got, want - got);
    if (r <= 0) break;
    got += static_cast<size_t>(r);
  }
  buffer[got] = 0;
  return got;
}

uint32_t changeCount() { return g_changes; }
void setChangeFilter(ChangeFilter filter) { g_filter = filter; }

// SF-BTUSB (usb_drive_backend.cpp): the card's FAT is detached / reattached for a USB drive session under the storage
// lock; the session counts as one change (unfiltered: the host may have changed anything).
void withCardLock(void (*fn)(void*), void* ctx) {
  Lock l;
  fn(ctx);
}
void noteCardReplaced() { ++g_changes; }

// ---- Arduino-typed (until step 7): same results as HalStorage's -----------------------------------------
String readFile(const char* path) {
  std::string s;
  if (!path || !readFileToString("storage", path, 1u << 20, s)) return String();
  return String(std::move(s));
}

extern "C" void bobo_sifli_wifi_saved(void);  // app/identity_sifli.cpp: the keep copy follows wifi.json

// SF-WIFI v1702 (U15): BoBo's own data files (/.bobo/..., every PersistableStore - settings, wifi.json ...) are written
// to "<path>.tmp", closed (FAT f_close syncs), then put in place with replaceFile(). A save cut short (power, card
// error) leaves the old file or, between FAT's unlink and rename, the complete .tmp (identity_sifli.cpp's guard puts
// wifi.json.tmp back) - never a truncated file. Other paths keep the direct write.
bool writeFile(const char* path, const String& content) {
  const size_t n = content.length();
  if (!path || strncmp(path, "/.bobo/", 7) != 0) {
    File f = File::openPath(Volume::Card, path, O_WRONLY | O_CREAT | O_TRUNC);
    if (!f) return false;
    const bool ok = f.write(content.c_str(), n) == n;
    return f.close() && ok;
  }
  char tmp[160];
  if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= static_cast<int>(sizeof(tmp))) return false;
  bool ok;
  {
    File f = File::openPath(Volume::Card, tmp, O_WRONLY | O_CREAT | O_TRUNC);
    if (!f) return false;
    ok = f.write(content.c_str(), n) == n;
    ok = f.close() && ok;
  }
  if (!ok) {
    sifli::remove(Volume::Card, static_cast<const char*>(tmp));
    return false;
  }
  if (!replaceFile(tmp, path)) {
    // The old file could not be unlinked (FAT refuses while it is open somewhere): write it in place, as before.
    sifli::remove(Volume::Card, static_cast<const char*>(tmp));
    rt_kprintf("[storage] replace of %s refused: written in place\n", path);
    File f = File::openPath(Volume::Card, path, O_WRONLY | O_CREAT | O_TRUNC);
    if (!f) return false;
    ok = f.write(content.c_str(), n) == n;
    if (!(f.close() && ok)) return false;
  }
  if (!strcmp(path, "/.bobo/wifi.json")) bobo_sifli_wifi_saved();
  return true;
}

bool readFileToStream(const char* path, Print& out, size_t chunkSize) {
  File f = File::openPath(Volume::Card, path, O_RDONLY);
  if (!f) return false;
  uint8_t buf[256];
  if (!chunkSize || chunkSize > sizeof(buf)) chunkSize = sizeof(buf);
  for (;;) {
    const int r = f.read(buf, chunkSize);
    if (r < 0) return false;
    if (r == 0) return true;
    out.write(buf, static_cast<size_t>(r));
  }
}

std::vector<String> listFiles(const char* path, int maxFiles) {
  std::vector<String> names;
  File dir = File::openPath(Volume::Card, path, O_RDONLY);
  if (!dir || !dir.isDirectory()) return names;
  char name[256];
  for (File e = dir.openNextFile(); e && static_cast<int>(names.size()) < maxFiles; e = dir.openNextFile()) {
    if (e.isDirectory()) continue;
    e.getName(name, sizeof(name));
    names.emplace_back(name);
  }
  return names;
}

}  // namespace sifli
}  // namespace bobo::storage
