// bobo-sifli shim (SF-M5): lib/hal/HalMemory.h (portable header) implemented on bobo::mem for the SiFli
// build (InflateStream.cpp reports heap state through it). The ESP32 implementation is lib/hal/HalMemory.cpp
// (heap_caps). Request: InflateStream -> bobo::mem::stats (a SiFli -> HAL request).
#include <HalMemory.h>

#include <bobo/mem.h>

namespace {
HalMemory::HeapStats statsOf(uint32_t caps) {
  const auto s = bobo::mem::stats(caps);
  return HalMemory::HeapStats{s.free, s.total, s.minFree, bobo::mem::largest_free_block(caps)};
}
}  // namespace

void HalMemory::PsramDeleter::operator()(uint8_t* buffer) const { bobo::mem::free(buffer); }

HalMemory::PsramBuffer HalMemory::allocatePsram(size_t bytes) {
  return PsramBuffer(static_cast<uint8_t*>(bobo::mem::alloc(bytes, bobo::mem::Psram)));
}

HalMemory::HeapStats HalMemory::getDefaultHeap() { return statsOf(bobo::mem::Internal); }
HalMemory::HeapStats HalMemory::getInternalHeap() { return statsOf(bobo::mem::Internal); }
HalMemory::HeapStats HalMemory::getInternal8BitHeap() { return statsOf(bobo::mem::Internal); }
HalMemory::HeapStats HalMemory::getPsramHeap() { return statsOf(bobo::mem::Psram); }
