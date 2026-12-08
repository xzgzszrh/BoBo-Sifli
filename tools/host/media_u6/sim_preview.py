"""SF-MEDIA: host model of the patched HuabaoActivity paintPreviewInk() (same arithmetic, written separately in
Python): the portrait screen (684x1216) a BMP should produce on the glass (grey = 15 - ink, linear curve), without
chrome. Used to check the board's frame grab against an independent model.
  python -I sim_preview.py <bmp> <out.pgm> [flip]
"""
import struct
import sys

W, H = 684, 1216


def main():
    d = open(sys.argv[1], "rb").read()
    flip = len(sys.argv) > 3 and sys.argv[3] == "flip"
    off = struct.unpack_from("<I", d, 10)[0]
    dib = struct.unpack_from("<I", d, 14)[0]
    sw, sh = struct.unpack_from("<ii", d, 18)
    bpp = struct.unpack_from("<H", d, 28)[0]
    colors = struct.unpack_from("<I", d, 46)[0]
    top_down = sh < 0
    sh = abs(sh)
    lum = [i * 255 // ((1 << bpp) - 1) for i in range(1 << bpp)] if bpp <= 8 else []
    if bpp <= 8:
        if colors == 0 or colors > (1 << bpp):
            colors = 1 << bpp
        for i in range(colors):
            b, g, r, _ = d[14 + dib + 4 * i:18 + dib + 4 * i]
            lum[i] = (r * 77 + g * 150 + b * 29) >> 8
    row = ((sw * bpp + 31) // 32) * 4
    scale = min(W / sw, H / sh)
    dw = max(1, min(W, int(sw * scale + 0.5)))
    dh = max(1, min(H, int(sh * scale + 0.5)))
    x0, y0 = (W - dw) // 2, (H - dh) // 2
    col = [min(sw - 1, int((dx + 0.5) / scale)) for dx in range(dw)]
    rs = lambda sy: max(0, min(dh, int(sy * scale + 0.5)))
    ink = bytearray(W * H)
    for i in range(sh):
        raw = d[off + i * row:off + (i + 1) * row]
        sy = i if top_down else sh - 1 - i
        a, b = rs(sy), rs(sy + 1)
        if a >= b:
            continue
        inkrow = []
        for sx in range(sw):
            if bpp <= 8:
                bit = sx * bpp
                idx = (raw[bit >> 3] >> (8 - bpp - (bit & 7))) & ((1 << bpp) - 1)
                l = lum[idx]
            else:
                n = bpp // 8
                l = (raw[sx * n + 2] * 77 + raw[sx * n + 1] * 150 + raw[sx * n] * 29) >> 8
            inkrow.append(((255 - l) * 15 + 127) // 255)
        for dy in range(a, b):
            for dx in range(dw):
                x, y = x0 + dx, y0 + dy
                if flip:
                    x, y = W - 1 - x, H - 1 - y
                ink[y * W + x] = inkrow[col[dx]]
    px = bytes((15 - v) * 17 for v in ink)
    open(sys.argv[2], "wb").write(b"P5\n%d %d\n255\n" % (W, H) + px)
    lv = sorted(set(15 - v for v in ink))
    print("%s: %dx%d %d bpp -> %dx%d at (%d,%d), levels %s" % (sys.argv[1], sw, sh, bpp, dw, dh, x0, y0, lv))


if __name__ == "__main__":
    main()
