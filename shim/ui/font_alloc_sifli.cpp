// bobo-sifli shim (SF-M4): the SiFli backend of FreeInkFont's FontAlloc.h.
// FreeInkFont/src/FontAlloc.c has exactly two backends: ESP-IDF heap_caps (PSRAM first) and plain
// malloc for host builds. On SiFli plain malloc is the 256 KiB SRAM heap, far too small for
// FreeType faces and glyph arenas, so font memory goes to the PSRAM heap through bobo-hal -
// the same policy as the ESP32 backend (PSRAM first, internal RAM as fallback).
#include <FontAlloc.h>

#include <bobo/mem.h>

extern "C" {

void* fiFontMalloc(size_t size) {
  void* p = bobo::mem::alloc(size, bobo::mem::Psram);
  if (!p) p = bobo::mem::alloc(size, bobo::mem::Internal);
  return p;
}

// PSRAM only: the SiFli backend's realloc keeps a block in the heap it came from.
void* fiFontRealloc(void* ptr, size_t size) { return bobo::mem::realloc(ptr, size, bobo::mem::Psram); }

void fiFontFree(void* ptr) { bobo::mem::free(ptr); }

}  // extern "C"
