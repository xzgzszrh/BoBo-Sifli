// bobo-sifli shim (SF-M4, SF-M5): the freeink::MemoryManager members BoBo's portable code calls on SiFli
// (TtfEpdFont: ensureFree; GfxRenderer: registerSink / freeBytes).
// The real MemoryManager.cpp (freeink-sdk/libs/hardware/MemoryManager) is ESP-only: esp_heap_caps.h,
// esp_system.h, FreeRTOS task stacks, Arduino Serial (a step-2 leftover, a SiFli -> HAL
// request). Here the cache sinks are kept and ensureFree() evicts through them (lowest priority first)
// until the PSRAM heap has the requested block, like the ESP32 version's relief path.
#include <MemoryManager.h>

#include <bobo/mem.h>

#include <cstring>

namespace freeink {
namespace {

constexpr int kSinks = 12;
CacheSink g_sinks[kSinks];
bool g_used[kSinks];

uint32_t capsOf(MemPool pool) { return pool == MemPool::Internal ? bobo::mem::Internal : bobo::mem::Psram; }

}  // namespace

MemoryManager& MemoryManager::instance() {
  static MemoryManager m;
  return m;
}

int MemoryManager::registerSink(const CacheSink& sink) {
  for (int i = 0; i < kSinks; ++i)
    if (g_used[i] && g_sinks[i].name && sink.name && !strcmp(g_sinks[i].name, sink.name)) {
      g_sinks[i] = sink;
      return i;
    }
  for (int i = 0; i < kSinks; ++i)
    if (!g_used[i]) {
      g_sinks[i] = sink;
      g_used[i] = true;
      return i;
    }
  return -1;
}

void MemoryManager::unregisterSink(int id) {
  if (id >= 0 && id < kSinks) {
    g_used[id] = false;
    g_sinks[id] = CacheSink{};
  }
}

void MemoryManager::unregisterSink(const char* name) {
  for (int i = 0; i < kSinks; ++i)
    if (g_used[i] && g_sinks[i].name && name && !strcmp(g_sinks[i].name, name)) unregisterSink(i);
}

size_t MemoryManager::freeBytes(MemPool pool) const { return bobo::mem::stats(capsOf(pool)).free; }

bool MemoryManager::ensureFree(size_t bytes, MemPool pool) {
  const uint32_t caps = capsOf(pool);
  if (bobo::mem::largest_free_block(caps) >= bytes) return true;
  // Evict, lowest priority first, until the block fits.
  for (;;) {
    int best = -1;
    for (int i = 0; i < kSinks; ++i)
      if (g_used[i] && g_sinks[i].evict && (best < 0 || g_sinks[i].priority < g_sinks[best].priority)) best = i;
    if (best < 0) break;
    const CacheSink s = g_sinks[best];
    g_used[best] = false;  // each sink once per call
    s.evict(bytes);
    g_used[best] = true;
    if (bobo::mem::largest_free_block(caps) >= bytes) return true;
    break;
  }
  return bobo::mem::largest_free_block(caps) >= bytes;
}

}  // namespace freeink
