# The start menu: macOS or Android at power-on (Y700 Gen 5)

Status 2026-12-30: **in the flash (`boot_b`): the tablet starts macOS by itself, no computer needed.** macOS answers the network 43 to 50 s after the restart. The menu, the key, both systems and the
quiet start after it were tried by hand from RAM; from the flash macOS comes by the countdown, and Android by macOS's own request, 6 of 6 since that request lies in the power chip ("The mark" below).

![The start menu](images/start-menu.png)

    loader -> stage0 (256 KiB, in front of both kernels) -> menu -> macOS's image, or Android's own kernel

The [menu source](../tools/boot-menu/start/) contains the arm64 entry point, charger check and jump in `stage0.S`,
the display, key and counter in `menu.c`, and the artwork generator in `art.py`. You can build and test the menu offline.
The output is an unconfigured 256 KiB prefix. **Do not boot or flash it.** It has no kernels, addresses or timing settings.
The references below to `bootimage.py`, partition rehearsals and installation describe the lab setup. The public tree
omits that packaging machinery, the device inputs and generated font data.

## What it shows

The whole screen, black, in landscape as macOS is: a title, two large cards (macOS and Android, each with its sign) and two lines about the key. The chosen card is told by
more than its colour: a white frame, a lighter ground, a tick, its sign in full colour, and inside it the countdown in words and as a bar. The other card is dim. The first
version was a box with two rows and a blue bar; the owner found that hard to read.

After the choice the card says "Starting…" and stays until the chosen system draws its own picture. Apple's sign comes from a font of the Mac that builds the menu, the robot is
drawn by `art.py`; both marks belong to their owners, and neither the generated pictures nor `stage0.bin` are in the repository.

## The key and the countdown

| you do | it does |
|---|---|
| nothing | the chosen system starts after 8 s |
| press Volume Up (50 ms or longer) and let go | the other card is chosen, the 8 s begin again |
| hold Volume Up for 1.5 s | the system that is chosen starts at once |
| keep pressing | 15 s after stage0 began the chosen system starts, whatever the key does |

- The highlight moves when the key is let go, so a long press starts the card one sees chosen. Until the afternoon of 30 December it moved when the key went down: holding it on macOS
  started Android, and the line below the cards did not say which key to hold.
