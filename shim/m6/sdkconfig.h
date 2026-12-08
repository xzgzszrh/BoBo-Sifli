// bobo-sifli shim (SF-M6): the sdkconfig.h names BoBo sources test, with this board's values.
#pragma once
#define CONFIG_SPIRAM 1
#define CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL 4096
// SF-NET: large malloc blocks do go to PSRAM on SiFli (app/heap_sifli.cpp). NetworkStartup::prepare() reads real
// heap numbers under this name; without it the snapshot is all zeros and every picker open dropped the font cache.
#define CONFIG_SPIRAM_USE_MALLOC 1
#define CONFIG_FREERTOS_HZ 1000
#define CONFIG_IDF_TARGET "sf32lb57"
