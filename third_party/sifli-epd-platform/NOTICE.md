# Third-party: SiFli-EPD-Platform panel driver

Source: https://github.com/OpenSiFli/SiFli-EPD-Platform
Commit: 74d2dafe859489de1b9962bb636a4079c42a0b2e (2026-11-18, "feat(platform): support PCB V1.1 and replaceable system fonts")
SDK submodule at that commit: jingxbw-work/SiFli-SDK f0cb4ac0dfaf07a19b1a632717b80b60f4f22885
License: Apache License 2.0 (copy in `LICENSE`). Copyright SiFli Technologies (Nanjing) Co., Ltd.

Copied unmodified:

| Here | Upstream |
|---|---|
| `epd_e0470a03_57x/epd_display_chunks.h` | `src/boards/epd_e0470a03_57x/epd_display_chunks.h` |
| `epd_e0470a03_57x/epd_gray_pixels.h` | `src/boards/epd_e0470a03_57x/epd_gray_pixels.h` |
| `epd_e0470a03_57x/epd_panel_pm.h` | `src/boards/epd_e0470a03_57x/epd_panel_pm.h` |
| `epd_e0470a03_57x/epd_waveform_bin_reader_port.c` | `src/boards/epd_e0470a03_57x/epd_waveform_bin_reader_port.c` |
| `epd_e0470a03_57x/reference57/*` | `src/boards/epd_e0470a03_57x/reference57/*` |
| `../../project/sf32lb57-epd-gyd7n6_hcpu/{ptab.json,link.lds,link.sct,custom_mem_map.h}` | `project/sf32lb57-epd-gyd7n6_hcpu/*` |

Written for BoBo (replacing platform services the driver includes):

| File | Replaces |
|---|---|
| `shim/epd_memory.h`, `shim/epd_memory.c` | `src/platform/epd_memory.{h,c}` (subset; same API, same SDK heap `app_image_psram_memheap`) |
| `shim/platform/epd_render_profile.h` | `src/ui/platform/epd_render_profile.h` (profiling compiled out) |
| `shim/platform/epd_power.h` | `src/platform/epd_power.h` (declaration only) |

The timing (`epd_e0470a03_timing.c`), waveform policy (`gyd7n6/epd_policy.c`, `gyd7n6/reference_waveform.c`)
and the closed waveform BIN reader (`libepd_waveform_bin_reader_gcc.a`) are compiled from the SDK submodule
(`customer/peripherals/display/epd_e0470a03`) and are not copied.

Changed by bobo-sifli (M2, 2026-11-21), marked in the code with "bobo-sifli change":

| File | Change |
|---|---|
| `epd_e0470a03_57x/reference57/epd_e0470a03.c` | A4 (GRAY4) input goes through a tile transpose (`bobo_copy_a4`, 16x32 tiles, 4-byte column stores) instead of the per-pixel row loop that touched one PSRAM cache line per pixel; `bobo_epd_a4_legacy` switches the original loop back on for before/after measurements. New `epd_panel_stats_snapshot()` returns the `epd_stats` counters as an API. |
| `epd_e0470a03_57x/epd_panel_stats.h` | New header for the two additions above. |
| `shim/epd_memory.{h,c}` | The PSRAM heap is bobo-sifli's own (6 MiB, `BOBO_PSRAM_HEAP_SIZE`) and is exposed as `epd_app_psram_heap()` for `bobo::mem`. |

- SF-M3 (2026-11-22): `epd_e0470a03_57x/epd_waveform_bin_reader_port.c` - with `BOBO_AB_LAYOUT` (project-ab only) the waveform is read from the copy linked into the image (`bobo_waveform_bin`, src/embedded_assets.c) instead of the fixed `wave_table` partition; bytes past the file read as 0xFF like the erased tail of that partition.

- SF-NET (2026-11-22, step 8): `wlan/` = upstream `components/wlan/` (the RT-WLAN adapter of the AIC8800D40-N, its radio
  power / fault / shutdown guards, log gate, RX bridge, thread priorities), copied unmodified except, marked
  "bobo-sifli change" / "bobo-sifli addition" in `wlan/SConscript`: the SDK path comes from `SIFLI_SDK` (upstream:
  `../../SiFli-SDK`), and RT-WLAN's `wlan_mgnt.c` is compiled at warning log level (its info line prints the joined
  SSID; BoBo never logs SSIDs). `wlan/epd_wlan_alloc.h` = upstream `src/platform/epd_wlan_alloc.h` (force-included
  into the SDK's D40-N port, as the platform's `project/SConstruct` does), changed: realloc on bobo-sifli's PSRAM
  memheap (the shim has no `epd_app_realloc`). The platform's SConstruct integration steps (lwIP `MEMP_MEM_INIT`,
  `RT_WLAN_SCAN_CACHE_NUM=64`, the D40-N objects built in the build directory) are reproduced in
  `project-ab/SConstruct`; its Kconfig options (driver, lwIP, mbedTLS, `RT_LWIP_ETH_MTU`) in `project-ab/proj.conf`
  and `Kconfig.proj`.