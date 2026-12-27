# The start menu: macOS or Android at power-on (Y700 Gen 5)

Status 2026-12-25: **written and tested on the Mac, not yet on the tablet.** Nothing is written to the flash; the first tries are `fastboot boot`.

    loader -> stage0 (32 KiB, in front of both kernels) -> menu -> macOS's image, or Android's own kernel

Source: `work/drivers/deploy/start/`: `stage0.S` (header, charger check, jump), `menu.c` (picture, key, counter), `labels.py` (texts), `bootimage.py` (builds the image).

## What it shows

A dark box in the middle of the screen, 1200 x 800 pixels, in landscape as macOS is:

| line | text |
|---|---|
| title | 选择要启动的系统 / Choose a system |
| row 1 | macOS |
| row 2 | Android |
| countdown | N 秒后启动 / starts in N s |
| hint, two lines | 音量上键：切换　长按：立即启动 / Volume Up: switch, hold: start now |

The highlighted row is blue. Around the box the loader's screen stays as it was. The box stays until the chosen system draws its own picture.

## The key and the countdown

| you do | it does |
|---|---|
| nothing | the highlighted row starts after 5 s |
| press Volume Up (50 ms or longer) | the highlight moves to the other row, the 5 s begin again |
| hold Volume Up for 1.5 s | the highlighted row starts at once |
| keep pressing | 15 s after stage0 began the highlighted row starts, whatever the key does |

- The highlight moves when the key goes down, also at the beginning of a long press. So from the normal menu a long press starts Android; a short press and then
  a long one starts macOS.
- The 15 s are there because of the watchdog (see Limits). The countdown on the screen knows them: a press after 12 s shows 3 s, not 5.
- A press that begins just before the end of the 5 s still counts; at the end of the 15 s it does not. Contact breaks shorter than 20 ms do not end a press; pulses shorter than 50 ms are not one.
- No menu and no waiting: when the tablet is only being charged (Android's kernel starts, for its charging screen), in the test image that always starts
  Android, and when the key's pin is not a plain input. In the last case the row that would be highlighted starts at once.

`bootimage.py twin --window MS --hold MS --total MS` changes the three times (5000, 1500 and 15000). `twin` refuses an image that would not fit into the boot
partition (100,655,104 bytes are free for it) and says how many bytes it is too large.

## The counter

One line of RAM (`0xD1FFF000`: "UNXSTART", count, inverted count) says how many starts of macOS in a row never became good. macOS wipes it after 3 minutes, **but only if it is
started with `baldur-start-counter=2`** (or `baldur-platform=2`). The driver is in the kernel; without the argument it does nothing, and day 105 has no such argument.
**Then build with `--limit 0`**: a counter nobody wipes makes every fourth start Android, if the RAM keeps it.

| | highlighted at first | afterwards |
|---|---|---|
| fewer than 3 | macOS | macOS starts: count + 1. Android starts: wiped |
| 3 or more | **Android** | Android starts: wiped. macOS chosen by hand: count = 1 |

A damaged counter counts from new. `--limit 0` switches the counter off. Whether the RAM keeps the line over a restart has to be seen on the tablet (test R4 of
the plan).

## macOS asks for Android: the word "UNXDROID"

After the write to `boot_b` every restart ends in the menu, and the menu starts macOS. A test nobody watches needs Android afterwards (`adb`, the reports). So macOS
can leave a request in RAM, in the same line as the counter:

| address | bytes | meaning |
|---|---|---|
| `0xD1FFF000` | 8 + 4 + 4 | the counter: "UNXSTART", count, inverted count |
| **`0xD1FFF010`** | 8 | **"UNXDROID"** (`0x44494F5244584E55`): Android starts next. Anything else: no request |

stage0 looks there before the menu. If the word is there, it removes it, wipes the counter and starts Android **at once, without a menu**, whatever the key does. The
start after that is an ordinary one. The word also works with `--limit 0`. An image with a fixed start (`--start android` or `macos`) and a start for charging do not
look at it.

The kernel's side is a patch for `package/BaldurLab`, `work/drivers/deploy/kernel/0001-next-start-android.patch` (applied in `src/UniXNU-baldur` with `git apply`; a kernel
built without it never asks). By boot argument:

| boot arguments | every restart of this macOS brings |
|---|---|
| none (the day image) | the menu, then macOS |
| `baldur-lab=<s>` (a test) | Android |
| `baldur-next=android` | Android; for an image somebody starts by hand and wants to come back from |
| `baldur-next=menu` | the menu, also for a test (for R4) |

