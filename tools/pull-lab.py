#!/usr/bin/env python3
"""Fetch what a test left in the log's export region (package/BaldurLab): pictures of the panel and macOS's reports. Android must be running.
usage: pull-lab.py N [--file REGION_BIN]   -> logs/labN/ (private: the reports describe the user's macOS)"""
import os, struct, subprocess, sys, zlib
from pathlib import Path

LAB = Path(__file__).resolve().parents[1]
BASE, BLOCK, HEAD = None, 4096, 4 * 4096   # the 256 MiB below the log window of the pinned file: its size minus 288 MiB (log=1, log-reserve 1024)
SHOTS, REPORTS = 40, 160

def region(offset, size, dump):
    global BASE
    if dump:
        return dump[offset:offset + size]
    p = '/data/local/tmp'
    if BASE is None:   # the file grew from 50 GB to 431 GiB on 26 December: the windows moved with its end
        out = subprocess.run(['adb', 'shell', '-n', f"su -c 'stat -c %s {p}/macos-root.img'"], stdin=subprocess.DEVNULL, capture_output=True, check=True).stdout
        BASE = int(out.strip()) - (32 + 256) * 1024 * 1024
    size = -(-size // BLOCK) * BLOCK
    data = subprocess.run(['adb', 'exec-out', f"su -c '{p}/pinfile readat {p}/macos-root.img /dev/block/by-name/userdata {BASE + offset} {size} 2>/dev/null'"],
                          stdin=subprocess.DEVNULL, capture_output=True, check=True).stdout
    if len(data) != size:
        sys.exit(f'short read at {offset}: {len(data)} of {size} bytes: {data[:200]!r}')
    return data

def png(path, width, height, rows):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    raw = b''.join(b'\0' + r for r in rows)
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)) +
                     chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))

R = bytes((v >> 11) * 255 // 31 for v in range(65536))
G = bytes((v >> 5 & 63) * 255 // 63 for v in range(65536))
B = bytes((v & 31) * 255 // 31 for v in range(65536))

def picture(path, data, width, height, turn):
    """RGB565 as the panel stands; saved the way macOS sees it (package/BaldurGopDisplay/PanelTurn.h)."""
    pixels = memoryview(data)[:width * height * 2].cast('H')
    if turn == 90:      # picture (x, y) is panel (y, W - 1 - x)
        lines = [pixels[y::width].tolist()[::-1] for y in range(width)]
    elif turn == 180:
        lines = [pixels[y * width:(y + 1) * width].tolist()[::-1] for y in reversed(range(height))]
    elif turn == 270:   # picture (x, y) is panel (H - 1 - y, x)
        lines = [pixels[width - 1 - y::width].tolist() for y in range(width)]
    else:
        lines = [pixels[y * width:(y + 1) * width].tolist() for y in range(height)]
    rows = []
    for line in lines:
        row = bytearray(3 * len(line))
        row[0::3], row[1::3], row[2::3] = bytes(R[v] for v in line), bytes(G[v] for v in line), bytes(B[v] for v in line)
        rows.append(bytes(row))
    png(path, len(lines[0]), len(lines), rows)

def main():
    out = LAB / 'logs' / f'lab{sys.argv[1]}'
    dump = Path(sys.argv[3]).read_bytes() if sys.argv[2:3] == ['--file'] else None
    head = region(0, HEAD, dump)
    magic, boot, shots, reports, seconds, lab, turn, base = struct.unpack_from('<8sQIIIIII', head)
    if magic != b'BDLAB001':
        sys.exit(f'no lab data ({magic!r})')
    tag = head[64:96].split(b'\0')[0].decode(errors='replace')
    os.umask(0o077)
    out.mkdir(parents=True, exist_ok=True)
    index = [f'boot {boot:#x} tag {tag or "-"} mode {lab} last written {seconds} s, {shots} pictures, {reports} reports; '
             f'second 0 is {base} s in the kernel log']
    for i in [*range(min(shots, SHOTS)), *range(SHOTS, SHOTS + min(reports, REPORTS))]:
        start, last, block, size, width, height, name = struct.unpack_from('<6I40s', head, 96 + 64 * i)
        if not size:
            continue
        data = region(block * BLOCK, size, dump)[:size]
        if i < SHOTS:
            file = f'{start:04d}s.png'
            up = name.split(b'\0')[0].decode(errors='replace').split()      # "up <edge>": how the desktop lay on the panel just then (PanelHold.h)
            picture(out / file, data, width, height, int(up[1]) if up[:1] == ['up'] else turn)
            index.append(f'{file} unchanged until {last} s')
        else:
            title = name.split(b'\0')[0].decode(errors='replace')
            if title == 'monitor.565':              # what a pretended monitor showed
                file = f'{start:04d}s-monitor.png'
                picture(out / file, data, width, height, 0)
                index.append(file)
                continue
            if title == 'film.bin':                 # tools/film.py
                (out / f'{start:04d}s-film.bin').write_bytes(data)
                index.append(f'{start:04d}s-film.bin {len(data)} bytes, ended at {last} s')
                continue
            file = f'{start:04d}s-' + ''.join(c if c.isalnum() or c in '.-_' else '_' for c in title)
            body = data[data.index(b'\n') + 1:]
            if file.endswith('.gz') and not file.endswith('.tar.gz'):
                try:
                    body, file = zlib.decompressobj(31).decompress(body), file[:-3]
                except zlib.error as error:
                    index.append(f'{file}: {error}')
            (out / file).write_bytes(body)
            index.append(f'{file} {len(body)} bytes, finished at {last} s')
    (out / 'index.txt').write_text('\n'.join(index) + '\n')
    print('\n'.join(index))

main()
