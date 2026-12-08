// bobo-sifli STEP9: the SiFli backend of <bobo/appabi.h> (hal/sifli/bobo_backend/appabi.h explains the design):
// BoBo's own verification of an app.elf, then RT-Thread dlmodule loads it into PSRAM.
//
// Console (measurements / the clean-failure proof, not product paths):
//   bobo_apps elfload <path>   one-call bobo::appabi::load(path) + symbol("app_main") + unload, with timings
//   bobo_apps elfraw <path>    the SDK's own dlmodule_load(path) without BoBo's check (shows what the resolver
//                              does with a symbol outside the host API: the load fails, no assert)
#include <CryptoPsa.h>
#include <bobo/appabi.h>
#include <bobo/mem.h>
#include <bobo/storage.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>
#include <new>
#include <string>

namespace bobo::appabi::sifli {
void registerResolver();
}

extern "C" {
#include "dlmodule.h"
rt_err_t dlmodule_load_shared_object(struct rt_dlmodule* module, void* module_ptr, uint8_t module_mode);
int dlclose(void* handle);
void* dlsym(void* handle, const char* symbol);
// BoBo's host API table (src/apps/ElfHostApi.cpp kSymbols): the ESP32 loader's resolver, here dlmodule's.
uintptr_t elf_find_sym_default(const char* name);
}

// dlmodule's memory (RT_MODULE_MEM_CUSTOM, shim/apps-sdk/app_mem.h): bobo-sifli's PSRAM heap, 16-byte aligned
// (rt_memheap gives 4; a module's segments may ask for 8).
extern "C" void* app_cache_alloc(size_t size, int /*type*/) {
  return bobo::mem::alloc_aligned(16, size, bobo::mem::Psram);
}
extern "C" void app_cache_free(void* p) { bobo::mem::free(p); }