The word is written when the lab driver starts, a few seconds into macOS, and again right before the test's own restart. So a panic, a hang and the watchdog bring
Android as well. The log says `BALDUR Lab: next start: Android`.

What it cannot do:

- **It needs RAM that keeps its content over a restart**, as the counter does. That has not been seen on the tablet yet: test R5 below, before the write to `boot_b`.
- A restart that ends in the firmware's charger mode: Android's charging screen, no adb. The word stays where it is until the next ordinary start, if the RAM keeps it.
- A macOS that dies before the lab driver starts has not asked: the menu and the day's macOS follow, three times at most, then Android by the counter. With
  `--limit 0` there is no such end: somebody has to press Volume Up.
- Power off, or the power key held for long: the word is gone with the RAM.
- As long as `boot_b` holds Android's own image, nobody removes the word. A `twin.img` started later may still find it and go to Android without a menu. That is
  then not a fault; start it again.

## How it draws

- The loader leaves the display running from the splash screen's memory: `0xFC800000`, 1904 x 3040, 4 bytes per pixel (`0xAARRGGBB`), 7616 bytes per row.
- stage0 draws there **only if the device tree it was given agrees**: `/reserved-memory/splash_region` must have a `reg` with this address and room for a whole
  picture. If not, not one pixel is written; key, countdown and counter work the same, unseen.
- The panel stands upright. Picture (x, y) is panel pixel (y, 3039 - x), the same turn as macOS's own (`PanelTurn.h`).
- MMU and caches are off, so every access is aligned and only the box is drawn. Ground and text of a line are painted together: it does not flicker.
- The texts are pictures with 1 bit per pixel, made at build time from a font of the Mac (`LABEL_FONT=file` names another one). The folder `start/gen/`, and
  `stage0.bin` too, hold pictures of that font's characters: they are built, not exported.
- The C code has 16 KiB of stack below the counter's line, no writable data and no absolute address; `build.sh` and `stage0.ld` refuse anything else.
  30,186 of the 32,768 bytes are used.

## Tests on the Mac

    cd work/drivers/deploy
    start/build.sh
    python3 tests/test_start.py        # about 3 minutes; Stage0 alone: python3 tests/test_start.py Stage0

`tests/run_stage0.c` runs the very bytes of `stage0.bin` on the Mac's arm64 processor. The pin, the counter, the stack and the panel are plain memory, with
forbidden pages around stack and panel; a second thread plays the finger; the jump into a kernel is caught and reported.

- Which kernel starts and when: no key, one, two and three presses, a long press, a loose contact, a spike, a press at the last moment, presses that
  go on beyond the longest time.
- macOS's request: Android at once in every state of counter and key, once only; half a word or a wrong bit is no request. The word and the address are the same in
  `menu.c` and in the kernel's `NextStart.h`; that comes with the patch
  and has its own small test, `package/BaldurLab/tests/next_start.cpp`.
- The counter in each case, also after a series of crashes.
- **The picture pixel by pixel**: every line of text in its place, only the chosen row blue, the right number of seconds, nothing outside the box.
  `out/menu.png` is that picture for people; the green around it is the test's filling, on the tablet it is the loader's screen.
- Ten device trees that do not confirm the memory (no pixel, start as usual), this tablet's own tree, 400 damaged trees.
- `tests/check_menu.c`: the same C code with the compiler's checks for memory, alignment and undefined behaviour, and about 175,000 damaged trees.

## Checks without anyone at the tablet (R1, R2, R4, R5)

The tests are in the plan (`work/drivers/deploy/plan.md`, section 4). Android also comes when stage0 fails: the watchdog restarts the tablet and the untouched
`boot_b` starts. So "Android is there" proves nothing. These signs tell the two apart, the strongest first.

**1. Where Android's kernel lies in memory** (needs root). The loader puts Android's own kernel at `0xc7800000`; stage0 starts the one inside the two-kernel image,
far behind it. The kernel stays where it was started, and its code begins 0x10000 after that:

