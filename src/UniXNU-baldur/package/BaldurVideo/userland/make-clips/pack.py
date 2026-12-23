# SPDX-License-Identifier: BSD-2-Clause-Patent
# clips.json (from make.html) into the files baldur-video-test reads: binary property lists with the decoder's configuration, pictures and check sums.
import base64, json, plistlib, sys
from pathlib import Path
def leb(data, at):
    value = shift = 0
    while True:
        b = data[at]; at += 1; value |= (b & 127) << shift; shift += 7
        if not b & 128: return value, at
def sequence(data):            # the sequence header OBU of an AV1 key picture
    at = 0
    while at < len(data):
        head, begin = data[at], at; at += 1 + (head >> 2 & 1)
        size, at = leb(data, at) if head & 2 else (len(data) - at, at)
        if head >> 3 & 15 == 1: return data[begin:at + size]
        at += size
    raise SystemExit('no sequence header')
for c in json.load(open(sys.argv[1])):
    frames = [base64.b64decode(f['d']) for f in c['frames']]
    assert not c['error'] and len(frames) == len(c['sums'])
    if c['codec'].startswith('vp09'):
        kind, atom = 'vp09', 'vpcC'; _, profile, level, depth = c['codec'].split('.')
        config = bytes([1, 0, 0, 0, int(profile), int(level), int(depth) << 4 | 1 << 1, 1, 1, 1, 0, 0])
    else:
        kind, atom = 'av01', 'av1C'; level = int(c['codec'].split('.')[2][:2])
        config = bytes([0x81, 0 << 5 | level, 0b00001100, 0]) + sequence(frames[0])
    out = Path(sys.argv[2]) / (c['name'] + '.clip')
    out.write_bytes(plistlib.dumps({'codec': kind, 'atom': atom, 'config': config, 'width': c['w'], 'height': c['h'], 'pictures': frames, 'keys': [f['key'] for f in c['frames']], 'full': kind == 'av01',      # the browser's AV1 encoder writes full range
                                   
                                    'sums': [bytes.fromhex(s) for s in c['sums']]}, fmt=plistlib.FMT_BINARY))
    print(out.name, out.stat().st_size, config.hex())
