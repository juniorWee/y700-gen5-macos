#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Puts Bluetooth's user space files into an addon tree laid out as build-baldur-desktop-tools.py's: DIR/bin -> /private/var/ngpu/bin,
DIR/Library -> /Library. Nothing is compiled or signed: macOS's own bluetoothd, BlueTool and setup assistant do the work. The job in it runs
once at every start of macOS and leaves what the daemons find when the driver has them started again.
usage: build.py --out DIR (an existing tree is added to)"""
import argparse
import plistlib
import shutil
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOOLS = ('baldur-bt-pair', 'baldur-bt-status')
# A HID report map may be as long as an attribute gets, 512 bytes; keyboards with a touchpad have longer ones and send them in full only
# when the MTU is not above that (onepluspad-2pro-macos, issue 287; the stock value is 527).
GATT_MTU = 512
# Asked by bluetoothd to boot a UART controller, BlueTool looks for newer firmware for the flash chip of a Mac's Broadcom controller. It has
# none for ours, answers 10 to the first request, and bluetoothd ends itself and is started again before it goes on. With this (empty) file
# it answers 0 at once. Read in the code of 26C5035r's BlueTool, not tried; without the file it only takes longer.
SKIP = '/private/etc/bluetool/SkipBluetoothAutomaticFirmwareUpdate'
SETUP = (f'/bin/mkdir -p {SKIP.rpartition("/")[0]} && : > {SKIP}; '
         f'exec /usr/bin/defaults write /Library/Preferences/com.apple.MobileBluetooth.debug GATT -dict-add MTU -int {GATT_MTU}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    out = parser.parse_args().out
    for name in TOOLS:
        target = out / 'bin' / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(HERE / name, target)
        target.chmod(0o755)
    label = 'org.unixnu.baldur-bluetooth'
    job = out / 'Library/LaunchDaemons' / f'{label}.plist'
    job.parent.mkdir(parents=True, exist_ok=True)
    job.write_bytes(plistlib.dumps({'Label': label, 'RunAtLoad': True, 'ProgramArguments': ['/bin/sh', '-c', SETUP]}))
    job.chmod(0o644)
    print('Bluetooth user space:', ', '.join([f'bin/{name}' for name in TOOLS] + [str(job.relative_to(out))]))


if __name__ == '__main__':
    main()
