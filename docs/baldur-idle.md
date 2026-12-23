# baldur-idle: idle cores in retention, the GPU on a dark panel, preparation of a system sleep

Status 2026-12-23: compiles, host test of the state choice passes, **nothing of it has run on the tablet**. Package `package/BaldurIdle`, archive
`libBaldurIdle.a` (`scripts/build-baldur-idle.py`). Sources and licences: `UPSTREAM` in the package. Firmware: none. User space: nothing.
Patches (in `work/drivers/idle/`, not in the series yet): `0115-baldur-cpuidle-hook` (needed for the idle states), `0116-baldur-system-sleep` and
`0002-armcpu-sleep-board-poll` (for `patches/unixnu/`; both only for the sleep). The archive links without them; the log
names 0115 or 0002 when it is missing. Without 0116 macOS simply stays forbidden to sleep.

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
| `baldur-sleep=1` | says whether everything for a sleep is there |
| `baldur-sleep=2` / `3` | macOS may sleep; the boot core waits in WFI / in retention |
| `baldur-sleep-max=<s>` | wakes by itself (120; 0: only by the power key) |
| `baldur-sleep-test=<s>` | sleeps once, so long after the driver's start |

`sysctl debug.baldur_cpuidle=<0..3>` (root) changes the level while macOS runs, also back to 0. The last report is the property `BaldurIdle` of the
platform expert in the IORegistry; the log has three lines a minute, after fifteen reports every ten minutes.

For other drivers (`BaldurIdle.h`): `baldur_idle_touched()` from the touch driver (**without it the touch rule never applies**),
`baldur_idle_panel()` when the panel goes on or off (without it `baldur-gpuidle` looks once a second, ten times a second while parked),
`baldur_idle_hold(true/false)` for hardware that cannot bear the longer wake-up. MiaM1ku has such a hold for USB devices; whether this
tablet needs it is not known.

## System sleep

macOS stops the drivers, cores 1 to 7 go off (`CPU_OFF`), the boot core waits with interrupts masked, reads the power key five times a second and
pings the watchdog every five seconds. ArmCpu does this already in every image (`platform-sleep=1`), but its hook stands at the wrong place in
`ml_arm_sleep`: with today's patch 0001 a sleep would never end. Only the ADT's `sleep-disabled = 1` prevents it. 0116 moves the hook and lifts
the ban with `baldur-sleep=2`.

What a sleep saves until more is done: the cores, not the chip. The always-on block, CX and the memory sleep only when every driver has withdrawn its
RPMh votes, and none does (GPU: GX held on for ever; display, Wi-Fi, USB, audio DSP: no sleep handling). The log compares the chip's own sleep
counters (`ram@c3f0000`) before and after, which shows it. `CPU_OFF` for all but one core may also lead the firmware into CL5; Linux's s2idle did that
on this tablet without a reset.

## Tests, in this order

1. `baldur-cpuidle=1`. PSCI line, `wakes/s`, `level 2 would retain`. High wake-ups with short lengths mean that polling drivers have to go first.
2. `baldur-cpuidle=2 baldur-cpuidle-ab=60` on battery, screen untouched, ten minutes or more; then touch, scrolling, sound, Wi-Fi, a USB keyboard.
3. The same with `=3`.
4. `baldur-gpuidle=1`, panel off and on several times.
5. `baldur-sleep=1`; then `baldur-sleep=2 baldur-sleep-max=30 baldur-sleep-test=120`; then the key before the limit; then `=3`.

## Missing

- GPU slumber and IFPC. Our driver holds the GMU's OOB vote for ever, so GX never loses power. It takes: release the vote, `PREPARE_SLUMBER`, GX's
  GDSC off, and the whole a8xx start again at the next submission. No SM8850 port has it.
- Polling threads (touch 8 ms lit and 40 ms dark, buttons 20 to 50 ms, GPU clock 8 and 24 ms, battery) should become interrupts. mzakamin's port gained more
  from that than from any state.
- The display's own idle (the panel controller stays on when the backlight is off).
