// bobo-sifli SF-INT: the PSRAM side of lib/opus on SiFli (shim/port/opus/custom_support.h).
#include <bobo/mem.h>

#include <cstddef>

// The pseudo-stack of the non-thread-safe build: one 120,000 B block on first use, kept for the session (libopus
// never frees it). Null if PSRAM is short; libopus then fails its allocation as it would anywhere.
extern "C" void* bobo_sifli_opus_scratch(size_t size) { return bobo::mem::alloc(size, bobo::mem::Psram); }
