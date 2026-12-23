#!/usr/bin/env python3
"""Unpack the payload embedded in boot.img and look for byte strings, also inside the files of the user-space add-ons (zlib, make-gpu-addon.py). usage: check-image.py BOOT_IMG PAYLOAD_IMG TIANOCOMPRESS STRING..."""
import hashlib, os, re, struct, subprocess, sys, tempfile, zlib
boot, payload, tool, *want = sys.argv[1:]
x = zlib.decompressobj(31).decompress(open(boot, 'rb').read()[4096:])
at = -1
while True:
    at = x.find(b'UNXNFAT1', at + 1)
    if at < 0: sys.exit('no packed payload in boot.img')
    _, size, chunk, count = struct.unpack_from('<8sQII', x, at)
    if chunk == 1 << 20 and count == (size + chunk - 1) // chunk: break
out = []
with tempfile.TemporaryDirectory() as d:
    a, b = d + '/a', d + '/b'
    for i in range(count):
        o, n = struct.unpack_from('<II', x, at + 24 + 8 * i)
        open(a, 'wb').write(x[at + o:at + o + n])
        subprocess.run([tool, '-d', '--uefi', '-q', '-o', b, a], check=True, capture_output=True)
        out.append(open(b, 'rb').read())
p = b''.join(out)
ref = open(payload, 'rb').read()
print('embedded payload', len(p), 'identical to payload.img:', hashlib.sha256(p).digest() == hashlib.sha256(ref).digest())
files = []
for m in re.finditer(rb'\x78\xda', p):
    z = zlib.decompressobj()
    try:
        if len(z.decompress(p[m.start():m.start() + 65536], 256)) < 256: continue
        z = zlib.decompressobj()
        body = z.decompress(p[m.start():m.start() + (64 << 20)])
    except zlib.error:
        continue
    if z.eof and len(body) >= 1024: files.append(body)
print(len(files), 'packed files')
for w in want: print(p.count(w.encode()), 'x plain,', sum(f.count(w.encode()) for f in files), 'x in packed files:', w)
