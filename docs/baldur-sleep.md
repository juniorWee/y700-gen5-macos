# baldur-sleep: the whole chip asleep

Status 2 January 2027. **Off unless the boot words below ask for it.** With them, a minute after the power button all eight cores stand still and the chip, its main
supply and the memory sleep, for half an hour at a time. A press of the button ends it. Picture, touch, sound and Wi-Fi come back. On one TB323FU it is in
everyday use since 1 January.

| screen dark | power |
|---|---|
| macOS awake (28 December 2026: 3.7 W) | 0.77 W |
| asleep, with the main supply still on (31 December) | about 0.6 W |
| the whole chip asleep (1 January) | 185 ±3 mW |
| that, and five supplies around the storage and the USB port off | 157 ±2 mW |
| Android on the same tablet | 91 mW |

The last three were measured at the cable with the battery full and the charger stopped (a program on the computer at the other end reads it); while it charges the cable says nothing.

## How a sleep goes

1. **Who may sleep** (`SleepDaily.h`): the tablet is closed by its button or a cover for `baldur-sleep-dark` seconds, no sound plays, no monitor is on, nothing uses USB.
   Then macOS is asked to sleep, as by a closed lid on a Mac. Its programs and drivers are told before, and again when it wakes.
2. **The parts that can think for themselves go first,** while macOS still runs: the Wi-Fi radio off, Bluetooth's chip and the sensors at rest, the sound processor's graphs
   closed and its clocks given back, the USB host down, the display's settings saved and its power domain off.
3. **All cores stop.** The last one switches the graphics block's domain off, puts the storage's chip, link and clocks to rest, takes back the clock votes of whoever rests, hands the power
   controller a list of what may go (`SleepLists.h`), and asks the firmware for the chip's deepest state (PSCI `0x0200c354`).
4. **What wakes it:** the power button, the charger and an alarm, all three over the power chips' clock line at the wake controller (`WakeLine.h`). A core's own timer
   does not reach a chip in this state.
5. **Back:** the same core brings the storage back and compares its registers before anybody may run. A difference stops the machine: a controller that has lost its
   list would write anywhere. Wi-Fi loads its firmware anew and macOS joins by itself.

The first four sleeps after every start are short ones that the board takes alone, without a word to macOS. They prove that the alarm rings, and only then the chip may go
all the way down. `debug.baldur_sleeps` counts both kinds ("macOS's own").

## The three things that kept it awake

Everybody who tries this on the SM8850 will meet them:

1. **The Wi-Fi link's way into the memory never stood still.** The link's core asks for it as long as the PHY's pipe clock and aux clock run together, and keeps asking after
   they stop. With that the system network cannot stop, and the chip hangs on its way down. Stop the PHY's clocks first, then reset the core (`LinkOff.h`).
2. **The display's supply (`mmcx`) hangs on the main one.** It can only go if the display saves all its settings first (`PanelDomain.h`).
3. **The controller beside the PCIe links (the vendor calls it CESTA) never says that it sleeps.** Android puts it aside with two registers before its PCIe driver even
   starts: 1 to `0x1d08040` and 1 to `0x1d08048`. Without them the main supply goes off and the chip itself does not.

How each was found is in "It gets stuck on the way down", below.

## Boot words

None of them is set in `board.toml`. "Everyday" is what the tablet of the measurements above runs with; take them all, or none. They belong into `baldur-boot-args`:

```
baldur-cpuidle=3 baldur-sleep=3 baldur-sleep-dark=60 baldur-sleep-max=1800 baldur-sleep-deep=1 baldur-sleep-line=1 baldur-sleep-lists=5
baldur-sleep-votes=15 baldur-sleep-storage=4 baldur-sleep-watchdog=1 baldur-wifi-sleep=2 baldur-bt-sleep=3 baldur-audio-rest=1 baldur-panelsleep=7
baldur-panel-start=1 baldur-gpupower=2 baldur-mem=2 baldur-mem-base=1 baldur-llcc=4 baldur-llcc-island=1 baldur-usb-rails=2
baldur-lid=2
```

| word | everyday | what it does |
|---|---|---|
| `baldur-sleep=<0 to 3>` | 3 | 0 or absent: nothing. 1: the board alone, macOS is not told. 2, 3: macOS's own sleep, and macOS may begin one itself, too; its cores wait in WFI or in retention. Live: `debug.baldur_sleep_level` |
| `baldur-sleep-dark=<s>` | 60 | a closed tablet sleeps after so long (0: never). Live: `debug.baldur_sleep_after` |
| `baldur-sleep-max=<s>` | 1800 | the longest single sleep; the next one begins two seconds later. 0: only the button ends it; never more than 45 s when the sound processor's sensors do not come to rest or a cover's magnet is watched. A time that macOS asks for ends it earlier. Live: `debug.baldur_sleep_most` |
| `baldur-cpuidle=3` | 3 | idle cores rest in retention; the deepest state is asked for the same way (baldur-idle.md) |
| `baldur-sleep-deep=1` | 1 | the chip's deepest state. Needs `baldur-cpuidle` |
| `baldur-sleep-line=1` | 1 | the button, the charger and the alarm wake over the wake controller |
| `baldur-sleep-lists=<0 to 5>` | 5 | what the power controller takes away meanwhile, up to the main supply (4) and the storage's clock (5) |
| `baldur-sleep-votes=<1 to 15>` | 15 | whose clock votes the last core takes back: 1 the serial blocks', 2 the radio's link's, 4 the graphics block's, 8 the boot program's |
| `baldur-sleep-storage=<1 to 4>` | 4 | the storage's link asleep (1), its power domains (2), its PHY's clock (3), its chip (4) |
| `baldur-sleep-watchdog=1` | 1 | the hypervisor's watchdog is off in the deepest state; otherwise an alarm serves it every 8 s |
| `baldur-wifi-sleep=2` | 2 | the radio is off in a sleep (baldur-wifi.md) |
| `baldur-bt-sleep=3` | 3 | Bluetooth's chip sleeps (baldur-bluetooth.md) |
| `baldur-audio-rest=1` | 1 | the sound processor lets go of the main supply (baldur-audio.md) |
| `baldur-panelsleep=7` | 7 | the display saves its settings (baldur-idle.md) |
| `baldur-panel-start=1` | 1 | the glass starts from its reset when it wakes. Without it the picture comes back and touch does not (baldur-idle.md) |
| `baldur-gpupower=2` | 2 | the graphics block may lose its power; without it the main supply stays on (baldur-gpu-display.md) |
| `baldur-mem=2`, `baldur-mem-base=1` | both | the memory's clock is led, and the boot program's request for 3187 MHz with it. Its fall is also the proof that the power controller has sent the lists: without it they never go beyond the first stage (baldur-memory-clock.md) |
| `baldur-llcc=4`, `baldur-llcc-island=1` | both | the system cache as in Linux, with the sound processor's slice (baldur-memory-clock.md) |
| `baldur-usb-rails=2` | 2 | the USB port's supplies go off when nothing is plugged in (baldur-usb.md) |
| `baldur-lid=2` | 2 | macOS hears of a closed lid when the button makes the screen dark. Without it macOS lights its display when its own sleep ends, the tablet counts as open, and no further sleep comes. Live: `debug.baldur_lid` |
| `baldur-sleep-test=<s>`, `-count=<n>`, `-gap=<s>`, `-weigh=1` | | for tests: sleeps by itself, first after s seconds, n times (1), so far apart (60), and weighs it on the battery |
| `baldur-sleep-lab=1` | | for tests: `debug.baldur_sleep_try` changes the list for one sleep |

Each stage needs the ones before it. If one is missing, the sleep goes only as deep as is safe, and the log says why.

**To look at it:** `sysctl -n debug.baldur_sleeps` says how many, how long and how they ended; `debug.baldur_depth` what slept (`aosd` the chip, `cxsd` the main supply, `ddr`
the memory). How long a closed tablet waits: `sysctl -w debug.baldur_sleep_after=<s>`, 0 for never, until the next start. A tablet that is only left lying does not sleep.

**Not known yet:** what Bluetooth's sleep saves, whether a Bluetooth mouse or keyboard comes back by itself, and where the last 66 mW to Android's 91 are.

