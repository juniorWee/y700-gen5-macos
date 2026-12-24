#!/usr/bin/env python3
"""Pictures that differ from the one before and the one after while those two are alike: what flickers for a picture or two.
usage: film.py FILM_BIN [--out DIR]     FILM_BIN: logs/labN/*-film.bin (package/BaldurLab, debug.baldur_film)
Prints how evenly the pictures came and the strangest ones; with --out they are written as PNG strips (before, it, after)."""
import struct, sys
from pathlib import Path
from PIL import Image, ImageChops, ImageStat

SIZE, STEP = 16 + 2 * 96 * 60, 32

def load(path):
    data, film = Path(path).read_bytes(), []
    for at in range(0, len(data) - SIZE + 1, SIZE):
        us, w, h, n = struct.unpack_from('<4I', data, at)
        if not 0 < w * h <= 96 * 60:
            break
        # RGB565, blue in the low bits: Pillow's BGR;16
        film.append((us, Image.frombytes('RGB', (w, h), data[at + 16:at + 16 + 2 * w * h], 'raw', 'BGR;16')))
    return film

def most(a, b):
    """per pixel, the largest of the three channels' differences"""
    r, g, b_ = ImageChops.difference(a, b).split()
    return ImageChops.lighter(ImageChops.lighter(r, g), b_)

def main():
    film = load(sys.argv[1])
    out = Path(sys.argv[3]) if sys.argv[2:3] == ['--out'] else None
    if len(film) < 3:
        sys.exit(f'{len(film)} pictures')
    gaps = sorted(b[0] - a[0] for a, b in zip(film, film[1:]))
    print(f'{len(film)} pictures of {film[0][1].size[0]}x{film[0][1].size[1]} in {(film[-1][0] - film[0][0]) / 1e6:.1f} s; between two: '
          f'half under {gaps[len(gaps) // 2] / 1000:.1f} ms, a tenth over {gaps[len(gaps) * 9 // 10] / 1000:.1f} ms')
    odd = []
    for reach in (1, 2, 3):
        for i in range(1, len(film) - reach):
            a, b = film[i - 1][1], film[i + reach][1]
            if a.size != b.size or a.size != film[i][1].size:
                continue
            d = ImageChops.subtract(ImageChops.darker(most(film[i][1], a), most(film[i][1], b)), most(a, b))
            bad = d.point(lambda v: 255 if v > 40 else 0)
            count = bad.histogram()[255]
            if count >= 4:
                odd.append((count, i, reach, bad.getbbox()))
    odd.sort(reverse=True)
    seen, kept = set(), []
    for count, i, reach, box in odd:
        if any(abs(i - j) <= 3 for j in seen):
            continue
        seen.add(i)
        kept.append((count, i, reach, box))
    print(f'{len(kept)} places where something flickers')
    for count, i, reach, box in kept[:25]:
        x0, y0, x1, y1 = (v * STEP for v in box)
        print(f'  {film[i][0] / 1e6:7.3f} s, picture {i}, for {reach}: {count} of the points, within {x0},{y0} to {x1},{y1}')
    if out:
        out.mkdir(parents=True, exist_ok=True)
        for count, i, reach, box in kept[:12]:
            w, h = film[i][1].size
            strip = Image.new('RGB', (w * 4 * 3 + 16, h * 4))
            for k, j in enumerate((i - 1, i, i + reach)):
                strip.paste(film[j][1].resize((w * 4, h * 4), Image.NEAREST), (k * (w * 4 + 8), 0))
            strip.save(out / f'{i:05d}.png')
        whole = film[::max(1, len(film) // 48)][:48]
        w, h = whole[0][1].size
        sheet = Image.new('RGB', (w * 2 * 8, h * 2 * 6))
        for k, (_, picture) in enumerate(whole):
            sheet.paste(picture.resize((w * 2, h * 2)), (k % 8 * w * 2, k // 8 * h * 2))
        sheet.save(out / 'all.png')

main()