namespace bobo::appabi::sifli {
namespace {

constexpr uint16_t kEmArm = 40;
constexpr uint32_t kMaxSpan = 1024 * 1024;  // code + data of one app in PSRAM
constexpr size_t kMaxElfBytes = 512 * 1024;  // ElfAppActivity kMaxElfBytes

struct Ehdr {
  uint8_t ident[16];
  uint16_t type, machine;
  uint32_t version, entry, phoff, shoff, flags;
  uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct Phdr {
  uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};
struct Shdr {
  uint32_t name, type, flags, addr, offset, size, link, info, addralign, entsize;
};
struct Sym {
  uint32_t name, value, size;
  uint8_t info, other;
  uint16_t shndx;
};
struct Rel {
  uint32_t offset, info;
};
static_assert(sizeof(Ehdr) == 52 && sizeof(Phdr) == 32 && sizeof(Shdr) == 40 && sizeof(Sym) == 16 && sizeof(Rel) == 8);

enum : uint32_t { kPtLoad = 1, kShtSymtab = 2, kShtStrtab = 3, kShtRela = 4, kShtNobits = 8, kShtRel = 9, kShtDynsym = 11 };
enum : uint32_t { kRNone = 0, kRAbs32 = 2, kRRel32 = 3, kRGlobDat = 21, kRJumpSlot = 22, kRRelative = 23 };

// The image check() accepted last: relocate() takes exactly that buffer (BoBo's check before dlmodule).
struct Checked {
  const uint8_t* image = nullptr;
  uint32_t vstart = 0, vend = 0;
} g_checked;
bool g_resolver = false;

const char* machineName(uint16_t m) {
  switch (m) {
    case 94:
      return "Xtensa, an ESP32-S3 (--target s3) build";
    case 243:
      return "RISC-V, an ESP32-S31 (--target s31) build";
    case kEmArm:
      return "ARM";
    default:
      return "not a BoBo app CPU";
  }
}

const char* relocName(uint32_t t) {
  switch (t) {
    case 10:
      return "R_ARM_THM_CALL";
    case 30:
      return "R_ARM_THM_JUMP24";
    case 28:
      return "R_ARM_CALL";
    case 29:
      return "R_ARM_JUMP24";
    case kRJumpSlot:
      return "R_ARM_JUMP_SLOT";
    default:
      return "";
  }
}

// A NUL-terminated name inside the string table, or nullptr.
const char* strAt(const uint8_t* image, const Shdr& str, uint32_t off) {
  if (off >= str.size) return nullptr;
  const char* s = reinterpret_cast<const char*>(image + str.offset + off);
  return memchr(s, 0, str.size - off) ? s : nullptr;
}

rt_uint32_t resolveHost(const char* name) {
  // Exactly BoBo's host API; 0 (and a log line from ElfHostApi.cpp) for anything else -> the load fails.
  return static_cast<rt_uint32_t>(elf_find_sym_default(name));
}

void ensureResolver() {
  if (g_resolver) return;
  dlmodule_register_ex_symbol_resolver(&resolveHost);
  g_resolver = true;
}

// An imported symbol: in BoBo's host API, and resolving there in dlmodule too (RTMSymTab is searched first).
bool importOk(const char* name, char* why, size_t whySize) {
  const uintptr_t host = elf_find_sym_default(name);
  if (!host) {
    snprintf(why, whySize, "imports %s, which is not in BoBo's host API (app-sdk/host_symbols.json)", name);
    return false;
  }
  ensureResolver();
  const uintptr_t dl = dlmodule_symbol_find(name);
  if (dl != host) {
    snprintf(why, whySize, "import %s: RTMSymTab gives 0x%08lx, the host API 0x%08lx", name,
             static_cast<unsigned long>(dl), static_cast<unsigned long>(host));
    return false;
  }
  return true;
}

}  // namespace

void registerResolver() { ensureResolver(); }

Verdict check(const uint8_t* image, const size_t size, char* why, const size_t whySize) {
  g_checked = Checked{};
  if (!image || size < sizeof(Ehdr) || memcmp(image, "\x7f" "ELF", 4) != 0) {
    snprintf(why, whySize, "not an ELF file");
    return Verdict::Damaged;
  }
  Ehdr h;
  memcpy(&h, image, sizeof(h));
  if (h.ident[4] != 1 || h.ident[5] != 1) {
    snprintf(why, whySize, "ELF class %u data %u, need 32-bit little-endian", h.ident[4], h.ident[5]);
    return Verdict::OtherDevice;
  }
  if (h.machine != kEmArm) {
    snprintf(why, whySize, "e_machine %u (%s); this device runs --target sf57 apps", h.machine, machineName(h.machine));
    return Verdict::OtherDevice;
  }
  if ((h.flags >> 24) != 5 || (h.flags & 0x400) == 0) {
    snprintf(why, whySize, "ARM e_flags 0x%lx, need EABI5 hard-float (app-sdk/build.py --target sf57)",
             static_cast<unsigned long>(h.flags));
    return Verdict::OtherDevice;
  }
  if (h.type != 3) {
    snprintf(why, whySize, "e_type %u, need a shared object", h.type);
    return Verdict::Damaged;
  }
  if (h.shentsize != sizeof(Shdr) || h.shnum == 0 || h.shstrndx >= h.shnum || (h.shoff & 3) || h.shoff > size ||
      static_cast<size_t>(h.shnum) * sizeof(Shdr) > size - h.shoff) {
    snprintf(why, whySize, "section headers outside the file");
    return Verdict::Damaged;
  }
  if (h.phnum == 0 || h.phentsize != sizeof(Phdr) || (h.phoff & 3) || h.phoff > size ||
      static_cast<size_t>(h.phnum) * sizeof(Phdr) > size - h.phoff) {
    snprintf(why, whySize, "program headers outside the file");
    return Verdict::Damaged;
  }
  const auto* sh = reinterpret_cast<const Shdr*>(image + h.shoff);
  const auto* ph = reinterpret_cast<const Phdr*>(image + h.phoff);
  for (unsigned i = 0; i < h.shnum; ++i) {
    if (sh[i].type != kShtNobits && (sh[i].offset > size || sh[i].size > size - sh[i].offset)) {
      snprintf(why, whySize, "section %u outside the file", i);
      return Verdict::Damaged;
    }
  }
  // PT_LOAD segments as dlelf lays them out: one block from the first segment's start to the last one's end.
  uint32_t vstart = 0, vend = 0;
  bool any = false;
  for (unsigned i = 0; i < h.phnum; ++i) {
    const Phdr& p = ph[i];
    if (p.type != kPtLoad) continue;
    if (p.memsz < p.filesz || p.offset > size || p.filesz > size - p.offset || p.vaddr + p.memsz < p.vaddr ||
        (any && p.vaddr < vend) || p.align > 16) {
      snprintf(why, whySize, "PT_LOAD %u: bad size, offset, order or alignment", i);
      return Verdict::Damaged;
    }
    if (!any) vstart = p.vaddr;
    any = true;
    vend = p.vaddr + p.memsz;
  }
  if (!any || vend - vstart > kMaxSpan || vend == vstart) {
    snprintf(why, whySize, "loadable span %lu bytes (1..%lu)", static_cast<unsigned long>(vend - vstart),
             static_cast<unsigned long>(kMaxSpan));
    return Verdict::Damaged;
  }
  if (h.entry < vstart || h.entry >= vend || !(h.entry & 1)) {
    snprintf(why, whySize, "entry 0x%lx is not Thumb code inside the image", static_cast<unsigned long>(h.entry));
    return Verdict::Damaged;
  }
  // .dynsym: every undefined global must be BoBo host API.
  int dynsym = -1;
  for (unsigned i = 0; i < h.shnum; ++i) {
    if (sh[i].type == kShtRela) {
      snprintf(why, whySize, "RELA section %u: the SiFli loader applies REL only", i);
      return Verdict::Damaged;
    }
    if (sh[i].type == kShtDynsym) dynsym = static_cast<int>(i);
  }
  if (dynsym < 0 || sh[dynsym].entsize != sizeof(Sym) || (sh[dynsym].offset & 3) || sh[dynsym].size % sizeof(Sym) ||
      sh[dynsym].link >= h.shnum || sh[sh[dynsym].link].type != kShtStrtab) {
    snprintf(why, whySize, "no usable .dynsym/.dynstr");
    return Verdict::Damaged;
  }
  const Shdr& dstr = sh[sh[dynsym].link];
  const auto* syms = reinterpret_cast<const Sym*>(image + sh[dynsym].offset);
  const uint32_t nsyms = sh[dynsym].size / sizeof(Sym);
  for (uint32_t i = 1; i < nsyms; ++i) {
    const uint8_t bind = syms[i].info >> 4;
    if (syms[i].shndx != 0 || bind == 0 /* LOCAL */) continue;
    const char* name = strAt(image, dstr, syms[i].name);
    if (!name) {
      snprintf(why, whySize, "symbol %lu: name outside .dynstr", static_cast<unsigned long>(i));
      return Verdict::Damaged;
    }
    if (*name && !importOk(name, why, whySize)) return Verdict::Damaged;
  }
  // Relocations: data words only, inside the image, against .dynsym.
  for (unsigned i = 0; i < h.shnum; ++i) {
    if (sh[i].type != kShtRel) continue;
    if (sh[i].entsize != sizeof(Rel) || (sh[i].offset & 3) || sh[i].size % sizeof(Rel) ||
        sh[i].link != static_cast<uint32_t>(dynsym)) {
      snprintf(why, whySize, "REL section %u malformed or not against .dynsym", i);
      return Verdict::Damaged;
    }
    const auto* rel = reinterpret_cast<const Rel*>(image + sh[i].offset);
    for (uint32_t k = 0; k < sh[i].size / sizeof(Rel); ++k) {
      const uint32_t type = rel[k].info & 0xFF, sym = rel[k].info >> 8;
      if (type != kRNone && type != kRAbs32 && type != kRRel32 && type != kRGlobDat && type != kRRelative) {
        snprintf(why, whySize, "relocation type %lu %s: the SiFli loader cannot apply it (build with -mlong-calls: "
                 "app-sdk/build.py --target sf57)", static_cast<unsigned long>(type), relocName(type));
        return Verdict::Damaged;
      }
      if (type == kRNone) continue;
      if (rel[k].offset < vstart || rel[k].offset + 4 > vend || (rel[k].offset & 3) || sym >= nsyms) {
        snprintf(why, whySize, "relocation at 0x%lx outside the image", static_cast<unsigned long>(rel[k].offset));
        return Verdict::Damaged;
      }
    }
  }
  g_checked = Checked{image, vstart, vend};
  return Verdict::Ok;
}

int relocate(Module* m, const uint8_t* image) {
  if (!m || !image || image != g_checked.image) {
    rt_kprintf("APPABI: relocate refused: the image was not accepted by check() first\n");
    return -2;
  }
  const Checked c = g_checked;
  g_checked = Checked{};
  ensureResolver();
  struct rt_dlmodule* mod = dlmodule_create();
  if (!mod) return -3;
  rt_strncpy(mod->parent.name, "boboapp", RT_NAME_MAX);
  const rt_err_t r = dlmodule_load_shared_object(mod, const_cast<uint8_t*>(image), DL_OPEN);
  if (r != RT_EOK) {
    rt_kprintf("APPABI: dlmodule_load_shared_object failed (%ld)\n", static_cast<long>(r));
    dlmodule_destroy(mod);
    return -4;
  }
  mod->nref++;  // as dlmodule_load(): dlclose() destroys it
  mod->stat = RT_DLMODULE_STAT_INIT;
  m->dl = mod;
  m->entry = reinterpret_cast<Entry>(mod->entry_addr);
  m->base = reinterpret_cast<uintptr_t>(mod->mem_space);
  m->vstart = c.vstart;
  m->span = c.vend - c.vstart;
  return 0;
}

void deinit(Module* m) {
  if (!m) return;
  if (m->dl) dlclose(m->dl);
  *m = Module{};
}

void* symbol(Module* m, const char* name) {
  if (!m || !m->dl || !name) return nullptr;
  // build.py links with -fvisibility=hidden: app_main is the ELF entry, not a .dynsym export.
  if (!strcmp(name, "app_main")) return reinterpret_cast<void*>(m->entry);
  return dlsym(m->dl, name);
}

void unload(Module* m) {
  if (!m) return;
  sifli::deinit(m);
  delete m;
}

Module* load(const char* path, char* err, size_t errLen) {
  if (err && errLen) err[0] = '\0';
  bobo::storage::File file;
  if (!path || !bobo::storage::openFileForRead("APPS", path, file)) {
    if (err) snprintf(err, errLen, "cannot open %s", path ? path : "(null)");
    return nullptr;
  }
  const size_t size = file.fileSize();
  uint8_t* image = size >= sizeof(Ehdr) && size <= kMaxElfBytes
                       ? static_cast<uint8_t*>(bobo::mem::alloc(size, bobo::mem::Psram | bobo::mem::Byte))
                       : nullptr;
  size_t got = 0;
  while (image && got < size) {
    const int n = file.read(image + got, size - got);
    if (n <= 0) break;
    got += static_cast<size_t>(n);
  }
  file.close();
  char why[160] = "size, memory or short read";
  Module* m = nullptr;
  bool ok = image && got == size;
  // Optional pin: <path>.sha256 = 64 hex digits of the image (the hook a store signature check would use).
  if (ok) {
    std::string pin;
    const std::string pinPath = std::string(path) + ".sha256";
    if (bobo::storage::exists(pinPath.c_str()) && bobo::storage::readFileToString("APPS", pinPath, 128, pin)) {
      uint8_t d[32];
      char hex[65];
      ok = crypto::sha256(image, size, d);
      for (int i = 0; i < 32; ++i) snprintf(hex + 2 * i, 3, "%02x", d[i]);
      if (!ok || pin.size() < 64 || strncmp(pin.c_str(), hex, 64) != 0) {
        snprintf(why, sizeof(why), "sha256 %.16s... does not match %s", hex, pinPath.c_str());
        ok = false;
      }
    }
  }
  if (ok && sifli::check(image, size, why, sizeof(why)) == Verdict::Ok) {
    m = new (std::nothrow) Module{};
    if (m && sifli::relocate(m, image) != 0) {
      delete m;
      m = nullptr;
      snprintf(why, sizeof(why), "dlmodule could not load it (see the log)");
    }
  }
  if (image) bobo::mem::free(image);
  if (!m && err) snprintf(err, errLen, "%s", why);
  return m;
}

}  // namespace bobo::appabi::sifli

// ---- console --------------------------------------------------------------------------------------------------
namespace {
void elfload(const char* path) {
  const auto ps0 = bobo::mem::stats(bobo::mem::Psram);
  const uint32_t t0 = rt_tick_get();
  char err[160];
  bobo::appabi::Module* m = bobo::appabi::load(path, err, sizeof(err));
  const uint32_t t1 = rt_tick_get();
  if (!m) {
    rt_kprintf("BOBO_APPABI load %s FAILED in %lu ms: %s\n", path, static_cast<unsigned long>(t1 - t0), err);
    return;
  }
  const auto ps1 = bobo::mem::stats(bobo::mem::Psram);
  void* entry = bobo::appabi::symbol(m, "app_main");
  rt_kprintf("BOBO_APPABI load %s ok in %lu ms: arch=%s base=0x%08lx span=%lu entry=%p psram used=%ld\n", path,
             static_cast<unsigned long>(t1 - t0), bobo::appabi::archId(), static_cast<unsigned long>(m->base),
             static_cast<unsigned long>(m->span), entry, static_cast<long>(ps0.free) - static_cast<long>(ps1.free));
  bobo::appabi::unload(m);
  const auto ps2 = bobo::mem::stats(bobo::mem::Psram);
  rt_kprintf("BOBO_APPABI unload: psram back to %lu (before load %lu)\n", static_cast<unsigned long>(ps2.free),
             static_cast<unsigned long>(ps0.free));
}

// The SDK's own path, no BoBo check: what dlmodule does with an import outside the host API.
void elfraw(const char* path) {
  bobo::appabi::sifli::registerResolver();
  const uint32_t t0 = rt_tick_get();
  struct rt_dlmodule* mod = dlmodule_load(path);
  rt_kprintf("BOBO_APPABI raw dlmodule_load %s -> %s (%lu ms)\n", path, mod ? "LOADED" : "failed cleanly (NULL)",
             static_cast<unsigned long>(rt_tick_get() - t0));
  if (mod) dlclose(mod);
}

void bobo_appabi(int argc, char** argv) {
  if (argc == 3 && !strcmp(argv[1], "load")) {
    elfload(argv[2]);
  } else if (argc == 3 && !strcmp(argv[1], "raw")) {
    elfraw(argv[2]);
  } else {
    rt_kprintf("usage: bobo_appabi load <app.elf> | raw <app.elf>   (arch %s, sdk target %s)\n",
               bobo::appabi::archId(), bobo::appabi::sdkTarget());
  }
}
MSH_CMD_EXPORT(bobo_appabi, STEP9 native apps: load <elf> (BoBo check + dlmodule) | raw <elf> (SDK dlmodule_load));
}  // namespace
