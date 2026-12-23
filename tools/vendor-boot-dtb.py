#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Take one device tree out of an Android vendor_boot image (header version 3 or 4).

  vendor-boot-dtb.py IMAGE               list the trees: number, bytes, qcom,msm-id, qcom,board-id
  vendor-boot-dtb.py IMAGE NUMBER OUT    write tree NUMBER to OUT

The bootloader picks a tree and tells Android its number: androidboot.dtb_idx in /proc/bootconfig. On the TB323FU of the lab it is 12 of 0 to 17.
"""
import struct
import sys
from pathlib import Path

MAGIC = b'\xd0\x0d\xfe\xed'


def trees(image: bytes) -> list[bytes]:
    if image[:8] != b'VNDRBOOT':
        sys.exit('not a vendor_boot image')
    version, page = struct.unpack_from('<II', image, 8)
    ramdisk, = struct.unpack_from('<I', image, 24)
    header, size = struct.unpack_from('<II', image, 28 + 2048 + 4 + 16)
    if version not in (3, 4) or not page:
        sys.exit(f'header version {version} is not known')
    def up(n): return -(-n // page) * page
    blob, found, at = image[up(header) + up(ramdisk):][:size], [], 0
    while (at := blob.find(MAGIC, at)) >= 0:
        length, = struct.unpack_from('>I', blob, at + 4)
        if not 40 <= length <= len(blob) - at:
            sys.exit(f'tree {len(found)} is cut off')
        found.append(blob[at:at + length])
        at += length
    return found


def root_cells(tree: bytes, name: str) -> str:
    """A property of the root node, in hexadecimal words."""
    at, strings = struct.unpack_from('>II', tree, 8)
    depth = 0
    while True:
        token, = struct.unpack_from('>I', tree, at)
        at += 4
        if token == 1:
            depth += 1
            if depth == 2:
                return '-'                  # the root's own properties come before its first child
            at = (tree.index(b'\0', at) + 4) & ~3
        elif token == 3:
            length, offset = struct.unpack_from('>II', tree, at)
            at += 8
            start = strings + offset
            if tree[start:tree.index(b'\0', start)].decode() == name:
                return ' '.join(f'{v:x}' for v in struct.unpack_from(f'>{length // 4}I', tree, at))
            at = (at + length + 3) & ~3
        elif token != 4:
            return '-'


def main() -> None:
    if len(sys.argv) not in (2, 4):
        sys.exit(__doc__)
    found = trees(Path(sys.argv[1]).read_bytes())
    if len(sys.argv) == 2:
        for number, tree in enumerate(found):
            print(f'{number:3} {len(tree):8}  msm-id {root_cells(tree, "qcom,msm-id")}  board-id {root_cells(tree, "qcom,board-id")}')
        return
    number = int(sys.argv[2])
    if not 0 <= number < len(found):
        sys.exit(f'there is no tree {number}: the image has {len(found)}')
    Path(sys.argv[3]).write_bytes(found[number])
    print(f'device tree {number} of {len(found)}, {len(found[number])} bytes -> {sys.argv[3]}')


if __name__ == '__main__':
    main()
