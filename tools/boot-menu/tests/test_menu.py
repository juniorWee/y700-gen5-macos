#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline test on Apple silicon. Only source and synthetic input enter the build."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SOURCES = ('art.py', 'stage0.S', 'stage0.ld', 'menu.c', 'build.sh')
AREA = 1904 * 3040 * 4
ADDRESS = b'@SPLASHB'  # The C harness replaces it with its own buffer.


def fixture(region=b'splash_region', size=AREA, address=ADDRESS, parent=b'reserved-memory'):
    """An FDT with one reserved memory range. Never use a tablet's tree here."""
    def node(name, children):
        return struct.pack('>I', 1) + name + bytes(4 - len(name) % 4) + children + struct.pack('>I', 2)

    prop = struct.pack('>III', 3, 16, 0) + address + struct.pack('>Q', size)
    memory = node(parent, node(region, prop) if region else b'')
    body = node(b'', memory) + struct.pack('>I', 9)
    strings = b'reg\0'
    names = 56 + len(body)
    header = struct.pack('>10I', 0xd00dfeed, names + len(strings), 56, names, 40, 17, 16, 0, len(strings), len(body))
    return header + bytes(16) + body + strings


class Menu(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.root = Path(temp.name)
        cls.start = cls.root / 'start'
        cls.start.mkdir()
        for source in SOURCES:
            shutil.copyfile(ROOT / 'start' / source, cls.start / source)
        tests = cls.root / 'tests'
        tests.mkdir()
        shutil.copyfile(ROOT / 'tests/check_menu.c', tests / 'check_menu.c')
        env = dict(os.environ, PYTHON=sys.executable, KEEP='')
        subprocess.run(['bash', 'build.sh'], cwd=cls.start, env=env, check=True, timeout=120)
        cls.exe = tests / 'check_menu'
        subprocess.run(['xcrun', 'clang', '-std=gnu2x', '-O1', '-g', '-Wall', '-Werror',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        'check_menu.c', '-o', cls.exe], cwd=tests, check=True, timeout=90)

    def test_header(self):
        image = (self.start / 'stage0.bin').read_bytes()
        self.assertEqual(len(image), 262144)
        self.assertEqual(image[56:60], b'ARM\x64')
        self.assertEqual(image[64:72], b'UNXSTG02')
        self.assertEqual(image[72:192], bytes(120))

    def test_menu(self):
        trees = [fixture(), fixture(b'splash_region@1000'), fixture(None),
                 fixture(size=AREA-1), fixture(address=bytes(8)),
                 fixture(parent=b'reserved-memory-wrong'), fixture(b'splash_region_extra')]
        files = []
        for index, data in enumerate(trees):
            file = self.root / f'tree{index}'
            file.write_bytes(data)
            files.append(file)
        result = subprocess.run([self.exe, *files], text=True, stdout=subprocess.PIPE,
                                timeout=120, check=True)
        lines = result.stdout.splitlines()
        self.assertEqual(lines[:-1], ['found'] * 2 + ['not found'] * 5)
        self.assertRegex(lines[-1], r'^\d+ of the damaged trees still name the panel, Android 2 times, count 1$')
        print(lines[-1])

    def test_empty_input(self):
        truncated = self.root / 'short'
        truncated.write_bytes(fixture()[:-1])
        for args in ([], [truncated]):
            with self.subTest(args=args):
                self.assertEqual(subprocess.run([self.exe, *args], timeout=5).returncode, 2)


if __name__ == '__main__':
    unittest.main()