- The 15 s are there because of the watchdog (see Limits). The countdown on the screen knows them: a press after 12 s shows 3 s, not 8.
- A press that begins just before the end of the 8 s still counts; at the end of the 15 s it does not. Contact breaks shorter than 20 ms do not end a press; pulses shorter than 50 ms are not one.
- No menu and no waiting: when the tablet is only being charged (Android's kernel starts, for its charging screen), in the test image that always starts
  Android, and when the key's pin is not a plain input. In the last case the row that would be highlighted starts at once.

`bootimage.py twin --window MS --hold MS --total MS` changes the three times (5000, 1500 and 15000 without them; the owner's image has 8000: 5 s were too short to reach the key, 10 s felt long). `twin` refuses an image that would not fit into the boot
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

The [kernel driver](../src/UniXNU-baldur/package/BaldurLab/NextStart.h) decides whether to ask for Android at the next start.
These settings apply to the running macOS kernel.

| boot arguments | every restart of this macOS brings |
|---|---|
| none (the day image) | the menu, then macOS |
| `baldur-lab=<s>` (a test) | Android |
| `baldur-next=android` | Android; for an image somebody starts by hand and wants to come back from |
| `baldur-next=menu` | the menu, also for a test (for R4) |

The word is written when the lab driver starts, a few seconds into macOS, and again right before the test's own restart. So a panic, a hang and the watchdog bring
Android as well. The log says `BALDUR Lab: next start: Android`.

What it cannot do:

- **It needs RAM that keeps its content over a restart**, as the counter does. It does: seen on 30 December, with the menu in the flash (R5 below).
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
- MMU and caches are off, so every access is aligned. Nothing is computed there: `art.py` stores finished pictures as runs of one colour, column by column (a column of the
  landscape picture is a piece of one panel row), 88 colours in the latest local build, equal columns once. When the choice moves only the cards are painted again, then only the seconds and the bar.
- The folder `start/gen/`, and `stage0.bin` too, hold pictures of a font's characters: they are built, not exported. `LABEL_FONT=file` names another font.
- The C code has 16 KiB of stack below the counter's line, no writable data and no absolute address; `build.sh` and `stage0.ld` refuse anything else.
  The December 30 build used 180,338 of the 262,144 bytes. Fonts, Pillow and compiler versions affect the size.

## Tests on the Mac

On Apple silicon, use Python 3 with Pillow, Xcode command line tools, and Homebrew LLVM and LLD. Run from the public repository root.
Use the lab environment if that is where Pillow is installed.

    source venv/bin/activate
    python3 -I tools/boot-menu/tests/test_menu.py -v

The [offline test](../tools/boot-menu/tests/test_menu.py) builds in a temporary directory and checks the header and the blank settings.
It runs the C menu with AddressSanitizer and UndefinedBehaviorSanitizer on simulated key presses, a mock power chip and synthetic
device trees. It checks the actual counter after six starts. No device, original boot image or system setting is involved.
The short press uses a timer, so an overloaded host can miss it. The arm64 entry point is compiled but does not run in this test.

To keep a local build for inspection, run `PYTHON=python3 bash tools/boot-menu/start/build.sh`. Set `LLVM_BIN` to the directory
of Homebrew's LLVM tools and `LD_LLD` to the linker executable if they live outside the default Apple silicon prefix.
Keep `start/gen/`, `stage0.bin` and any ELF output private.

### Additional tests in the lab

These older checks use the private packaging tools and copies of the tablet's files. They are included here as a record of the tests performed.

    cd work/drivers/deploy
    start/build.sh
    python3 tests/test_start.py        # about 3 minutes, on a Mac that does nothing else: the finger is a thread with a clock, and a busy Mac makes it miss presses; Stage0 alone: python3 tests/test_start.py Stage0

`tests/run_stage0.c` runs the very bytes of `stage0.bin` on the Mac's arm64 processor. The pin, the counter, the stack and the panel are plain memory, with
forbidden pages around stack and panel; a second thread plays the finger; the jump into a kernel is caught and reported.

- Which kernel starts and when: no key, one, two and three presses, a long press, a loose contact, a spike, a press at the last moment, presses that
  go on beyond the longest time.
- macOS's request: Android at once in every state of counter and key, once only; half a word or a wrong bit is no request. The word and the address are the same in
  `menu.c` and in the kernel's `NextStart.h`; that comes with the patch
  and has its own small test, `package/BaldurLab/tests/next_start.cpp`.
- The counter in each case, also after a series of crashes.
- **The picture pixel by pixel**: the whole screen compared with `art.py`'s own pictures.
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

**30 December 2026, 10:38 to 11:24, the owner at the tablet.** Everything from RAM; nothing was written.

| test | result |
|---|---|
| **R2**, the picture | **good**: upright, readable, macOS after the countdown |
| **R3**, the key | **good**: a short press chose Android, and Android came through stage0 (`Kernel code` at `cc010000`) with root |
| the new picture, 256 KiB | **good**: menu, switching there and back, macOS. Android from the same stage0 with a fixed start: `Kernel code` at `cc210000`, its kernel 23 s after the OKAY |
| "Restart to Android…" in the Y700 menu of macOS | the restart works and the kernel says `next start: Android, asked by a program`; whether stage0 finds the word needs the write, or Volume Down held over the restart (R5) |

**Review by GPT-6.3 Astra, 30 December, before the write.** Two rounds over the menu, the start code, the image builder and the script that writes the partition. It said "do not write", and it was
right about the script: undo would have put the old backup over a newer Android; a file that ends too early is no error for `dd`, so the footer could have been left pointing at an overwritten
block; a full `/data` could stop the rescue. Corrected, with a test for each. In the start code the splash memory is now cleaned from the caches before the first pixel, and
the charger check reads only inside its bounds and wants the whole word. 38 tests; both systems started from RAM again afterwards (Android's kernel 22 s after the OKAY).

**30 December 2026, 12:2x: the write.** The first try wrote nothing: the tablet's own `dd` (toybox) does not know `conv=nocreat` and stopped at the first block, which the script noticed by
reading back (`boot_b` still Android's, byte for byte). Neither the tests on the Mac, whose `dd` was a stand-in, nor the dry run could show that. The word is gone, the stand-in is now as strict as the
tablet's, and the real script was run on the tablet against a copy of the partition behind a loop device: write, undo, write, and an undo after the write had been killed half way, each read back
right. Then the write itself: read back from the flash, the hash is the image's.

| from the flash | result |
|---|---|
| restart out of Android, nobody presses | **macOS**, on the network 50 s after the restart was asked for |
| **R5**: `sysctl debug.baldur_next_android=1` in macOS, then its ordinary restart | **good**: Android without a menu, with root, `Kernel code` at `cc210000`: from stage0. The RAM keeps the word |
| fastboot out of Android | still reachable, as before: the way back in an emergency |
| restart out of fastboot | macOS again, 43 s |
| the owner's hands: power off and on, the countdown, a short press | **good** |
| a long press | **not good**: see "The key and the countdown" for what was changed |

**The word in RAM often does not live through the restart** (seen the same afternoon). The kernel's log says each time that it was written; of about 17 restarts that asked for Android,
stage0 found it in roughly every fifth. What the power chip's own log says about two of those afternoons' restarts:

- `pon248`: eight starts in a row by an ordinary hard reset, no lost supply among them, and the word was gone all the same after one of them. So a hard reset alone can lose it.
- `pon249`: a restart out of macOS after which the owner felt the tablet vibrate again and again: at least five times the supply failed and the tablet started anew by itself (`SMPL`,
  `UVLO`, battery full at 4.53 V, charger and computer attached). RAM cannot live through that. The cause of the failing supply is open (`baldur-restart.md`).

So "Restart into Android…" was a request, not a promise, and it left the Y700 menu for an afternoon (day114). With the mark below it is back (kernel 162, day116). The counter of
unfinished starts lies in the same line of RAM and forgets as well. A warm reset, which would keep the supply on, was tried once (round 248, `baldur-reset=1`): macOS came again, and the power
chip noted a hard reset like all others. The firmware offers the call and does not do what its name says.

**The mark (kernel 161, a new stage0): in the flash since 16:55, and it works.** The same request also goes into two spare bytes of a small memory in the power chip, the kind
of memory in which the chip's own log lived through those failures. stage0 only reads it, and shows its usual menu with Android chosen, so there is a way past it; without a usable key it does
not count. Whichever system comes up takes it away: macOS's kernel, or a script in Android (`next-android.sh`). A second failure in the middle of a start therefore finds it again. The code
is `BaldurLab/NextStart.h` and `start/menu.c`. GPT-6.3 Astra reviewed it and found five faults, all corrected: taking the request back could report success while the mark stayed, two
requests at once could mix, one failed look at the chip was final, the mark counted without a key, and the image builder took an old stage0.

| on the tablet, 30 December | result |
|---|---|
| the two bytes (PMK8850 `sdam@b600`, `0xb0` and `0xb1`) before the first use | zero, like everything around them; Android uses byte `0x50` of that memory |
| written by Android, then a restart forced with the power key, macOS twice, fastboot, the new stage0 from RAM | still there; the menu chose Android and nobody pressed |
| written by macOS (day115), then its ordinary restart | found by Android, which took it away |
| **from the flash: Android, macOS, Android, nobody touches anything** | **4 of 4.** Android answers 88 to 90 s after the request, including a minute waiting for the confirmation dialog. The power chip's log has four lost supplies from this time |

`tests/roundtrip.sh` does the last one. The image was written over the second version after a rehearsal on a copy (write, undo, write, an interrupted write and undo) and read back right.

The mark also helps on the way out of Android: before `tools/to-fastboot.sh` restarts the tablet it sets the mark, because the loader sometimes misses the request for fastboot (three of five
that afternoon, the last start after a hard reset). Then Android comes back by itself and the script can try again.

**17:30, day116** added the menu item. The update followed the same rehearsal. Both additional scripted round trips worked
(88 and 89 s). The menu item still needs a test by hand.

**12:53: the second write**, with that change. First from RAM with the owner: held on macOS, macOS starts at once. Then rehearsed as an update on a copy, then written over the first version, read back right. From the flash the owner chose Android with a short press
and held the key: **good**, Android answered 31 s after the restart was asked for.

## A quiet start

White text used to run over the panel between the menu and the desktop. It had four sources, and each needed its own answer:

| what stood there | from | answer |
|---|---|---|
| the log of every firmware driver, before UniXNU's picture | Mu-Silicium's `FrameBufferSerialPortLib`: no serial port, so the panel is the log, with a pause after each line | `firmware/mu-silicium/quiet-panel-log.patch`: only an assertion, an exception or a failed hand-over is drawn |
| "Booting macOS in 3 s" and a list nobody could operate | UniXNU's own menu | `timeout = 0` in `board.toml` and `patches/unixnu/0008`: no menu is drawn. When an entry fails it appears with the error |
| two dozen lines of addresses | DarwinBoot, before it starts the kernel | `patches/unixnu/0007`: only with `vc-text=1` |
| the kernel's own log | `vc-text=1` in the image | the word is gone from the day image; the log goes to the flash as before |

To see all of it again: `vc-text=1`, and the firmware built with `-DFB_LOG_ALL`. A trap on the way: `unixnu build package` does not build the firmware; `unixnu build firmware` does.
From the OKAY to a macOS that answers the network it took 62 s with 10 s of menu and 59 s with 8 s, against 65 to 73 s before.

## Limits

- **One key.** Volume Down and Power are on the power chip, behind another bus, and are not read. No touch.
- **Not seen on the tablet yet:** a start in charger mode through stage0.
- **Android's updates**: one that writes `boot_b` removes the menu. This tablet gets none.
- **The watchdog.** The firmware hands over a running 30 s watchdog (`board.toml` at `uefi-watchdog=1`, `BootReset.c`). We know of nothing that feeds it before
  macOS's kernel does, so the menu's time comes out of these 30 s: 8 s as a rule, 15 s at most. How much of it the rest of the way needs has not been measured.
  `BootReset.c` writes `last-ping=N ms` into the `[reset]` part of the start log's report; none of the lab's saved logs holds that part so far.
- Volume Up held already at power-on is taken by the loader first: it chooses recovery. See the plan, section 4.
