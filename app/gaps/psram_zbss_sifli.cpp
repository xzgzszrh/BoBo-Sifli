// bobo-sifli SF-GAPS: zero the PSRAM range the linker script gives large zero-initialised statics of shared BoBo
// sources (project-ab/.../link.lds, .RW_PSRAM1: __bobo_psram_zbss_start__ .. __bobo_psram_zbss_end__). The startup
// zero table only covers the SRAM .bss, and this PSRAM region is otherwise left as it was (retained data, thread
// stacks); the objects placed here are constant-initialised (= {}), no constructor touches them, and they are used
// only from BoBo's loop and its workers, so clearing them at INIT_PREV (after the board and its PSRAM are up, before
// the components and BoBo start) is soon enough. Console: bobo_gaps net prints the range's size.
#include <rtthread.h>

#include <cstdint>
#include <cstring>

extern "C" char __bobo_psram_zbss_start__[];
extern "C" char __bobo_psram_zbss_end__[];

namespace gaps {
uint32_t psramZbssBytes() {
  return static_cast<uint32_t>(__bobo_psram_zbss_end__ - __bobo_psram_zbss_start__);
}
}  // namespace gaps

static int boboPsramZbssClear() {
  memset(__bobo_psram_zbss_start__, 0, gaps::psramZbssBytes());
  return 0;
}
INIT_PREV_EXPORT(boboPsramZbssClear);
