#!/usr/bin/env python3
"""Compiles the two edited driver files with the kernel's own flags, into build/compile here. Nothing in src/ is written, no firmware is opened."""
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

here = Path(__file__).resolve().parents[1]
lab = here.parents[2]
tree = lab / 'src/UniXNU/out/baldur/macos-27.3-26C5035r/baldur_macos/tree'
work = here / 'build/compile'
shutil.rmtree(work, ignore_errors=True)
device = work / 'device'
(device / 'package/adreno840').mkdir(parents=True)
for f in (lab / 'src/UniXNU-baldur/package/adreno840').iterdir():
    if f.name != 'BaldurGpuHang.h':
        (device / 'package/adreno840' / f.name).symlink_to(f)
(device / 'package/adreno840/BaldurGpuHang.h').symlink_to(here / 'b/package/adreno840/BaldurGpuHang.h')
source = (here / 'b/scripts/build-baldur-adreno840.py').read_text()
first, second = '    # 1. ', '    # 2. Compile upstream'
assert source.count(first) == 1 and source.count(second) == 1
source = source[:source.index(first)] + '    objects = []\n' + source[source.index(second):]
end = "    # 4. Build staged AGXAccelerator"
assert source.count(end) == 1
source = source[:source.index(end)] + "    return\n" + source[source.index(end):]
os.environ.pop('SDKROOT', None)      # /usr/bin/python3 sets the Mac's
os.environ.update(BALDUR_GPU_OUT=str(work / 'out'), UNIXNU_ROOT=str(lab / 'src/UniXNU'))
sys.argv = ['build', '--tree', str(tree), '--device', str(device)]
names = {'__name__': 'driver', '__file__': str(here / 'b/scripts/build-baldur-adreno840.py')}
exec(compile(source, 'build-baldur-adreno840.py', 'exec'), names)
done = []
def run(cmd, **kw):
    target = cmd[cmd.index('-o') + 1]
    if Path(target).name not in ('NativeAdrenoSubmit.o', 'NativeAdrenoPublish.o'):
        return
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.exit(f'{Path(target).name}:\n' + r.stderr[:6000])
    done.append(Path(target).name)
names['run'] = run
names['main']()
assert sorted(done) == ['NativeAdrenoPublish.o', 'NativeAdrenoSubmit.o'], done
print('PASS compiled with the kernel\'s flags:', ', '.join(done))
