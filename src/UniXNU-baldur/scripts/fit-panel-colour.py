#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Turn the panel's factory colour table into the few numbers package/BaldurGopDisplay/PanelColor.h needs.

Every tablet carries a table measured at the factory: /mnt/vendor/persist/display/panel_*_cali_p3.txt (its own; root only) and the panel
type's typical one in /vendor/etc/display. It has 17 x 17 x 17 lines "R G B  R' G' B'" of 12 bits: what to send (right) for a Display P3
colour with gamma 2.2 (left). In linear light that is one matrix, so the panel's own red, green, blue and white follow from it.

  fit-panel-colour.py TABLE [HEADER]     prints the numbers; with HEADER also writes the header PanelColor.h includes when it is there
"""
from pathlib import Path
import sys

GAMMA = 2.2
P3, D65 = ((0.680, 0.320), (0.265, 0.690), (0.150, 0.060)), (0.3127, 0.3290)


def inverse(m):
    det = sum(m[0][i] * (m[1][(i + 1) % 3] * m[2][(i + 2) % 3] - m[1][(i + 2) % 3] * m[2][(i + 1) % 3]) for i in range(3))
    return [[(m[(j + 1) % 3][(i + 1) % 3] * m[(j + 2) % 3][(i + 2) % 3] - m[(j + 1) % 3][(i + 2) % 3] * m[(j + 2) % 3][(i + 1) % 3]) / det
             for j in range(3)] for i in range(3)]


def times(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def apply(m, v):
    return [sum(m[i][k] * v[k] for k in range(3)) for i in range(3)]


def light(point):
    x, y = point
    return [x / y, 1, (1 - x - y) / y]


def to_xyz(primaries, white):
    columns = [list(row) for row in zip(*map(light, primaries))]
    share = apply(inverse(columns), light(white))
    return [[columns[i][j] * share[j] for j in range(3)] for i in range(3)]


def chromaticity(xyz):
    return xyz[0] / sum(xyz), xyz[1] / sum(xyz)


def fit(lines):
    square, mixed, rows = [[0.0] * 3 for _ in range(3)], [[0.0] * 3 for _ in range(3)], []
    for line in lines:
        value = [int(word) for word in line.split()]
        if len(value) != 6 or not all(0 <= v <= 4095 for v in value):
            raise SystemExit('not a colour table: ' + line[:60])
        asked, sent = ([(v / 4095) ** GAMMA for v in part] for part in (value[:3], value[3:]))
        grey = len(set(value[:3])) == 1
        # Values at an end of the range were cut off and say nothing about the matrix.
        if not grey and (max(value[3:]) == 4095 or min(value[3:]) == 0):
            continue
        weight = 1 / (0.02 + max(sent)) ** 1.2
        rows.append((asked, sent))
        for a in range(3):
            for b in range(3):
                square[a][b] += weight * asked[a] * asked[b]
                mixed[a][b] += weight * asked[a] * sent[b]
    if len(rows) < 1000:
        raise SystemExit('too few lines in the colour table')
    solved = times(inverse(square), mixed)
    matrix = [[solved[j][i] for j in range(3)] for i in range(3)]
    miss = sum(sum((p - q) ** 2 for p, q in zip(apply(matrix, a), s)) ** 0.5 / (0.02 + max(s)) for a, s in rows) / len(rows)
    panel = times(to_xyz(P3, D65), inverse(matrix))
    points = [chromaticity([panel[i][j] for i in range(3)]) for j in range(3)]
    white = apply(matrix, [1, 1, 1])
    gains = [round(255 * (v / max(white)) ** (1 / GAMMA)) for v in white]
    return points, chromaticity(apply(panel, [1, 1, 1])), gains, miss


def main():
    table = Path(sys.argv[1])
    points, native, gains, miss = fit([line for line in table.read_text().splitlines() if line.strip()])
    if miss > 0.02 or any(abs(p - q) > 0.03 for a, b in zip(points, P3) for p, q in zip(a, b)) or min(gains) < 200:
        raise SystemExit(f'{table.name}: no table of this panel (fit {miss:.4f}, {points}, {gains})')
    print('panel colour:', ' '.join(f'{n} {x:.4f} {y:.4f}' for n, (x, y) in zip(('red', 'green', 'blue', 'white'), points + [native])),
          'gains', gains, f'fit {miss:.4f}')
    if len(sys.argv) > 2:
        fixed = ', '.join(f'{{{round(x * 65536)}, {round(y * 65536)}}}' for x, y in points)
        Path(sys.argv[2]).write_text('// Made by scripts/fit-panel-colour.py from one tablet\'s own factory table: private, not for the repository.\n'
                                     f'#define BALDUR_PANEL_POINTS {fixed}\n#define BALDUR_PANEL_D65 0x{gains[0]:02x}{gains[1]:02x}{gains[2]:02x}\n')


if __name__ == '__main__':
    main()
