# baldur-idle: idle cores in retention, the GPU on a dark panel, clocks that follow the work, a system sleep

Status 2026-12-23: retention (levels 2 and 3) **runs on the tablet without trouble**; what it saves is not measured, so it is off by default. Never use
level 4. The sleep of a closed tablet, down to the chip's own deepest state, has a page of its own: [baldur-sleep.md](baldur-sleep.md). Package
`package/BaldurIdle`, archive `libBaldurIdle.a`
(`scripts/build-baldur-idle.py`). Sources and licences: `UPSTREAM` in the package. Firmware: none. User space: nothing.
Kernel patches, all in the series: `0115-baldur-cpuidle-hook` (needed for the idle states), `0130-baldur-s2idle` (only for the sleep), `0140-baldur-who-wakes`
and `0141-baldur-idle-latency` (what wakes the cores, and how long they need for it). The archive links without them.

## What the chip offers

| state | PSCI number | entry / exit / pays after (us) | live.dts | here |
|---|---|---|---|---|
| WFI | - | - | - | today, levels 0 and 1 |
| "ret" (C4), cpu0-5 | 0x00000004 | 93 / 129 / 560 | 316-325 | levels 2 and 3 |
| "ret" (C4), cpu6-7 | 0x00000004 | 172 / 130 / 686 | 327-336 | levels 2 and 3 |
| cluster, "ret-pll-off" (CL5) | 0x01000054 | 2150 / 1983 / 9144 | 337- | level 4 |
| whole system (SS3) | 0x0200c354 | 2800 / 4400 / 10150 | after CL5 | in a sleep only |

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
| `baldur-gpuidle=1` | panel dark for 2 s: the GPU at its lowest clock without a memory vote (`iceland_gpu_sleep`). With `baldur-gpupower=2` or more a job ends the rest before it runs, and a quarter of a second without work brings it back (`package/adreno840/DarkRest.h`). **Never let a job run without that vote:** a game started on a dark panel stopped the tablet within 12 s, the sound processor first, then Wi-Fi, then everything (30 December 2026) |
| `baldur-sleep=0` or absent | nothing; macOS stays forbidden to sleep |
| `baldur-sleep=1` | the board alone, only with `-test` or `-dark`: all cores stand still, macOS and its drivers are not told |
| `baldur-sleep=2` / `3` | macOS may sleep; its cores wait in WFI / in retention |
| `baldur-sleep-max=<s>` | wakes by itself (0: only by the power key). Default 30 with `-test`, 45 with `baldur-sensors=2`, else 120 |
| `baldur-sleep-test=<s>` | sleeps by itself, so long after the driver's start; at level 1 first in WFI, from the second time in retention |
| `baldur-sleep-count=<n>`, `baldur-sleep-gap=<s>` | so many times (1), so far apart (60) |
| `baldur-sleep-deep=1` | needs `baldur-cpuidle`. The firmware is told that the system coordinates the cores; in a sleep the last core then asks for the chip's own deepest state (SS3): at level 1 from the fifth sleep on, with `baldur-sleep-line=1`, at level 3 always |
| `baldur-sleep-line=1` | the power key and the alarm of the power chips' clock wake the boot core over the wake controller, which needs no supply that a deep sleep takes away (`WakeLine.h`) |
| `baldur-sleep-weigh=1` | level 1 in a test and without a charger, best with `baldur-sleep-max=40`: the battery's own charge counter is read before and after each sleep, and around the same time awake with the screen dark. The log ends with what each kind took: `weighed: ...` |
| `baldur-sleep-lists=1` | needs `baldur-sleep-deep`. The power controller's sleeping and waking lists carry our bus requests, unchanged; `=2` to `=4`: once that is proven, more and more of them go while asleep, at 4 the main supply's last ones, at 5 the storage's clock and two of its supplies ([baldur-sleep.md](baldur-sleep.md)) |
| `baldur-sleep-storage=1`, `=2`, `=3`, `=4` | needs `baldur-sleep-deep`. While all cores stand still the storage's link and clocks rest; `=2`: its power domains too; `=3`: and the crystal's clock for its PHY; `=4`: and its chip is told to sleep |
| `baldur-sleep-votes=<1 to 15>` | needs `baldur-sleep-lists=4`. The last core takes back clock votes of whoever rests: 1 the serial blocks', 2 the radio's link's, 4 the graphics block's, 8 the boot program's ([baldur-sleep.md](baldur-sleep.md)); live `debug.baldur_sleep_votes` |
| `baldur-sleep-watchdog=1` | the hypervisor's watchdog is off while the chip is in its deepest state, as Linux has it; otherwise it stays armed and every look serves it. Live `debug.baldur_sleep_watchdog` |
| `armcpu-idle-latency-us=<n>` | how long a core needs to leave idle, told to the kernel when the cores are registered; `sysctl debug.baldur_idle_latency` (kernel patch 0141) changes it while macOS runs, 0 to 200. **Without it every short delay of a driver sleeps**: `IODelay(1)` sets a timer, switches the thread out and wakes a core again, because XNU spins only through a delay shorter than this. On 29 December the touch driver, which waits for its bus that way, was woken 3,591 times a second. The other side of it: an idle core's timer is set earlier by as much, and the rest is waited out awake |
| no word needed | `sysctl debug.baldur_woke`: which interrupt lines ended the waits of all cores, as line:times. The first look starts the counting; before it nothing is counted |
| no word needed | `sysctl debug.baldur_wakers` (kernel patch 0140): the same by name, a line each: `t` threads that an interrupt made run (`program/thread`; a nameless one of the kernel: `+` the function it goes on with, or `@` the places it was called from), `c` functions a timer's thread was called for, `d` functions of drivers' timers, with their addresses in the kernel file |
| `baldur-depth=1` | asks the control processor once, at the start, where it keeps its table of how deep each core, cluster and the whole block rested ([baldur-sleep.md](baldur-sleep.md)). `sysctl debug.baldur_depth` tells it any time; without the word only the whole block's count from the shared memory |
| `baldur-sleep-dark=<s>` | daily use: a tablet closed by its power key or a cover sleeps after so long, unless a sound plays, a monitor is on or something uses the USB port (0: never). `sysctl debug.baldur_sleep_after` changes it while macOS runs, `debug.baldur_sleeps` says how it went. A rest is a row of sleeps of up to `baldur-sleep-max` seconds with a breath of 2 s between them (`SleepDaily.h`); after each start the first four are short, as in a test |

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

