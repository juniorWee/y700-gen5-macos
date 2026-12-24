# baldur-sleep: a system sleep that switches nothing off

Status 2026-12-24. Written, compiled with the build's own flags, tested on the Mac. **First run on the tablet (three rehearsals, level 1): a kernel panic before any core
stood still.** The loop over the cores ran to `MAX_CPUS`, and `cpu_datap()` asserts that the core exists (`cpu_common.c:87`, core 8 of 0 to 7). Fixed; the host test had `MAX_CPUS`
equal to the number of cores and could not see it, now it has more and finds the old code. The panic did not end in a restart either: it stood still for a night. Since then a panic
restarts at once when nobody is there (`baldur-lab`), and after a minute on the screen otherwise. Not run again yet. Off without `baldur-sleep`.

## Decision

The smallest safe step is Linux's s2idle, without any deeper state: macOS stops its drivers as on every Mac, then **no core is switched off**. Cores 1
to 7 stand still in bound kernel threads with interrupts masked; the boot core looks at the power key and a time limit twenty times a second and pings
Gunyah's watchdog. They wait in WFI, or in the retention state (PSCI `0x4`) that `baldur-cpuidle` already uses on this tablet. Never used: CL5
(`0x01000054`), SS3 (`0x0200c354`), `CPU_OFF`, `SYSTEM_SUSPEND`, any RPMh vote. So nothing has to be restored but the clock.

Before that comes a **rehearsal** (level 1): all cores stand still for some seconds while macOS and its drivers know nothing of it. It proves parking,
wake-up, clock and watchdog without the risky half (drivers going down, USB, lock screen).

What it does not do: CX, memory, display controller and the DSPs stay powered. How much this saves against a dark idle tablet is not known; it may be little.
Gain comes later, when drivers give up their votes. The log compares the chip's own sleep counters before and after.

## Boot arguments

| argument | effect |
|---|---|
| `baldur-sleep=0` or absent | nothing |
| `=1` | rehearsal, only with `-test` or `-dark`. First time WFI, from the second time retention |
| `=2` | macOS may sleep, cores in WFI |
| `=3` | the same, cores in retention |
| `baldur-sleep-max=<s>` | wakes by itself. Default 30 with `-test`, 45 with `baldur-sensors=2`, else 120. 0: only by the key; never more than 60 s when the key cannot be read |
| `baldur-sleep-test=<s>`, `-count=<n>`, `-gap=<s>` | sleeps by itself, first after s seconds, n times (1), so far apart (60) |
| `baldur-sleep-dark=<s>` | daily use: sleeps when the panel was dark that long and no sound plays (0: never) |

Level 2 or 3 falls back to 1 while `baldur-usb` is 2 or 3 and `BaldurUsb` is one that does not take its host down.

The kernel's half is `src/UniXNU-baldur/patches/xnu-12377/0130-baldur-s2idle.patch`, the board's `package/BaldurIdle/BaldurSleep.cpp`. `BaldurUsb` takes its
host down before a sleep and starts it anew, `BaldurAudio` switches the amplifiers off, `BaldurDesktop/tune.sh` lets macOS sleep only when the image has
`baldur-sleep=2` or `3`.

Tested on the Mac: the kernel's half with eight threads as cores (200 sleeps, stray IPIs, a core that stays busy; address, undefined behaviour and thread
sanitizers): no wake-up lost, not a tick of the clock lost or invented. That cannot show what the hypervisor, the interrupt controller or real drivers do.

## Our drivers

Judged by reading the code. "Freeze": what happens at level 1, and at 2 and 3 to every driver without sleep handling.

| driver | freeze | macOS sleep (2, 3) |
|---|---|---|
| UFS | survives: commands finish in memory, the interrupt waits | the same; no hibern8, no rail change |
| Wi-Fi | survives; the access point may drop a long sleeper (group key) | no hooks; `onLinkLost` leads to a new join. AWDL knows sleep |
| Bluetooth | survives, chip stays powered | no hooks; devices may have to reconnect |
| touch | survives: polled, controller keeps power and firmware | the same |
| display (GOP), backlight | survive: panel controller stays on, backlight off before | the same; never the black panel of Gen 4 with state 3, because nothing loses power |
| GPU | survives | `iceland_gpu_sleep` around it |
| USB | survives | **does not**: Apple's xHCI driver saves and restores the controller, ours comes back dead (seen by MiaM1ku). So the host goes before the sleep |
| audio DSP | survives when silent; no freeze in daily use while sound plays | amplifiers off first |
| **sensors, light** | **on that DSP a watchdog bites after about a minute without service** (seen on the Pad 8 Pro, not measured here): sound and sensors would be gone until a restart | the same: hence 45 s |
| battery, charging | survive: the SOCCP charges by itself, limit included | the same |
| haptics, camera, video, SD, DP, thermal, buttons | survive: threads stand still, interrupts wait | the same; DP only logically |

## Tests

Every test is one `tools/lab-run.sh` run; append to the daily `baldur-boot-args`. `baldur-lab` counts macOS's clock, which stands still in a sleep.

**Test 1, silent, nobody there**: `baldur-sleep=1 baldur-sleep-test=90 baldur-sleep-count=3 baldur-sleep-gap=30 baldur-sleep-max=20 baldur-lab=300`

In the log, in this order (`BALDUR Sleep:`):

