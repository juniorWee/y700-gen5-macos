#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Puts the video test into an addon tree laid out as build-baldur-desktop-tools.py's: DIR/bin -> /private/var/ngpu/bin, DIR/Library ->
/Library. The decoder itself needs nothing in user space. The clips (4 MB) are drawn and encoded here, on the Mac, once, and kept in
work/drivers/video/clips of the lab (or $BALDUR_VIDEO_CLIPS).
usage: build.py --out DIR (an existing tree is added to)"""
import argparse
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CLIPS = Path(os.environ.get('BALDUR_VIDEO_CLIPS') or HERE / '../../../../../work/drivers/video/clips').resolve()
FRAMEWORKS = ('Foundation', 'AVFoundation', 'CoreMedia', 'CoreVideo', 'VideoToolbox', 'IOKit')


def compile_test(output, tablet):
    # The tablet's programs are arm64e with 4 KiB pages, as build-baldur-desktop-tools.py's; a Mac starts neither.
    target, pages = ('arm64e-apple-macos14.0', ['-Wl,-segalign,0x1000']) if tablet else ('arm64-apple-macos14.0', [])
    sdk = subprocess.run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], check=True, capture_output=True, text=True).stdout.strip()
    subprocess.run(['xcrun', 'clang', '-target', target, '-isysroot', sdk, '-O2', '-Wall', '-Wextra', '-Werror', '-fobjc-arc', '-fblocks',
                    *pages, str(HERE / 'baldur-video-test.m'), '-o', str(output),
                    *(word for name in FRAMEWORKS for word in ('-framework', name))], check=True)
    output.chmod(0o755)
    if tablet:
        subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier', 'org.baldur.video-test', str(output)], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    out = parser.parse_args().out
    if not list(CLIPS.glob('*.mov')):
        with tempfile.TemporaryDirectory() as work:
            compile_test(Path(work) / 'test', False)
            subprocess.run([str(Path(work) / 'test'), '--make', str(CLIPS)], check=True)
    tool = out / 'bin/baldur-video-test'
    tool.parent.mkdir(parents=True, exist_ok=True)
    compile_test(tool, True)
    folder = out / 'Library/Application Support/BaldurVideo'
    folder.mkdir(parents=True, exist_ok=True)
    for clip in sorted([*CLIPS.glob('*.mov'), *CLIPS.glob('*.clip')]):
        shutil.copyfile(clip, folder / clip.name)
    print('video test:', ', '.join(str(p.relative_to(out)) for p in [tool, *sorted(folder.iterdir())]))


if __name__ == '__main__':
    main()