Everything below is the way there, in the order in which it was written. What it says of "now" was true on its day. Images, logs and `tools/live/` belong to
https://github.com/simonpham/legion-y700-gen5-macos.

## How it began: a sleep that switches nothing off

29 December 2026. **macOS itself sleeps and wakes on this tablet** (level 3, the chip in its deepest state, 130 s at a time, image `sleep18`): its own log says "Entering Sleep
state" and "Wake", Wi-Fi answers within two seconds of the wake, the audio DSP lives. Before that the board alone slept 43 of 43 times, and 8 of 8 with sleeps of up to 93 s.
Off without `baldur-sleep`. The real power key has not ended a sleep yet: it was always the time limit.

The first run ever (24 December, three rehearsals, level 1) was a kernel panic before any core stood still: the loop over the cores ran to `MAX_CPUS`, and `cpu_datap()` asserts that
the core exists (`cpu_common.c:87`, core 8 of 0 to 7). The host test had `MAX_CPUS` equal to the number of cores and could not see it; now it has more and finds the old code.

## Decision

The smallest safe step is Linux's s2idle, without any deeper state: macOS stops its drivers as on every Mac, then **no core is switched off**. Cores 1
to 7 stand still in bound kernel threads with interrupts masked; the boot core looks at the power key and a time limit twenty times a second and pings
Gunyah's watchdog. They wait in WFI, or in the retention state (PSCI `0x4`) that `baldur-cpuidle` already uses on this tablet. Never used: CL5
(`0x01000054`), SS3 (`0x0200c354`), `CPU_OFF`, `SYSTEM_SUSPEND`, any RPMh vote. So nothing has to be restored but the clock.

Before that comes a **rehearsal** (level 1): all cores stand still for some seconds while macOS and its drivers know nothing of it. It proves parking,
wake-up, clock and watchdog without the risky half (drivers going down, USB, lock screen).

What it does not do: CX, memory, display controller and the DSPs stay powered. How much this saves against a dark idle tablet is not known; it may be little.
Gain comes later, when drivers give up their votes. The log compares the chip's own sleep counters before and after.

## What the first version had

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
| Bluetooth | survives, chip stays powered; its line is parked when the main supply may go (stage 4) | the same; devices may have to reconnect |
| touch | survives: polled, controller keeps power and firmware | the same |
| display (GOP), backlight | survive: panel controller stays on, backlight off before | the same; never the black panel of Gen 4 with state 3, because nothing loses power |
| GPU | survives | `iceland_gpu_sleep` around it |
| USB | survives | **does not**: Apple's xHCI driver saves and restores the controller, ours comes back dead (seen by MiaM1ku). So the host goes before the sleep |
| audio DSP | survives when silent; no freeze in daily use while sound plays | amplifiers off first |
| sensors, light | on that DSP a watchdog bites about a minute after a request that nobody answers (seen on the Pad 8 Pro). So before every sleep all streams are switched off and nothing may be under way (`baldur_sensors_rest`, 0.8 s at most); then sleeps of 93 and 130 s left it alive | the same |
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
| 2, 3, 5 | done 29 December, by the daily use's way (`tools/live/dailysleep.sh` of the notes) with the everyday USB, levels 2 and 3 | macOS goes down and comes back |
| 2 | `baldur-sleep=2 baldur-usb=0 baldur-sleep-test=120 baldur-sleep-max=30 baldur-lab=420` | does macOS go down and come back; Wi-Fi, touch, sound afterwards |
| 3 | the same with the daily `baldur-usb=2` | does the USB host start a second time (never run) |
| 4 | the same as 3, somebody presses the power key before the limit | wake by key, panel lit, lock screen |
| 5 | `baldur-sleep=3` | the same in retention |
| 6 | done 29 December: level 1, 90 s | the sensor DSP survives longer than a minute, with its sensors at rest |
| 7 | `baldur-sleep-dark=300` for a night, battery level before and after, against a night without | is it worth it |

## The chip's deepest state (`baldur-sleep-deep=1`)

A step towards a sleep in which the chip's main supply (CX) goes off and the memory refreshes itself. PSCI is told once, at the start, that the system
coordinates (`SET_SUSPEND_MODE` 1). In a sleep every core asks for retention (`0x4`), the last of the two big ones for its cluster (`0x01000054`), and the
boot core, once all others are on their way, for the chip (`0x0200c354`). All of them come back like a function: nothing has to be restored. A refusal
means retention or WFI for that round. `Descent` in `IdlePolicy.h` has the rules; its test runs eight threads against a firmware that refuses as the
specification says.

Only in a system sleep. While macOS runs, these states stay forbidden: Linux on this tablet reset twice in 78 minutes of ordinary idling with them, and
never in its s2idle, which uses them too (joonhoekim). PiPiGaui's port on this model asked for the chip's state 56 times, by the clock, and came back
56 times (R175s); there the other cores had been switched off.

**It works on this tablet model** (PiPiGaui/UniXNU-baldur, records R177 to R177p of 28 December 2026, `devices/baldur/records/`): the same `0x0200c354`, the same
way of asking (the system coordinates), 12 and 60 s at a time, 24 to 120 entries each, no error and no early return; the core's own timer woke it every time, all
eight cores, the panel and SSH came back. The processors' own counter agrees with the calls, 99 % of the time in the state. The counters for CX and the memory stood
still there too. Different there: the other cores are switched off (`CPU_OFF`), here they rest. Wi-Fi came back by itself but often lost its connection first (reason 6).