| `Kernel code` in `/proc/iomem` begins at | Android came from |
|---|---|
| `c7810000` (as in the lab's copy of a normal start) | `boot_b`: a restart, or stage0 never ran |
| `android_at` of `bootimage.py unpack` + `0x10000` (the test images of 26 December: `cc010000`) | **stage0** |
| `00000000` | nothing: asked without root |

    adb shell -n "su -c 'grep -m1 \"Kernel code\" /proc/iomem; cat /proc/uptime'"; date +%s

**2. Uptime reaching back to the OKAY.** Note the Mac's time at fastboot's last `OKAY` (T). When Android answers: start of its kernel = the Mac's time now - the
first number of `/proc/uptime`.

| start of the kernel - T | meaning |
|---|---|
| **23 s** without the menu (R1, measured on 26 December); with the menu about 28 s expected | the first start after the OKAY |
| well above that | a restart came in between: up to 30 s of the watchdog and the loader once more |

Use only the Mac's clock. This sign alone is weaker: a fault that resets the tablet at once would give a time not much longer. Sign 1 decides.

**3. No second loader text.** Between `OKAY` and the system the loader's text must not come a second time. Only an eye or a camera sees that; without one, signs 1
and 2 stand in for it.

| test | good without anyone there | bad |
|---|---|---|
| **R1** `ramtest-android.img` | sign 1 says stage0, sign 2 about 23 s, `su -c id` says root | `c7810000`: stage0 or the kernel behind it did not start |
| **R2** `twin.img`, nothing pressed | macOS runs and leaves its log. That is proof enough: `boot_b` holds Android, so this macOS can only have come through stage0. Compared with the plain image of the same day it starts about 11 s later (measured): 5 s are the menu, the rest probably the larger image | Android with `c7810000` and no new log from macOS |
| **R4**, starts 1 to 3 | as R2. With `baldur-start-counter=1` the kernel log says `start counter: found, start 1`, then 2, then 3 | `found, start 1` each time: the RAM does not keep the line over the restart. `none`: something overwrote it between stage0 and the kernel |
| **R4**, start 4 | **Android, and sign 1 says stage0.** No macOS log for this start; sign 2 is the value of R1 + about 5 s. A fifth start is macOS again, with `start 1` | macOS: the counter was not kept. Android with `c7810000`: this start itself failed, no result |

What nobody sees this way: the picture. Whether the menu was drawn, upright and readable, needs an eye or a photo in R2.

**R5, the request.** Run any lab image whose kernel writes the word (`next start: Android` in its log), plain or as a `twin`. After its restart: `fastboot boot out/twin.img`.
Good: Android, sign 1 says stage0, sign 2 is the value of R1 without the 5 s of the menu, and no new log from macOS. Then RAM keeps its content and the way back works.

**Through Android or not.** With today's `boot_b` a lab image restarts into Android, and `lab-run.sh` goes on from there. Android has then had the line in its own
memory. A good result of R4 or R5 on this way counts all the same; a bad one (macOS starts) proves nothing.

**R4 is only a test of the counter if four things hold:**

- **No Android between the starts.** The counter's line is ordinary memory for Android (`c20c0000-d77fffff : System RAM`), which may put anything there. The usual way
  back, macOS -> Android -> `to-fastboot.sh`, therefore spoils it: if the fourth start is macOS then, it proves nothing. macOS has to restart straight into
  fastboot. `autoreset=<s>` of our kernel is made for that (after `<s>` seconds it restarts with "bootloader" as the reason), but it has not been seen on this tablet.
- **macOS must not wipe the counter.** The driver for that is in the kernel, but **off without an argument**. Level 2 (`baldur-start-counter=2` or `baldur-platform=2`) wipes after
  3 minutes and at every orderly restart; level 1 only looks and logs. Neither the arguments of day 105 nor those of `grow380-lab` name it, so with these images nothing
  is wiped and R4 can be done, only without the lines `start counter:` in the log. With them: `baldur-start-counter=1`.
- **macOS must not ask for Android**: a lab image with the word needs `baldur-next=menu`, or the second start is Android already.
- **No power off**, also not by holding the power key: the RAM is lost then, and the four starts begin again with the first.

A failed R4 with `fastboot boot` does not yet mean that it fails from `boot_b`: fastboot receives the image into RAM first, perhaps over that line.

## Results on the tablet

**26 December 2026, 00:57 to 01:58, nobody at the tablet.** Script `work/drivers/deploy/tests/ramtests.sh`, log `logs/ramtests-102.log` (private). Everything from RAM with
`fastboot boot`; nothing was written, `boot_b` is stock.

| test | result | measured |
|---|---|---|
| **R1** | **good**: Android from stage0, with root | `Kernel code` at `cc010000`; its kernel started **23 s after the OKAY: the reference value** |
| **R2** | **good**: the countdown, then macOS, restart after 300 s, Android back | log 102; macOS starts 11 s later than from the plain image (second 55 of the kernel's clock, log 101: 44) |
| **R4**, starts 1 and 2 | macOS each time, as it should be | logs 103 and 104. No word about the counter: with an empty one macOS starts as well |
| **R4**, start 3 | **no result**: OKAY at 01:18:44, then no Android and no kernel log | see below |
| **R4**, start 4 | **not done**: the tablet was not in fastboot any more | |
| **R5**, 27 December | **no result**: the word was written (`BALDUR Lab: next start: Android` at second 944 of round 107, kernel 119), then Android ran for a minute, and `fastboot boot twin.img` gave macOS | as written above: on this way Android lies between the write and the read, and a bad result proves nothing. The word can only be judged after the write to `boot_b`, or in an attended R3 |
| R3, the picture | not done: needs somebody at the tablet | |

The log's last line says `R1=FAIL`. That was the script: it did not expect the blanks in front of the line from `/proc/iomem`. The values are good and the script is corrected.

**Start 3.** By all signs the tablet is in Android's charger mode, the one for charging while off (USB `05C6:F000`; no adb, no fastboot; nobody has seen the screen). It stays there until
somebody holds the power key.

- *Seen:* the Mac's USB record says this device appeared at 01:25:34, 410 s after the OKAY. In the rounds before, Android was back 360 to 363 s after it.
- *Probable, not proven:* macOS ran its 300 s, and the restart after it ended in charger mode. A start 3 that went there at once would have appeared some 6 minutes earlier,
  unless the device was there before and only connected again. There is no kernel log of this start.
- *Not known:* why. The battery was at 100 % with the charger attached in logs 102 to 104. It is the first round in the lab's saved outputs that did not come back.

**What follows for the design: nothing changes.** A start that the firmware makes in charger mode can happen at any restart, so it must do no harm. stage0's rule for it, *charger mode ->
Android's kernel at once, no menu, counter and request left alone*, is the right one: the tablet then shows its charging screen as it does today, and the power key gets it out. With
macOS there instead, a tablet that should only charge would start a whole system. Two limits:

- The rule is tested on the Mac only (`test_charging_is_androids`). This event does not test it: if the reading above is right, that restart came
  from the stock `boot_b`, without stage0.
- It makes the event harmless, **not short**: nobody at the tablet means no adb and no way on, with `boot_b` written or not. After the power key the menu and macOS follow, not Android.

**What remains before the write to `boot_b`:** the power key (the owner, about 28 December), then **R4 from start 1** (the RAM is lost, starts 1 and 2 do not count any more), and R5:
`baldur-m3-meas117c-lab.img` from RAM, after its restart `fastboot boot out/twin.img`. R3 and a look at the picture while somebody is there.

**28 December 2026, 02:03 to 02:37, nobody at the tablet.** The same script, log `logs/ramtests-135.log` (private), run as the fifth night queue after the lab's rounds of the night, the
charger attached, the battery at 100 %. Everything from RAM; nothing was written.

| test | result | measured |
|---|---|---|
| **R1** | **good** again: Android from stage0, with root | `Kernel code` at `cc010000`, its kernel 23 s after the OKAY |
| **R2** | **good**: macOS, restart after 300 s, Android back 6 minutes after the OKAY | log 135; macOS at second 55 of the kernel's clock, as on 26 December |
| **R4**, starts 1 to 3 | macOS each time, as it should be | logs 136 to 138, 300 s each, Android back 6 minutes after each OKAY; the twin's macOS has no `baldur-start-counter`, so no counter lines |
| **R4**, start 4 | **macOS, by the timing** (no root 4 minutes after the OKAY, Android 6 minutes after it, as after a run of 300 s); no kernel log of this start: the script's pull came back empty and the next queue's round then overwrote the flash ring | **proves nothing**, as "Through Android or not" says: Android ran between every two starts and had the counter's line in its own memory |

So the counter is still untested, and this way cannot test it. **Next for R4:** a twin whose macOS restarts straight into fastboot, `autoreset=<s>` in its line (not seen on this tablet yet;
a twin of the `grow380-lab` words with `autoreset=330 baldur-start-counter=1`), so that nothing runs between the four starts; the script then reads `start counter: found, start N`
in each log and expects Android at once from the fourth. Until that, or an attended R4 with the tablet kept in fastboot by hand, W4 waits.

## Limits

- **One key.** Volume Down and Power are on the power chip, behind another bus, and are not read. No touch.
- **Not seen on the tablet yet:** the picture, the key at that moment, how long drawing takes without caches, a start in charger mode through stage0.
- **The watchdog.** The firmware hands over a running 30 s watchdog (`board.toml` at `uefi-watchdog=1`, `BootReset.c`). We know of nothing that feeds it before
  macOS's kernel does, so the menu's time comes out of these 30 s: 5 s as a rule, 15 s at most. How much of it the rest of the way needs has not been measured.
  `BootReset.c` writes `last-ping=N ms` into the `[reset]` part of the start log's report; none of the lab's saved logs holds that part so far.
- Volume Up held already at power-on is taken by the loader first: it chooses recovery. See the plan, section 4.
