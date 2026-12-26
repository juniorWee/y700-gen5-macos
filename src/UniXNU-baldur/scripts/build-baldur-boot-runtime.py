#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The framework's build-boot-runtime.py with the board's desktop files in the addon.

NativeSoftMetal.bundle (CPU) and, with BALDUR_NM_BUNDLE naming the bundle tools/build-nm-bundle.sh made, NMAdrenoMetal.bundle (Adreno 840)
go to the Data volume's /Library/GPUBundles; the kernel's accelerator names the one Metal loads. The tablet tools (landscape, on-screen
keyboard, menu) and managed preferences that turn transparency off for the software compositor come along. All of it joins the boot
shims' addon before the framework adds its own pieces and collects the CDHashes, so every hash is in the owner trust bundle of the build.

With BALDUR_AUTOLOGIN naming a private JSON file (user, password; mode 600), the addon also logs that existing account in at boot and
keeps the display awake (make-macos-autologin-addon.py). Such an image holds the password in macOS's reversible kcpassword form.
"""
import importlib.util
import json
import os
import plistlib
import shutil
import subprocess
import sys
from pathlib import Path

TREE = Path(os.environ.get('UNIXNU_TREE') or Path.cwd())
SPEC = importlib.util.spec_from_file_location('boot_runtime', TREE / 'scripts/build-boot-runtime.py')
runtime = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(runtime)
DEVICE = Path(os.environ['UNIXNU_DEVICE'])
boot_shims = runtime.build_boot_shims
# Upstream took its session restorer out again (UniXNU 484b8a6, 2026-12-22); here it was only one more "App Background Activity" notice.
runtime.build_session_restorer_runtime = lambda addon, *args, **kwargs: (addon, None)


def desktop_files(work):
    """tune.sh, lab.sh and their launchd jobs. The still wallpaper is set by Y700.app: WallpaperAgent writes its own store over a file put there."""
    support, jobs = work / 'baldur-desktop', work / 'baldur-desktop-jobs'
    for directory in (support, jobs):
        directory.mkdir(parents=True, exist_ok=True)
    for name, label, extra in (('tune.sh', 'org.unixnu.baldur-desktop', {}), ('lab.sh', 'org.unixnu.baldur-lab', {'Nice': 5})):
        (support / name).write_bytes((DEVICE / 'package/BaldurDesktop' / name).read_bytes())
        (jobs / f'{label}.plist').write_bytes(plistlib.dumps({
            'Label': label, 'RunAtLoad': True, 'ProgramArguments': ['/bin/sh', f'/Library/Application Support/UniXNU/Desktop/{name}'], **extra}))
    for extra in filter(None, os.environ.get('BALDUR_DESKTOP_EXTRA', '').split(':')):     # films and the like, copied to /Users/Shared by tune.sh
        (support / Path(extra).name).write_bytes(Path(extra).read_bytes())
    earlier = os.environ.get('BALDUR_LAB_EARLIER')          # 'YYYY-MM-DD hh:mm:ss/YYYY-MM-DD hh:mm:ss', for lab.sh
    if earlier:
        (support / 'lab-earlier').write_text(earlier.replace('/', '\n') + '\n')


def build_boot_shims(work, *args, **kwargs):
    addon = boot_shims(work, *args, **kwargs)
    bundles, prefs = work / 'softmetal', work / 'softmetal-prefs'
    subprocess.run([sys.executable, str(DEVICE / 'scripts/build-baldur-soft-metal.py'), '--out', str(bundles)], check=True)
    for user in ('', '_windowserver'):
        directory = prefs / user
        directory.mkdir(parents=True, exist_ok=True)
        for name, keys in (('com.apple.universalaccess', ('reduceTransparency', 'reduceMotion')),
                           ('com.apple.Accessibility', ('ReduceTransparency', 'ReduceMotionEnabled'))):
            (directory / f'{name}.plist').write_bytes(plistlib.dumps(dict.fromkeys(keys, True), fmt=plistlib.FMT_XML))
    plugin = os.environ.get('BALDUR_NM_BUNDLE', '')
    if plugin:
        shutil.copytree(plugin, bundles / 'NMAdrenoMetal.bundle', symlinks=True)
        # The plug-in gives Metal no device unless this file lies beside its bundle (nm_check_publish_marker); WindowServer then waits 30 s
        # for one and aborts (m3-log19).
        (bundles / 'NativeAdrenoMetal.publish').write_text('1\n')
        print('Adreno Metal plugin:', plugin)
    else:
        print('Adreno Metal plugin: left out (BALDUR_NM_BUNDLE is not set)')
    desktop_files(work)
    tools = work / 'baldur-tools'
    subprocess.run([sys.executable, str(DEVICE / 'scripts/build-baldur-desktop-tools.py'), '--out', str(tools)], check=True)
    audio = work / 'baldur-audio'
    subprocess.run([sys.executable, str(DEVICE / 'scripts/build-baldur-audio.py'), str(audio), 'arm64e-apple-macos27.0'], check=True)
    camera = work / 'baldur-camera'
    subprocess.run([sys.executable, str(DEVICE / 'scripts/build-baldur-camera.py'), str(camera), 'arm64e-apple-macos27.0'], check=True)
    shutil.copy(camera / 'jobs/org.baldur.camera.extension.plist', work / 'baldur-desktop-jobs')
    video = work / 'baldur-video-service'       # hardware decoding for programs in a sandbox; the kernel shows it (patches/xnu-12377/0134)
    subprocess.run([sys.executable, str(DEVICE / 'package/BaldurVideo/userland/build-service.py'), '--out', str(video)], check=True)
    candidate = work / 'softmetal-addon.bin'
    runtime.script('addon-add-dir.py', addon, candidate, 'GPUBundles', bundles, 'Library/Managed Preferences', prefs,
                   'Library/Application Support/UniXNU/Desktop', work / 'baldur-desktop', 'Library/LaunchDaemons', work / 'baldur-desktop-jobs',
                   'Library/Audio/Plug-Ins/HAL/ShengAudio.driver', audio / 'ShengAudio.driver',
                   'Library/Application Support/UniXNU/Camera', camera / 'files', 'video', video,
                   *(word for name in ('bin', 'Library', 'Applications') for word in (name, tools / name)))
    account = os.environ.get('BALDUR_AUTOLOGIN', '')
    if not account:
        print('automatic login: off (BALDUR_AUTOLOGIN is not set)')
        return candidate
    path = Path(account)
    if path.stat().st_mode & 0o077:
        raise SystemExit(f'{path}: must be readable by its owner only')
    record = json.loads(path.read_text())
    output = work / 'autologin-addon.bin'
    output.unlink(missing_ok=True)
    subprocess.run([sys.executable, str(TREE / 'scripts/make-macos-autologin-addon.py'), str(candidate), str(output),
                    '--user', record['user'], '--password-stdin'], input=record['password'].encode(), check=True)
    return output


runtime.build_boot_shims = build_boot_shims
runtime.main()
