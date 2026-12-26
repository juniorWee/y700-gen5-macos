#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The decoder plug-in for programs in a sandbox (userland/service): what its Info.plist must say, and its factory on this Mac, where no decoder has
the names it asks for: it must say so and not give another one. After yzddmr6/onepluspad-2pro-macos userland/video-service/tests."""
import ctypes
import plistlib
import runpy
import subprocess
import sys
import tempfile
from pathlib import Path

PACKAGE = Path(__file__).resolve().parents[1]
BUILD = runpy.run_path(str(PACKAGE / 'userland/build-service.py'))
NOT_FOUND = -12906      # kVTCouldNotFindVideoDecoderErr


def code(name):
    return int.from_bytes(name.encode(), 'big')


def main():
    driver = BUILD['inventory']()
    with tempfile.TemporaryDirectory() as work:
        subprocess.run([sys.executable, PACKAGE / 'userland/build-service.py', '--out', work, '--host'], check=True, capture_output=True)
        bundle = Path(work) / 'BaldurVideoService.bundle'
        info = plistlib.loads((bundle / 'Contents/Info.plist').read_bytes())
        entries = info['CMClassImplementations']
        assert [e['CMMatchingInfo']['VTCodecType'] for e in entries] == [['avc1'], ['hvc1'], ['vp09'], ['av01']] and len(driver) == 4
        for entry, item in zip(entries, driver):
            match, kernel = entry['CMMatchingInfo'], item['Entry']
            assert match['VTDecoderCapabilities'] == kernel['VTDecoderCapabilities'] and match['VTIsHardwareAccelerated'] is True
            assert match['VTRating'] < kernel['VTRating']           # a program that may open the driver keeps doing so itself
            # VTDecoderXPCService leaves out an entry whose VTAllowSandboxedDecode is false, and CMDependencies can hide one.
            assert 'VTAllowSandboxedDecode' not in match and 'CMDependencies' not in entry
        factory = getattr(ctypes.CDLL(str(bundle / 'Contents/MacOS/BaldurVideoService')), entries[0]['CMFactoryFunction'])
        factory.argtypes, factory.restype = (ctypes.c_uint32, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)), ctypes.c_int32
        for name in ('avc1', 'hvc1', 'vp09', 'av01', 'ap4h'):
            made = ctypes.c_void_p()
            status = factory(code(name), None, ctypes.byref(made))
            assert status == NOT_FOUND and not made.value, (name, status, made.value)
    print('service_host: Info.plist from the driver\'s list, factory refuses what is not there: PASS')


if __name__ == '__main__':
    main()
