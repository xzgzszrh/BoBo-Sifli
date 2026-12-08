// bobo-sifli U-09: what a screen draws over its own grey page (the reader's toolbar, panels, menus, dialogs, the
// arc menu) as a layer ON TOP of that page. Pure functions on plain buffers - no RT-Thread, no backend - used by the
// SiFli HalDisplay (app/hal_display_sifli.cpp, showOverGrey) and run on the host by tests/ghost_layers_test.cpp.
//
// The problem they solve (the U-08 merge): the reader's page goes out as one 16-level Gray4 refresh; its 1-bit
// framebuffer keeps a black/white copy (`base1`: black where the glyph ink is >= 5 of 15). The toolbar etc. are then
// drawn into that 1-bit frame and merged over the grey page pixel by pixel: where the new 1-bit value equalled base1
// the page's grey was kept. Under an overlay's white, every light anti-aliased edge (white in base1) stayed grey; under
// a black band (the R2 toolbar), every glyph core (black in base1) stayed dark grey: the page showed through the
// chrome, and the glass ended up as a mix of two layers.
//
// Now: the pixels where the 1-bit frame differs from base1 locate the overlay; their 8-connected groups (32 x 32
// tiles) give rectangles (each group's exact bounding box, grown by a few pixels for the anti-aliased edges next to
// the covered glyph cores). Inside the rectangles the glass gets the 1-bit frame (black/white, nothing of the page);
// outside, the grey page. The result is compared with the Gray4 frame on the glass (not with the 1-bit page), so the
// pixels an overlay covered come back from the grey page when it goes, and the caller learns whether any changed pixel
// was or becomes grey (DU only quantizes: such a refresh needs GL16).
//
// Frames are in the panel's native layout: `rows` rows of `rowBytes` bytes. 1-bit: MSB = leftmost pixel, 1 = white.
// Gray4: one 32-bit word per 1-bit byte (its 8 pixels, the leftmost in the low nibble; 0 = black, 15 = white).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "ghost_layers.h reads 1-bit rows as little-endian words"
#endif

