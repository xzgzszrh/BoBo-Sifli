"""Compare two PGMs: differing pixels, their rows/columns, and whether each differing pixel equals a 1-pixel neighbour
of the other image (an off-by-one sampling boundary).  usage: python -I pgmdiff.py a.pgm b.pgm"""
import sys


def read(p):
    d = open(p, "rb").read()
    parts = d.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]


w, h, a = read(sys.argv[1])
_, _, b = read(sys.argv[2])
diff = [(i % w, i // w) for i in range(w * h) if a[i] != b[i]]
near = 0
for x, y in diff:
    v = a[y * w + x]
    if any(0 <= x + dx < w and 0 <= y + dy < h and b[(y + dy) * w + x + dx] == v for dx in (-1, 0, 1) for dy in (-1, 0, 1)):
        near += 1
rows = sorted({y for _, y in diff})
cols = sorted({x for x, _ in diff})
print("differing pixels %d of %d; explained by a 1-px neighbour: %d; rows %s; cols %s" %
      (len(diff), w * h, near, rows[:12], cols[:12]))
