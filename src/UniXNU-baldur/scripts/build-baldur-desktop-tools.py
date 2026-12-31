#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Builds the tablet's desktop tools into an addon tree: baldur-rotated (landscape), baldur-osk (on-screen keyboard) and Y700.app (their
menu bar item), ad hoc signed with 4 KiB code pages, and the LaunchAgents that start them. usage: build-baldur-desktop-tools.py --out DIR
DIR/bin -> /private/var/ngpu/bin, DIR/Library -> /Library, DIR/Applications -> /Applications (build-baldur-boot-runtime.py)."""
import argparse
import os
import plistlib
import shutil
import re
import subprocess
import sys
from pathlib import Path

DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
SOURCE = DEVICE / 'package/BaldurDesktop'
DISPLAY = f'-I{DEVICE / "package/BaldurGopDisplay"}'       # PanelLiftMessage.h, shared with the kernel


def build(sources, output, identifier, frameworks, extra=(), entitlements=None):
    sdk = subprocess.run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], check=True, capture_output=True, text=True).stdout.strip()
    output.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(['xcrun', 'clang', '-target', 'arm64e-apple-macos14.0', '-isysroot', sdk, '-O2', '-Wall', '-Wextra', '-Werror',
                    '-fobjc-arc', '-fblocks', '-Wl,-segalign,0x1000', f'-I{SOURCE}', *extra, *map(str, sources), '-o', str(output),
                    *(word for name in frameworks for word in ('-framework', name))], check=True)
    output.chmod(0o755)
    sign = ['codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier', identifier]
    if entitlements:
        sign += ['--entitlements', str(entitlements)]
    # An app is signed as a whole (its Info.plist belongs to the signature), a tool by itself.
    subprocess.run([*sign, str(output.parents[2] if output.parent.name == 'MacOS' else output)], check=True)


def agent(out, label, program):
    path = out / 'Library/LaunchAgents' / f'{label}.plist'
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(plistlib.dumps({'Label': label, 'ProgramArguments': [program], 'LimitLoadToSessionType': ['Aqua'], 'RunAtLoad': True,
                                     'KeepAlive': {'SuccessfulExit': False}, 'ThrottleInterval': 10,
                                     'ProcessType': 'Interactive'}))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    out = parser.parse_args().out
    shutil.rmtree(out, ignore_errors=True)
    build([SOURCE / 'rotate/baldur-rotated.m'], out / 'bin/baldur-rotated', 'org.baldur.rotated',
          ('Foundation', 'CoreFoundation', 'CoreGraphics', 'IOKit'))
    build([SOURCE / 'osk' / name for name in ('baldur-osk.m', 'BaldurKeys.m', 'BaldurLift.m', 'BaldurLock.m', 'BaldurPinyin.m', 'BaldurRoom.m')], out / 'bin/baldur-osk', 'org.baldur.osk',
          ('Foundation', 'CoreFoundation', 'IOKit', 'AppKit', 'ApplicationServices', 'Carbon', 'QuartzCore'),
          (f'-I{SOURCE / "osk"}', DISPLAY), SOURCE / 'osk/entitlements.plist')
    build([SOURCE / 'pace/baldur-smooth.m'], out / 'bin/baldur-smooth', 'org.baldur.smooth', ('AppKit', 'Foundation', 'CoreGraphics'))
    build([SOURCE / 'mouse/baldur-mousedrag.m'], out / 'bin/baldur-mousedrag', 'org.baldur.mousedrag', ('AppKit', 'Foundation', 'CoreGraphics', 'CoreVideo'))
    build([SOURCE / 'pace/baldur-steps.m'], out / 'bin/baldur-steps', 'org.baldur.steps',
          ('Foundation', 'Metal', 'CoreImage', 'CoreVideo', 'IOSurface', 'ImageIO', 'CoreGraphics'))
    build([SOURCE / 'screens/baldur-screens.m'], out / 'bin/baldur-screens', 'org.baldur.screens', ('AppKit', 'Foundation', 'ApplicationServices', 'CoreGraphics'),
          entitlements=SOURCE / 'screens/entitlements.plist')
    build([SOURCE / 'record/baldur-record.m'], out / 'bin/baldur-record', 'org.baldur.record', ('AVFoundation', 'AppKit', 'Foundation', 'CoreMedia', 'CoreGraphics'),
          entitlements=SOURCE / 'record/entitlements.plist')
    build([SOURCE / 'gl/baldur-gl-test.c'], out / 'bin/baldur-gl-test', 'org.baldur.gl-test', ('OpenGL', 'IOSurface', 'IOKit', 'CoreFoundation'))
    build([SOURCE / 'gl/baldur-gl-window.m'], out / 'bin/baldur-gl-window', 'org.baldur.gl-window', ('AppKit', 'Foundation', 'OpenGL'))
    build([SOURCE / 'memory/baldur-membench.c'], out / 'bin/baldur-membench', 'org.baldur.membench', ())
    build([SOURCE / 'readback/baldur-readback.m'], out / 'bin/baldur-readback', 'org.baldur.readback', ('Foundation', 'Metal', 'IOSurface', 'CoreGraphics', 'ImageIO'))
    build([SOURCE / 'disk/baldur-diskbench.c'], out / 'bin/baldur-diskbench', 'org.baldur.diskbench', ())
    build([SOURCE / 'threads/baldur-threads.c'], out / 'bin/baldur-threads', 'org.baldur.threads', ())
    build([SOURCE / 'threads/baldur-watch.c'], out / 'bin/baldur-watch', 'org.baldur.watch', ())
    build([SOURCE / 'pace/baldur-night.m'], out / 'bin/baldur-night', 'org.baldur.night', ('Foundation',))
    bench = DEVICE / 'package/BaldurWorkbench'
    build([bench / name for name in ('baldur-workbench.m', 'WorkGpu.m', 'WorkPicture.m', 'WorkFilm.m')], out / 'bin/baldur-workbench', 'org.baldur.workbench',
          ('Foundation', 'Metal', 'MetalPerformanceShaders', 'CoreImage', 'CoreGraphics', 'CoreML', 'Vision', 'AVFoundation', 'CoreMedia', 'CoreVideo', 'VideoToolbox', 'IOKit'))
    location = DEVICE / 'package/BaldurLocation/userland'
    build([location / 'baldur-location.m'], out / 'bin/baldur-location', 'org.baldur.location', ('Foundation', 'CoreLocation'),
          entitlements=location / 'entitlements.plist')
    contents = out / 'Applications/Y700.app/Contents'
    contents.mkdir(parents=True)
    version = re.search(r'#define BALDUR_VERSION "([0-9.]+)"', (SOURCE / 'menu/MenuIcons.h').read_text()).group(1)
    (contents / 'Info.plist').write_bytes(plistlib.dumps({
        'CFBundleExecutable': 'Y700', 'CFBundleIdentifier': 'org.baldur.menu', 'CFBundleName': 'Y700', 'CFBundlePackageType': 'APPL',
        'CFBundleInfoDictionaryVersion': '6.0', 'CFBundleShortVersionString': version, 'CFBundleVersion': version,
        'LSMinimumSystemVersion': '14.0', 'LSUIElement': True, 'NSHighResolutionCapable': True}))
    build([SOURCE / 'menu/BaldurMenu.m'], contents / 'MacOS/Y700', 'org.baldur.menu', ('AppKit', 'Foundation', 'CoreFoundation', 'CoreGraphics', 'ColorSync', 'IOKit'),
          (DISPLAY,))
    agent(out, 'org.baldur.rotated', '/private/var/ngpu/bin/baldur-rotated')
    agent(out, 'org.baldur.osk', '/private/var/ngpu/bin/baldur-osk')
    agent(out, 'org.baldur.menu', '/Applications/Y700.app/Contents/MacOS/Y700')
    subprocess.run([sys.executable, str(DEVICE / 'package/BaldurBluetooth/userland/build.py'), '--out', str(out)], check=True)
    subprocess.run([sys.executable, str(DEVICE / 'package/BaldurVideo/userland/build.py'), '--out', str(out)], check=True)
    print('desktop tools:', ', '.join(str(p.relative_to(out)) for p in sorted(out.rglob('*')) if p.is_file()))


if __name__ == '__main__':
    main()