With these words alone a sleep saves the cores, not the chip: the always-on block, CX and the memory sleep only when every driver has withdrawn its RPMh votes.
Each of them has a word for that now (display, GPU, Wi-Fi, Bluetooth, sound, USB, storage, memory), all off by default, and [baldur-sleep.md](baldur-sleep.md)
lists the set that reaches the deepest state. The log compares the chip's own sleep counters (`ram@c3f0000`) before and after, which shows it.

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

## The panel in the dark

Without a word a dark panel only has its light off: the controller reads a picture 120 times a second and sends it to a glass nobody sees. `baldur-panelsleep`,
live `debug.baldur_panelsleep`, says how deep it goes two seconds after the light is off (`PanelSleep.h`, in the order of Linux `msm_dsi`; host tests `panel_sleep`, `panel_scan`):

| depth | what rests | on battery, screen dark |
| --- | --- | --- |
| 0 | the light only | 2,860 mW |
| 1 | the glass sleeps, the two timing engines stand still | 2,386 mW |
| 2 | + the clocks of the two links | |
| 3 | + the controller's own clocks | 2,076 mW |
| 4 | + both transmitters (DSI PHYs) and the clock generator in them (`PanelSenders.h`) | nothing measurable on 28 December, with the memory still at 3.2 GHz (`baldur-memory-clock.md`) |
| 5 | + the display's two clock generators, and less voltage for it (`PanelSource.h`, `PanelPower.h`) | the same |
| 6 | + the display's way to the memory, the bus `MM0`: small instead of what the boot program asks for (`PanelPower.h`) | |
| 7 | + the display's whole power domain (`PanelDomain.h`) | needed for the sleep without the main supply; in daily use since 1 January 2027 |

