# Helping

This is one person's hobby project on one tablet. The most useful things you can send:

1. **A second tablet.** Did [docs/from-zero.md](docs/from-zero.md) work on yours, and where did it stop? Nobody has repeated it yet, so "step 6 failed with this message" helps as much as a success.
2. **Tests of what was never tried:** a card in the microSD slot, a pen, USB 3 devices, other monitors on USB-C. The README's table says what is open.
3. **Reports from other tablets** that use one of the drivers: [docs/reuse.md](docs/reuse.md) says "not tried" in many places.
4. **Corrections** of a wrong origin, author or licence. These come first.

## Reporting a problem

Use the forms under "New issue". Before you attach anything, take out what is private. **Never post:**

- the whole log, an image (`boot.img`), a dump of a partition, or anything from `local/`, `hwinfo/`, `images/` and `logs/lab*`
- serial numbers, `unique_chip_id`, MAC and Bluetooth addresses, the device tree (it holds serial numbers), `PinnedExtentsTable.h`
- names of Wi-Fi networks, your account's name, names of your files, your Apple Account
- firmware, or files from macOS

An image built with automatic login holds your password.

Enough is usually: the last 100 to 200 lines of `msgbuf.txt`, or the output of `tools/summary.sh`, read by you line by line. This shows the lines that need a look:

    grep -n -i -E '([0-9a-f]{2}:){5}[0-9a-f]{2}|ssid|serial|/Users/|@' msgbuf.txt

`hwinfo/facts.txt` (written by `tools/pull-firmware.sh`) holds no serial number and may be posted.

## Changes

Welcome:

- fixes with a log line or a test that shows the difference
- anything that takes a fixed path, number or assumption of the author's tablet out of the code
- board files for other devices, if they do not change what this tablet gets
- tests that run on a Mac, better explanations, translations

Please:

- One change per pull request, and say on which device and with which boot arguments it ran. "Only compiled" is a fine answer, if you say so.
- A new driver, or a new way through one, starts switched off. Level 1 looks, level 2 works.
- Do not raise the limits for amplifiers, motors, rails, battery and temperatures without a source for the new number.
- No binaries, no firmware, no Apple files, no decompiled code of others.
- Write where something comes from: add a line to the package's `UPSTREAM` with repository, commit, file and licence. "Facts only, no code" is an own category there.
- Kernel C files need `-mkernel`; run `tools/check-pac.py` and `tools/check-undef.py` on what you built.

There is no promise that a change is taken or answered soon.

## Licences

- New files: `SPDX-License-Identifier: BSD-2-Clause-Patent` in the first line, unless they come from somewhere else. By sending a change you agree that it is published under the licence of the file it belongs to.
- Files with another notice keep it. Patches follow the licence of the project they change: the kernel (APSL-2.0), Linux's Wi-Fi code (GPL-2.0 and BSD-3-Clause-Clear), Mesa and NativeMetal (MIT).
- Do not copy GPL code into files under another licence. Register names, numbers and the order of steps are facts and may be used with their source named.
- A kernel built with the Wi-Fi driver or the video decoder must not be passed on. See [THIRD_PARTY.md](THIRD_PARTY.md).
