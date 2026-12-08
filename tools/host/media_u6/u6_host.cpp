// SF-MEDIA host test: the U6 patch's paintPreviewInk()/clearInkHoles() (extracted unchanged from the patched
// HuabaoActivity.cpp into u6_block.inc by extract.py) on host stubs; writes the portrait screen the board's bobo_fb
// would show (grey = 15 - ink: the linear ink->grey curve) as PGM, to compare with sim_preview.py's model.
//   u6_host <bmp> <out.pgm> [flip] [hole x y w h]
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>

#define LOG_INF(tag, ...) (std::printf("[INF] [%s] ", tag), std::printf(__VA_ARGS__), std::printf("\n"))
#define LOG_ERR(tag, ...) (std::printf("[ERR] [%s] ", tag), std::printf(__VA_ARGS__), std::printf("\n"))
struct Rect {
  int x = 0, y = 0, width = 0, height = 0;
};
namespace HalMemory {
using PsramBuffer = std::unique_ptr<uint8_t[]>;
inline PsramBuffer allocatePsram(size_t n) { return PsramBuffer(new (std::nothrow) uint8_t[n]); }
}  // namespace HalMemory
namespace bobo::time {
inline unsigned long millis() { return 0; }
}  // namespace bobo::time
namespace bobo::storage {
struct File {
  FILE* f = nullptr;
  ~File() {
    if (f) fclose(f);
  }
  int read(void* p, size_t n) { return static_cast<int>(fread(p, 1, n, f)); }
  bool seek(size_t pos) { return fseek(f, static_cast<long>(pos), SEEK_SET) == 0; }
};
inline bool openFileForRead(const char*, const char* path, File& out) {
  out.f = fopen(path, "rb");
  return out.f != nullptr;
}
}  // namespace bobo::storage
enum class BmpReaderError { Ok, Bad };
class Bitmap {  // the header fields the block reads, parsed the way lib/GfxRenderer/Bitmap.cpp does
 public:
  explicit Bitmap(bobo::storage::File& f) : f_(f) {}
  BmpReaderError parseHeaders() {
    uint8_t h[54];
    if (!f_.seek(0) || f_.read(h, 54) != 54) return BmpReaderError::Bad;
    auto le32 = [&](int o) { return int32_t(h[o] | (h[o + 1] << 8) | (h[o + 2] << 16) | (uint32_t(h[o + 3]) << 24)); };
    w_ = le32(18);
    int32_t hh = le32(22);
    topDown_ = hh < 0;
    h_ = hh < 0 ? -hh : hh;
    bpp_ = uint16_t(h[28] | (h[29] << 8));
    rowBytes_ = (w_ * bpp_ + 31) / 32 * 4;
    return f_.seek(uint32_t(le32(10))) ? BmpReaderError::Ok : BmpReaderError::Bad;
  }
  int getWidth() const { return w_; }
  int getHeight() const { return h_; }
  bool isTopDown() const { return topDown_; }
  int getRowBytes() const { return rowBytes_; }
  uint16_t getBpp() const { return bpp_; }

 private:
  bobo::storage::File& f_;
  int w_ = 0, h_ = 0, rowBytes_ = 0;
  bool topDown_ = false;
  uint16_t bpp_ = 0;
};
class GfxRenderer {  // the SiFli panel: native 1216 x 684, UI portrait 684 x 1216
 public:
  uint16_t getDisplayWidth() const { return 1216; }
  uint16_t getDisplayHeight() const { return 684; }
  int getScreenWidth() const { return 684; }
  int getScreenHeight() const { return 1216; }
};

namespace {
#include "u6_block.inc"
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  GfxRenderer r;
  const bool flip = argc > 3 && !strcmp(argv[3], "flip");
  if (!paintPreviewInk(r, argv[1], flip)) {
    std::printf("paintPreviewInk failed\n");
    return 1;
  }
  if (argc > 8 && !strcmp(argv[4], "hole")) {
    addInkHole(Rect{atoi(argv[5]), atoi(argv[6]), atoi(argv[7]), atoi(argv[8])});
    clearInkHoles(r);
  }
  const uint8_t* ink = g_previewInk->canvas.get();
  const int W = 684, H = 1216, stride = 1216 / 2;
  std::string px(size_t(W) * H, '\0');
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {  // bobo_fb: portrait (x, y) = native row 683 - x, column y
      const uint8_t b = ink[size_t(683 - x) * stride + y / 2];
      const int v = (y & 1) ? b >> 4 : b & 15;
      px[size_t(y) * W + x] = char((15 - v) * 17);
    }
  FILE* o = fopen(argv[2], "wb");
  std::fprintf(o, "P5\n%d %d\n255\n", W, H);
  fwrite(px.data(), 1, px.size(), o);
  fclose(o);
  releasePreviewInk();
  return 0;
}
