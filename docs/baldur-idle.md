# baldur-idle: idle cores in retention, the GPU on a dark panel, clocks that follow the work, a system sleep

Status 2026-12-23: retention (levels 2 and 3) **runs on the tablet without trouble**; what it saves is not measured, so it is off by default. Never use
level 4. The clocks by load and the system sleep have **not run on the tablet yet**. Package `package/BaldurIdle`, archive `libBaldurIdle.a`
(`scripts/build-baldur-idle.py`). Sources and licences: `UPSTREAM` in the package. Firmware: none. User space: nothing.
Kernel patches, both in the series: `0115-baldur-cpuidle-hook` (needed for the idle states) and `0130-baldur-s2idle` (only for the sleep). The archive
links without them.

## What the chip offers

| state | PSCI number | entry / exit / pays after (us) | live.dts | here |
|---|---|---|---|---|
| WFI | - | - | - | today, levels 0 and 1 |
| "ret" (C4), cpu0-5 | 0x00000004 | 93 / 129 / 560 | 316-325 | levels 2 and 3 |
| "ret" (C4), cpu6-7 | 0x00000004 | 172 / 130 / 686 | 327-336 | levels 2 and 3 |
| cluster, "ret-pll-off" (CL5) | 0x01000054 | 2150 / 1983 / 9144 | 337- | level 4 |
| whole system (SS3) | 0x0200c354 | 2800 / 4400 / 10150 | after CL5 | not used |

- There is **one** state below WFI for a core. It is retention: registers, caches, timer and interrupt controller stay, `CPU_SUSPEND` returns like
  a function. So nothing has to be saved, and levels 2 and 3 differ only in when they use it.
- Android on this tablet (354 s after its start, read on 2026-12-23) had spent 71 to 84 % of every core's time in that state, with no request counted as
  rejected. Its GPU driver has IFPC on (counter 0x28b0b) and an idle timer of 80 ms.
- **CL5 and SS3 at run time reset this tablet.** joonhoekim found it under Linux: cpu0-4 do not come back, about 1.5 silent resets an hour, and no
  saving that could be measured (658 / 659 / 621 mW). Level 4 therefore needs a second boot argument and should stay off.

## Boot arguments

| argument | meaning |
|---|---|
| `baldur-cpuidle=0` or absent | nothing: no hook, no thread, no log; `cpu_idle` runs its own `wfi` behind one check for NULL |
| `=1` | the WFI, timed; PSCI's answers; what level 2 would have done |
| `=2` | retention when the core's timer is far enough away and its last idles were long enough; panel lit and a touch within the last second: WFI |
| `=3` | also when only the timer promises it: first WFI for as long as retention needs to pay, then retention |
| `=4` with `baldur-cpuidle-cluster=1` | as 3, and CL5 on a dark panel. Dangerous, see above |
| `baldur-cpuidle-lit=<us>` | longest wake-up on a lit panel (500) |
| `baldur-cpuidle-touch=<ms>` | only WFI for so long after a touch (1000) |
| `baldur-cpuidle-ab=<s>` | level 1 and the wanted level in turns, each with the battery's power in the log (at least 20; use 60 or more) |
| `baldur-gpuidle=1` | panel dark for 2 s: the GPU at its lowest clock without a memory vote (`iceland_gpu_sleep`, which nobody calls today) |
| `baldur-sleep=0` or absent | nothing; macOS stays forbidden to sleep |
| `baldur-sleep=1` | the board alone, only with `-test` or `-dark`: all cores stand still, macOS and its drivers are not told |
| `baldur-sleep=2` / `3` | macOS may sleep; its cores wait in WFI / in retention |
| `baldur-sleep-max=<s>` | wakes by itself (0: only by the power key). Default 30 with `-test`, 45 with `baldur-sensors=2`, else 120 |
| `baldur-sleep-test=<s>` | sleeps by itself, so long after the driver's start; at level 1 first in WFI, from the second time in retention |
| `baldur-sleep-count=<n>`, `baldur-sleep-gap=<s>` | so many times (1), so far apart (60) |
| `baldur-sleep-dark=<s>` | daily use: sleeps once the panel has been dark for so long and no sound plays (0: never) |

