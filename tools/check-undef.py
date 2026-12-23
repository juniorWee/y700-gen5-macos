#!/usr/bin/env python3
"""check-undef.py ARCHIVE_OR_OBJECT... : list symbols that neither the kernel tree nor the given archives define.
Also reports symbols that two archives define (strong). Exit 1 when something is missing."""
import glob, os, subprocess, sys
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../src/UniXNU/out/baldur/macos-27.3-26C5035r/baldur_macos')
def nm(path, *flags):
    return subprocess.run(['xcrun', 'nm', '-m', *flags, path], text=True, capture_output=True).stdout.splitlines()
weakref = set()   # weak imports: the kernel link refuses them too when nobody defines them
def scan(path):
    d, w, u = set(), set(), {}
    member = ''
    for line in nm(path):
        if line.endswith(':'): member = line.rstrip(':'); continue
        parts = line.split()
        if line.endswith('.ptrauth'): continue   # signed pointer slots, resolved with their symbol
        if '(undefined)' in line:
            u.setdefault(parts[-1], []).append(member)
            if 'weak' in line: weakref.add(parts[-1])
        elif ' external ' in line: (w if 'weak' in line else d).add(parts[-1] if '(' not in parts[-1] else parts[-1])
    return d, w, u
kernel = set()
for obj in (root + '/tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped', root + '/kernel/kernel.macho'):
    if not os.path.exists(obj): continue
    inside = True   # kernel.macho also lists every Apple extension; the kernel link sees none of those
    for l in nm(obj):
        if l.startswith('Symbols for '): inside = l.startswith('Symbols for com.apple.kernel:')
        elif inside and '(undefined)' not in l and l.split(): kernel.add(l.split()[-1])
given = [os.path.realpath(p) for p in sys.argv[1:]]
others = [p for p in glob.glob(root + '/tree/build/*/*.a') if os.path.realpath(p) not in given]
provided, multi, strong = {}, {}, {}
for p in others + given:
    d, w, _ = scan(p)
    for s in d:
        if s in strong: multi.setdefault(s, {strong[s]}).add(os.path.basename(p))
        strong.setdefault(s, os.path.basename(p))
        provided.setdefault(s, os.path.basename(p))
    for s in w: provided.setdefault(s, os.path.basename(p))
bad = 0
for p in given:
    for s, m in sorted(scan(p)[2].items()):
        if s not in kernel and s not in provided: bad += 1; print('MISSING', '(weak import)' if s in weakref else '', s, 'used by', ', '.join(sorted(set(m)))[:160])
for s, ps in sorted(multi.items()):
    if any(os.path.basename(g) in ps for g in given): print('DUPLICATE', s, sorted(ps))
print(f'{len(given)} checked, {bad} missing')
sys.exit(1 if bad else 0)
