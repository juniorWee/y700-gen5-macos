#!/usr/bin/env python3
"""Count byte strings in the UEFI volume inside boot.img. usage: check-uefi-text.py BOOT_IMG STRING..."""
import lzma, re, sys, zlib
x = zlib.decompressobj(31).decompress(open(sys.argv[1], 'rb').read()[4096:])
for m in re.finditer(b'\x5d\x00\x00', x):
    try: d = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(x[m.start():])
    except Exception: continue
    if len(d) > 1 << 20:
        for w in sys.argv[2:]: print(d.count(w.encode()), 'x', w)
