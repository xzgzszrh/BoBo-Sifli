// bobo-sifli M2: bobo-hal on RT-Thread, dirty-rectangle panel updates and the
// BoBo Lua light-app runtime (API 7) on the SiFli SF32LB57 EPD board.
#include <rtthread.h>

#include "bobo/log.h"
#include "bobo/mem.h"
#include "bobo/os.h"
#include "shell.h"
#include "sifli_hal.h"

extern "C" int bobo_tf_detect_level(void);
#ifdef BOBO_AB_LAYOUT
extern "C" void bobo_ab_boot_report(void);  // src/ab_cmds.cpp
#endif

int main() {
  rt_kprintf("\n[bobo] bobo-sifli M2 (%s %s), panel %dx%d GRAY4\n", __DATE__, __TIME__, LCD_HOR_RES_MAX,
             LCD_VER_RES_MAX);
#ifdef BOBO_AB_LAYOUT
  bobo_ab_boot_report();
#endif
  const auto ps = bobo::mem::stats(bobo::mem::Psram);
  const auto sram = bobo::mem::stats(bobo::mem::Internal);
  BOBO_LOGI("boot", "PSRAM heap %u B free of %u, SRAM heap %u B free of %u, TF detect level %d",
            static_cast<unsigned>(ps.free), static_cast<unsigned>(ps.total), static_cast<unsigned>(sram.free),
            static_cast<unsigned>(sram.total), bobo_tf_detect_level());
  // SF-M6: the internal LittleFS (settings partition: KV store, BoBo state) on "/", then the TF card on
  // "/sd" (bobo::storage Card paths stay card-rooted). On the card bobo-sifli's own tests write only inside
  // /bobo-m2-test and /bobo-m3-test; BoBo's code writes where it does on ESP32 (/.bobo, /.crosspoint ...).
  bobo::fs::mountInternal();
  bobo::fs::mountSd("sd1", 3000);
  bobo::fs::startCardWatch();  // SF-USERFIX: TF hot-plug (hal/sifli/sd_mount.cpp)
  bobo::shell::run();
  return 0;
}