namespace bobo::ghost {

struct Rect {
  int16_t x0, y0, x1, y1;  // inclusive; x = pixel along a native row, y = native row
  int width() const { return x1 - x0 + 1; }
  int height() const { return y1 - y0 + 1; }
  bool coversRow(int y) const { return y >= y0 && y <= y1; }
};

constexpr int kTileW = 32;      // one 32-bit word of a 1-bit row
constexpr int kTileH = 32;      // rows
constexpr int kMaxRects = 16;   // overlay rectangles kept (more: the closest are merged)
constexpr int kMaxGroups = 64;  // tile groups collected before that
constexpr int kMaxRowBytes = 256;

struct Tile {
  uint8_t x0, x1, y0, y1;  // the changed pixels' bounds inside the tile; x0 > x1: no change in it
};

inline int tileCols(int rowBytes) { return rowBytes / 4; }
inline int tileRowsOf(int rows) { return (rows + kTileH - 1) / kTileH; }
// Scratch for scanChanges / overlayRects, owned by the caller (PSRAM on the board: 836 tiles, 6.7 KB).
inline size_t workBytes(int rows, int rowBytes) {
  return static_cast<size_t>(tileCols(rowBytes)) * static_cast<size_t>(tileRowsOf(rows)) *
         (sizeof(Tile) + 2 * sizeof(int16_t));
}

struct Scan {
  uint32_t changedBytes = 0;  // 1-bit bytes of the frame that differ from the page's (the U-08 page-change test)
  uint32_t tiles = 0;         // 32 x 32 tiles holding such a difference
};

// Pass 1 (a full read of both 1-bit frames, word by word): where the frame differs from the 1-bit page. Records the
// changed pixels' bounds per tile in `work`.
inline Scan scanChanges(const uint8_t* m1, const uint8_t* base1, int rows, int rowBytes, void* work) {
  Scan s;
  const int tc = tileCols(rowBytes), tr = tileRowsOf(rows);
  Tile* t = static_cast<Tile*>(work);
  for (int i = 0; i < tc * tr; ++i) t[i] = Tile{0xFF, 0, 0xFF, 0};
  for (int r = 0; r < rows; ++r) {
    const uint8_t* a = m1 + static_cast<size_t>(r) * rowBytes;
    const uint8_t* b = base1 + static_cast<size_t>(r) * rowBytes;
    Tile* trow = t + (r / kTileH) * tc;
    const uint8_t ry = static_cast<uint8_t>(r % kTileH);
    for (int w = 0; w < tc; ++w) {
      uint32_t x, y;
      memcpy(&x, a + 4 * w, 4);
      memcpy(&y, b + 4 * w, 4);
      uint32_t d = x ^ y;
      if (!d) continue;
      s.changedBytes += ((d & 0xFFu) != 0) + ((d & 0xFF00u) != 0) + ((d & 0xFF0000u) != 0) + ((d >> 24) != 0);
      d = __builtin_bswap32(d);  // first byte (leftmost 8 pixels) in the top bits: bit 31 = leftmost pixel
      const uint8_t fx = static_cast<uint8_t>(__builtin_clz(d));
      const uint8_t lx = static_cast<uint8_t>(31 - __builtin_ctz(d));
      Tile& tl = trow[w];
      if (tl.x0 > tl.x1) {
        tl = Tile{fx, lx, ry, ry};
        ++s.tiles;
      } else {
        if (fx < tl.x0) tl.x0 = fx;
        if (lx > tl.x1) tl.x1 = lx;
        tl.y1 = ry;
      }
    }
  }
  return s;
}

inline Rect unite(const Rect& a, const Rect& b) {
  return Rect{a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1,
              a.y1 > b.y1 ? a.y1 : b.y1};
}
inline bool touches(const Rect& a, const Rect& b) {
  return a.x0 <= b.x1 + 1 && b.x0 <= a.x1 + 1 && a.y0 <= b.y1 + 1 && b.y0 <= a.y1 + 1;
}
inline int32_t area(const Rect& r) { return static_cast<int32_t>(r.width()) * r.height(); }

// Merges rectangles that overlap or touch until none do; then, while more than maxOut remain, the pair whose union
// adds the least area. Returns the count.
inline int mergeRects(Rect* g, int n, int maxOut) {
  for (;;) {
    bool merged = false;
    for (int i = 0; i < n && !merged; ++i)
      for (int j = i + 1; j < n; ++j)
        if (touches(g[i], g[j])) {
          g[i] = unite(g[i], g[j]);
          g[j] = g[--n];
          merged = true;
          break;
        }
    if (merged) continue;
    if (n <= maxOut) return n;
    int bi = 0, bj = 1;
    int32_t best = INT32_MAX;
    for (int i = 0; i < n; ++i)
      for (int j = i + 1; j < n; ++j) {
        const int32_t extra = area(unite(g[i], g[j])) - area(g[i]) - area(g[j]);
        if (extra < best) {
          best = extra;
          bi = i;
          bj = j;
        }
      }
    g[bi] = unite(g[bi], g[bj]);
    g[bj] = g[--n];
  }
}

// Pass 2 (tiles only): the overlay rectangles. 8-connected groups of changed tiles (changes up to 32-63 px apart
// join), each group's exact pixel bounding box grown by `pad` and clamped to the frame, then mergeRects. Returns the
// count written to `out` (<= maxOut <= kMaxRects).
inline int overlayRects(int rows, int rowBytes, int pad, void* work, Rect* out, int maxOut) {
  const int tc = tileCols(rowBytes), tr = tileRowsOf(rows), n = tc * tr;
  const Tile* t = static_cast<const Tile*>(work);
  int16_t* seen = reinterpret_cast<int16_t*>(static_cast<Tile*>(work) + n);
  int16_t* stack = seen + n;
  for (int i = 0; i < n; ++i) seen[i] = 0;
  Rect groups[kMaxGroups];
  int ng = 0;
  for (int i = 0; i < n; ++i) {
    if (t[i].x0 > t[i].x1 || seen[i]) continue;
    Rect g{INT16_MAX, INT16_MAX, INT16_MIN, INT16_MIN};
    int sp = 0;
    stack[sp++] = static_cast<int16_t>(i);
    seen[i] = 1;
    while (sp) {
      const int k = stack[--sp];
      const int ky = k / tc, kx = k % tc;
      const Tile& tk = t[k];
      const Rect b{static_cast<int16_t>(kx * kTileW + tk.x0), static_cast<int16_t>(ky * kTileH + tk.y0),
                   static_cast<int16_t>(kx * kTileW + tk.x1), static_cast<int16_t>(ky * kTileH + tk.y1)};
      g = unite(g, b);
      for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
          const int ny = ky + dy, nx = kx + dx;
          if (ny < 0 || ny >= tr || nx < 0 || nx >= tc) continue;
          const int m = ny * tc + nx;
          if (seen[m] || t[m].x0 > t[m].x1) continue;
          seen[m] = 1;
          stack[sp++] = static_cast<int16_t>(m);
        }
    }
    g.x0 = static_cast<int16_t>(g.x0 - pad < 0 ? 0 : g.x0 - pad);
    g.y0 = static_cast<int16_t>(g.y0 - pad < 0 ? 0 : g.y0 - pad);
    g.x1 = static_cast<int16_t>(g.x1 + pad > rowBytes * 8 - 1 ? rowBytes * 8 - 1 : g.x1 + pad);
    g.y1 = static_cast<int16_t>(g.y1 + pad > rows - 1 ? rows - 1 : g.y1 + pad);
    if (ng < kMaxGroups) {
      groups[ng++] = g;
    } else {
      groups[kMaxGroups - 1] = unite(groups[kMaxGroups - 1], g);  // pathological scatter: one catch-all
    }
  }
  if (maxOut > kMaxRects) maxOut = kMaxRects;
  if (maxOut < 1) maxOut = 1;
  ng = mergeRects(groups, ng, maxOut);
  for (int i = 0; i < ng; ++i) out[i] = groups[i];
  return ng;
}