`sysctl debug.baldur_cpuidle=<0..3>` (root) changes the level while macOS runs, also back to 0. The last report is the property `BaldurIdle` of the
platform expert in the IORegistry; the log has three lines a minute, after fifteen reports every ten minutes.

For other drivers (`BaldurIdle.h`): `baldur_idle_touched()` from the touch driver (**without it the touch rule never applies**),
`baldur_idle_panel()` when the panel goes on or off (without it `baldur-gpuidle` looks once a second, ten times a second while parked),
`baldur_idle_hold(true/false)` for hardware that cannot bear the longer wake-up. MiaM1ku has such a hold for USB devices; whether this
tablet needs it is not known.

## System sleep

As Linux's s2idle: macOS stops its drivers, then no core is switched off. Every core but the boot core stands still in a kernel thread of its own with
interrupts masked, in WFI or in the retention state from above; the boot core looks at the power key and the time limit twenty times a second and pings
the watchdog every five seconds. No cluster state, no supply vote, no reset vector: only the clock has to be set back. `mach_absolute_time` stands still
meanwhile, the calendar does not. A core that does not follow within a second ends the sleep before it begins. If the waiting itself hangs, the
watchdog restarts the tablet into Android after 30 s.

The panel goes dark first; the USB host is taken down and started anew (`baldur_usb_sleeps`; without that part level 2 falls back to 1 while
`baldur-usb` is 2 or more). Wi-Fi, Bluetooth, touch, storage and the DSPs keep their power and simply find that time has passed. **The sensor
domain on the audio DSP must not be left alone for about a minute**, hence the limit of 45 s with `baldur-sensors=2` until that is measured here.

What a sleep saves until more is done: the cores, not the chip. The always-on block, CX and the memory sleep only when every driver has withdrawn its
RPMh votes, and none does (GPU: GX held on for ever; display, Wi-Fi, USB, audio DSP: no sleep handling). The log compares the chip's own sleep
counters (`ram@c3f0000`) before and after, which shows it.

## Tests, in this order

1. `baldur-cpuidle=1`. PSCI line, `wakes/s`, `level 2 would retain`. High wake-ups with short lengths mean that polling drivers have to go first.
2. `baldur-cpuidle=2 baldur-cpuidle-ab=60` on battery, screen untouched, ten minutes or more; then touch, scrolling, sound, Wi-Fi, a USB keyboard.
3. The same with `=3`.
4. `baldur-gpuidle=1`, panel off and on several times.
5. The sleep, each step only after the one before: `baldur-sleep=1 baldur-sleep-test=90 baldur-sleep-count=3 baldur-sleep-gap=30 baldur-sleep-max=20`;
   then `baldur-sleep=2` with `baldur-usb=0`; then with USB; then the key before the limit; then `=3`. What the log has to show: [baldur-sleep.md](baldur-sleep.md).

## Missing

- GPU slumber and IFPC. Our driver holds the GMU's OOB vote for ever, so GX never loses power. It takes: release the vote, `PREPARE_SLUMBER`, GX's
  GDSC off, and the whole a8xx start again at the next submission. No SM8850 port has it.
- Polling threads (touch 8 ms lit and 40 ms dark, buttons 20 to 50 ms, GPU clock 8 and 24 ms, battery) should become interrupts. mzakamin's port gained more
  from that than from any state.
- The display's own idle (the panel controller stays on when the backlight is off).

## Clocks that follow the work

Until 2026-12-23 `BaldurPower` held both clusters at the highest level that temperature and battery allowed, also with the cores 90 % idle: 2.9 and
3.9 GHz, and a resting chip of 60 C and more. `BaldurPower/LoadPolicy.h` (host test `BaldurPower/tests/load_policy.cpp`) now chooses the level 50 times a
second from the busiest core of each cluster, with the idle times this package counts (so `baldur-cpuidle` must be 1 or more): up at once, down after
100 ms of less. A finger within the last second holds 78 % of the top level, 30 pictures a second or more hold 58 %. The temperature rules stay above it.