1. `level 1: power key readable, 1024 interrupt lines` (the number may be smaller, not 0) and `kernel 0 (0 is good)`.
2. Three times `all cores stop now`, then `sleep N over after 20000 ms by the time limit`, about 400 looks, 0 unread, 0 refusals, no `NOT all of them`.
   Also the first with `waiting in WFI`, the others `in retention`.
3. `test over: slept 3 of 3 times`.
4. After each sleep: Wi-Fi still has its address, touch still polls, no `DSP crashed`, no UFS or GPU recovery, no new USB lines. The calendar is right:
   the log's wall clock moved on by 20 s while its uptime did not.

`early` in the thousands means that an interrupt outside the masked lines stays pending (`last line` names it): harmless, but the boot core does not rest.

| next | arguments | question |
|---|---|---|
| 2 | `baldur-sleep=2 baldur-usb=0 baldur-sleep-test=120 baldur-sleep-max=30 baldur-lab=420` | does macOS go down and come back; Wi-Fi, touch, sound afterwards |
| 3 | the same with the daily `baldur-usb=2` | does the USB host start a second time (never run) |
| 4 | the same as 3, somebody presses the power key before the limit | wake by key, panel lit, lock screen |
| 5 | `baldur-sleep=3` | the same in retention |
| 6 | level 1, `baldur-sleep-max=60`, then `90` | does the sensor DSP survive longer than a minute |
| 7 | `baldur-sleep-dark=300` for a night, battery level before and after, against a night without | is it worth it |

## If it does not wake

1. The time limit wakes it: the boot core compares the raw counter itself, no interrupt of a device and no thread needed.
2. A core that does not park within 1 s, or does not answer within 0.1 s: no sleep, all go on, the log says which core.
3. The waiting itself hangs: nobody pings Gunyah's watchdog, the tablet resets after about 30 s and starts Android (macOS only ever starts by `fastboot boot`).
   `lab-run.sh` then fetches the log; its last line is `all cores stop now`, because the log is flushed right before.
4. A driver hangs on the way down or up (levels 2, 3): XNU's own watchdog panics after 180 s, which restarts the tablet (at once with `baldur-lab`, else after a minute).
5. By hand: the power key held for a long time (the PMIC's own reset).

Limit of point 3: it relies on the watchdog being armed (`uefi-watchdog=1`, as in every image). A hang in which the boot core still loops and pings is
ended only by the time limit, so tests always have one.

## Risks

- Clocks. `mach_absolute_time` stands still, so drivers' timeouts do not expire. The raw counter runs on; only `BootReset`, `BootLog` and `BaldurIdle` read it,
  all harmlessly. `mach_continuous_time` counts the sleep, also at level 1: Wi-Fi uses it for ages only (scan results, link up since; its timers run on
  the clock that stops), the DP display for time stamps. In user space, timers on the continuous clock fire after the sleep, as on every Mac.
- Interrupt lines are switched off at the distributor and on again. A line that a driver switches on in between is caught by the second round.
- Levels 2, 3: macOS locks the screen, and there is no keyboard. The user would have to turn that off (`sysadminctl -screenLock off`, needs the
  password) or use a USB or Bluetooth keyboard.
- Every wake-up of macOS is a full one, also by the time limit; the panel stays dark then, but applications run.
- With `baldur-sensors=2` and the limit of 45 s, a night consists of short sleeps. Level 1 suits that better than taking all drivers down each time.

## Unknown

- Power saved; whether `ram@c3f0000`'s counters move at all.
- Whether all eight cores in retention at once is treated by the firmware as something deeper. Each asks only for `0x4`, a core state; MiaM1ku reports eight cores
  in it on this tablet. That is why the first rehearsal uses WFI.
- The true time of the sensor DSP's watchdog here, and whether its stream continues after a pause.
- Wi-Fi after minutes; how Bluetooth devices take it.
- The second start of the USB host; what a disk that was mounted on it does (it is pulled out).
- What macOS's daemons and applications make of a sleep on this board.

## Origin and licences

Everything here is written anew; no code was copied. BSD-2-Clause-Patent, except `0130-baldur-s2idle.patch`: APSL-2.0, like the XNU files it changes.

| source | licence | taken |
|---|---|---|
| yzddmr6/onepluspad-2pro-macos, k27 patch 0062 (from lenzhang's and leozhang's UniXNU-xiaomipad8pro) | repository BSD-2-Clause-Patent, XNU patches APSL-2.0 | the method: bound threads, polling boot core, clock set back |
| MiaM1ku/Y700-5th-Gen-macOS (the same tablet) | s2idle patch APSL-2.0, `BaldurHostSleep.h` BSD-2-Clause-Patent | facts: eight cores in retention work, the xHCI must go first, lock screen trouble |
| chenyuhao0628/legion-y700-gen4-macos 3cca6ef, f467c14 (SM8750P) | BSD-2-Clause-Patent | facts: state 3 lost the panel, state 2 worked with a new Wi-Fi join; tests limited to 30 s |
| Nothing1024/y700-gen3-macos 49a592c | BSD-2-Clause-Patent | nothing: its "s2idle" is a counter in a screen-off state machine, no core is parked |
| joonhoekim/tb323fu-linux | GPL-2.0 | facts only: s2idle works on this tablet, cluster states at run time reset it |
| Linux s2idle | GPL-2.0 | the idea only |
