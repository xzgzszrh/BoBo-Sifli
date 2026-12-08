/* Read-only assets linked into the image (.incbin; the assembler finds the
 * files through -Wa,-I paths set in src/SConscript):
 *  - fonts in .font_data, the platform's fixed system-font slot at the start
 *    of main:2 (BUILTIN_RESOURCE, link.lds .rom2):
 *      Montserrat Medium (SIL OFL 1.1, third_party/fonts/Montserrat) - test pattern;
 *      BoBoSerifSC-Base.ttf (frozen console face; resources/demo/font) - the light-app UI face, also
 *        exported as bobo_cjk_font_ttf for the console pages that chain a CJK fallback face
 *        (the reference platform's fallback font is no longer carried);
 *  - lua-2048, ink-lights and ink-dice: main.lua + app.json prepared by tools/demo_assets.py
 *    and checked against v1983 (not packages from a development machine);
 *  - A/B layout only (CONFIG_BOBO_AB_LAYOUT, SF-M3): the panel waveform
 *      (SiFli-EPD-Platform src/boards/epd_e0470a03_57x/waveform/epd_waveform.bin, Apache-2.0),
 *      which lives inside each slot instead of a fixed wave_table partition. */
#include <rtconfig.h>

#define BOBO_BLOB(section, name, file)          \
    "  .section " section ",\"a\",%progbits\n" \
    "  .balign 4\n"                             \
    "  .global " name "\n"                      \
    name ":\n"                                  \
    "  .incbin \"" file "\"\n"                  \
    "  .global " name "_end\n"                  \
    name "_end:\n"                              \
    "  .byte 0\n"                               \
    "  .balign 4\n"                             \
    "  .previous\n"

__asm__(BOBO_BLOB(".font_data", "bobo_font_ttf", "Montserrat-Medium.ttf")
        BOBO_BLOB(".font_data", "bobo_ui_font_ttf", "BoBoSerifSC-Base.ttf")
        "  .global bobo_cjk_font_ttf\n"
        "  .set bobo_cjk_font_ttf, bobo_ui_font_ttf\n"
        "  .global bobo_cjk_font_ttf_end\n"
        "  .set bobo_cjk_font_ttf_end, bobo_ui_font_ttf_end\n"
        BOBO_BLOB(".rodata.bobo_apps", "bobo_app_2048_main", "lua-2048/main.lua")
        BOBO_BLOB(".rodata.bobo_apps", "bobo_app_2048_json", "lua-2048/app.json")
        BOBO_BLOB(".rodata.bobo_apps", "bobo_app_lights_main", "ink-lights/main.lua")
        BOBO_BLOB(".rodata.bobo_apps", "bobo_app_lights_json", "ink-lights/app.json")
        BOBO_BLOB(".rodata.bobo_apps", "bobo_app_dice_main", "ink-dice/main.lua")
        BOBO_BLOB(".rodata.bobo_apps", "bobo_app_dice_json", "ink-dice/app.json"));

#ifdef BOBO_AB_LAYOUT
/* SF-M5: a unique file name (src/SConscript copies the panel BIN to it). With the plain name
 * "epd_waveform.bin" the assembler found the SDK's generic E0470A03 table first (gcc passes the
 * SDK's -I .../epd_e0470a03/waveform to as): M3/M4 images carried a table without GL16_FAST, so
 * every partial update ran GL16 (44 frames, ~730 ms) instead of GL_FAST (29 frames, ~552 ms). */
__asm__(BOBO_BLOB(".font_data", "bobo_waveform_bin", "bobo_e0470a03_57x_panel_waveform.bin"));
#endif