// Bit 0 of every nibble of x that is non-zero.
inline uint32_t nibblesSet(uint32_t x) {
  uint32_t t = x | (x >> 1);
  t |= t >> 2;
  return t & 0x11111111u;
}
// Bit 0 of every nibble of x that is a grey level (neither 0 = black nor 15 = white).
inline uint32_t greyNibbles(uint32_t x) {
  uint32_t f = x & (x >> 1);
  f &= f >> 2;
  return nibblesSet(x) & ~f & 0x11111111u;
}

// Sets pixels x0..x1 (inclusive) of a 1-bit mask row.
inline void maskSpan(uint8_t* row, int x0, int x1) {
  const int b0 = x0 >> 3, b1 = x1 >> 3;
  const uint8_t m0 = static_cast<uint8_t>(0xFFu >> (x0 & 7));
  const uint8_t m1 = static_cast<uint8_t>(0xFFu << (7 - (x1 & 7)));
  if (b0 == b1) {
    row[b0] |= static_cast<uint8_t>(m0 & m1);
    return;
  }
  row[b0] |= m0;
  for (int b = b0 + 1; b < b1; ++b) row[b] = 0xFF;
  row[b1] |= m1;
}

// The rectangle widened to whole 8-pixel groups (what composeLayers / equalOutside treat as inside).
inline Rect groupAligned(const Rect& r) {
  return Rect{static_cast<int16_t>(r.x0 & ~7), r.y0, static_cast<int16_t>(r.x1 | 7), r.y1};
}

// True when the Gray4 frames a and b hold the same words outside the rectangles (an 8-pixel group touching a
// rectangle counts as inside: callers refresh groupAligned() rectangles).
inline bool equalOutside(const uint32_t* a, const uint32_t* b, const Rect* r, int n, int rows, int rowBytes) {
  uint8_t in[kMaxRowBytes];
  if (rowBytes > kMaxRowBytes) return false;
  for (int y = 0; y < rows; ++y) {
    const size_t base = static_cast<size_t>(y) * rowBytes;
    bool any = false;
    for (int k = 0; k < n; ++k) {
      if (!r[k].coversRow(y)) continue;
      if (!any) memset(in, 0, static_cast<size_t>(rowBytes));
      any = true;
      memset(in + (r[k].x0 >> 3), 1, static_cast<size_t>((r[k].x1 >> 3) - (r[k].x0 >> 3) + 1));
    }
    if (!any) {
      if (memcmp(a + base, b + base, static_cast<size_t>(rowBytes) * 4u)) return false;
      continue;
    }
    for (int c = 0; c < rowBytes; ++c)
      if (!in[c] && a[base + c] != b[base + c]) return false;
  }
  return true;
}

