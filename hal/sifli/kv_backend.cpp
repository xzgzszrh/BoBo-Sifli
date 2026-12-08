// bobo::storage::kv (feature/port bobo/kv.h, step 4) on SiFli (SF-M6): the internal LittleFS ("settings"
// partition, 128 KiB at 0x12FC0000, mounted on "/" by bobo::fs::mountInternal). See bobo_backend/kv.h.
//
// One file per namespace, /kv/<ns>.kv = "BKV1" | u32 payload length | payload | u32 CRC-32 of the payload;
// payload = records [u8 NVS type][u8 key length][u32 value length][key][value]. A namespace is read once
// into a PSRAM buffer (shared by every handle on it, so writes are visible at once, as in NVS) and written
// back by commit(): /kv/<ns>.tmp, fsync, close, then rename over /kv/<ns>.kv - LittleFS renames atomically,
// so a power cut leaves either the old or the new file, never a torn one (a stale .tmp is ignored and
// replaced by the next commit). A file that fails its CRC check is logged and treated as empty (NVS-like:
// the namespace starts over) and is only replaced by the next commit.
// Thread safety: one recursive rt_mutex around every call (the handle functions are not on a hot path:
// settings, account, onboarding marks).
#include <dfs_posix.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>

#include "bobo/fs.h"
#include "bobo/kv.h"
#include "bobo/log.h"
#include "bobo/mem.h"

