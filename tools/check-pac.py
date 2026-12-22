#!/usr/bin/env python3
"""Find objects whose C function pointers are signed without the type (compiled without -mkernel). XNU and every C++ object sign and check
them with the type, so the first call across such a border is a PAC failure panic (m3-log18, Adreno 840).
usage: check-pac.py ARCHIVE...     exit code 1 when something is found
Counts per object: paciza/blraaz/braaz (sign or call with discriminator 0) and authenticated pointers in data with diversity 0, key IA."""
import re, struct, subprocess, sys, tempfile
from pathlib import Path

def zero_data_pointers(data):
    """ARM64_RELOC_AUTHENTICATED_POINTER (type 11): the pointer word holds addend, diversity (bits 32-47), address diversity (48), key (49-50)."""
    if struct.unpack_from('<I', data)[0] != 0xfeedfacf: return 0
    n, off, count = struct.unpack_from('<I', data, 16)[0], 32, 0
    for _ in range(n):
        cmd, size = struct.unpack_from('<2I', data, off)
        if cmd == 0x19:
            for i in range(struct.unpack_from('<I', data, off + 64)[0]):
                at = off + 72 + 80 * i
                fileoff, _, reloff, nreloc = struct.unpack_from('<4I', data, at + 48)
                for r in range(nreloc):
                    address, info = struct.unpack_from('<iI', data, reloff + 8 * r)
                    if info >> 28 != 11: continue
                    word = struct.unpack_from('<Q', data, fileoff + address)[0]
                    if not (word >> 32) & 0xffff and not (word >> 48) & 1 and (word >> 49) & 3 == 0: count += 1
        off += size
    return count

bad = 0
for name in sys.argv[1:]:
    archive = Path(name).resolve()
    with tempfile.TemporaryDirectory() as tmp:
        members = [m for m in subprocess.run(['ar', '-t', archive], capture_output=True, text=True, check=True).stdout.splitlines() if not m.startswith('__.SYMDEF')]
        if len(set(members)) != len(members): print(f'{archive.name}: members with the same name, only the last of each is checked')
        subprocess.run(['ar', '-x', archive], cwd=tmp, check=True)
        found = []
        for m in sorted(set(members)):
            p = Path(tmp, m); p.chmod(0o600)
            text = subprocess.run(['xcrun', 'llvm-objdump', '-d', p], capture_output=True, text=True).stdout
            code = len(re.findall(r'\t(?:paciza|blraaz|braaz)\b', text)); words = zero_data_pointers(p.read_bytes())
            if code or words: found.append(f'    {m}: code {code}, data {words}')
        print(f'{archive.name}: {len(set(members))} objects, {len(found)} with untyped function pointers'); print('\n'.join(found), end='\n' if found else '')
        bad += len(found)
sys.exit(1 if bad else 0)
