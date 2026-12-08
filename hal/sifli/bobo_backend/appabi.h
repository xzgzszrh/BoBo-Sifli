// bobo-hal SiFli backend for <bobo/appabi.h> (STEP9): native apps are ARM Thumb-2 hard-float shared objects
// (app-sdk/build.py --target sf57) loaded by RT-Thread's dlmodule - the loader the SiFli EPD platform uses for its
// own .sap apps (SiFli-SDK rtos/rtthread/components/libc/libdl: PT_LOAD segments copied into PSRAM, R_ARM_*
// relocations, D-cache clean + I-cache invalidate). Included at the end of <bobo/appabi.h>.
//
// What BoBo adds around dlmodule (app/apps/appabi_sifli.cpp):
//   check()     before any byte is trusted: ELF32 LE, EM_ARM, EABI5 + hard-float, ET_DYN; section / program
//               headers, PT_LOAD segments (sorted, filesz <= memsz, inside the file, total <= 1 MiB), every REL
//               section and its .dynsym/.dynstr inside the file; relocation types limited to the data words the
//               platform loader really applies (ABS32 REL32 GLOB_DAT RELATIVE - dlelf ignores the result of
//               dlmodule_relocate(), so a branch it cannot reach would be left unpatched, silently); relocation
//               targets inside the image; every import in BoBo's host API (app-sdk/host_symbols.json = the kSymbols
//               table of src/apps/ElfHostApi.cpp, elf_find_sym_default) and resolving there to the very address the
//               host table gives (RTMSymTab is searched first by dlmodule) - an app cannot reach rt_* or any other
//               firmware function the SDK's RTM_EXPORTs publish. Optional SHA-256 pin: load(path) compares
//               <path>.sha256 (64 hex digits) when that file exists.
//   relocate()  only an image check() accepted (the last one checked, same buffer), then dlmodule_create +
//               dlmodule_load_shared_object(DL_OPEN) from that buffer - no second file read, no dlopen name cache
//               (every app's file is app.elf). Unresolved symbols go to BoBo's resolver (registered once), which
//               answers 0 for anything outside the host API: the load fails cleanly instead of RT_ASSERTing.
//   memory      RT_MODULE_MEM_CUSTOM: dlmodule's dlm_malloc/dlm_free are bobo-sifli's PSRAM heap (shim/apps-sdk/app_mem.h).
#pragma once

#include <cstddef>
#include <cstdint>

struct rt_dlmodule;

namespace bobo::appabi {

struct Module {
  struct rt_dlmodule* dl = nullptr;
  Entry entry = nullptr;
  uint32_t base = 0;    // run address of the first PT_LOAD (dlmodule mem_space)
  uint32_t vstart = 0;  // its address in app.elf
  uint32_t span = 0;    // first PT_LOAD start .. last PT_LOAD end
};

BOBO_INLINE constexpr Arch hostArch() { return Arch::ArmV8mMain; }
BOBO_INLINE constexpr const char* archId() { return "armv8m-sf32lb57"; }
BOBO_INLINE constexpr const char* archDir() { return "sf32lb57"; }
BOBO_INLINE constexpr const char* sdkTarget() { return "sf57"; }

namespace sifli {
Verdict check(const uint8_t* image, size_t size, char* why, size_t whySize);
int relocate(Module* m, const uint8_t* image);
void deinit(Module* m);
Module* load(const char* path, char* err, size_t errLen);
void* symbol(Module* m, const char* name);
void unload(Module* m);
}  // namespace sifli

BOBO_INLINE Verdict check(const uint8_t* image, size_t size, char* why, size_t whySize) {
  return sifli::check(image, size, why, whySize);
}
BOBO_INLINE int init(Module* m) {
  *m = Module{};
  return 0;
}
BOBO_INLINE int relocate(Module* m, const uint8_t* image) { return sifli::relocate(m, image); }
BOBO_INLINE void deinit(Module* m) { sifli::deinit(m); }
BOBO_INLINE Entry entry(const Module& m) { return m.entry; }
// dlmodule loads all PT_LOAD segments into one block: one region.
template <class Add>
BOBO_INLINE void regions(const Module& m, const uint8_t* /*image*/, Add&& add) {
  add(m.vstart, m.base, m.span);
}
BOBO_INLINE Module* load(const char* path, char* err, size_t errLen) { return sifli::load(path, err, errLen); }
BOBO_INLINE void* symbol(Module* m, const char* name) { return sifli::symbol(m, name); }
BOBO_INLINE void unload(Module* m) { sifli::unload(m); }

}  // namespace bobo::appabi
