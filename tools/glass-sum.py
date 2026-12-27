#!/usr/bin/env python3
# Summarise the passes of a prof-glass report (the glass pass round with nm-prof): by target size, draw count and GMEM/SYSMEM -> count, median us, cover range.
# usage: python3 -I tools/glass-sum.py logs/labN/*prof-glass-2.txt
import re, sys, statistics
rx = re.compile(r'#(\d+) (GMEM|SYSMEM)\s+(\d+)x(\d+)\s+mrt=(\d+)\s+tiles=(\d+)\s+draws=(\d+).*?->\s+([\d.]+) us (.*)$')
for path in sys.argv[1:]:
    groups = {}
    n = 0
    for line in open(path, errors='replace'):
        m = rx.search(line)
        if not m:
            continue
        n += 1
        mode, w, h, tiles, draws, us, rest = m.group(2), int(m.group(3)), int(m.group(4)), int(m.group(6)), int(m.group(7)), float(m.group(8)), m.group(9)
        full = (w, h) == (3040, 1904)
        cm = re.search(r'cover=([\d.]+)', rest)
        cover = float(cm.group(1)) if cm else None
        if full:
            if draws >= 31: db = '31+'
            else: db = str(draws)
        else:
            db = 'small'
        key = ('full' if full else 'other', db, mode)
        g = groups.setdefault(key, {'us': [], 'cover': [], 'tiles': set(), 'barrier': 0, 'overlap': 0})
        g['us'].append(us)
        if cover is not None: g['cover'].append(cover)
        g['tiles'].add(tiles)
        if 'barrier' in rest: g['barrier'] += 1
        if 'overlap' in rest: g['overlap'] += 1
    print(f'== {path}: {n} passes')
    print(f"{'target':6} {'draws':6} {'mode':7} {'n':>4} {'median':>8} {'min':>8} {'max':>8}  cover         tiles barrier overlap")
    for key in sorted(groups, key=lambda k: (k[0], (int(k[1]) if k[1].isdigit() else 99), k[2])):
        g = groups[key]
        us = g['us']
        cov = f"{min(g['cover']):.2f}-{max(g['cover']):.2f}" if g['cover'] else '-'
        print(f"{key[0]:6} {key[1]:6} {key[2]:7} {len(us):4} {statistics.median(us):8.1f} {min(us):8.1f} {max(us):8.1f}  {cov:13} {sorted(g['tiles'])} {g['barrier']:5} {g['overlap']:5}")
