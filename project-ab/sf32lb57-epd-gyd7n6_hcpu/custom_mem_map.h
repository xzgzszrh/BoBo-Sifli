#ifndef EPD_CUSTOM_MEM_MAP_H
#define EPD_CUSTOM_MEM_MAP_H

#ifdef USING_PARTITION_TABLE
#include "ptab.h"
#endif

/* BoBo A/B layout (SF-M3): no wave_table partition, the waveform is linked into
 * each slot image (src/embedded_assets.c, read through
 * third_party/.../epd_waveform_bin_reader_port.c). The platform reader only
 * needs the size bound it had before (the old 256 KiB partition; bytes past the
 * file read as 0xFF, as the erased tail of that partition did). */
#ifndef CUSTOM_EPD_WAVE_TABLE_SIZE
#define CUSTOM_EPD_WAVE_TABLE_SIZE (0x00040000)
#endif

#define FAL_PART_TABLE \
{ \
    {FAL_PART_MAGIC_WORD, "ble", NOR_FLASH2_DEV_NAME, KVDB_BLE_REGION_OFFSET, KVDB_BLE_REGION_SIZE, 0}, \
}

#endif
