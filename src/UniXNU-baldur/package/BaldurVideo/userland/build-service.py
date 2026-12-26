#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Builds BaldurVideoService.bundle, the VideoToolbox plug-in through which programs in a sandbox reach the hardware decoder (service/). It goes into the
addon as video/BaldurVideoService.bundle -> /private/var/ngpu/video, which the kernel shows in /System/Library/Video/Plug-Ins.
usage: build-service.py --out DIR [--host] (DIR/BaldurVideoService.bundle; --host: for this Mac, to test the factory)"""
import argparse
import plistlib
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PACKAGE = HERE.parent
NAME, FACTORY, IDENTIFIER = 'BaldurVideoService', 'BaldurVideoServiceCreateInstance', 'org.baldur.video.service'
# Above Apple's software decoders and below the 400 of the kernel's own entries: a program that may open the driver keeps doing so itself.
RATING = 300


def run(*words, **more):
    return subprocess.run([str(w) for w in words], check=True, **more)


def inventory():
    """What the kernel's driver tells VideoToolbox, made by the driver's own code."""
    with tempfile.TemporaryDirectory() as work:
        tool = Path(work) / 'inventory'
        run('xcrun', 'clang++', '-std=c++17', '-O1', '-w', f'-I{PACKAGE}', f'-I{PACKAGE / "vt"}', f'-I{PACKAGE / "support"}', HERE / 'service/inventory.cpp', '-o', tool)
        return plistlib.loads(run(tool, capture_output=True).stdout)


def info(entries):
    named = dict(re.findall(r"case '(\w{4})': name = CFSTR\(\"paravirtualized:([\w.]+)\"\)", (HERE / f'service/{NAME}.c').read_text()))
    known = {item['Entry']['VTCodecType'][0]: item['Entry']['CMClassImplementationID'] for item in entries}
    if named != known:
        raise SystemExit(f'the plug-in asks for {named}, the driver offers {known}')
    # Keys as in Apple's AppleVideoDecoder.bundle, without VTAllowSandboxedDecode: VTDecoderXPCService takes its absence for yes.
    return {
        'CFBundleDevelopmentRegion': 'en', 'CFBundleExecutable': NAME, 'CFBundleIdentifier': IDENTIFIER, 'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleName': NAME, 'CFBundlePackageType': 'BNDL', 'CFBundleShortVersionString': '1.0', 'CFBundleSupportedPlatforms': ['MacOSX'],
        'CFBundleVersion': '1', 'LSMinimumSystemVersion': '14.0',
        'CMClassImplementations': [{
            'CMClassID': 'com.apple.videotoolbox.videodecoder',
            'CMClassImplementationID': f'{IDENTIFIER}.{item["Codec"]}',
            'CMClassImplementationName': item['Entry']['CMClassImplementationName'] + ' service',
            'CMClassImplementationVersion': 1,
            'CMExecutableArchitectures': ['arm64e'],
            'CMFactoryFunction': FACTORY,
            'CMMatchingInfo': {'VTCodecType': item['Entry']['VTCodecType'], 'VTDecoderCapabilities': item['Entry']['VTDecoderCapabilities'],
                               'VTIsHardwareAccelerated': True, 'VTRating': RATING},
        } for item in entries],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--host', action='store_true')
    options = parser.parse_args()
    bundle = options.out / f'{NAME}.bundle'
    shutil.rmtree(bundle, ignore_errors=True)
    binary = bundle / 'Contents/MacOS' / NAME
    binary.parent.mkdir(parents=True)
    (bundle / 'Contents/Info.plist').write_bytes(plistlib.dumps(info(inventory())))
    sdk = run('xcrun', '--sdk', 'macosx', '--show-sdk-path', capture_output=True, text=True).stdout.strip()
    target, pages = ('arm64-apple-macos14.0', []) if options.host else ('arm64e-apple-macos14.0', ['-Wl,-segalign,0x1000'])
    run('xcrun', 'clang', '-target', target, '-isysroot', sdk, '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-four-char-constants', '-fvisibility=hidden', *pages, '-bundle',
        HERE / f'service/{NAME}.c', '-framework', 'VideoToolbox', '-framework', 'CoreFoundation', '-o', binary)
    binary.chmod(0o755)
    run('codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier', IDENTIFIER, bundle)
    run('codesign', '--verify', '--strict', bundle)
    print('decoder plug-in:', bundle)


if __name__ == '__main__':
    main()
