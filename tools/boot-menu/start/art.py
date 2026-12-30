#!/usr/bin/env python3
"""Draws the start menu into start/gen/art.h: whole pictures as runs of one colour, column by column.

  python3 start/art.py            (build.sh calls it; needs PIL)

A column of the landscape picture is a piece of one panel row, so stage0 only copies runs: no blending, no text and no geometry there. Equal columns are kept
once. A run is 16 bits: colour (index into 256) << 8 | length (1 to 255). The letters come from fonts of this Mac, Apple's sign too (U+F8FF, a character of
Apple's own fonts); the robot is drawn below. LABEL_FONT names another font for all letters. Nothing is downloaded. start/gen/ is generated and not exported.
"""
import json, math, os, sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

GEN = Path(__file__).resolve().parent / 'gen'
PLAIN = (('/System/Library/Fonts/HelveticaNeue.ttc', 0, 1), ('/System/Library/Fonts/Supplemental/Arial Unicode.ttf', 0, 0))     # where SF is missing
LATIN = '/System/Library/Fonts/SFNS.ttf'
APPLE = (('/System/Library/Fonts/HelveticaNeue.ttc', 0), ('/System/Library/Fonts/Helvetica.ttc', 0))

W, H = 3040, 1904
BLACK, CARD, DARK_CARD, TRACK = (0, 0, 0), (44, 44, 48), (17, 17, 19), (84, 84, 90)
WHITE, LIGHT, GRAY, DIM, BLUE, GREEN = (255, 255, 255), (235, 235, 245), (152, 152, 160), (92, 92, 98), (10, 132, 255), (61, 220, 132)
CARD_W, CARD_H, GAP, RADIUS, CARD_Y = 640, 740, 120, 80, 550
LEFT = (W - 2 * CARD_W - GAP) // 2
RING, AIR = 10, 12                                                  # the chosen card's frame, and the black between the two
AREA = (LEFT - 40, CARD_Y - 40, 2 * CARD_W + GAP + 80, CARD_H + 80)  # what changes when the choice moves
COUNT_W, COUNT_H, COUNT_Y = 520, 56, CARD_Y + 580                    # "Starting in 9 s", in the chosen card
BAR_W, BAR_H, BAR_Y = 400, 12, CARD_Y + 662
MOST = 20                                                           # seconds the countdown can say
S = 4                                                               # shapes are drawn this much larger, then made small


def other(size, bold):
    own = os.environ.get('LABEL_FONT')
    if own: return ImageFont.truetype(own, size)
    for path, plain, heavy in PLAIN:
        if os.path.exists(path): return ImageFont.truetype(path, size, index=heavy if bold else plain)
    sys.exit('art.py: none of the fonts is here; set LABEL_FONT to a TrueType font')


def latin(size, bold):
    if os.environ.get('LABEL_FONT') or not os.path.exists(LATIN): return other(size, bold)
    font = ImageFont.truetype(LATIN, size); font.set_variation_by_name('Semibold' if bold else 'Regular'); return font


def write(image, middle, baseline, text, size, colour, bold=False):
    """One line around `middle`."""
    f = latin(size, bold)
    for ch in set(text) - {' '}:
        if bytes(f.getmask(ch)) == bytes(f.getmask('\U0010fffe')): sys.exit(f'art.py: the font has no "{ch}"')
    ImageDraw.Draw(image).text((middle - f.getlength(text) / 2, baseline), text, fill=colour, font=f, anchor='ls')


def shape(image, box, colour, draw):
    """draw(ImageDraw, S) onto a mask of box's size, S times as large."""
    x, y, w, h = box
    mask = Image.new('L', (w * S, h * S)); draw(ImageDraw.Draw(mask))
    image.paste(colour, (x, y), mask.resize((w, h), Image.LANCZOS))


def rounded(image, box, radius, colour):
    shape(image, box, colour, lambda d: d.rounded_rectangle((0, 0, box[2] * S - 1, box[3] * S - 1), radius * S, fill=255))