| argument | meaning |
|---|---|
| `baldur-cpu-load=0`, `1`, `2` | the highest level allowed, the same and count, by the work. `sysctl debug.baldur_cpu_load` changes it while macOS runs |
| `baldur-cpu-ab=<s>` | by the work and at the limit in turns; a line `BALDUR Load:` for each turn with clocks, temperatures and the battery's power |
| `baldur-cpu-boost=1`, sysctl `debug.baldur_cpu_boost` | while a finger is on the glass (last second) or pictures keep coming (from the first picture after a pause of 100 ms, `baldur_cpu_moved` from the display driver), both clusters take the highest level the temperature allows and the memory its top rung. `sysctl debug.baldur_cpu_boost` changes it. An experiment after round 67 (docs/performance.md): the clocks held high all the time took the small late pictures away; this does the same only while something moves |
| `baldur-cpu-floors=<n>`, sysctl `debug.baldur_cpu_floors` | the clock levels kept however little there is to do, in percent of the top: 0 (default) dark 20, a finger 78, pictures coming 58, still 30; 1: 20 / 50 / 30 / 15, and the memory's rungs 2 and 1 instead of 4 and 3; 2: hardly any (level 1, no memory floor): the clocks follow the work alone. Build 95; measured by lab mode 1750 (the idle desktop's power) |
| `iceland-gpu-burst-busy=<percent>` | the GPU does the same: moving pictures raise its clock only when it is that busy, or after a finger |
| `iceland-gpu-floor=<MHz>` | the clock the GPU does not go below while pictures move, one of its table's; absent: 902 (kernel 120, not run yet; `performance.md`) |

Not measured on the tablet yet.

## Heat: what the idle desktop takes

The owner finds the tablet warm (2026-12-24). Round 70's idle desktop (lab 900's quiet minutes) took 5.9 W with the clusters held at level 15 of 27 by the
"pictures coming" floor (58 %): something repainted at about 16 pictures a second. Lab mode 1750 (`heat96-lab`, build 96) measures the idle desktop in
five stretches of 300 s: as it is, lower floors (`debug.baldur_cpu_floors=1`), hardly any (2), lower floors at 60 Hz, as it is at 60 Hz; with
`baldur-cpuidle=2 baldur-cpuidle-ab=150` the retention state alternates inside each stretch. The power is the battery driver's draw figure
(`baldur_battery_draw`, read every 5 s, averaged over each Load line); the tablet hangs on the USB cable throughout.

Round 73 (first run) is only half usable: macOS put the panel to sleep after a few minutes, so most stretches were measured dark, and the
Load line slows from every 60 s to every 600 s after its 15th line. Round 75 (`heat102-lab`, build 102: `caffeinate` keeps the panel lit,
the Load line stays at one a minute for 40 minutes) measured all five stretches lit, nothing moving (pictures in 0 to 3 % of the looks),
the battery full on the cable, the chip at 40 to 45 C:

| stretch | clock levels (of 27 / 26) | draw |
|---|---|---|
| as it is, 165 Hz | 8.3 to 9.0 / 7.0 to 7.4 | 3.9 to 4.1 W |
| lower floors, 165 Hz | 4.4 to 10.1 / 3.0 to 6.0 | 3.8 to 5.0 W |
| hardly any floor, 165 Hz | 1.3 to 4.3 / 1.0 to 2.9 | 3.85 to 3.9 W |
| lower floors, 60 Hz | 3.0 to 5.7 / 1.8 to 3.8 | 4.2 to 4.75 W |
| as it is, 60 Hz | 6.5 to 8.2 / 4.8 to 7.0 | 4.5 to 4.7 W |

- With nothing moving the ordinary policy already sits at level 8 to 9 of 27: the floors are not what heats the tablet at rest. Taking them
  away changes the draw by less than the noise (0.2 W between lines of the same stretch); the floors stay as they are.
- 60 Hz costs more than 165 Hz at rest, 4.5 against 3.9 W: the panel's 60 Hz mode is no saving on this tablet (the controller or the
  panel's own driver draws more in it). A lower refresh rate is not a lever against the heat.
- Retention (level 2) ran through both rounds without a refusal: 69 to 80 % of the idle time retained, wake-ups 2200 to 3200 a second;
  level 1 against level 2 is inside the noise once the start is over (3.88 against 3.80 W).
- The 5.9 W of round 70 against 3.9 W here: the difference is what moves on the desktop (repaints, the clocks they pull up, the GPU).
  The heat in use is composition and the picture path, not the idle policy; the window-drag work in performance.md is the lever.

