// USERFIX2 system-wide text anti-aliasing (设置 › 显示 › 系统界面抗锯齿): the shared-code snapshot's
// src/components/SystemTextAa.cpp is compiled here, not listed in
// app/sources.txt, so a snapshot without that file still builds (this file is then empty). SiFli side of the feature:
// hal_display_sifli.cpp (HalDisplay::INK4_WAVE_UI: one ordinary screen's grey page over another's is a page turn) and
// disp_sifli.cpp (bobo_disp sysaa).
#if __has_include("components/SystemTextAa.cpp")
#include "components/SystemTextAa.cpp"
#endif
