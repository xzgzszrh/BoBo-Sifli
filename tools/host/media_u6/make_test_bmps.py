"""SF-MEDIA test pictures for the 画报 full-screen preview (U6). Written to the out dir given; pushed to the card's
test folder and copied into 我的图片 (/sleep) only for the session, then removed.
  a) sfm-480x800-2bpp.bmp  a poster at the 3.97" (S3) cloud size, 2 bpp, the cloud's 4 greys (0/85/170/255):
     four horizontal bands, a frame, diagonal - shows the enlargement to 684x1216 and the four exact levels
  b) sfm-342x608-4bpp.bmp  a 16-step grey ramp (4 bpp palette 0..255 in 17s) at half the panel size: 16 levels,
     enlarged x2
usage: python -I make_test_bmps.py <out dir>
"""
import os
import struct
import sys


def bmp(path, w, h, bpp, palette, pixel):
    row = ((w * bpp + 31) // 32) * 4
    pal = b"".join(struct.pack("<BBBB", v, v, v, 0) for v in palette)
    off = 14 + 40 + len(pal)
    data = bytearray()
    for y in range(h - 1, -1, -1):  # bottom-up
        bits = 0
        nbits = 0
        line = bytearray()
        for x in range(w):
            bits = (bits << bpp) | pixel(x, y)
            nbits += bpp
            if nbits == 8:
                line.append(bits)
                bits = nbits = 0
        if nbits:
            line.append(bits << (8 - nbits))
        line += b"\0" * (row - len(line))
        data += line
    hdr = b"BM" + struct.pack("<IHHI", off + len(data), 0, 0, off)
    dib = struct.pack("<IiiHHIIiiII", 40, w, h, 1, bpp, 0, len(data), 2835, 2835, len(palette), 0)
    open(path, "wb").write(hdr + dib + pal + bytes(data))
    return os.path.getsize(path)


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)

    def poster(x, y):  # index 0 black .. 3 white (palette below)
        if x < 8 or y < 8 or x >= 472 or y >= 792:
            return 0
        if abs(x * 800 - y * 480) < 2400:
            return 0
        return 3 - min(3, y * 4 // 800)

    a = bmp(os.path.join(out, "sfm-480x800-2bpp.bmp"), 480, 800, 2, [0, 85, 170, 255], poster)

    def ramp(x, y):  # 16 vertical steps, white left -> black right; a black frame
        if x < 4 or y < 4 or x >= 338 or y >= 604:
            return 0
        return 15 - min(15, x * 16 // 342)

    b = bmp(os.path.join(out, "sfm-342x608-4bpp.bmp"), 342, 608, 4, [i * 17 for i in range(16)], ramp)
    print("sfm-480x800-2bpp.bmp", a)
    print("sfm-342x608-4bpp.bmp", b)


if __name__ == "__main__":
    main()