struct ComposeStats {
  uint32_t visitedGroups = 0;
  uint32_t changedGroups = 0;   // 8-pixel groups whose Gray4 word changed
  uint32_t restoredGroups = 0;  // ... with a changed pixel taken from the grey page (the page coming back)
  bool greySource = false;      // a changed pixel was grey on the glass (DU from grey leaves residue)
  bool greyTarget = false;      // a changed pixel becomes grey (DU cannot show it)
};

// The picture the glass should show: inside `cur` (the overlay now) the 1-bit frame, elsewhere the grey page
// `page4`. Writes the words that differ from `g4` (the Gray4 frame on the glass) and reports each row's changed
// 8-pixel groups as sink.addRow(row, first, last). Visits only rows/groups under `cur` or `prev` (the overlay on the
// glass: outside both, g4 already holds the page), or, with `all` (g4 not known to be what the glass shows), every
// group - then every word is rewritten and the caller lets the backend diff the frame.
template <typename Sink>
inline void composeLayers(const uint8_t* m1, const uint32_t* page4, const Rect* cur, int nCur, const Rect* prev,
                          int nPrev, bool all, uint32_t* g4, int rows, int rowBytes, const uint32_t* expand, Sink& sink,
                          ComposeStats& st) {
  uint8_t mask[kMaxRowBytes];
  uint8_t visit[kMaxRowBytes];
  if (rowBytes > kMaxRowBytes) return;
  for (int r = 0; r < rows; ++r) {
    int lo = rowBytes, hi = -1;
    bool masked = false;
    for (int k = 0; k < nCur + nPrev; ++k) {
      const Rect& q = k < nCur ? cur[k] : prev[k - nCur];
      if (!q.coversRow(r)) continue;
      if (hi < 0) {
        memset(mask, 0, static_cast<size_t>(rowBytes));
        memset(visit, 0, static_cast<size_t>(rowBytes));
      }
      const int b0 = q.x0 >> 3, b1 = q.x1 >> 3;
      memset(visit + b0, 1, static_cast<size_t>(b1 - b0 + 1));
      if (b0 < lo) lo = b0;
      if (b1 > hi) hi = b1;
      if (k < nCur) {
        maskSpan(mask, q.x0, q.x1);
        masked = true;
      }
    }
    if (all) {
      if (hi < 0) memset(mask, 0, static_cast<size_t>(rowBytes));
      lo = 0;
      hi = rowBytes - 1;
    } else if (hi < 0) {
      continue;
    }
    int a = -1, b = -1;
    const size_t base = static_cast<size_t>(r) * rowBytes;
    for (int c = lo; c <= hi; ++c) {
      if (!all && !visit[c]) continue;
      const size_t i = base + static_cast<size_t>(c);
      const uint8_t o = masked ? mask[c] : 0;
      uint32_t w = page4[i];
      const uint32_t e = expand[o];
      if (o) w = (w & ~e) | (expand[m1[i]] & e);
      ++st.visitedGroups;
      const uint32_t old = g4[i];
      if (old == w) continue;
      const uint32_t changed = nibblesSet(old ^ w);
      if (changed & ~e & 0x11111111u) ++st.restoredGroups;
      if (greyNibbles(old) & changed) st.greySource = true;
      if (greyNibbles(w) & changed) st.greyTarget = true;
      g4[i] = w;
      ++st.changedGroups;
      if (a < 0) a = c;
      b = c;
    }
    if (a >= 0) sink.addRow(r, a, b);
  }
}

}  // namespace bobo::ghost
