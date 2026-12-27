#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Make the public copy of this lab: export-repo.py DEST

Copies only what is listed here, drops what belongs to one tablet or to somebody else, and then looks for private values (read from local/ and from
the attached tablet, never shown). Exits with an error when it finds one. DEST keeps its .git folder.
"""
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

LAB = Path(__file__).resolve().parents[1]
BOARD = LAB / 'src/UniXNU-baldur'
SKIP_NAMES = {'.DS_Store', '__pycache__', '.cache', '.git'}
# Not finished, or only of use for the iPadOS port of the sister tablet this board repository started from.
SKIP_BOARD = ('package/.gitkeep', 'firmware/mu-silicium/make-binaries-wuji.py')
BOARD_FILES = ['board.toml', 'feeds.toml', 'unixnu.lock', 'upstream.lock.json', 'local.toml.example', '.gitignore',
               'tools/pinned-extents-header.py', 'dts/baldur.dts', 'scripts/run-host-tests.sh',
               'scripts/baldur_archive_util.py', 'scripts/baldur_hid_abi.py', 'scripts/baldur_light_abi.py', 'scripts/legacy-display-26C5035r.json', 'scripts/net-ether-26C5035r.json']
BOARD_TREES = ['package', 'configs', 'firmware', 'soc', 'patches/unixnu', 'tests/ufs']
TOOLS_SKIP = {'pinfile'}
DOCS_SKIP = {'driver-port-brief.md'}
# Being written: not in board.toml yet, so nobody could build them (names of folders in package/).
UNFINISHED = set()


def copy(source: Path, target: Path):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)
    target.chmod(0o755 if os.access(source, os.X_OK) or source.suffix == '.sh' else 0o644)


def tree(source: Path, target: Path, skip=()):
    for path in sorted(source.rglob('*')):
        relative = path.relative_to(source)
        if path.is_file() and not SKIP_NAMES & set(relative.parts) and not any(str(path.relative_to(LAB)).startswith(s) for s in skip):
            copy(path, target / relative)


def edit(path: Path, pattern: str, new: str, count=1):
    text = path.read_text()
    text, done = re.subn(pattern, new, text)
    if done < count:
        sys.exit(f'{path}: nothing matches {pattern!r}')
    path.write_text(text)


def board(out: Path):
    for name in BOARD_FILES:
        copy(BOARD / name, out / name)
    for name in BOARD_TREES:
        tree(BOARD / name, out / name, [f'src/UniXNU-baldur/{s}' for s in (*SKIP_BOARD, *(f'package/{u}/' for u in UNFINISHED))])
    for path in BOARD.glob('scripts/build-baldur-*.py'):
        if path.stem.removeprefix('build-') not in {'baldur-' + u.removeprefix('Baldur').lower() for u in UNFINISHED}:
            copy(path, out / 'scripts' / path.name)
    for path in BOARD.glob('scripts/fit-*.py'):
        copy(path, out / 'scripts' / path.name)
    series = BOARD / 'patches/xnu-12377/series'
    copy(series, out / 'patches/xnu-12377/series')
    for line in series.read_text().splitlines():
        if line.strip() and not line.startswith('#'):
            copy(series.parent / line.strip(), out / 'patches/xnu-12377' / line.strip())
    # While an image is built, this tablet's own numbers stand here (board-identity.sh).
    edit(out / 'board.toml', r'(?m)^serial-number = ".*"$', 'serial-number = "DLXWUJI00001"')
    edit(out / 'board.toml', r'(?m)^mlb-serial-number = ".*"$', 'mlb-serial-number = "DLX00000000WUJI01"')
    # The working copy's line belongs to the last test; this one is for a tablet somebody sits at.
    edit(out / 'board.toml', r'(?m)^baldur-boot-args = ".*"$',
         'baldur-boot-args = "baldur-gpu=2 iceland-gpu-perf=14 iceland-gpu-dcvs-min=5 iceland-gpu-dcvs-max=18 baldur-clock=2 baldur-backlight=2 baldur-battery=2 '
         'baldur-buttons=2 baldur-poweroff=2 baldur-syscfg=2 baldur-thermal=2 baldur-usb=2 baldur-bt=2 vmm-hide=adid,akd,corebrightnessd,apsd,identityservicesd,'
         'imagent,AirPlayXPCHelper,AirPlayUIAgent,sharingd,rapportd,ControlCenter,wifip2pd,Weather,WeatherWidget,bluetoothd,BlueTool,AppleIDSettings,accountsd,appleaccountd,cdpd '
         'baldur-wifi=2 baldur-awdl=1 awdl=1 baldur-audio=2 baldur-sensors=2 baldur-dp=2 baldur-haptics=2 baldur-charge=2 baldur-sd=1 baldur-light=2 baldur-portrait=1 baldur-video=2 baldur-mic=2 baldur-gpurecover=2 baldur-drivers=8 baldur-drivers-gap=2 baldur-camera=2 baldur-shots=0"')


def upstream_patch(repo: Path, target: Path, base: str, leave_out=()):
    git = ['git', '-C', str(repo)]
    new = [n for n in subprocess.run([*git, 'ls-files', '-o', '--exclude-standard'], check=True, capture_output=True, text=True).stdout.split('\n')
           if n and n not in leave_out]
    text = subprocess.run([*git, 'diff', '--', '.'], check=True, capture_output=True, text=True).stdout
    for name in new:
        text += subprocess.run([*git, 'diff', '--no-index', '--', '/dev/null', name], capture_output=True, text=True).stdout
    commit = subprocess.run([*git, 'rev-parse', 'HEAD'], check=True, capture_output=True, text=True).stdout.strip()
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(f'Changes to {base} at {commit}\n\n{text}')


def private_values():
    values = {}
    chip = (LAB / 'local/unique_chip_id').read_text().strip()
    values['chip id'] = [chip]
    try:
        number = int(chip, 0)
        values['chip id'] += [f'{number:x}', str(number)]
    except ValueError:
        pass
    identity = LAB / 'local/identity'
    values['serial numbers'] = identity.read_text().split() if identity.is_file() else []
    account = json.loads((LAB / 'local/autologin.json').read_text())
    values['login password'] = [account['password']]
    values['clock'] = [str(v) for v in json.loads((LAB / 'local/clock/rtc-offset.json').read_text()).values() if isinstance(v, int) and v > 10**8]
    values['this Mac'] = [os.environ.get('USER', ''), subprocess.run(['scutil', '--get', 'LocalHostName'], capture_output=True, text=True).stdout.strip()]
    values['mail'] = [subprocess.run(['git', 'config', '--global', 'user.email'], capture_output=True, text=True).stdout.strip()]
    values['name'] = [subprocess.run(['git', 'config', '--global', 'user.name'], capture_output=True, text=True).stdout.strip()]
    for prop in ('ro.serialno', 'ro.boot.serialno', 'ro.boot.wifimacaddr', 'ro.boot.btmacaddr'):
        try:
            answer = subprocess.run(['adb', 'shell', '-n', 'getprop', prop], capture_output=True, text=True, timeout=8).stdout.strip()
        except (OSError, subprocess.TimeoutExpired):
            answer = ''
        values[f'tablet {prop}'] = [answer]
    return {k: [x for x in v if len(x) > 4] for k, v in values.items()}


def check(out: Path):
    values, bad = private_values(), []
    firmware = {p.read_bytes()[:64] for d in (LAB / 'local').glob('*-fw') for p in d.rglob('*') if p.is_file() and p.stat().st_size > 256}
    files = [p for p in out.rglob('*') if p.is_file() and '.git' not in p.relative_to(out).parts]
    for path in files:
        data = path.read_bytes()
        low = data.lower()
        for name, forms in values.items():
            if any(form.lower().encode() in low for form in forms):
                bad.append(f'{path.relative_to(out)}: {name}')
        if data[:64] in firmware or data[:4] in (b'\x7fELF', b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe'):
            bad.append(f'{path.relative_to(out)}: a program or firmware file')
        if re.search(rb'BEGIN [A-Z ]*PRIVATE KEY|ghp_[A-Za-z0-9]{20}|/Users/(?!unixnu/)[a-z]', data):
            bad.append(f'{path.relative_to(out)}: a key, a token or a home folder')
    print(f'{len(files)} files, {sum(p.stat().st_size for p in files) / 1e6:.1f} MB; looked for: ' + ', '.join(k for k, v in values.items() if v))
    if bad:
        sys.exit('NOT FIT TO PUBLISH:\n' + '\n'.join(bad))
    print('nothing private found')


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = Path(sys.argv[1]).resolve()
    out.mkdir(parents=True, exist_ok=True)
    for entry in out.iterdir():
        if entry.name != '.git':
            shutil.rmtree(entry) if entry.is_dir() else entry.unlink()
    tree(LAB / 'publish-src', out)                       # README, LICENSE, pictures
    board(out / 'src/UniXNU-baldur')
    for path in (LAB / 'tools').iterdir():
        if path.is_file() and path.name not in TOOLS_SKIP:
            copy(path, out / 'tools' / path.name)
    for path in (LAB / 'docs').glob('*.md'):
        if path.name not in DOCS_SKIP | {f'baldur-{u.removeprefix("Baldur").lower()}.md' for u in UNFINISHED}:
            copy(path, out / 'docs' / path.name)
    for name in ('build-m3-image.sh', 'build-m3-payload.sh', 'build-nm-bundle.sh', 'driver-env.sh'):
        path = out / 'tools' / name
        path.write_text(''.join(line for line in path.read_text().splitlines(True) if '127.0.0.1:7890' not in line))
    for path in (LAB / 'patches/nm').glob('*.patch'):
        copy(path, out / 'patches/nm' / path.name)
    for path in (LAB / 'patches/nmp3').glob('*.patch'):   # our patches on the nm-a840-p3 branch (0008 profiler words, 0009 capture wait)
        copy(path, out / 'patches/nmp3' / path.name)
    for sub in ('nmp3v', 'nmshader', 'nmshader/mesa', 'nmgmem', 'nmdayg'):   # nmdayg: the everyday series with the rule by the record (0010 to 0014)   # nmgmem: nmp3v + 0015, tile memory only for passes that draw much   # the profiler series with per-draw timings (0013, 0014); the fewer-compiles series (0009, mesa 0023)
        for path in (LAB / 'patches' / sub).glob('*.patch'):
            copy(path, out / 'patches' / sub / path.name)
    # Written, but in no image: for people who want to go on from there.
    drivers = LAB / 'work/drivers'
    copy(drivers / 'platform/0114-baldur-shutdown.patch', out / 'experiments/kernel/baldur-shutdown.patch')
    copy(drivers / 'usb/iokit-usb-ports-stay-on.patch', out / 'experiments/kernel/iokit-usb-ports-stay-on.patch')
    tree(drivers / 'platform/host', out / 'experiments/platform-tests', ['work/drivers/platform/host/build/'])
    edit(out / 'experiments/platform-tests/run.sh', re.escape('$H/../../../../src'), '$H/../../src')
    tree(drivers / 'sleep/public', out / 'experiments/sleep-test')
    tree(drivers / 'opengl/tests', out / 'experiments/opengl-rig')
    edit(out / 'experiments/opengl-rig/rig.sh', re.escape('$here/../../../..'), '$here/../..')
    tree(drivers / 'gpuhang/tests', out / 'experiments/gpuhang-tests', ['work/drivers/gpuhang/tests/build/'])   # the hang rule's host tests (performance.md)
    tree(drivers / 'securetoken/tests', out / 'experiments/securetoken-tests', ['work/drivers/securetoken/tests/build/', 'work/drivers/securetoken/tests/compile.sh'])
    edit(out / 'experiments/securetoken-tests/test_securetoken.py', re.escape('here.parents[3]'), 'here.parents[1]')
    # PinnedExtentsTable.h says where the macOS file lies on ONE tablet's flash: with another tablet's table the driver would write into foreign data.
    upstream_patch(LAB / 'src/ShengUfs', out / 'patches/ShengUfs.patch', 'https://github.com/UniXNU/ShengUfs', {'PinnedExtentsTable.h'})
    check(out)


if __name__ == '__main__':
    main()
