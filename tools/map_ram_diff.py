#!/usr/bin/env python
"""SF-GAPS: static SRAM (.data + .bss) per object between two GNU ld maps of the SiFli build (HAL-PERF: every byte of
static internal RAM added must be explained).

  python -I map_ram_diff.py A.map B.map [--sections .data,.bss]

Prints the objects whose contribution changed (B - A), the per-section totals, and the sum. Input sections are read
from the output sections' bodies (the "*(...)" pattern lines are skipped; wrapped lines are joined); the fill between
input sections is attributed to "*fill*".
"""
import re
import sys
from collections import defaultdict


def parse(path, wanted):
    out = defaultdict(int)  # (section, object) -> bytes
    cur = None
    pending = None
    with open(path, encoding='utf-8', errors='replace') as f:
        for raw in f:
            line = raw.rstrip('\n')
            m = re.match(r'^(\.\S+)\s+0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+', line)
            if m or re.match(r'^(\.\S+)\s*$', line):
                name = (m.group(1) if m else line.strip())
                cur = name if name in wanted else None
                pending = None
                continue
            if re.match(r'^\S', line):
                cur = None
                continue
            if not cur:
                continue
            if line.strip().startswith('*fill*'):
                mm = re.match(r'^\s*\*fill\*\s+0x[0-9a-fA-F]+\s+0x([0-9a-fA-F]+)', line)
                if mm:
                    out[(cur, '*fill*')] += int(mm.group(1), 16)
                continue
            m1 = re.match(r'^ (\.\S+|COMMON)\s+0x[0-9a-fA-F]+\s+0x([0-9a-fA-F]+)\s+(.+)$', line)
            if m1:
                out[(cur, m1.group(3).strip())] += int(m1.group(2), 16)
                pending = None
                continue
            m2 = re.match(r'^ (\.\S+|COMMON)\s*$', line)
            if m2:
                pending = m2.group(1)
                continue
            if pending:
                m3 = re.match(r'^\s+0x[0-9a-fA-F]+\s+0x([0-9a-fA-F]+)\s+(.+)$', line)
                if m3:
                    out[(cur, m3.group(2).strip())] += int(m3.group(1), 16)
                pending = None
    return out


def short(obj):
    obj = obj.replace('\\', '/')
    m = re.search(r'\(([^()]+)\)$', obj)
    if m:
        return m.group(1)
    return obj.split('/')[-1]


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    secs = '.data,.bss'
    for a in sys.argv[1:]:
        if a.startswith('--sections'):
            secs = a.split('=', 1)[1] if '=' in a else secs
    wanted = set(secs.split(','))
    a, b = parse(args[0], wanted), parse(args[1], wanted)
    def by_name(m):  # the two maps come from different worktrees: compare object names, not paths
        r = defaultdict(int)
        for (s, o), v in m.items():
            r[(s, short(o))] += v
        return r

    a, b = by_name(a), by_name(b)
    keys = set(a) | set(b)
    rows = []
    for k in keys:
        d = b.get(k, 0) - a.get(k, 0)
        if d:
            rows.append((d, k[0], k[1]))
    for d, sec, obj in sorted(rows, key=lambda r: (-r[0], r[1], r[2])):
        print('%+7d %-6s %s' % (d, sec, obj))
    for sec in sorted(wanted):
        ta = sum(v for (s, _), v in a.items() if s == sec)
        tb = sum(v for (s, _), v in b.items() if s == sec)
        print('total %-6s %8d -> %8d (%+d)' % (sec, ta, tb, tb - ta))


if __name__ == '__main__':
    main()