namespace bobo::storage::kv::sifli {
namespace {

constexpr const char* kTag = "kv";
constexpr const char* kDir = "/kv";
constexpr uint32_t kMagic = 0x3156'4B42u;  // "BKV1"
constexpr size_t kMaxFile = 64 * 1024;     // per namespace (NVS: strings <= 4000 B, our blobs are small)
constexpr int kMaxNs = 16;
constexpr int kMaxHandles = 24;
constexpr size_t kHdr = 6;  // type, key length, value length (u32)

constexpr Err kNotInit = 0x1101;   // ESP_ERR_NVS_NOT_INITIALIZED
constexpr Err kMismatch = 0x1103;  // ESP_ERR_NVS_TYPE_MISMATCH
constexpr Err kReadOnly = 0x1104;  // ESP_ERR_NVS_READ_ONLY
constexpr Err kInvalidHandle = 0x1107;
constexpr Err kKeyTooLong = 0x1109;
constexpr Err kInvalidLength = 0x110c;
constexpr Err kFail = -1;  // ESP_FAIL

struct Ns {
  char name[16];
  uint8_t* buf;
  size_t len, cap;
  bool used, dirty;
  uint16_t refs;
};
struct H {
  uint8_t ns;
  bool used, rw;
};

Ns g_ns[kMaxNs];
H g_h[kMaxHandles];
struct rt_mutex g_lock;
bool g_lockReady = false;

struct Lock {
  Lock() {
    if (!g_lockReady) {
      rt_enter_critical();
      if (!g_lockReady) {
        rt_mutex_init(&g_lock, "bobo_kv", RT_IPC_FLAG_PRIO);
        g_lockReady = true;
      }
      rt_exit_critical();
    }
    rt_mutex_take(&g_lock, RT_WAITING_FOREVER);
  }
  ~Lock() { rt_mutex_release(&g_lock); }
};

uint32_t crc32(const uint8_t* p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  while (n--) {
    c ^= *p++;
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return ~c;
}

void path(char* out, size_t cap, const char* ns, const char* ext) { snprintf(out, cap, "%s/%s.%s", kDir, ns, ext); }

bool reserve(Ns& n, size_t want) {
  if (want <= n.cap) return true;
  size_t cap = n.cap ? n.cap : 256;
  while (cap < want) cap *= 2;
  auto* p = static_cast<uint8_t*>(bobo::mem::realloc(n.buf, cap, bobo::mem::Psram));
  if (!p) return false;
  n.buf = p;
  n.cap = cap;
  return true;
}

uint32_t rd32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

// Loads /kv/<ns>.kv into n (empty when the file is missing or damaged). Returns false when it is missing.
bool load(Ns& n) {
  char p[48];
  path(p, sizeof(p), n.name, "kv");
  n.len = 0;
  const int fd = ::open(p, O_RDONLY, 0);
  if (fd < 0) return false;
  uint8_t hdr[8];
  bool ok = ::read(fd, hdr, 8) == 8 && rd32(hdr) == kMagic;
  const uint32_t len = ok ? rd32(hdr + 4) : 0;
  ok = ok && len <= kMaxFile && reserve(n, len ? len : 1);
  uint8_t tail[4];
  ok = ok && (len == 0 || ::read(fd, n.buf, len) == static_cast<int>(len)) && ::read(fd, tail, 4) == 4 &&
       rd32(tail) == crc32(n.buf, len);
  ::close(fd);
  if (!ok) {
    BOBO_LOGE(kTag, "%s: damaged (bad magic/length/CRC), starting the namespace empty", p);
    n.len = 0;
    return true;  // the namespace exists (its file is there)
  }
  n.len = len;
  return true;
}

// Record walk: returns the offset of key's record or -1.
long find(const Ns& n, const char* key) {
  const size_t kl = strlen(key);
  size_t o = 0;
  while (o + kHdr <= n.len) {
    const uint8_t klen = n.buf[o + 1];
    const uint32_t vlen = rd32(n.buf + o + 2);
    if (klen == kl && !memcmp(n.buf + o + kHdr, key, kl)) return static_cast<long>(o);
    o += kHdr + klen + vlen;
  }
  return -1;
}

void erase(Ns& n, long off) {
  const size_t recLen = kHdr + n.buf[off + 1] + rd32(n.buf + off + 2);
  memmove(n.buf + off, n.buf + off + recLen, n.len - off - recLen);
  n.len -= recLen;
}

Ns* nsOf(Handle h, bool write, Err& err) {
  if (h == 0 || h > static_cast<Handle>(kMaxHandles) || !g_h[h - 1].used) {
    err = kInvalidHandle;
    return nullptr;
  }
  if (write && !g_h[h - 1].rw) {
    err = kReadOnly;
    return nullptr;
  }
  err = kOk;
  return &g_ns[g_h[h - 1].ns];
}

bool writeFile(Ns& n, Err& err) {
  char tmp[48], fin[48];
  path(tmp, sizeof(tmp), n.name, "tmp");
  path(fin, sizeof(fin), n.name, "kv");
  struct stat st;
  if (::stat(kDir, &st) != 0 && ::mkdir(kDir, 0) != 0) {
    err = kFail;
    return false;
  }
  const int fd = ::open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0);
  if (fd < 0) {
    err = kFail;
    return false;
  }
  uint8_t hdr[8], tail[4];
  const uint32_t len = static_cast<uint32_t>(n.len), crc = crc32(n.buf, n.len);
  memcpy(hdr, &kMagic, 4);
  memcpy(hdr + 4, &len, 4);
  memcpy(tail, &crc, 4);
  bool ok = ::write(fd, hdr, 8) == 8 && (len == 0 || ::write(fd, n.buf, len) == static_cast<int>(len)) &&
            ::write(fd, tail, 4) == 4;
  const int e = rt_get_errno();
  ok = ::fsync(fd) == 0 && ok;
  ok = ::close(fd) == 0 && ok;
  if (!ok) {
    ::unlink(tmp);
    err = (e == -ENOSPC || e == ENOSPC) ? kNoSpace : kFail;
    BOBO_LOGE(kTag, "commit %s: write failed (errno %d)", n.name, e);
    return false;
  }
  if (::rename(tmp, fin) != 0) {  // LittleFS: atomic replace of fin
    err = kFail;
    BOBO_LOGE(kTag, "commit %s: rename failed (errno %d)", n.name, rt_get_errno());
    return false;
  }
  err = kOk;
  return true;
}

}  // namespace

Err open(const char* ns, Mode mode, Handle* out) {
  if (!ns || !out) return kFail;
  if (!bobo::fs::mounted(bobo::fs::Volume::Internal)) return kNotInit;
  if (!*ns || strlen(ns) > 15) return kKeyTooLong;
  Lock l;
  int slot = -1, freeSlot = -1;
  for (int i = 0; i < kMaxNs; ++i) {
    if (g_ns[i].used && !strcmp(g_ns[i].name, ns)) slot = i;
    if (!g_ns[i].used && freeSlot < 0) freeSlot = i;
  }
  if (slot < 0) {
    if (freeSlot < 0) return kNoSpace;
    Ns& n = g_ns[freeSlot];
    memset(&n, 0, sizeof(n));
    snprintf(n.name, sizeof(n.name), "%s", ns);
    const bool exists = load(n);
    if (!exists && mode == ReadOnly) {
      bobo::mem::free(n.buf);
      memset(&n, 0, sizeof(n));
      return kNotFound;
    }
    n.used = true;
    n.dirty = !exists;  // a namespace created by a ReadWrite open is written by its first commit
    slot = freeSlot;
  }
  for (int i = 0; i < kMaxHandles; ++i) {
    if (g_h[i].used) continue;
    g_h[i] = {static_cast<uint8_t>(slot), true, mode == ReadWrite};
    ++g_ns[slot].refs;
    *out = static_cast<Handle>(i + 1);
    return kOk;
  }
  return kNoSpace;
}

void close(Handle h) {
  Lock l;
  Err err;
  Ns* n = nsOf(h, false, err);
  if (!n) return;
  g_h[h - 1].used = false;
  if (n->refs) --n->refs;
  // The namespace stays cached (small; a later open needs no flash read). Uncommitted writes stay in
  // the cache too, as NVS keeps them - only commit() makes them durable.
}

Err commit(Handle h) {
  Lock l;
  Err err;
  Ns* n = nsOf(h, false, err);
  if (!n) return err;
  if (!n->dirty) return kOk;
  const uint32_t t0 = rt_tick_get();
  if (!writeFile(*n, err)) return err;
  n->dirty = false;
  BOBO_LOGD(kTag, "commit %s: %u B in %lu ms", n->name, static_cast<unsigned>(n->len),
            static_cast<unsigned long>(rt_tick_get() - t0));
  return kOk;
}

Err get(Handle h, const char* key, Type type, void* out, size_t* length) {
  if (!key || !length) return kFail;
  if (strlen(key) > 15) return kKeyTooLong;
  Lock l;
  Err err;
  Ns* n = nsOf(h, false, err);
  if (!n) return err;
  const long o = find(*n, key);
  if (o < 0) return kNotFound;
  if (n->buf[o] != static_cast<uint8_t>(type)) return kMismatch;
  const uint32_t vlen = rd32(n->buf + o + 2);
  const uint8_t* v = n->buf + o + kHdr + n->buf[o + 1];
  const bool scalar = type != Type::Str && type != Type::Blob;
  if (!out) {
    *length = vlen;
    return kOk;
  }
  if (scalar ? *length != vlen : *length < vlen) return kInvalidLength;
  memcpy(out, v, vlen);
  *length = vlen;
  return kOk;
}

Err set(Handle h, const char* key, Type type, const void* value, size_t length) {
  if (!key || (!value && length)) return kFail;
  const size_t kl = strlen(key);
  if (!kl || kl > 15) return kKeyTooLong;
  Lock l;
  Err err;
  Ns* n = nsOf(h, true, err);
  if (!n) return err;
  const long o = find(*n, key);
  if (o >= 0) {
    const uint32_t vlen = rd32(n->buf + o + 2);
    // Same type and bytes: nothing to write (NVS skips identical writes too - saves flash wear).
    if (n->buf[o] == static_cast<uint8_t>(type) && vlen == length &&
        !memcmp(n->buf + o + kHdr + kl, value, length))
      return kOk;
    erase(*n, o);
  }
  const size_t rec = kHdr + kl + length;
  if (n->len + rec > kMaxFile || !reserve(*n, n->len + rec)) return kNoSpace;
  uint8_t* p = n->buf + n->len;
  p[0] = static_cast<uint8_t>(type);
  p[1] = static_cast<uint8_t>(kl);
  const uint32_t vl = static_cast<uint32_t>(length);
  memcpy(p + 2, &vl, 4);
  memcpy(p + kHdr, key, kl);
  if (length) memcpy(p + kHdr + kl, value, length);
  n->len += rec;
  n->dirty = true;
  return kOk;
}

Err eraseKey(Handle h, const char* key) {
  if (!key) return kFail;
  Lock l;
  Err err;
  Ns* n = nsOf(h, true, err);
  if (!n) return err;
  const long o = find(*n, key);
  if (o < 0) return kNotFound;
  erase(*n, o);
  n->dirty = true;
  return kOk;
}

Err eraseAll(Handle h) {
  Lock l;
  Err err;
  Ns* n = nsOf(h, true, err);
  if (!n) return err;
  if (n->len) n->dirty = true;
  n->len = 0;
  return kOk;
}

bool isKey(Handle h, const char* key) {
  if (!key) return false;
  Lock l;
  Err err;
  Ns* n = nsOf(h, false, err);
  return n && find(*n, key) >= 0;
}

const char* errName(Err e) {
  switch (e) {
    case kOk:
      return "ESP_OK";
    case kNotFound:
      return "ESP_ERR_NVS_NOT_FOUND";
    case kNoSpace:
      return "ESP_ERR_NVS_NOT_ENOUGH_SPACE";
    case kNotInit:
      return "ESP_ERR_NVS_NOT_INITIALIZED";
    case kMismatch:
      return "ESP_ERR_NVS_TYPE_MISMATCH";
    case kReadOnly:
      return "ESP_ERR_NVS_READ_ONLY";
    case kInvalidHandle:
      return "ESP_ERR_NVS_INVALID_HANDLE";
    case kKeyTooLong:
      return "ESP_ERR_NVS_KEY_TOO_LONG";
    case kInvalidLength:
      return "ESP_ERR_NVS_INVALID_LENGTH";
    default:
      return "ESP_FAIL";
  }
}

// Console / self-test helpers (src/kv_cmds.cpp): drop every cached namespace (as after a reboot).
void dropCache() {
  Lock l;
  for (int i = 0; i < kMaxHandles; ++i) g_h[i].used = false;
  for (int i = 0; i < kMaxNs; ++i) {
    bobo::mem::free(g_ns[i].buf);
    memset(&g_ns[i], 0, sizeof(g_ns[i]));
  }
}

// Prints every record of the namespace (type, key, value as number/text/hex), for bobo_kv dump.
void dump(const char* ns, void (*line)(const char*)) {
  Handle h;
  if (sifli::open(ns, ReadOnly, &h) != kOk) {
    line("(no such namespace)");
    return;
  }
  Lock l;
  Err err;
  Ns* n = nsOf(h, false, err);
  size_t o = 0;
  char buf[160];
  while (n && o + kHdr <= n->len) {
    const uint8_t t = n->buf[o], kl = n->buf[o + 1];
    const uint32_t vl = rd32(n->buf + o + 2);
    const uint8_t* v = n->buf + o + kHdr + kl;
    int w = snprintf(buf, sizeof(buf), "  %.*s [%02x %lu B] ", kl, reinterpret_cast<const char*>(n->buf + o + kHdr),
                     t, static_cast<unsigned long>(vl));
    if (t == static_cast<uint8_t>(Type::Str)) {
      snprintf(buf + w, sizeof(buf) - w, "\"%.*s\"", static_cast<int>(vl ? vl - 1 : 0), reinterpret_cast<const char*>(v));
    } else if (vl <= 8 && t != static_cast<uint8_t>(Type::Blob)) {
      uint64_t x = 0;
      memcpy(&x, v, vl);
      if (t & 0x10) {  // signed: sign-extend
        const int sh = 64 - 8 * static_cast<int>(vl);
        snprintf(buf + w, sizeof(buf) - w, "%lld", static_cast<long long>(static_cast<int64_t>(x << sh) >> sh));
      } else {
        snprintf(buf + w, sizeof(buf) - w, "%llu", static_cast<unsigned long long>(x));
      }
    } else {
      for (uint32_t i = 0; i < vl && i < 24 && w < static_cast<int>(sizeof(buf)) - 4; ++i)
        w += snprintf(buf + w, sizeof(buf) - w, "%02x", v[i]);
    }
    line(buf);
    o += kHdr + kl + vl;
  }
  sifli::close(h);
}

}  // namespace bobo::storage::kv::sifli
