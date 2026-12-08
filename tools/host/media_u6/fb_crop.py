"""SF-MEDIA: grey-level histogram of bobo_fb frames (PGM from media_board.py: 4-bit levels stored as level*17) and
side-by-side crops, enlarged with nearest-pixel scaling.
  python -I fb_crop.py hist a.pgm [x y w h]
  python -I fb_crop.py crop out.png x y w h scale a.pgm [b.pgm ...]     (crops side by side, 8 px gap)
"""
import struct
import sys
import zlib


def read_pgm(path):
    data = open(path, "rb").read()
    parts = data.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    px = parts[3]
    return w, h, px


def hist(path, x=0, y=0, w=None, h=None):
    W, H, px = read_pgm(path)
    w = W - x if w is None else w
    h = H - y if h is None else h
    c = [0] * 16
    for j in range(y, y + h):
        row = px[j * W:(j + 1) * W]
        for i in range(x, x + w):
            c[row[i] // 17] += 1
    levels = [i for i in range(16) if c[i]]
    return c, levels


def write_png(path, w, h, px):
    raw = b"".join(b"\x00" + bytes(px[y * w:(y + 1) * w]) for y in range(h))

    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)

    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) +
                           chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def main():
    if sys.argv[1] == "hist":
        a = [int(v) for v in sys.argv[3:7]] if len(sys.argv) >= 7 else []
        c, levels = hist(sys.argv[2], *a)
        print("%s levels=%d %s" % (sys.argv[2], len(levels), " ".join("%d:%d" % (i, c[i]) for i in range(16) if c[i])))
    elif sys.argv[1] == "crop":
        out = sys.argv[2]
        x, y, w, h, s = (int(v) for v in sys.argv[3:8])
        frames = sys.argv[8:]
        gap = 8
        OW = len(frames) * w * s + (len(frames) - 1) * gap
        OH = h * s
        img = bytearray([255]) * (OW * OH)
        for n, f in enumerate(frames):
            W, H, px = read_pgm(f)
            ox = n * (w * s + gap)
            for j in range(OH):
                sy = y + j // s
                for i in range(w * s):
                    img[j * OW + ox + i] = px[sy * W + x + i // s]
        write_png(out, OW, OH, img)
        print("wrote", out, OW, "x", OH)


if __name__ == "__main__":
    main()
