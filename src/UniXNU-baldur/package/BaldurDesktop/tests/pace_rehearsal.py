#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Runs baldur-smooth on this Mac with a made-up /dev/baldurpace: an invisible window, no taps anywhere, pictures every 6.06 ms for 0.4 s after a tap and
one that comes 24 ms late.  usage: python3 -I package/BaldurDesktop/tests/pace_rehearsal.py"""
import ctypes, re, socket, subprocess, tempfile, threading, time
from pathlib import Path
source = Path(__file__).resolve().parents[1] / 'pace/baldur-smooth.m'
with tempfile.TemporaryDirectory() as folder:
    tool = Path(folder) / 'smooth'
    subprocess.run(['xcrun', 'clang', '-O1', '-Wall', '-Wextra', '-Werror', '-fobjc-arc', '-fblocks', '-DPACE_REHEARSAL', '-fsanitize=address,undefined',
                    str(source), '-o', str(tool), '-framework', 'AppKit', '-framework', 'CoreGraphics', '-framework', 'QuartzCore'], check=True)
    now = lambda: time.clock_gettime_ns(time.CLOCK_UPTIME_RAW) // 1000
    def run(*words, start=()):
        ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
        theirs.setblocking(False)
        for s in (ours, theirs):
            for option in (socket.SO_SNDBUF, socket.SO_RCVBUF): s.setsockopt(socket.SOL_SOCKET, option, 1 << 20)
        taps = []
        def device():
            begun = now()
            for offset in start:
                time.sleep(max(0, begun + offset - now()) / 1e6)
                ours.send(b'%d 1500 0\n' % (begun + offset))
            while (word := ours.recv(100)):
                taps.append(tuple(map(int, re.fullmatch(rb'(?:tap|drag) ([\d ]+)\n', word).group(1).split())))
                at = now() + 20000
                for i in range(66):
                    at += 30000 if i == 30 else 6060
                    time.sleep(max(0, at - now()) / 1e6)
                    ours.send(b'%d 1500 1\n' % at)
        thread = threading.Thread(target=device, daemon=True)
        thread.start()
        out = subprocess.run([str(tool), '--device', str(theirs.fileno()), *words], pass_fds=[theirs.fileno()], capture_output=True, text=True, timeout=90)
        print(out.stdout, out.stderr, sep='')
        return out, taps
    out, taps = run('--rounds', '3')
    assert out.returncode == 0 and len(taps) == 6 and taps[0][2] == 70 and taps[0][0] < taps[1][0] and taps[0][1] < taps[1][1], (out.returncode, taps)
    assert len(re.findall(r'  66 pictures in  4\d\d ms, the first after +\d+ ms; longest gap +30\.0 ms; later than 1/120 s: +1, than 1/60 s: +1; swap to panel 1\.5 ms; apart', out.stdout)) == 6
    assert 'untouched, 1 s         no picture' in out.stdout and 'buttons, without the first: 2 times, 132 pictures' in out.stdout
    out, taps = run('--drag', '1', start=[1000000 + 6060 * i for i in range(4000)])
    assert out.returncode == 0 and len(taps) == 2 and len(taps[0]) == 5 and taps[0][2] > taps[0][0] and taps[0][4] == 5200, (out.returncode, taps)
    screen = ctypes.CDLL('/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics')
    if screen.CGDisplayIsAsleep(screen.CGMainDisplayID()): print("left out: this Mac's display sleeps, so no program can move a window with it")
    else: assert out.stdout.count('did not move') == 2 and re.search(r' (\d{2,3}) steps of the program', out.stdout), 'the window has to move by the program only'
    out, _ = run('--watch', '2', start=[300000 + 6060 * i for i in range(50)] + [1000000 + 12120 * i for i in range(20)])
    assert out.returncode == 0 and len(re.findall('^at ', out.stdout, re.M)) == 2 and 'all movements: 2 times, 70 pictures' in out.stdout and 'later than 1/120 s: 19 of 68' in out.stdout
    stream = [1000000 + 6060 * i for i in range(4000)]
    for words, said, total in (('--whose 2', r'    1?\d\d\.\d sizes a second by the program\n', 'resized by a finger: 1 times'), ('--whose 3', r'    \d+\.\d sizes a second by the program\n', 'resized by a finger: 1 times'),
                               ('--whose 2 --move 1', r'^moved 1 ', 'moved by a finger: 1 times')):
        out, _ = run('--resize', '1', *words.split(), start=stream)      # the window of the rehearsal moves itself, as the kernel's finger would
        assert out.returncode == 0 and 'window 1240x780 points' in out.stdout and 'held at place 1' in out.stdout and total in out.stdout, (words, out.returncode)
        assert re.search(said, out.stdout, re.M) and 'did not follow' not in out.stdout and 'not counted' not in out.stdout and 'the first time' in out.stdout and '  its first way: 1 times' in out.stdout and len(re.findall('^    processors, ', out.stdout, re.M)) == 2, words
    out, _ = run('--resize', '1', '--whose', '2', '--rounds', '1', '--user', '501', start=stream[:10])                 # no picture is said, not counted
    assert out.returncode == 0 and out.stdout.count('no picture') == 2, out.returncode
    out, _ = run('--apps', '2', start=[2900000 + 6060 * i for i in range(20)] + [3500000 + 6060 * i for i in range(20)])        # nothing is opened here
    assert out.returncode == 1 and 'no window came' in out.stdout and 'no picture for ' in out.stdout and 'pictures, us' not in out.stdout, out.returncode
    out, _ = run('--apps', '2', '--times', '1', start=[2900000 + 6060 * i for i in range(20)] + [3500000 + 6060 * i for i in range(20)])
    told = re.search(r'pictures, us: (\d+) to (\d+):((?: \d+)+)$', out.stdout, re.M)
    times = list(map(int, told[3].split()))
    assert int(told[2]) - int(told[1]) == 2500000 and len(times) == int(re.search(r'opens 1 +(\d+) pictures', out.stdout)[1]) and [b - a for a, b in zip(times, times[1:])].count(6060) >= 30, times
    out, taps = run('--safari', '1')         # Safari's window only, never one of this program; here there is none, and it says so
    assert out.returncode == 0 and 'Safari has no window' in out.stdout and not taps and 'full screen 1' not in out.stdout, out.returncode
print('ok')
