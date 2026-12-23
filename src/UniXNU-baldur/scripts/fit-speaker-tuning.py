#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Turn the speaker correction in the tablet's own Android sound settings into a few filters for package/BaldurAudio/BaldurAudioFilter.h.

/vendor/etc/dolby/dax-default.xml says for the built-in speakers, in landscape, how much each of 20 bands is to be raised or lowered (1/16 dB):
the vendor's measurement of these speakers in this case. Only that table is used, nothing of Dolby's processing. Peaking filters (R. Bristow-
Johnson's Audio EQ Cookbook) are fitted to it; the lowest band is left to the driver's high-pass.

  fit-speaker-tuning.py DAX_XML HEADER
"""
import cmath
import math
from pathlib import Path
import sys
import xml.etree.ElementTree as ElementTree

RATE, STAGES, ONE = 48000, 7, 1 << 30


def bands(path):
    for tuning in ElementTree.parse(path).getroot().iter('tuning'):
        if tuning.get('name') == 'speaker_landscape':
            rows = [(int(b.get('frequency')), int(b.get('gain_left')) / 16, int(b.get('gain_right')) / 16) for b in tuning.iter('band_optimizer')]
            if len(rows) == 20 and all(l == r and -15 <= l <= 3 for _, l, r in rows):
                return [(f, l) for f, l, _ in rows][1:]
            raise SystemExit('the speaker table is not the expected one (20 bands, both sides alike, -15 to +3 dB)')
    raise SystemExit('no speaker_landscape in ' + str(path))


def peaking(frequency, gain, q):
    a, w = 10 ** (gain / 40), 2 * math.pi * frequency / RATE
    alpha, c = math.sin(w) / (2 * q), math.cos(w)
    n = 1 + alpha / a
    return [(1 + alpha * a) / n, -2 * c / n, (1 - alpha * a) / n, -2 * c / n, (1 - alpha / a) / n]


def decibels(stage, frequency):
    z = cmath.exp(-2j * math.pi * frequency / RATE)
    return 20 * math.log10(abs((stage[0] + stage[1] * z + stage[2] * z * z) / (1 + stage[3] * z + stage[4] * z * z)))


def fit(table):
    # The table's points and, between them, points on the straight line (gain over log frequency).
    points = list(table)
    for (f0, g0), (f1, g1) in zip(table, table[1:]):
        points += [(f0 ** (1 - t) * f1 ** t, g0 + (g1 - g0) * t) for t in (1 / 3, 2 / 3)]
    points.sort()
    start = (330, 470, 700, 1700, 3000, 4700, 5900)
    state = [[math.log(f), next(g for b, g in table if b >= f * 0.99) * 0.7, 1.4] for f in start[:STAGES]]
    curve = [[decibels(peaking(math.exp(f), g, q), p) for p, _ in points] for f, g, q in state]
    miss = lambda c: sum((sum(row[i] for row in c) - g) ** 2 for i, (_, g) in enumerate(points))
    best, step = miss(curve), [0.12, 1.0, 0.35]
    while max(step) > 0.002:
        better = False
        for stage in range(STAGES):
            for part in range(3):
                for sign in (1, -1):
                    trial = list(state[stage])
                    trial[part] = trial[part] * math.exp(sign * step[2]) if part == 2 else trial[part] + sign * step[part]
                    if not (math.log(150) < trial[0] < math.log(16000) and -14 < trial[1] < 6 and 0.5 < trial[2] < 6):
                        continue
                    row = [decibels(peaking(math.exp(trial[0]), trial[1], trial[2]), p) for p, _ in points]
                    value = miss(curve[:stage] + [row] + curve[stage + 1:])
                    if value < best - 1e-9:
                        best, better = value, True
                        state[stage], curve[stage] = trial, row
        if not better:
            step = [s / 2 for s in step]
    return [(math.exp(f), g, q) for f, g, q in state]


def main():
    table = bands(sys.argv[1])
    stages = fit(table)
    filters = [[round(v * ONE) for v in peaking(*s)] for s in stages]
    total = lambda f: sum(decibels([v / ONE for v in c], f) for c in filters)
    worst = max(abs(total(f) - g) for f, g in table)
    top = max(total(20 * 1.02 ** i) for i in range(348))
    print('speaker tuning:', ' '.join(f'{f:.0f}Hz{g:+.1f}dB/{q:.2f}' for f, g, q in stages), f'| misses the table by {worst:.2f} dB at most, highest {top:+.2f} dB')
    if worst > 1.5 or top > 2:
        raise SystemExit('the filters do not follow the table')
    rows = ',\n'.join('    {' + ', '.join(map(str, c)) + '}' for c in filters)
    Path(sys.argv[2]).write_text('/* Made by scripts/fit-speaker-tuning.py from this tablet\'s own sound settings: private, not for the repository. */\n'
                                 f'#define BALDUR_TUNE_STAGES {len(filters)}\n#define BALDUR_TUNE_FILTERS {{\\\n' + rows.replace('\n', '\\\n') + '}\n')


if __name__ == '__main__':
    main()