Test, with somebody beside the tablet: `baldur-sleep=1 baldur-sleep-deep=1 baldur-sleep-line=1 baldur-sleep-test=90 baldur-sleep-count=6 baldur-sleep-gap=30
baldur-sleep-max=20`. Sleep 1 is WFI, 2 retention, 3 and 4 the same with the wake line, 5 and 6 the deepest state. **The deepest state always has two alarms**, the core's
timer and the power chips' clock, and it is only entered when that clock has just ended two lighter sleeps without a fault (`IdlePolicy.h`, `testSleep`). The log then says `the chip's deepest state: granted N times`. The counters of `ram@c3f0000` are
expected to stand still: our drivers' requests to the power controller hold for the sleeping chip as well, because they are only ever sent for the
running one.

**The wake comes before the requests are taken back.** Once CX is down, a core's timer no longer reaches it: the twenty looks a second, the pings and the time
limit all stop, and Gunyah's watchdog ends it after 30 s (yzddmr6 lost a tablet's sleep that way, 2026-12-10). Only what is wired to the wake controller (PDC,
`0x0b220000`) brings the chip back. On this tablet the power chips' interrupt is its line 1 (interrupt 778): the power key, the charger and the alarm of the power
chips' clock, which then also has to stand in for the time limit and for the pings. That is `baldur-sleep-line=1`, below. Taking the requests back is the step after it.

Until then the deepest state is only asked for while a request of ours, acknowledged, keeps CX on (`SleepRequests.h`; usually `SN4`, the Wi-Fi chip's way to the
memory, and `SN2`, USB's). Without one the cores only rest in retention, and the log says so.

### The wake line (`baldur-sleep-line=1`)

`WakeLine.h` sets the power key's interrupt and the clock's alarm (`rtc@6100`, block `0x62`) to ring, opens line 1 of the wake controller for them and puts all
of it back afterwards, an alarm of Android's included. In a sleep the boot core then takes interrupt 778 and nothing else: the alarm comes every 8 s for the
watchdog and the time limit, the key at once, and the core's own timer stays as a reserve every 10 s. The log says how often that was needed (0 is good).
Somebody else's interrupt on the same line cannot be answered here: after three of those the line is closed and the key is looked at 20 times a second again.
MiaM1ku's port wakes the same tablet over the same line (`baldur-sm8850-s2idle.patch`); the registers were read there and in Linux, the code is new.

**First run on the tablet (kernel 137, 29 December 2026, log 101): six sleeps of 20 s, six wakes, no error; touch, sound, Wi-Fi, Bluetooth and films worked afterwards.** But the
core that watches never rested: 7 to 9 million waits a second, all ended by line 27, the core's own timer. An interrupt that the hypervisor has handed to a core stays
pending until the core acknowledges it, whatever the source does since, and nobody acknowledged this one. The wake line stayed up for the same reason after its first
alarm, was taken for somebody else's and switched off, so the deepest state was never asked for. Since then `baldur_take()` takes the timer and the board's line, and
the log also counts how often the other cores came out of their wait. `tests/sleep_wait.py` runs that part of the patch against such a controller.

**Second run (kernel 152, log 103): six of six again, the last two in the chip's deepest state (`0x0200c354`), granted 12 times, 0 refusals, back in 1.7 ms.** The watching
core came out of its wait 5 to 12 times in 20 s, the others never (in plain WFI 416 times), and the wake line's alarm ended every wait. The counters of the always-on
block, CX and the memory did not move: our drivers' requests keep the main supply on.

**It can be tried while macOS runs, without any sleep:** `sysctl debug.baldur_wake_line=5` lets the alarm ring in 5 s and once more 3 s later;
Tried on the tablet on 29 December 2026, three times out of three: 5 s asked for, awake after 5.7 s; 12 and 12.7; 3 and 3.7. `sysctl debug.baldur_wake_told` says how it went, for instance `alarm after 4310 ms (5 s asked for); alarm after 2990 ms (3 s asked for); all put back`.
A press of the power key meanwhile is told too. The first try on the tablet (29 December) set nothing: the clock's block belongs to another
processor. It is only read, and every processor may read every block. In a test at level 1 the line is used from the third sleep on.

Before the first sleep of a test the log lists what stands (`requests: …`): ours by name and value; what the boot program sent in our name and left in the request
slots; and the buses that neither names. A bus of the third kind must not be switched off blindly: nobody could put it back. `QcomRpmh.c` remembers ours, all
drivers but the video core go through it; the video core's three are in the words it shares and are printed too.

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

### Did the core ever run again? (`debug.baldur_sleep_probe`, sleep lab only)

After every sleep that did not end, the first alarm was still set in the power chip. That was read as "the core never ran again". It proves less: between its return from the firmware and
the next alarm the core takes its interrupt and asks the power chips over their bus, and a stop there leaves the same alarm. With `debug.baldur_sleep_probe` the core restarts the tablet
(PSCI `SYSTEM_RESET`) at a point that is asked for, after a sleep of four seconds or more: 1 as soon as the firmware has given it back, 2 before it looks who woke it, 3 once the next alarm is
set. A tablet that comes back by itself has been there (`WakeProbe.h`). First in a sleep that is known to end, to see that the restart itself works.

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

### Giving the requests back for the time asleep (`baldur-sleep-lists=1`, `=2`)

The power controller has two lists of its own per sender: slots 3 and 4 of drv-2 for the sleeping state, 5 and 6 for the waking one (`qcom,tcs-config`). It sends the
first when the last core has gone and the second before a core is back, so nothing of ours has to run while a supply is away. Linux (`rpmh_flush`) and yzddmr6's port
do it this way. The boot program leaves all four empty here.

| stage | what the lists carry | what it can break |
|---|---|---|
| 1 (`=1`; first run 29 December, log 105: the lists stayed empty, see below) | the buses our drivers asked for and the controller acknowledged (SN4, LP0), the same value in both | nothing changes. The status of each command (`+0x40`, bit 8 sent, bit 16 answered) shows whether the lists are used at all |
| 2a (`=2`, written, not run) | after a sleep in which both lists were sent and answered in full: LP0, the sound block's bus, at 0 while asleep | sound after the sleep |
| 2 | the multimedia, sound and boot program's bus requests at 0 while asleep; SN4 stays and holds CX | whoever works through them during a sleep |
| 3 | every bus at 0, `xo.lvl` too: CX may go | UFS, PCIe with Wi-Fi, USB, the serial engines and the SMMU lose state. Each driver has to be able to stop and start again first |

Linux marks CN0, MC0, QUP0 to QUP4, SH0 and SN0 as "keepalive" on this chip: at 0 **only** in the sleeping list, never while a core runs. MMCX and MXC stay on for the
display controller's registers, as in yzddmr6's port. That port reports CX off for 98 to 99 % of a sleep, on the Pad 2 Pro (SM8750); for this tablet nobody has shown it yet.

`SleepLists.h` fills the lists on the last core with all others stopped, and empties them on waking. It leaves them empty when a driver was stopped with a request under
way, when somebody else's words are in them, or when they do not read back; the taking list is never on without the giving one. The test uses them from the second deep sleep
on. Host test: `BaldurIdle/sleep_lists`.

**First run (`sleep14`, kernel 153, log 105): seven sleeps of seven, the deepest state granted 18 times, but both lists stayed empty.** The code took the controller only
for version 3, and this chip has a newer one with the same registers: Linux uses that layout for "3 or later". Now the layout alone decides (`qcom_rsc_layout`, which has the
status register too), the host test runs versions 2.7 to 5, and the log names the version.

**Second run (`sleep15`, kernel 154, log 107): eight sleeps of eight, the deepest state granted 16 times, both lists filled (three requests each), and the controller sent neither.**
Not one command had the mark "issued", so nothing was taken away and the sound block's bus stayed on. The controller is version 4.3 with 8 slots of 16 commands. Linux writes the
next wake-up time into the controller only where it has a slot for that (`CONTROL_TCS`); this tablet's device tree gives it none, so that is not what is missing.

**Asking the controller does not help either.** Linux's `rpmh_read` was tried on 30 December (00:29, image `ask1`): all 47 questions were answered without an error, and
every supply and bus "stood at 0", `xo.lvl` and `lcx.lvl` too, which we hold at 3 and 7. Linux uses it for voltages only. Taken out again.

**So a witness decides that can be measured:** the memory's clock, which has a register of its own (0x310ba050). The base request asks for 547 MHz; the waking list
asks for the boot program's old 3187. When the first core is back, and all others still stand, the clock is read: at 3000 or more the controller has sent the list,
because nobody else could have asked. Afterwards the memory's driver sends its own requests again. Only once that is proven does the sleeping list take anything away.

| `baldur-sleep-lists`, live `debug.baldur_sleep_lists` | what is gone while all cores stand still |
|---|---|
| 0 | nothing, there are no lists |
| 1 | nothing, only the witness |
| 2 | the sound block's bus (`LP0`) |
| 3 | the display's, video's and cameras' way to the memory (`MM0`) and the way to everybody's settings (`CN0`) too: the boot program's requests, given back as it left them |
| 4 (runs since 30 December, `deep9`: back with network, sound, graphics and storage) | the memory itself and the way there (`MC0 SH0 SN0`), the serial engines' way (`QUP1`), and `xo.lvl`: nothing of ours holds the main supply. Only while the storage and the graphics block rest, the radio is off, Bluetooth's serial line rests and the system cache keeps its slice 12; else the sleep stays at 3 and the log says why |
| 5 (in use since 1 January 2027) | the storage's 38.4 MHz clock (`C8A`), its PHY's supply on our side (`L4G`) and that PHY's reference (`L3I`), only while the storage's chip sleeps (`baldur-sleep-storage=4`) |

**The memory rests too.** Until 30 December it kept the clock of the last moment awake for the whole sleep, up to 2092 MHz. Now its driver takes its own request back
first (`baldur_memory_rest`), and the log says at what clock the memory ran when the cores went.

### What it takes to switch the main supply off

Read on 29 and 30 December 2026 in yzddmr6/onepluspad-2pro-macos (SM8750), where the main supply is off for 98 to 99 % of a sleep. In this order, one at a time:

| step | why | here |
|---|---|---|
| an alarm over the wake controller | a core's own timer does not reach the chip any more; their tablet was reset by its watchdog | done, the wake line |
| the lists are really sent | else nothing changes | the witness above |
| the system cache's slice 12 (ISLAND1) reserved, before the audio DSP starts | without it the chip resets | `BaldurLlcc.h` has the way, not yet this slice |
| the charger's processor (SOCCP) parked (here it sleeps by itself: 48 times in the first minute, by its own count, 30 December) | the boot program leaves it running without a bus request of its own. With all buses at 0 it, and the tablet, did not come back. Until it is parked, `SN3 SN0 SH1 SH0 MC0 ACV` keep a small request asleep | The device tree names bits 9 and 10 of the smp2p word for "sleep" and "wake up", but Android on this tablet sends neither (31 December: only attached, no `wake-ack` line taken), nor do we. Here it sleeps by itself 99 % of the time and comes back every two seconds or so for some 20 ms, by its own count. Stage 4 waits up to 100 ms until it sleeps; if it does not, the sleep stays at stage 3 |
| the storage at rest | its controller, its link and its address unit lose what they know with the main supply | `baldur-sleep-storage=1`: the last core sends the link into Hibern8 and stops the nine clocks; `=2`: the two power domains go too, with their registers kept. On the way back everything is compared before the first command; if a register is lost, the machine stops instead of writing. Stage 4 asks for `=2`: only then the memories inside keep their words. A link that does not answer before anybody has moved it gets its timer back, and the sleep goes on without this rest. **Runs since 30 December (`deep8`):** six sleeps with `=1`, down in 4 to 8 ms, up in 3 to 8; with `=2` both domains gone, down in 9.5 ms, up in 8; 11 of 12 places compared alike, one could not be read |
| the graphics block at rest | its clock controller, its address unit and its clock hang on the main supply; without its settings the block would read and write memory untranslated | its controller goes into the slumber of `baldur-gpupower=4` before the cores stop; the last core notes the address unit, switches the block's domain off (since 31 December, `deep16`) and brings both back before anybody can draw (`GpuKept.h`). If that fails, the machine stops. The order is yzddmr6's. Written on 30 December, in use since 1 January 2027; a review found that the way back would have stopped the machine every time (one step was not told that the clock controller had been read), and the test now runs the real steps (`ig_back_on`). **First runs, 30 December (`deep8`): the tablet was reset in the moment the cores stopped, three times of three.** The registers were all right: read one by one while the controller was stopped they all answered, and a sleep with the controller stopped by the dark panel came back. It was the instruction, see "Plain loads only" below. With plain ones (`deep9`) it rests and comes back, nothing lost |
| Bluetooth's chip at rest (`baldur-bt-sleep=3`) | it never sleeps: our first bring-up switched that off, and it goes on listening for devices | its sleep is on as in Linux, and before a sleep its scans and advertising stop and come back after it; in use since 1 January 2027 |
| Bluetooth's serial line at rest | the engine loses its clock, and a byte the chip sends then is gone: the stream has lost its place and Bluetooth is dead until the next start | `uartRest` / `uartBack` (`BtBringup.h`), asked for by a thread before and after (`baldur_bluetooth_rest`): the chip is told to wait by a plain output that needs no engine, what it had begun is taken in, the clock votes go. Afterwards the engine gets all its settings again, whether it lost them or not; the log says how many. The controller stays on with its connections. If the line cannot rest the sleep stays at stage 3. On this Mac: 877 such sleeps under a talking client, the engine empty after each, no byte lost. Ran on the tablet on 30 December, in a sleep of its own |
| touch, amplifiers, motor, backlight | their engines hang on the same supply | idle in a sleep. Linux writes their settings once at the start, so they should keep them; the lab compares (`SleepKept.h`). The clock votes, on which their engines run, are compared after every sleep of stage 4 and given again if they are gone, before another core runs |
| `mmcx.lvl` | the display controller forgets everything without it: a black panel after the first sleep | goes only once the display has saved its settings (depth 7) |
| `xo.lvl` 0 asleep, 3 in the waking list | else the clock has no request of ours after the first sleep | |
| the boot program's own requests 0 asleep, its value again in the waking list | the controller keeps them for ever: here `SN0 MM0 CN0 CN1 CE0 IP0 QUP0 QUP1 QUP4 CO0 QPC0 ACV` | `requests` in the log names them |
| The radio at rest (`baldur-wifi-sleep=1`) | told that the tablet sleeps, still joined, its link's protocol in M3 | the firmware refuses while it is joined (30 December); off |
| Wi-Fi's way to the memory (`SN4`) 0 asleep | the biggest user | its link has to be down first: `baldur-wifi-sleep=2` takes the whole radio off. First run (30 December, `radio1`): the sleep was fine, the way back stopped the machine; the last line that reached the storage is the one before the first read over the new link, but only such steps are written out at once, so it may have come further. Two mistakes found in the way down: the order to rest (`PME turn-off`) stayed in the port, and no 100 ms for the link. `radio2`, with both corrected: the link came back and the radio answered, then the machine stopped as soon as the firmware's start was asked for. `radio3`, the power domains, the way to the memory, its clocks left on: the same, so none of those. (The chip's own switch was to stay on as well, but the way back pulled it down for 10 ms in any case; since then `4` really leaves it alone.) Two things a reset takes away were given once and never again, and **neither correction has run on the tablet yet** (`radio6` has both). (1) The chip's configuration space, and with it the address its messages go to: the radio core writes that when it is probed, and afterwards only switches the messages on. Linux saves and restores that space around a sleep (`pci_restore_state`); so does `EndpointState.h` now. (2) The pause and the context registers that the chip's loader needs before it is offered the firmware: they were given before the first image only (`core/0026`). In the logs the way back ends at "Power on setup success". The next line, "contexts programmed before the image", was printed once per start only, so its absence says nothing; the one after it would come some 22 ms later. In that window lie both the chip's first message, to address 0, and its first read of the image from the memory. The first is the stronger suspect: such a write goes nowhere and holds up the answers to the processor behind it. A review found no other difference that could stop the machine. The way back now writes down where the messages went and go, looks whether the SMMU still knows the radio's streams, does not go on without the way to the memory, and looks for messages itself until the first interrupt has come. The way down lets the port agree to L1, as Linux does: until now the link never reached L2. The power domains stay on as in Linux (`PWRSTS_RET_ON` on most sister chips) and rest by themselves when CX does. `debug.baldur_wifi_keep` leaves the way to the memory (1), its clocks (2) or the chip (4) on for a test. `debug.baldur_sleep_radio=1` and `0` (with `baldur-sleep-lab=1`) take the radio down and back without a sleep |
| the other processors asleep | each keeps the supply on by itself | in a sleep the sound processor and the charger's both sleep (30 December, `debug.baldur_depth`), but the sound processor still asks for the main supply: `baldur-audio-rest=1`, see below |

**With all that gone the main supply still never slept** (`cxsd 0`): the lists did not name it. The boot program asks for `cx.lvl` (index 6) in the cores' name, and such a request
stands, awake and asleep, until the same sender says something else. Our survey called it "named by nobody", because the place where the boot program wrote it had been used again.

**Who else holds it?** The always-on processor can be asked (`SupplyVoters.h`, only with `baldur-powerlab=1`; words and places from the vendor's Linux, `qcom_stats.c` and `sys_pm_vx.c`):
`sysctl -w "debug.baldur_powerlab=who cx"` names every processor that asks for the main supply and its level, `who memory` the same for the memory. After `watch cx` it writes that
down itself every second, in a sleep too, and the log gets it after each sleep: "always held by" is who has to go first.

**The answer (31 December, `deep10`): the sound processor.** In a sleep with `cx.lvl` at 0 everybody let go of the main supply, the cores and the secure side among them; `AUDIO` asked
for it in every single look. It sleeps, but it keeps a request for us: our sound driver asks it once, at the start, for the two hardware blocks of its codec and for the amplifiers'
bit clock, and opens the graphs. Android does that for each sound and takes it back. `baldur-audio-rest=1` (`debug.baldur_audio_rest`, in use since 1 January 2027) closes the graphs and
gives all three back while macOS sleeps, and asks again when it wakes (10 ms). The microphones' registers answer only while those clocks run, and reading them without stops the
machine. So their thread has to say first that it is off, with the number of this very rest; if it does not, the clocks stay.

**Nobody asks any more, and it stays on (31 December, `deep11`).** With `baldur-audio-rest=1` no processor holds the main supply in a sleep. One after the other, each sleep
with the radio off, the storage and the graphics block at rest, and each ending well:

| 0 while asleep, besides stage 4 | the chip's own meter | `cxsd`, `ddr` |
|---|---|---|
| `cx.lvl mx.lvl mmcx.lvl mxc.lvl` | 71 mW | 0, 0 |
| the same and `lcx.lvl lmx.lvl` | 45 mW | 0, 0 |

So a supply's level is not what keeps it on. That the panel shows a picture after `mmcx.lvl` was 0 has not been looked at yet.

**Android gets there on this tablet** (`tools/live/android-who-run.sh`): main supply and memory off for 260 s, with the cable in. Its USB port has to lose its role first; with the role
`device` its USB controller refuses every sleep. What it takes away in the sleeping list: `MC0 SH0 SH1 SN0 CN0 QPC0 MC4 SH5` and two regulators, `L1D` and `L3D`. `SN2` and `SN3`
it has given back before that, while still awake. Different here: those two regulators and some others stay on, the USB controller keeps its role, and the memory has never slept.

**One sleep did not end** (31 December, log 152). `cx.lvl lcx.lvl lmx.lvl` at 0, `mx.lvl` at 1, and, new and all at once, `SH1`, `SN2` and `SN3` taken away. The last line is "all cores
stop now". The watchdog did not restart the tablet in more than six minutes; the owner had to hold the buttons. Whether it slept and nothing woke it, or it hung, is not known. The other
port keeps `SN3` and `SH1` for the charger's processor until that is parked. Next time one bus at a time, and only with the owner beside the tablet.

**It is `SN2`, and only together with the main supply** (31 December, `deep11`, log 157). `SN2` is the first collecting bus's way to the memory: storage, USB, the serial block of
sound and motor, the crypto block. One sleep each, on top of stage 4 with `lcx.lvl` and `lmx.lvl` at 0:

| `cx.lvl` asleep | `SH1` | `SN2` | `SN3` | |
|---|---|---|---|---|
| 0 | 0 | as awake | as awake | wakes up, `cxsd 0` |
| 0 | as awake | 0 | as awake | **does not wake up** |
| 0 | 0 | one unit (`60004001`) | small (`60008002`) | wakes up, `cxsd 0` |
| 6, as awake | as awake | 0 | as awake | wakes up after its 15 s |
| 2 | as awake | 0 | as awake | wakes up, 63 mW on the chip's own meter |
| 1 (retention) | as awake | 0 | as awake | wakes up, 67 mW, nobody holds the main supply, all three counters 0. **It was not in retention**, see "The supply never went down" |

So nobody needs `SN2` for itself. It seems to be the last request that kept the main supply on, and then it is the way back from there that fails; that the supply really went off
is not proven, the counters do not survive the buttons. The charger's processor needs no parking on this chip: the vendor's driver has a step for it on SM8750 (`check_status`) and
none here.

**What Android has given back by then and we have not:** every clock vote of the words 0x52000 to 0x52020 whose clock is known, but the first PLL's for USB. Ours still stand, 32 of
them: a driver at rest expects its registers to answer. `baldur-sleep-votes` (`debug.baldur_sleep_votes`; 1 the serial blocks', 2 the radio's link's, 4 the graphics block's, 8 the boot program's, 15 all):
in the last stage the last core takes them back and gives them again before anybody runs, and waits until the engines' clocks run (`SleepKept.h`). **They are not the reason**
(31 December, `deep12`, all 15): 16 votes were still there and taken back, and with `SN2` at one unit the tablet woke up, 80 mW, the engines' clocks ran again after 29 µs. With
`SN2` at 0 it did not.

**`mmcx` and `mxc` at 0 as well** (Android has both there): with `SN2` at one unit the chip draws 50 mW instead of 67 and wakes up, but the panel does not: ten tries, each
failing in its last step, because the display block has lost its registers. They stay at 8 until the display driver writes those again after a sleep.

**Who brings what back.** Side by side with Android's trace one more thing differs, and it lies exactly where ours stops. Android asks for nothing of the crystal, the main supply,
`lcx`, `lmx`, `mmcx`, `mxc` and not for `SN2` and `SN3` while this tablet still runs in the dark; `mx.lvl` is at 1. Its two lists hold ten small requests: `MC0 SH0 SH1 SN0 CN0 QPC0 MC4 SH5`
and the regulators `L1D` and `L3D`. Ours keep all of the others until the last core has gone, so the waking list has to bring up the crystal, four supplies and up to eleven buses,
in no order that anybody checked, before any core runs. As long as something held the main supply up, that did no harm.

So the last core can take requests back itself, one after the other, each answered before the next, and give them again in the opposite order when it is back (`SleepSteps.h`). It does
what Android's drivers do long before. In the lab's words a `=` says so: `SN2=0:20004001 cx.lvl=0:6` are steps, `SH1:0:20000001` is a word for the lists. If the controller does not answer on the
way down, everything stands again and the sleep is a shallower one. It has a second use: a core is there when the supplies come up, so if one of them stops the tablet, the alarm below
has already moved on. Run on 31 December (`deep15`): ten requests taken back in 479 µs and given again in 728 µs, each answered, with `SN2` and `SN3` small.

**One commit for each clock domain.** Every bus belongs to one: `SN0` to `SN5` are one domain, `SH0 SH1 SH5` another (`cmd-db` says so). The controller works a domain out anew when a
request with the commit bit comes, so Linux, yzddmr6's port and Android on this chip set it on the domain's last request only: "`SH1 20000001`, `SH0 60fe1082`". Our lists had set it on
each, and with `SN0 SN2 SN3 SN4` in them the system's domain was worked out four times in a row on the way back, just when nothing else stood yet. Now they are sorted by domain and each is
committed once (`arrange()` in `SleepLists.h`). yzddmr6's port has the supplies and `SN2` in its lists too, on SM8750, and wakes up; so of the two differences this is the better
founded one. Run on 31 December (`deep15`) with `SN2` and `SN3` small: fine. **Neither of the two brings the tablet back once `SN2` is at 0** (below).

**The memory's own request was never in the lists.** Our memory driver asks for 547 MHz (`MC0` and `SH0`, `61000400`) through the controller's fast slot, and only requests of slots 0 to 2 are
remembered, so the sleep knew nothing of it: both kept standing in every sleep so far, and nothing asked for the memory on the way back. With `MC0:0:21000400 SH0:0:21000400` as lab
words the lists hold six requests instead of four, and the tablet wakes up (31 December, 13:55, `SN2` small, the block down twice for 16 s, 54 mW on the chip's meter). The clean form
since then: the shared layer remembers the requests of all eight slots, also the fast one (whose sender says itself when the answer is there, because that slot is written again without
going back to idle), and the lists take them at the last stage like everybody else's. Falling asleep waits until the memory driver has really stopped asking. Not yet run on the tablet.

**What stops the tablet is the main supply's going OFF, not `SN2`** (31 December, `deep15`; corrected below: its going DOWN). The table above has it already: `SN2` at 0 with the supply in
retention (`cx.lvl` 1) wakes up, with the supply at 0 it does not. With everything new at once (depth 7 of the panel, steps, one commit for each domain, `MC0` and `SH0` in the lists, `SN2` and `SN3` at 0):

| | granted | the block went down | |
|---|---|---|---|
| 13:56 | 3 times | **0 times**, both clusters on, 174 mW | woke up, and proves nothing |
| 13:58 | not known | not known | **does not wake up**, buttons |

**Nor is it a clock that has to stay on** (14:26, buttons). Linux and the vendor's driver switch eleven clocks of the main controller on at their start and never off again. Here eight of
them were on and three were off: `gcc_cam_bist_mclk_ahb_clk` (0xa0004), `gcc_eva_ahb_clk` (0x9f004), `gcc_eva_xo_clk` (0x9f024). Switched on by hand, seen running, then the same sleep: it
does not wake up either. The alarm of 13:58 was the first one again (353776, the cores had stopped at 353768).

So five sleeps were asked to go to the supply's end (0:50, 12:07, 12:56, 13:58, 14:26; a sixth below) and none came back. What differs between retention and off is only what lives on that supply and loses its
contents, or the wake-up line that has to work without it. Why the block stayed up at 13:56 is not known either; the first core never reached its own deep state in those 16 s.

**What the five had in common** (an independent comparison with Linux, the vendor's driver and yzddmr6's port, 31 December, reads only). In the last core's own path nothing is left that all
of them have and we have not. But the five failures were not five independent tests; these things were the same in all of them, and the good sleeps clear none of it, because the supply
stayed up there:

| | here | the others | read first (awake) |
|---|---|---|---|
| the always-on processor's monitor (`watch cx`, a look every second, on the processor that has to bring the supply back) | running | never on in Linux and in yzddmr6's port; the vendor starts it only after a sleep that did not go down | the record at 0x0c320000 stands still after `watch off` |
| the boot program's votes for `ebi gfx gmxc mss nsp nsp2 ddr lnoc` | untouched | Linux and yzddmr6 take them back, the vendor sets six of them to retention | an RPMh read of each |
| `mmcx` and `mxc` | standing | Android has them at 0; yzddmr6 keeps `mmcx` and comes back | `debug.baldur_sleep_requests` |
| the system cache's slices | as Linux since `baldur-llcc=4` and `baldur-llcc-island=1` (f6c0c10): **ruled out**, twice black with them on 31 December | Linux has 1 17 18 26 30 31 32 on, 12 only set up | status words, against Android |
| clocks that never go off in the display, camera and video blocks | as the boot program left them | Linux switches them on at its start | bit 0 and bit 31, only while the block's own bus clock runs |
| the wake controller's other pins | never looked at | all off at the start | 0x0b220110 + 4n: bit 3 at n = 1 only |

Nothing here is evidence yet. The order: the reads; then the sleep that is known to wake up (`SN2` at one unit) with the monitor off, those votes at 0 and the slices on; then one real one with
all of it together and WITHOUT `WATCH=`. Taking things out again by halves only if it comes back.

**The sixth (31 December, 16:01, `deep15`, buttons).** The monitor off, those votes taken back, `mmcx` and `mxc` at 0, the crystal, both memories' supplies and the sound block's held up, and
`cx.lvl`, `SN2`, `SN3` at 0. Just before it the same sleep with one unit of `SN2` had woken up. The alarm left behind is the first one again. So none of the rows above is the reason, but for the
slices and the display, camera and video clocks, which are not tried. Read and ruled out without a sleep, the same afternoon:

- **the firmware of slot a**, older than Android's in slot b: the always-on processor's, the secure side's and the hypervisor's code is the same, only the signatures differ;
- **slice 12** (ISLAND1): reserved as Linux does it;
- **bus requests the boot program left**: `CN1 CE0 IP0 QUP0 QUP4 CO0 LP0 QPC0 ACV` were given back by itself, their word is `40000000`, which asks for nothing;
- **the secure side's log in Android** (`/proc/tzdbg`): begins with the new start, nothing of the sleep is left.

**The graphics block never let go of its domain.** "At rest" meant: its core off, its controller stopped. Its power domain on the main supply stayed on, its PLL ran, and its address unit had a
clock, in all six. `GpuKept.h` needs them to read the settings, and nothing switched them off afterwards. Linux (`gdsc.c`, `a6xx_gmu_suspend`) and yzddmr6's port do that before each such
sleep, and the latter complains in its log when the domain stays on. Now the last core does it too (`ig_switch_off`): the settings noted, then the clocks of the address unit and of the
registers, the two clock sources to the crystal, the PLL, the domain, and after that the clock votes on which the PLL hangs. The way back was there already for a supply that was lost, and now
runs in every sleep of the last stage. The log says "its domain off" or "STILL ON". Run on 31 December, 16:43 and 16:44 (`deep16`): off in both sleeps, on again
afterwards, all sixteen scenes of `passbench` draw the same pictures and none of `edgetest`'s 35 cases is wrong. **It is not the reason, though.** The sleep of 16:01 once more with only this
changed (16:46): does not wake up, buttons.

**The supply never went down in any sleep that woke up** (31 December, 17:20). Two more sleeps, both with `cx.lvl` at 1 (the lowest level that keeps everything) and `SN2 SN3 SH1 QPC0` at 0:

| `MC0 SH0` | |
|---|---|
| 0 | does not wake up, buttons (17:00) |
| `21000400`, the memory driver's own request | does not wake up, buttons (17:17) |

So it is neither the supply's end nor the memory's sleep, and nothing that is lost with the supply: at level 1 nothing is lost. The sleep of 12:27 with `cx.lvl` 1, which had said otherwise,
had left `SN3` alone. The meter tells the difference: the main supply drew 33 to 41 mW in every sleep that woke up, whatever level was asked for, 37 mW in that one. It never went down there.
Nine sleeps let it go down, none came back.

What is left: something on that supply still runs when it goes down, or the wake-up does not arrive while it is down. For the first, the log names what runs at the last moment
(`LastClocks.h`, with `baldur-sleep-lab=1`): 120 branches, six power domains and five PLLs of the main clock controller. A sleep with `SN2` at one unit wakes up and has the same state.

**What ran, and what Android has** (31 December, 19:20, `deep17`, a sleep with everything at rest and one unit of `SN2`; Android dark, its own kernel's view of the same registers:
`/sys/kernel/debug/clk/*/clk_print_regs`, and single registers of `/sys/kernel/debug/regmap/100000.clock-controller`):

| | ours at the last moment | Android |
|---|---|---|
| votes `52000 52008 52010 52018 52020` | `00a0217f 40000200 00f40000 0 1` | `00a0217f 40000200 00f00000 0 1` |
| the boot ROM's clock (`38004`, vote `52010` bit 18) | runs | stands |
| storage's three symbol clocks (`7702c 77030 770d8`) | switched off, but still running | stand; their sources (`77058 77068 770ec`) are on the crystal |
| storage's reference clock (TCSR `1fd5054`) | on | off when it is suspended |
| core clocks of the serial blocks 1 to 4 | run, also block 2's, for which nobody here votes | stand |
| the radio's link's way to the memory (`1007c`) | runs once the radio is off | stands |
| the radio's link's two power domains | on, also with `debug.baldur_wifi_keep` 8 | on: no difference, closed |

The symbol clocks come out of the storage's PHY. When its link sleeps they end, and a branch needs a running source to stop. Linux moves the source to the crystal after the
branches (`clk_regmap_phy_mux_ops`); so does `RootRest.h` now. The boot ROM's vote goes with the boot program's (`baldur-sleep-votes` 8), the reference clock with
`baldur-sleep-storage=3`. The list is taken after the last core's own requests now, because the serial blocks' core clock comes from one of them (`QUP1`).

Ruled out on the way: no memory area that Android keeps for the firmware is used by macOS (all 48 of the device tree compared with `MemoryMapLib.c`).

**A sleep that never got down must say so.** The 13:56 one looked like the way back that had been searched for all day: "granted 3 times", woken up, network fine. Only the chip's own
count told the truth, and the report had been cut short because the sleeps before it had gone well. Now the report compares that count itself (`stayedUp()` in `ChipDepth.h`), is never
cut short for such a sleep, and `debug.baldur_sleeps` counts them ("never got down").

**Did it come back at all?** The alarm of the power chips' clock tells it, even after the buttons: every normal wake puts back the alarm it had found (0), a sleep that never ended
leaves its own there. In Android `cat /proc/driver/rtc`: about 8 s after the beginning, and the first alarm never got an answer; later, and the core had run again.

**The power chip's own log** outlives every restart, the buttons too: the PMK8850 keeps its last 58 events in its memory blocks 0x74 and 0x75, without times. On a test image
`tools/live/ponlog.sh` of the notes reads it, in Android its own driver has it decoded (`/sys/kernel/debug/ipc_logging/pmic_pon/log`). An ordinary restart of ours is `PS_HOLD` with
`HARD_RESET`. After both real sleeps of 31 December in which this was looked at there is, before the owner's buttons, `PS_HOLD` with `WARM_RESET` and `PON Successful`: the processor
restarted itself warm and did not get on from there. Whether that happened in the sleep or only at the buttons the log does not say. The boot program sets the kind to warm at every start
(block 0x008, 0x52 = 1), for its crash dumps; no crash dump device ever showed up on USB. **Our kernel cannot change that kind:** the
arbiter's table names us as the block's owner, but the first access to its write channel (0x0c900000, channel 0) ends in an external abort and macOS crashes (31 December, log 173; nothing
had been written). So the hard restart instead of the warm one, which would bring the tablet back without the buttons, is left to the secure side.

### It gets stuck on the way down (1 January 2027)
Three measurements of that day, none of which needs the tablet to be awake:

- **The draw, once a second, from the computer at the other end of the cable** (Macs with Apple silicon have a meter for each USB-C port, keys `AP1P`, `AP2P` … of the power controller). A sleep
  that wakes up draws 241 to 253 mW. The real one that does not (12:20, the fifteenth) draws 236 to 268, no less. Android's deepest sleep on the same cable, its port without a role: **91 mW.**
  In a curve with one value a second nothing of the main supply's end is to be seen in any of our sleeps.
- **50 s after falling asleep the chip restarts itself** (`PS_HOLD`, warm) and hangs in its start at 640 mW until the buttons cut the supplies. The same buttons held while macOS was awake leave no
  warm restart in the power chip's log, so it is not theirs.
- The alarm after 8 s had woken nobody, although the wake-up controller and its clock live outside of everything that goes off.

So most likely the always-on processor gets stuck while it takes the supply down, and a watchdog ends that. Its program lies unencrypted in `aop_a` (RISC-V, 32 bits) and tells two useful things:

- **It keeps a log of its own** at 0x0c370000, which this tablet's access table lets us read: 59 entries of 16 bytes (the low word of the time at 19.2 MHz, eight letters, a value), behind them
  its counters. On a tablet in use it is idle from 1.6 s after the start on, so every later line counts.
- **Two steps can be left out** by a line to its mailbox (`baldur-powerlab=1`, `sleep cx stays|goes`, `sleep aop stays|goes`): the main supply goes no lower than its lowest working level, or the
  always-on processor does not sleep itself. There is a third command for the memory (`ddr_mol`), but it sets a flag that nothing reads.

**Neither of these two steps is where it gets stuck** (13:20, `deep28`, both left out): the sixteenth sleep that does not wake up, the same 264 mW and the same restart after 50 s. All sleeps
side by side differ in two words only: with one unit of `SN2` and `SN3` the tablet wakes up, with both at 0 it does not. They are the last that keep the system network's clock on. So it is this
network's stop that never ends, and who still wants something from it is the question.

**The Wi-Fi link's way into the memory never stood** (`gcc_ddrss_pcie_sf_qtb_clk`, 0x1007c: `08100000` in our sleeps, `88100000` in Android). Tried by hand on a tablet awake, one vote at a time:

- while the PHY's pipe clock and its aux clock run together, the link's core asks for that way; each of them alone does not do it;
- the request stays when they stop, in whatever order, and the way runs on with nobody's vote;
- only a reset of the core (`GCC_PCIE_0_BCR`) ends it, and only when those two clocks are off. With them on, it is back at once.

So the way down (`LinkOff.h`) lets the PHY's clocks go first, as Linux does, then resets the core, then gives back the rest. The log says "its memory side stands" or "STILL WORKS".

**With it the tablet wakes up** (`deep30`, 1 January, 14:25 to 14:33): the first sleeps with `SN2` and `SN3` at 0 that came back, each after its 15 s, with the same words that had failed sixteen
times: once with both steps left out, twice with only the always-on processor kept from sleeping, then twice with nothing left out. Wi-Fi was there again each time. The memory slept in every one
(`ddr` 0 -> 18, 16 s in each sleep).

**The main supply's and the chip's own counters stayed at 0** (`cxsd`, `aosd`), and the cable says 226 to 233 mW where Android's deepest sleep draws 91. The always-on processor's record of who asks
(`watch cx`, `watch chip`) says: nobody asks for the main supply while the tablet sleeps, but six hold the whole chip in every look, asleep and awake: TZ, L3, HYP, AOP, PCIE-CESTA, DDR-AUX.

**It was the display's supply.** That record knows the chip's processors only. Supplies that hang on the main one ask for it too, and `who cx` lists those as `inside0` to `inside13`, in the order
of the database's supplies. Number 8, `mmcx`, stood at 4 in every answer. It had been left on since 31 December, because the panel stayed black after it. Since then the display saves all
of its settings and takes its own power domain down (`PanelDomain.h`, depth 7), and with that it comes back:

| 1 January 2027, `deep30` | on the cable | main supply off (`cxsd`) | memory asleep (`ddr`) |
|---|---|---|---|
| 14:30, all as Android but `mmcx` and `mxc` | 229 mW | never | 16 s |
| 14:40, `mmcx.lvl` and `mxc.lvl` at 0 too | 193 mW | **16.4 s of 16** | 16 s |
| 14:42, the same, two minutes | 169 to 193 mW | **120.4 s of 120** | 120 s |
| 14:49, the same, five minutes | 167 to 223 mW, mostly 181 to 189 | yes | yes |
| 15:01, up to ten minutes, **ended by the power button after 31 s** | 186 mW | yes | yes |

"Panel: awake, depth 0, 0 steps failed" after the first two, and no lost packet on Wi-Fi after any. After the last one the owner looked: the picture is back and touch works.

So all of this is the last stage now (`baldur-sleep-lists=4`, the table `kMayGo` in `SleepLists.h`), without the lab's words: what a core lives on goes by the controller's lists, the rest by the
last core. Two more things have to be true first: the display has saved its settings, and the wake line is armed.

**What is left is the chip itself** (`aosd` 0; Android's deepest sleep is at 91 mW). Of the six above, four have no bit in the register that decides and the always-on processor leaves itself
out. The one that counts is PCIE-CESTA: the small controller beside the PCIe links never says that it sleeps. Android loads a program into it and tells it when the link is off
(`msm_pcie_cesta_load_sm_seq`, `msm_pcie_disable_cesta`); nothing of ours has ever spoken to it.

There is a short way too, and Android takes it first of all, before its PCIe driver even knows a link (`pcie_init` in `pci-msm.c`): "override" the controller's two power registers. Its comment says
why: "If the override is not done then CX Power Collapse won't happen." The addresses are in Android's own boot line, `pcie_sm_regs=0x1D07000,0x1040,0x1048,0x3000,0x1`: base, `PWR_CTRL`, its mask,
the distance to the next link, one link. So for this tablet: 1 to `0x1d08040` and 1 to `0x1d08048`. Linux for this chip and the other macOS ports do not do it.

**With both at 1 the whole chip sleeps** (1 January 2027; both were 0 as macOS found them, Wi-Fi works as before):

| | asleep | whole chip (`aosd`) | main supply (`cxsd`) | on the cable |
|---|---|---|---|---|
| 15:17, ten sleeps without them, the last four in the last stage | 86 s | 0 | 86 s | 178 to 210 mW |
| 15:23, three sleeps with them | 97 s | **94 s** | 97 s | 176 to 182 mW |
| 15:46, unplugged, macOS's own sleeps, ended by the power button | 2827 s | **2815 s** | 2815 s | |

The Wi-Fi driver sets them at its start now (`managerAside` in `LinkOff.h`). After the last one picture, touch and Wi-Fi were back; sound played after the 13 before it.

**What the battery gives is not known yet.** In those 48 minutes its counter went down by 4 mAh, where the cable's value would be 33: it probably does not count in this sleep. All three counters of the chip
are where Android's are, but on the same cable Android takes 91 mW. So what is left lies around the chip: the regulators that Android switches off or puts into their saving mode, and the USB port.

`baldur-sleep-watchdog=1` (live `debug.baldur_sleep_watchdog`) switches the hypervisor's watchdog off while the chip is down, as Linux does on this tablet; otherwise it stays armed and every look
serves it. Good sleeps on 1 January with it (`deep27`): off and armed again each time.

### What is on outside the processor (measured 1 January 2027, 18:46 to 19:04)

With the whole chip asleep this tablet takes 183 to 188 mW under macOS and 91 under Android. What is left lies outside the processor. Android turns off or down
eleven requests more than we do, and by its own list of users (`regulator_summary`, `clk_summary`, 31 December) they belong to three parts:

| part | request | what it is for | Android asleep | macOS asleep |
|---|---|---|---|---|
| storage | `L17B` | the flash memory (VCC, 2.5 V), nobody else | off | on |
| | `L4D` | the storage's own controller and the link (VCCQ), nobody else | low-power mode | full |
| | `S7F` | feeds `L4D`, and the radio | mode 3 | full |
| | `L4G` | the link's PHY on our side, nobody else | off | on |
| | `L3I` | that PHY's reference, also the cameras' and the USB 2 PHY's | off | on |
| | `C8A` | the 38.4 MHz clock for both ends of the link, nobody else | off | on |
| USB port | `L5B` | the repeater between the chip and the sockets (3.1 V), nobody else | off | on, and the repeater out of reset |
| | `L4F` | both USB PHYs, also DisplayPort's | off | on |
| | `L15B` | the repeater (1.8 V) and others | low-power mode | full |
| card reader | `L8B`, `L9B` | the card and its lines | off | on |

(`L1D` and `L3D`, for the PHYs of storage, USB and PCIe together, go to low-power mode by Android's sleeping list; they serve all three.)

Each can be tried for one row of sleeps with a word of the lab (`L5B_E0+4=0:1`), because the last core takes it back after the storage has gone to rest and gives it again,
answered, before the storage comes back. The repeater may forget settings that the boot program gave it: USB has to be looked at afterwards.

**What each of them takes**, two sleeps of 40 s each, battery full, charger stopped, measured at the cable (`tools/cablewatts`, image `deep32`):

| off asleep | mW | |
|---|---|---|
| nothing more | 185 ±3 | |
| the storage's chip asleep (`baldur-sleep-storage=4`) | 183 ±2 | within the spread: the chip rests well by itself once its link does |
| that, and the USB port's `L5B L4F` | 168 ±2 | **17 less.** USB works afterwards. `baldur-usb-rails=2`: its own driver switches them off |
| that, and the card reader's `L8B L9B` | 188 ±3 | nothing |
| that, and the storage's `C8A L4G L3I` | 177 ±3 | **8 less.** `baldur-sleep-lists=5` |
| all seven | 158 ±1 | **27 less** |
| all seven, and five supplies in their low-power modes (`L4D` `L15B` `L1D` `L3D` at 4, `S7F` at 3) | 158 ±1 | nothing |
| that, and only the five that count: `L5B L4F C8A L4G L3I` | 157 ±2 | **28 less.** What `baldur-usb-rails=2` and `baldur-sleep-lists=5` do together |

The card reader and the low-power modes are left as they are: they save nothing. Some 66 mW to Android's 91 remain. Where they may be, from
Android's own records, in the order to be measured: Bluetooth's chip, which we never let sleep and which goes on listening (`baldur-bt-sleep=3`, baldur-bluetooth.md);
its 76.8 MHz clock `C1A_E0`, which our driver holds and Android does not; the radio chip's supplies, which we hold at full strength (`S1J S2J` at 892 mV, `S7F S8F` in
their strongest mode), while Android hands them to the radio's own power controller and withdraws its word (400 and 500 mV are all it still asks for); `L17B`.

### The storage's own chip (`baldur-sleep-storage=4`)

**It runs:** 21 sleeps on 1 January 2027, the chip said yes each time and was back each time, a file of 200 MB written and read afterwards.

The reason is ours: the driver sent only the link to rest. The chip at its other end was never told anything and stayed in its active state. Linux and Android send it
START STOP UNIT with the power condition SLEEP first, and ACTIVE when they are back (`ufshcd.c`, `__ufshcd_wl_suspend`). Before it they take back its permission to
work in the background.

`=4` does the same. Asleep the chip answers only that one command, so a thread cannot send it: somebody would still want a block. The last core does it, all others
stopped, with the packet in the slot that is kept for a crash, because a stopped thread may have half a command in any other. It writes its cache before it says yes.

| what can happen | then |
|---|---|
| it says no | the log has its reason, the sleep goes on as with `=3` |
| it restarted in between, or its queue is full | it is asked up to four times |
| the link does not go to sleep afterwards | the chip is woken again before anybody runs |
| it does not answer within 5 s | the machine stops: a command of ours would still be out |
| a crash while it sleeps | it is woken for the crash record |

Tests: `ufs_rest` (a chip that refuses, restarts, says nothing) and `ufs_recover` (the driver's own packets, at the end of every run, 362 of 600). Each of these
changes makes them fail: not waking it, not waking it when the link stays, leaving its background work on, going on without an answer, asking once.

**Not before that works:** its supply off as well (`L17B_E0+4=0:1` as a word of the lab). Cutting it while the chip is awake is a power cut. First the lab has to read
whether our side asks for that supply at all, and for which voltage: a request that nobody can give back must not be taken away. Linux has
the supply on again before the reference clock and the link, waits after switching it off (every chip needs that), and for some makers 2 ms before.

### What a night costs besides the sleep itself

From the log of the 48 minutes without a cable (182, 1 January 2027):

| what | how often | cost | now |
|---|---|---|---|
| the alarm that serves the hypervisor's watchdog | every 8 s, 213 times in 30 minutes, the whole chip up for some 34 ms each | not measured alone | that watchdog is off in the chip's deepest state, so the alarm comes once in ten minutes there, and at the limit (`IdlePolicy.h`, `alarmIn`). Before that state, and in every lighter one, 8 s as before |
| the limit, `baldur-sleep-max=1800` | every 30 minutes | macOS is awake for 103 s: 30 s are the kernel's minimum after any wake, 60 s the shortest setting of the display's timer. At 0.7 W that is a fifth of what the half hour asleep takes | that was a sleep which macOS began by itself. In the everyday one it is asked again after two seconds, and agrees: 434 of 446 s asleep in six sleeps (1 January) |

With a longer limit it matters that macOS can say when it wants to be awake. It hands over a date for that (`kIOPMSettingAutoWakeCalendarKey`: alarms, `pmset schedule
wake`), and nobody listened. Now a sleep ends two seconds before it (`WakeDate.h`). Its wishes for its own upkeep come under other keys and are not served: a closed
tablet stays asleep for them, as in yzddmr6's port.

**Left for later:** a wake by the limit is a full one, as if somebody had pressed the key (`0130-baldur-s2idle.patch`). On a Mac it would be a dark one, over after 30 s. But in
a dark one drivers hear other messages than in a full one, and ours have never had to live with that.

### Plain loads only (`BaldurQcom/PlainIo.h`)

The hypervisor keeps some register pages for itself, those of the address units among them, and answers in the chip's place. For that it has to know which register it was
and which word to fill. The processor tells it only for a plain load or store. A load whose pointer moves on in the same step (`ldr w15, [x10], #4`) is described by nothing,
and the hypervisor answers with an external abort. A `volatile` in a loop becomes such a load whenever the compiler likes it better. So every driver reads and writes registers
through one header with the two plain instructions, and its test reads the finished machine code of the routine that once had the wrong one.

**How it was found:** with the storage asleep a crash could write nothing down, and the reset came within a second, too early for a watchdog. The same sleep with the storage
awake left a full crash record with the address and the instruction. Since then a crash while the storage rests brings it back first (`RootRest.h`, `forCrash`), once.

### If a sleep does not end (`LastWords.h`)

With all cores but one stopped and the storage at rest nobody can write a log. So the sleep writes its steps into Android's crash record in the memory (`0xc2040000`, the
console part), which a warm restart leaves alone. The next start of macOS says "THE LAST SLEEP DID NOT END. It came so far:" and Android shows the same in
`/sys/fs/pstore/console-ramoops-0`. The radio's way back writes there too, line by line. Everybody back: the record is emptied. After the resets of 30 December nothing
of it was left, neither in Android nor in macOS: the memory does not survive them. So far this record has never helped; the crash record in the storage has.

### Did the block really sleep? (`baldur-depth=1`, `debug.baldur_depth`)

"Granted" is the hypervisor's word: it took the wish. The chip counts for itself, in two places, and both can be read without touching anything:

- **the shared memory's item 631** ("apss" of Linux's `qcom_stats.c`): how often the whole block slept and for how long;
- **the control processor's table** (`qcom,cpuss-telemetry`): 62 counters with names, `c4ent_20` to `c4tnr_27` for the cores, `cl5ent_1N` for the clusters, `ss3ent_0` for the
  block; `ent` is how often, `tnr` how many milliseconds. One SCMI message (protocol 0x80, GET_PARAM) tells its address.

**Android on this tablet, dark, cable in, half a minute after its start** (`tools/live/android-sleep-run.sh` of the notes, 29 December): in 25 s the block slept 236 times and 2.8 s,
the small cores' cluster 287 times, the large ones' 72 times. Both places agree. The counters of the always-on block, CX and the memory stayed at 0 there too. So the block can
sleep with CX on and USB in use, and nothing has to be given back first. The next sleep says which level we reach: a core, a cluster or the block.
