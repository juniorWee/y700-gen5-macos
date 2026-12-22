#!/usr/bin/env python3
"""Turn a mounted macOS Data volume (tools/pull-data.sh) into a .logarchive of its last boot.
Usage: make-logarchive.py MOUNTPOINT OUT.logarchive ; then: /usr/bin/log show --archive OUT.logarchive --style compact --info --debug"""
import datetime, pathlib, plistlib, shutil, struct, subprocess, sys, uuid
mnt, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
db = mnt / 'private/var/db'
if out.exists(): shutil.rmtree(out)
out.mkdir(parents=True)
for sub in ('diagnostics', 'uuidtext'):
    subprocess.run(['cp', '-R', f'{db/sub}/.', str(out)], check=False, stderr=subprocess.DEVNULL)
boot = wall = None
for f in sorted((out / 'timesync').glob('*.timesync')):
    d = f.read_bytes(); at = 0
    while at + 48 <= len(d):
        sig = struct.unpack_from('<H', d, at)[0]
        if sig == 0xbbb0:
            size = struct.unpack_from('<H', d, at + 2)[0]
            boot = uuid.UUID(bytes=d[at+8:at+24]); wall = struct.unpack_from('<q', d, at + 32)[0]; at += size or 48
        else: at += 32
print('last boot', str(boot).upper(), 'wall', datetime.datetime.fromtimestamp(wall / 1e9))
for sub in ('Persist', 'Special', 'Signpost', 'HighVolume'):
    for f in (out / sub).glob('*.tracev3'):
        with open(f, 'rb') as h: h.seek(0x90); same = h.read(16) == boot.bytes
        if not same: f.unlink()
B = str(boot).upper()
ref = {'ContinuousTime': 0, 'UUID': B, 'WallTime': wall}
src = plistlib.loads((out / 'version.plist').read_bytes())
info = {'OSArchiveVersion': 5, 'ArchiveIdentifier': str(uuid.uuid4()).upper(), 'SourceIdentifier': src.get('Identifier', ''),
        'EndTimeRef': {'ContinuousTime': 2**42, 'UUID': B, 'WallTime': wall + 7200 * 10**9}}
for k in ('Persist', 'Special', 'Live'): info[k + 'Metadata'] = {'OldestTimeRef': dict(ref)}
(out / 'Info.plist').write_bytes(plistlib.dumps(info))
