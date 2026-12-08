// SF-INPUT: the edge-gesture hint pictures as the firmware draws them (app/edge_nav.h renderHint with BoBo's
// header-back arrow from the snapshot), written as PGM: 4x scale, page grey (0xC0) where the page shows through.
// Built and run by hint_preview.sh (convert the PGM files to PNG to view them).
#include <cstdio>
#include <string>

#include "components/icons/headerIcons.h"
#include "edge_nav.h"

static void write(const std::string& path, const uint8_t* ink, const uint8_t* mask, int n, int scale) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return;
  std::fprintf(f, "P5\n%d %d\n255\n", n * scale, n * scale);
  for (int y = 0; y < n * scale; ++y)
    for (int x = 0; x < n * scale; ++x) {
      const int i = (y / scale) * n + (x / scale);
      std::fputc(!mask[i] ? 0xC0 : ink[i] ? 0x00 : 0xFF, f);
    }
  std::fclose(f);
}

int main(int argc, char** argv) {
  const std::string out = argc > 1 ? argv[1] : ".";
  uint8_t ink[60 * 60], mask[60 * 60];
  bobo::app_sifli::nav::renderHint(60, icon_header_back_40.bits, false, ink, mask);
  write(out + "/hint-back.pgm", ink, mask, 60, 4);
  bobo::app_sifli::nav::renderHint(60, nullptr, true, ink, mask);
  write(out + "/hint-home.pgm", ink, mask, 60, 4);
  std::printf("written %s/hint-back.pgm, hint-home.pgm (240 x 240 = 60 px x4)\n", out.c_str());
  return 0;
}