The tablet's own device tree rates a transmitter at 98 mA on the 0.88 V supply while it is on and 0.1 mA while it is off, and says that this panel may lose it
(`qcom,panel-allow-phy-poweroff`). In Android's dark clock list both generators are off. The transmitter forgets everything, so its registers are read once, before the
first time off, and written back in Linux's order (`dsi_7nm_phy_enable`, then the generator, then the clock's way out). If its reference or the generator does not
come back, the glass stays asleep, no link's clock is started, and it is tried again every two seconds. With a monitor connected depth 2 is the deepest.

Depth 5 puts the controller's and the bus's clock back to the crystal, stops both generators and asks for level 56 instead of 384 on mmcx and mxc. Android asks for
nothing at all there; 56 keeps the registers, and logic still runs at it from the crystal. The display is one of several that ask for these supplies: the highest need
counts (`BaldurQcom/Sm8750MmVotes.h`), so the cameras and the video core get theirs in the dark as well. All requests of all drivers to the power controller now take
turns (`BaldurQcom/RpmhTurn.h`): USB, Wi-Fi and the display had shared its request slots without asking each other. If a supply or a generator does not answer on the
way up, no clock of the controller is started, and it is tried again every two seconds.

Depth 7 is what Android, Linux and yzddmr6's port do in the dark: all three have the display's power domain (`MDSS` GDSC) off, and all three come back from a sleep in which
the main supply `cx` goes off: the display's supply hangs on it. With the domain goes everything
the controller, the links' hosts, the port to the memory and the transmitters were set to. So before it, while the controller's clock still runs, about 4,600 words are read:
the blocks of Linux's own snapshot (`dpu_kms_mdp_snapshot`), and only those that the panel's path names, because this chip has a second domain for a second half of the
controller. Then the port to the memory is halted (VBIF), the bus clocks stop, and the domain is told to collapse. On the way up the domain comes first, then the
controller's clock, then every word is compared: a setting that differs is written again and announced for the next picture, a state is left alone, and a word that this driver
does not know is named in the log (`the display's power was off: … unknown ones differ`). A colour curve or a gamut lives in tables that cannot be read like words: with one
switched on the domain stays on. If the port does not stop or the domain does not go off, the panel sleeps at depth 6; if it does not come on, nothing behind it is touched and
it is asked again.

### Waking up: the picture is not everything

The glass and the touch controller are one chip (NT36523/NT36536). "Sleep out" and "display on" bring the picture back, because the glass keeps its registers. The touch
half does not come back with them. In three logs with several wakes (22, 24, 46) its firmware loads without an error every time, and then: after the first wake it never
gets past "started" (`a0`, its reference scan does not end, our wait of half a second runs out), and from the second wake on its watchdog says 24 to 48 ms later that it hangs
(`fd`). Loading it again, twice as slowly each time, and its own reset line change nothing, so it is not the touch half that is in the wrong state.

Lenovo's description of the panel in this tablet's device tree (`mdss_dsi_baldur_nt36523_csot_3k_dsc_vid`) starts the glass from its reset at every wake: reset line low 11 ms,
high 1, low 3, high 10; 24 commands; sleep out, 105 ms; display on, 40 ms; the touch firmware after that. Linux's driver sends the same. Some of the commands are about the
picture, others (register pages 0x23, 0x27, 0xe0, 0xf0) are not. `baldur-panel-start=1`, live `debug.baldur_panel_start`, does it here (`PanelStart.h`). The reset line is pin 10
of the power chip number 5 (`BaldurQcom/PmicPin.h`); it is only used after the pin has said that it is an output, enabled and high, as the boot loader leaves it.

`sysctl debug.baldur_touch_state` tells whether the touch controller scans, without a finger: the electrodes' raw values are read twice, 40 ms apart, 0.3 s after each load.
While it scans they are never the same.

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

