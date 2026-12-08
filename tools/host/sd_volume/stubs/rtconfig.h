// Host stub (tools/host/sd_volume): the DFS ELM options of the board build
// (project-ab/build_sf32lb57-epd-gyd7n6_hcpu/rtconfig.h, v1214: lines 41-53), except RT_DFS_ELM_REENTRANT
// (no RTOS on the host; it only adds the volume mutex).
#pragma once
#define RT_USING_DFS 1
#define RT_USING_DFS_ELMFAT 1
#define RT_DFS_ELM_CODE_PAGE 437
#define RT_DFS_ELM_WORD_ACCESS 1
#define RT_DFS_ELM_USE_EXFAT 1
#define RT_DFS_ELM_EXFAT_THRESHOLD_GB 10
#define RT_DFS_ELM_USE_LFN_3 1
#define RT_DFS_ELM_USE_LFN 3
#define RT_DFS_ELM_LFN_UNICODE_2 1
#define RT_DFS_ELM_LFN_UNICODE 2
#define RT_DFS_ELM_MAX_LFN 255
#define RT_DFS_ELM_DRIVES 2
#define RT_DFS_ELM_MAX_SECTOR_SIZE 4096
