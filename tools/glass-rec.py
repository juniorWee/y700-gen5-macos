#!/usr/bin/env python3
# Does a report of the glass window keep to the rule of nm-fbf-gmem=4 (tile memory by the record, patches/nmgmem 0016)?
# usage: python3 -I tools/glass-rec.py [--limit US] logs/labN/*prof-glass-2.txt
# For the passes on targets of more than two million pixels: their times by draws, memory and heavy or light; every pass that does not
# follow its rec=; and the GPU time of a picture (reports over 2 ms). A pass of an image without rec= only counts for the last two.
import re, statistics, sys

line_rx = re.compile(r'#(\d+) (GMEM|SYSMEM)\s+(\d+)x(\d+)\s+mrt=\d+\s+tiles=(\d+)\s+draws=(\d+).*?->\s+([\d.]+) us(.*)$')
head_rx = re.compile(r'\[NM-PROF pid=\d+ sub=#(\d+) .*?total=([\d.]+)ms')
rec_rx = re.compile(r' rec=(\d+|-)/(\d+|-)( retry)?')

args = sys.argv[1:]
limit = 1500
if args[:1] == ['--limit']:
    limit, args = int(args[1]), args[2:]
if not args:
    sys.exit('usage: glass-rec.py [--limit US] REPORT...')

for path in args:
    groups, wrong, totals = {}, [], []
    passes = recorded = retries = waiting = 0
    submit = '?'
    for line in open(path, errors='replace'):
        if m := head_rx.search(line):
            submit = m[1]
            totals.append(float(m[2]))
            continue
        m = line_rx.search(line)
        if not m or int(m[3]) * int(m[4]) <= 2_000_000:
            continue
        passes += 1
        memory, draws, us = m[2], int(m[6]), float(m[7])
        r = rec_rx.search(m[8])
        sysmem, gmem, retry = (int(r[1]) if r[1] != '-' else 0, int(r[2]) if r[2] != '-' else 0, bool(r[3])) if r else (0, 0, False)
        kind = '-'
        if r:
            recorded += 1
            retries += retry
            kind = 'heavy' if sysmem > limit else 'light'
            tiles = sysmem > limit and (gmem == 0 or gmem < sysmem)
            # The record may be newer than the choice: a pass that is just being moved has two or three pictures under way.
            if (memory == 'GMEM') != (tiles != retry):
                if memory == 'SYSMEM' and gmem == 0:
                    waiting += 1
                else:
                    wrong.append(f'  submit #{submit}: {line[line.index("#", line.index(m[0])):].strip()}')
        groups.setdefault((kind, draws if draws < 31 else 31, memory), []).append(us)
    print(f'== {path}: {passes} large passes, {recorded} with a record, {retries} out of turn, {waiting} heavy ones not moved yet')
    print(f"{'kind':6} {'draws':>5} {'memory':7} {'n':>4} {'median':>8} {'min':>8} {'max':>8}")
    for (kind, draws, memory), us in sorted(groups.items()):
        print(f"{kind:6} {str(draws) + ('+' if draws == 31 else ''):>5} {memory:7} {len(us):4} {statistics.median(us):8.1f} {min(us):8.1f} {max(us):8.1f}")
    pictures = [t for t in totals if t > 2]
    if pictures:
        print(f'a picture: {statistics.median(pictures):.2f} ms in the middle, {statistics.mean(pictures):.2f} on average ({len(pictures)} reports over 2 ms)')
    if recorded:
        print(f'not as the record says: {len(wrong)}')
        print('\n'.join(wrong[:20]))