def apple(image, middle, top, high, colour):
    for path, index in APPLE:
        if not os.path.exists(path): continue
        font = ImageFont.truetype(path, high * 3, index=index)
        if bytes(font.getmask('')) == bytes(font.getmask('\U0010fffe')): continue
        l, t, r, b = font.getbbox('', anchor='ls')
        mask = Image.new('L', (r - l, b - t)); ImageDraw.Draw(mask).text((-l, -t), '', fill=255, font=font, anchor='ls')
        mask = mask.crop(mask.getbbox()); mask = mask.resize((round(mask.width * high / mask.height), high), Image.LANCZOS)
        image.paste(colour, (middle - mask.width // 2, top), mask); return
    print('art.py: no font here has the apple; a plain ring stands there')
    shape(image, (middle - high // 2, top, high, high), colour, lambda d: d.ellipse((0, 0, high * S - 1, high * S - 1), outline=255, width=24 * S))


def robot(image, middle, top, wide, colour, ground):
    """A robot's head: a dome, two feelers, two eyes."""
    u = wide * S / 100                                              # the head is 100 units wide, 60 high
    def head(d):
        d.pieslice((0, 11 * u, 100 * u, 111 * u), 180, 360, fill=255)
        for side in (-1, 1):
            a, b = (50 + side * 23, 22), (50 + side * 33.5, 3.5)
            d.line((a[0] * u, a[1] * u, b[0] * u, b[1] * u), fill=255, width=round(5 * u))
            for p in (a, b): d.ellipse(((p[0] - 2.5) * u, (p[1] - 2.5) * u, (p[0] + 2.5) * u, (p[1] + 2.5) * u), fill=255)
            d.ellipse(((50 + side * 23 - 4.2) * u, (41 - 4.2) * u, (50 + side * 23 + 4.2) * u, (41 + 4.2) * u), fill=0)
    shape(image, (middle - wide // 2, top, wide, wide * 62 // 100), colour, head)


def tick(image, x, y, size):
    """White on a blue disc: this one is chosen."""
    shape(image, (x, y, size, size), BLUE, lambda d: d.ellipse((0, 0, size * S - 1, size * S - 1), fill=255))
    u = size * S / 100
    def mark(d):
        line = [(28 * u, 52 * u), (44 * u, 67 * u), (73 * u, 35 * u)]
        d.line(line, fill=255, width=round(10 * u), joint='curve')
        for p in line: d.ellipse((p[0] - 5 * u, p[1] - 5 * u, p[0] + 5 * u, p[1] + 5 * u), fill=255)
    shape(image, (x, y, size, size), WHITE, mark)


def cards(chosen):
    image = Image.new('RGB', (W, H), BLACK)
    for n, name in enumerate(('macOS', 'Android')):
        x, on = LEFT + n * (CARD_W + GAP), n == chosen; middle = x + CARD_W // 2
        if on:
            for out, colour in ((AIR + RING, WHITE), (AIR, BLACK)):
                rounded(image, (x - out, CARD_Y - out, CARD_W + 2 * out, CARD_H + 2 * out), RADIUS + out, colour)
        rounded(image, (x, CARD_Y, CARD_W, CARD_H), RADIUS, CARD if on else DARK_CARD)
        if n == 0: apple(image, middle, CARD_Y + 110, 270, WHITE if on else DIM)
        else: robot(image, middle, CARD_Y + 175, 300, GREEN if on else DIM, None)
        write(image, middle, CARD_Y + 520, name, 76, WHITE if on else DIM, True)
        if on:
            tick(image, x + CARD_W - 104, CARD_Y + 36, 68)
            rounded(image, (middle - BAR_W // 2, BAR_Y, BAR_W, BAR_H), BAR_H // 2, TRACK)
    x, y, w, h = AREA
    return image.crop((x, y, x + w, y + h))


def pictures():
    screen = Image.new('RGB', (W, H), BLACK)
    write(screen, W // 2, 400, 'Choose a system to start', 76, WHITE, True)
    write(screen, W // 2, 1530, 'Press Volume Up to switch', 44, LIGHT); write(screen, W // 2, 1594, 'Hold Volume Up to start now', 44, LIGHT)
    yield 'SCREEN', screen
    yield 'CARDS_MACOS', cards(0)
    yield 'CARDS_ANDROID', cards(1)
    bar = Image.new('RGB', (BAR_W, BAR_H), CARD); rounded(bar, (0, 0, BAR_W, BAR_H), BAR_H // 2, WHITE); yield 'BAR', bar
    for n in range(MOST + 1):
        count = Image.new('RGB', (COUNT_W, COUNT_H), CARD); write(count, COUNT_W // 2, 42, f'Starting in {n} s' if n else 'Starting…', 40, LIGHT); yield f'COUNT_{n}', count


def main():
    all_ = [(n, p) for n, p in pictures()]
    # 256 colours for everything: the exact ones first, the blends at the letters' edges to the nearest step.
    def step(v): return tuple(min(255, (c + 8) // 17 * 17) for c in v)
    exact = {BLACK, CARD, DARK_CARD, TRACK, WHITE, LIGHT, GRAY, DIM, BLUE, GREEN}
    used, maps = {}, []
    for name, p in all_:
        colours = {c: (c if c in exact else step(c)) for _n, c in p.getcolors(1 << 24)}
        data = p.load(); maps.append((name, p.size, [[used.setdefault(colours[data[x, y]], len(used)) for y in range(p.height)] for x in range(p.width)]))
    if len(used) > 256: sys.exit(f'art.py: {len(used)} colours')
    runs, places, columns, known = [], [], [], {}
    for name, (w, h), pixels in maps:
        places.append((len(columns), w, h))
        for column in pixels:
            key = bytes(column)
            if key not in known:
                known[key] = len(runs); y = 0
                while y < h:
                    n = 1
                    while y + n < h and n < 255 and column[y + n] == column[y]: n += 1
                    runs.append(column[y] << 8 | n); y += n
            columns.append(known[key])
    palette = [0xff000000 | r << 16 | g << 8 | b for r, g, b in used]
    def table(kind, name, values, form): return [f'static const {kind} {name}[{len(values)}] = {{'] + ['    ' + ', '.join(form(v) for v in values[i:i + 16]) + ',' for i in range(0, len(values), 16)] + ['};']
    ax, ay, _w, _h = AREA
    out = ['// Generated by art.py. Do not edit, do not export.', 'enum { ' + ', '.join(n for n, _s, _p in maps) + ', PICTURES };',
           f'enum {{ AREA_X = {ax}, AREA_Y = {ay}, CARD_X = {LEFT}, CARD_STEP = {CARD_W + GAP}, COUNT_X = {(CARD_W - COUNT_W) // 2}, COUNT_Y = {COUNT_Y}, '
           f'BAR_X = {(CARD_W - BAR_W) // 2}, BAR_Y = {BAR_Y}, BAR_WIDTH = {BAR_W}, MOST_SECONDS = {MOST} }};',
           *table('unsigned int', 'COLOUR', palette, hex),
           'static const struct { unsigned int at; unsigned short width, height; } PICTURE[PICTURES] = {' + ', '.join(f'{{{a}, {w}, {h}}}' for a, w, h in places) + '};',
           *table('unsigned int', 'COLUMN', columns, str), *table('unsigned short', 'RUN', runs, str), '']
    GEN.mkdir(exist_ok=True)
    for old in ('labels.h',): (GEN / old).unlink(missing_ok=True)
    (GEN / 'art.h').write_text('\n'.join(out))
    # For the tests: the same pictures as plain colours, so that the drawing can be checked without knowing about runs.
    (GEN / 'art.json').write_text(json.dumps({'colours': palette, 'pictures': {n: [w, h] for n, (w, h), _p in maps}, 'area': AREA, 'card': [LEFT, CARD_W + GAP],
                                              'count': [(CARD_W - COUNT_W) // 2, COUNT_Y], 'bar': [(CARD_W - BAR_W) // 2, BAR_Y, BAR_W]}))
    (GEN / 'art.bin').write_bytes(b''.join(bytes(c) for _n, _s, p in maps for c in p))
    (GEN / 'README.md').write_text('Generated by `start/art.py` (called by `start/build.sh`) with fonts of this Mac. Do not edit and **do not export** this folder:\n'
                                   'it holds pictures of the fonts\' characters. `start/stage0.bin` holds the same pictures. Anyone can build both again.\n')
    print(f'art.h: {len(palette)} colours, {len(columns)} columns ({len(known)} different), {len(runs)} runs, {4 * len(columns) + 2 * len(runs) + 4 * len(palette)} bytes')


if __name__ == '__main__': main()
