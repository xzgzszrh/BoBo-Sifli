// bobo-sifli (SF-PWR, 11-24 missing-glyph hunt): the TTF glyph cache's failure counters (shared code,
// lib/EpdFont/TtfEpdFont.cpp) on the console. Every count but `flushes` / `releases` is a glyph drawn blank or as the
// replacement glyph.
//   bobo_font          counters since boot (or since the last reset) and the heap levels next to them
//   bobo_font reset    zero them (a test starts from here)
#include <bobo/mem.h>
#include <finsh.h>
#include <rtthread.h>

#include <cstdint>
#include <cstring>

extern uint32_t g_ttfRasterCount;
extern uint32_t g_ttfFailResolve;
extern uint32_t g_ttfFailTable;
extern uint32_t g_ttfFailRaster;
extern uint32_t g_ttfFailArena;
extern uint32_t g_ttfFlushes;
extern uint32_t g_ttfReleases;
extern bool g_ttfRecycleOnGrowFail;
extern uint32_t g_ttfRecycles;

static void bobo_font(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "reset")) {
    g_ttfRasterCount = g_ttfFailResolve = g_ttfFailTable = g_ttfFailRaster = g_ttfFailArena = 0;
    g_ttfFlushes = g_ttfReleases = g_ttfRecycles = 0;
  } else if (argc > 2 && !strcmp(argv[1], "recycle")) {
    g_ttfRecycleOnGrowFail = strcmp(argv[2], "off") != 0;
  }
  const auto in = bobo::mem::stats(bobo::mem::Internal), ps = bobo::mem::stats(bobo::mem::Psram);
  rt_kprintf("BOBO_FONT rastered=%lu blank: noface=%lu table=%lu raster=%lu arena=%lu | flushes=%lu releases=%lu "
             "recycles=%lu (recycle %s) | sram free=%u largest=%u | psram free=%u largest=%u\n",
             static_cast<unsigned long>(g_ttfRasterCount), static_cast<unsigned long>(g_ttfFailResolve),
             static_cast<unsigned long>(g_ttfFailTable), static_cast<unsigned long>(g_ttfFailRaster),
             static_cast<unsigned long>(g_ttfFailArena), static_cast<unsigned long>(g_ttfFlushes),
             static_cast<unsigned long>(g_ttfReleases), static_cast<unsigned long>(g_ttfRecycles),
             g_ttfRecycleOnGrowFail ? "on" : "off", static_cast<unsigned>(in.free), static_cast<unsigned>(in.largest),
             static_cast<unsigned>(ps.free), static_cast<unsigned>(ps.largest));
}
MSH_CMD_EXPORT(bobo_font, TTF glyph cache failure counters: bobo_font [reset | recycle on|off]);
