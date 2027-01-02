# baldur-usb: keyboards, mice, hubs and sticks for macOS on the Y700 Gen 5

Status 2026-12-22: it compiles (`check-undef.py`: 0 missing) and the register sequences are tested on the Mac against a model of the hardware.
**On the tablet level 2 starts the host** (2026-12-22): AppleUSBXHCI runs, two root ports, the repeater is out of reset, the SMMU entry is taken.
A hub, keyboards and a network adapter are recognised at the side connector; not each was used. Level 3 has not been tried. Package `package/BaldurUsb`, archive `libBaldurUsb.a`. Firmware: none. User space: nothing to install.

## What to plug in where

| | level 2 (first test) | level 3 (later) |
|---|---|---|
| connector | **the side one** (the default, `baldur-usb-port=1`) | the bottom one (the adb connector) |
| speed | USB 2 (480 Mbit/s and slower) | USB 3 too |
| adb / charger cable | may stay in the bottom one with the default: its data lines are not touched, it only charges. With `baldur-usb-port=0` or `=2` the lines can go to it | must be unplugged |

- **5 V.** The tablet's Type-C firmware (SOCCP) switches it on by itself when a device is plugged in. Linux on this tablet relies on that. Two things
  are not known: whether the firmware also does it under macOS, and whether it gives 5 V at the side while the bottom one is charging.
- **Safest first try:** a USB-C hub or dock with its **own USB-C power supply plugged in**, and a wired keyboard or mouse behind it. The 5 V then
  come from the dock. A hub with its own power brick but no USB-C power input is not the same: it still waits for the tablet's 5 V.
- Next: a wired keyboard straight into the side connector. If it stays dark, unplug the bottom cable and try again.
- Not an Apple keyboard at first: those want Apple's own drivers.
- **Charging.** The driver has no charger and no VBUS register, so it cannot put 5 V on a connector that a charger feeds, nor change the charging.
- **USB storage and `baldur-usb-port=2`.** The rule below never moves the lines away from a storage device macOS has mounted, but a stick plugged
  in after a move is still only reachable while the lines stay; eject before unplugging anything, as always. With a fixed `baldur-usb-port` the
  lines never move.

## Boot arguments

| argument | effect |
|---|---|
| `baldur-usb=0` or absent | nothing: no thread, no log |
| `baldur-usb=1` | look only. Nothing is written except the PMIC arbiter's read command |
| `baldur-usb=2` | host, USB 2; the USB 3 PHY is left alone |
| `baldur-usb=3` | host, and USB 3 on the bottom connector |
| `baldur-usb-port=N` | USB 2 lines to 0: bottom, 1: side, 2: automatic: the newest plug that is not a monitor, a recognised monitor's hub only when nothing else is there; a plug that does not answer in 3 s loses them again ("The rule for the lines" below). Seeing a plug at the side connector needs `baldur-typec=1`. Default 1 at level 2, 0 at level 3 |
| `baldur-usb-rails=0` | no supply votes |
| `baldur-usb-rails=2` | in a sleep of macOS nothing of the port stays on: not the controller's clocks, which the boot loader left running, and not the supplies that only the PHYs and the repeater live on (`L4F`, `L5B`): 15 mW less in a sleep (183 to 168 at the cable, 1 January 2027). Default 1: they stay |

`baldur-usb-port=2` follows what the power firmware reports about the two connectors (the section below). Without any report it moves the data lines between
the connectors every 2 s until a device answers; a charger can notice that, so `=2` is not the default yet.

**The order of plugging mattered with `=2` until kernel 128 (28 December, the owner, day109).** The USB 2 lines go to one connector at a time, and `=2` stopped
looking as soon as a device answered. Monitor first, then a hub with keyboard and mouse at the other connector: the lines stayed with the monitor's own hub and the
keyboard stayed dark. Keyboard first, then the monitor: both worked, since DisplayPort needs no USB 2 lines. The kernel log of that day (log 153) shows the owner's
hub (`05e3:0610` with a keyboard, a receiver and a network adapter) once at the bottom, once at the side. Kernel 128 (`work/drivers/usb-plug`) adds the rule for a
plug at the other connector while the lines are busy; the plugs are seen through the power firmware.

## What it does

1. Reads the state it finds (fastboot has just used the controller as a device). A block without clock or power is never accessed. If the
   firmware's switch (TCSR 0x1fc6000) is not 0xf, it stops there, as Android does.
2. Votes for the three supplies of the PHYs and the repeater; the values are Android's.
3. Stops the controller, resets the block, sets clocks and PHYs up, resets the core, switches it to host.
4. Gives the controller an SMMU context of its own that maps **only the memory macOS owns** (0x8c0000000 to 0xac0000000 with today's 8 GiB). A wrong
   access becomes a log line, not a reset of the machine.
5. Hands it to Apple's own `AppleUSBXHCI` from the kernel collection. Apple's hub, HID and storage drivers do the rest.
6. Adds five driver rules for plain keyboards and pointers, which Apple's rules only match in safe mode.
7. Holds each port at full power: a port that Apple's driver puts to sleep does not wake up on this controller.

If a step fails, everything is undone and the controller stays off. Role switching at run time does not exist: host until restart.

**How soon a mouse is heard (kernel 148, 29 December).** The controller's second interrupter, on which a mouse's reports come, has no line of its own here; a timer looks at it. It used to look every 4 ms (4.5 in practice). Now it is every
1 ms while transfers keep coming and for 100 ms after the last one. `sysctl debug.baldur_usb_look_ms` sets it from 1 to 4 while macOS runs. Kernel 149 also counts how far apart transfers come and how late the timer is
(`debug.baldur_usb_look_seen`): in four drags of 18 s it was late by more than 0.25 ms in 4 looks of 64,000. The jerky drag on a monitor was only a little better for it; see "Dragging a window with a mouse on the monitor" in
`docs/baldur-dp.md`.

## The rule for the lines (`baldur-usb-port=2`, kernel 128)

The names first, because they are easy to swap. GPIO 30 low is the **bottom** connector in this driver, the Linux port and the kernel log: the one that also
carries USB 3 and DisplayPort, UCSI connector 1, the DisplayPort driver's port 0. GPIO 30 high is the **side** connector: USB 2 only, UCSI connector 2.
Fastboot leaves the switch at bottom. Whatever the edge is called at the tablet: the monitor's connector is the bottom one.

**Who sees a plug.** This driver has no connector sensing of its own (GPIO 60 is only the bottom connector's orientation, read for USB 3). Two sources tell it,
through `baldur_usb_plug()` (`package/BaldurDrivers`; `BaldurUsbPlugs.h` keeps what they said): the DisplayPort driver, from the power firmware's alternate
mode notices (`baldur-dp=1` or `2`; in all 137 logs the firmware reports the bottom connector only), and the battery driver, which with **`baldur-typec=1`**
asks the firmware's UCSI about both connectors: it asks for change notices and reads both connectors' status every 10 s in any case, since the
firmware of log 164 gave no notice (`package/BaldurPlatform/BaldurTypec.h`; see `docs/baldur-platform.md`). Without the word, nobody reports on the
side connector. A source that loses its channel or gives up withdraws what it said: the connector is unknown to that source again, not empty, and what
the other source says stands. UCSI's "nothing" for a connector counts only once the firmware has shown that it reports that connector's changes (a
connector change in its CCI answered by that connector's status, or that connector's connect status differing from the last one read; what the boot
loader left in the CCI does not count, nor anything from before the channel last went): in log 164 it said "nothing" for both connectors once at boot
and never anything again while the owner plugged and unplugged for ten minutes, so until that proof a UCSI "nothing" leaves the connector unknown
(`BALDUR Platform: typec: connector 2 (side): nothing (not trusted until the firmware shows a change there)`), and once the proof comes the reader says
so (`connector 2 (side): the firmware reports its changes (…)`) and that connector's reports count from then on; the other connector's "nothing" stays
weak until it shows a change of its own.

**The rule** (`BaldurUsbPorts.h`, `Connector`). Each connector has a rank: a plug that is not a monitor 3 (of two the newest wins, of two reported at the
same moment the bottom one), a recognised DisplayPort monitor 2 (its own hub counts less than whatever is on the other connector), nothing 0. The lines go
to the highest. A plug they have not been on yet gets **3 s from the move** for a device to answer (a root port enabled: a device went through its reset);
when none does, the lines go back where they were and that plug is silent until it is pulled and plugged again. So a charger or a computer takes the lines
from a keyboard for about 3 s (the trial, plus the watch loop's 50 ms and the keyboard's own reconnection), and a recognised monitor's hub never takes
them. The lines wait 0.7 s after a plug's report before they move, since a monitor's "USB" report comes 0.36 s before its "DisplayPort" one; a monitor
whose DisplayPort report comes later than that is taken for a plain plug until it does, and the keyboard is interrupted once. A plug that goes takes its
marks and its trial with it (a reported change at a connector also ends its 10 min avoidance, below); a newer plug at the other connector, or a plug
that turns out to be a monitor, ends a trial early. A connector nobody reports on counts by what answers on it while the lines are there: a device that
went through its reset (the USB 2 root port enabled), and from then on a device macOS has on the USB 2 lines (low, full or high speed; what macOS still
lists of the connector the lines just left does not count, nor what sits on the bottom connector's USB 3 pairs). A storage device on the lines (macOS
has its driver on it, and the root port still shows the plug) is never left, whatever asks for the lines and whatever the firmware says about its
connector: a plug at the other connector waits until the storage device is gone (`a plug at the … connector waits: a storage device is on the … one`).
A USB 3 device at the bottom counts as a device there, not more. While the lines are on a recognised monitor's hub and nobody reports on the other
connector, a plug there would never be found (log 164: the owner's hub at the side after the monitor), so the other connector gets a look: 3 s after
the lines arrived, then 2, 4, 8 and from then on 10 s after the previous look's return, each 0.8 s long when nothing is connected there (`lines to the
side connector: a look there, nobody reports on it`, `back to the bottom connector: nothing at the side one`), or until a device answers (then it keeps
the lines), or 3 s when something is connected but mute (a charger: then not again for 10 min, unless a source reports a change there). A report that
comes for what a look found connected gives it its 3 s from when the look found it, not from the report. Should the monitor go while the lines are away
on a look, they do not go back to its empty connector: they stay where they are and the usual rule goes on from there. No look while anything macOS
drives hangs on the monitor's hub (a keyboard, a mouse, a storage device, a network or sound adapter: an interface a driver or a program has, other than
a hub's); a device nothing drives, a monitor's billboard device say, does not hold the looks. **The looks interrupt whatever else the monitor's hub
carries**, every 10.8 s for as long as nothing is found at the other connector: that is the price of finding a plug nobody reports on, and with
something in use on the monitor's hub and no trusted UCSI, a hub plugged in at the other connector is not found. `baldur-usb-port=0` and `1` never
move the lines.

What is looked at when nothing asks for the lines:

| bottom | side | the lines |
|---|---|---|
| unknown | unknown | both in turn every 2 s until a device answers, as before kernel 128 |
| reported empty | unknown | stay at the side; the bottom is not looked at |
| unknown | reported empty | stay at the bottom |
| reported empty | reported empty | stay where they are |
| a recognised monitor | unknown | with the monitor's hub, with a look at the side now and then (above) unless something macOS drives is on the hub |
| a plug found silent | anything | the silent plug is not looked at again until it is pulled |

"Unknown" includes a connector UCSI has reported empty before showing that it reports that connector's changes. Two plugs that one UCSI round finds
together have no order the rule can know: the side one, read second, counts as the newer.

**What the owner does at the tablet, and what should be seen** (image `baldur-m3-usbplugd-lab.img`, kernel 128 with `baldur-typec=1`; `usbplug0d` is the
same image without the word). Expected observations; log 164 (the `usbplugb` image) saw case 1 fail because UCSI reported the side connector empty once and
never again, which the rule then believed. After `host is up`, each case about a minute, the log says `lines to the … connector` with every move:

1. *Monitor first, then the hub with keyboard and mouse at the other connector.* The monitor: `the bottom connector: a plug (the DisplayPort driver)`,
   0.36 s later `the bottom connector: a plug, a DisplayPort monitor (the DisplayPort driver)`, then `lines to the bottom connector: a monitor there, for
   its hub` (or nothing, when the lines were there already) and `BALDUR Dp: connector: DisplayPort …`. The hub: `BALDUR Platform: typec: connector 2
   (side): a plug, a device, powered by the tablet`, `the side connector: a plug (UCSI)`, **`lines to the side connector: a plug there`**, then
   `root port 1 (USB 2): connected` and a `devices 05e3:0610 …; lines to the side connector` line: the keyboard types. Pulled: `lines to the bottom
   connector: the plug at the side went`. Should UCSI not report the hub (log 164), or in the `usbplug0d` image, the hub is found by one of the looks
   instead: `lines to the side connector: a look there, nobody reports on it` within 10 s, then the root port and devices lines, and no `back to the
   bottom connector` line; before the hub was plugged, pairs of `a look there` / `back to the bottom connector: nothing at the side one` lines.
2. *Hub first at the other connector, then the monitor.* `lines to the side connector` with the hub's devices; the monitor's report lines as above but **no
   `lines to the bottom connector` line**: the keyboard keeps typing and the monitor shows the picture. Should the firmware's DisplayPort report come
   later than 0.7 s after its first, two lines instead: `lines to the bottom connector: a plug there` and, as soon as the report comes, `back to the side
   connector: the plug at the bottom is a monitor`; the keyboard reconnects.
3. *A charger cable at the bottom with the keyboard at the side.* `typec: connector 1 (bottom): a plug, a host or a charger, powers the tablet`,
   `the bottom connector: a plug (UCSI)` (and perhaps `… (the DisplayPort driver)`), `lines to the bottom connector: a plug there`, and **3 s later
   `back to the side connector: nothing answered in 3 s`**; then no `lines to the bottom connector` line for as long as the charger stays. The keyboard
   is back a few seconds after that.

If the UCSI reader fails, `BALDUR Platform: typec:` says why (`no UCSI here (version 0)`, `given up for this boot`, `the firmware refuses …`) and withdraws
its reports (`the side connector: not known any more (UCSI)`); the rule then has the DisplayPort driver's reports only and looks around for the rest, as
in the `usbplug0d` image. So it does for one connector whose status fails three times in a row (`connector 2 (side): unknown to the USB driver until
its status answers again`). Every 10 s, after a connector change the CCI shows, and after a notice that shows none as long as such rounds find
something, the reader asks both connectors' status and logs one line with the raw words and what started the round (`round 12 by the poll: CCI
00000000; connector 1: 40380000 00000000, connector 2: 00000000 00000000; 4 notices (0 idle), changes 1/0, errors 0/0; trusted: bottom`; a connector
whose status failed says `no answer`): in log 164 the plugs never showed in a connector change, and the next round shows whether they show in the
status at all (bit 19, `0x00080000`, of a connector's first word is its connect status).

**Seen on the tablet (log 196, 29 December, the `usbplug0d` image: the fourth build without UCSI, the owner plugging).** The owner tried the monitor
at the bottom then the hub at the side, then the hub alone at the side, then the hub alone at the bottom, and reports that all three worked and that
the keyboard and mouse came quickly. The kernel log agrees with the rule and with the model test's expectations at every step it kept (kernel
seconds; the lab's clock is 44 s behind):
- At 62.6 s the host came up with the lines at the side; with both connectors unknown the rule looked at both in turn without logging (nothing
  connected). At 70.5 s the DisplayPort driver's first report, the Mac's fastboot cable at the bottom (`no DisplayPort, mux 1`; the battery had said
  `charger attached` since 58 s): `the bottom connector: a plug (the DisplayPort driver)`, the lines were there already, and 3.0 s later `back to the
  side connector: nothing answered in 3 s`. A host at the other end is a silent plug, as a charger is: tried once, then left alone.
- 80.6 to 92.9 s are missing: the lab's early dmesg capture ends at 80.6 s and the kept kernel ring (1 MB) begins at 92.9 s. The owner's first order
  (the monitor, then the hub) fell into that hole, so the `a look there` lines are not in this log.
- From 92.9 s the owner's hub (`05e3:0610`, keyboard `046a:01cf`, mouse `046d:c534`, then the Ethernet adapter `0bda:8153`) was on the lines at the side
  while the monitor was up at the bottom (the DisplayPort driver re-trained it at 93.2 to 94.7 s: `the monitor has left` after 135 pictures, then
  `monitor there`, hot plug told; its own matter). The monitor's hub never appears in a `devices` line: the lines were not on it. Whether the hub or
  the monitor came first is not in the kept log; the outcome is the right one either way.
- 99.9 s the monitor pulled (`the bottom connector: nothing`): no move, the lines were at the side. 101.8 s the hub pulled (`root port 1 (USB 2):
  empty`), 103.2 s `devices none; lines to the side connector`: the bottom reported empty and the side unknown, the lines stay at the side and
  nothing looks around, as the table says.
- 104.7 s the hub plugged at the side alone: `root port 1 (USB 2): connected` at once (the lines were parked there), enabled 0.15 s later, the hub
  alone in the first `devices` line and all four devices by 107.2 s.
- 110.2 s pulled. 113.9 s the hub plugged at the bottom alone: `the bottom connector: a plug (the DisplayPort driver)`, 0.71 s later `lines to the
  bottom connector: a plug there` (the 0.7 s settle), `connected` 51 ms after the move, enabled at 0.15 s, hub, keyboard and mouse in a `devices`
  line 0.75 s after the move: about 1.5 s from the plug to a typing keyboard.
- 125.0 s pulled: the root port saw it empty 0.1 s before the firmware did; on the firmware's `nothing` the lines went back in the same 50 ms tick
  (`lines to the side connector: the plug at the bottom went`).
- 130.1 s a charger at the bottom (`mux 1`; the battery: `charger attached`): `a plug there` after the settle, and `back to the side connector:
  nothing answered in 3 s` 3.0 s after the move, with the side empty. Nothing else was plugged for the rest of the 600 s (the controller's
  interrupt count stays at 29 a minute); at the reboot the DisplayPort channel went and `the bottom connector: not known any more`.
No `SMMU refused`, no `stopping`, no stray interrupt, no move the rule did not have a reason for. Not exercised in this log: the look lines themselves
(the hole), case 3 with a keyboard present at the side (the charger's trial and return ran twice, both with the side empty, so the 3 s bound is
seen but the keyboard's reconnection after it is not timed), a storage device on the lines, a monitor's hub with something in use on it, and the
UCSI twin (`usbplugd` has not run). Reading the ring: a `BALDUR Usb:` line without a `[time]` of its own was appended to another kernel line and
carries that line's earlier time; its own time lies between its neighbours' (so `a plug there` at 130 s reads as 0.12 s after the report and was
0.7 s after it).

**Verdict for the everyday image.** `baldur-usb-port=2` without `baldur-typec` is ready: on the tablet it did what the model says in every step
the log kept, and it needs nothing beyond the word (day110's words carry it) and a kernel built from the sources with the series in them
(`src/UniXNU-baldur` has it; kernel 128's lineage). `baldur-dp=2` (in the everyday words already) is what reports the bottom connector; without it the
rule still works by looking around, as before kernel 128. `baldur-typec=1` must not go in until the `usbplugd` image has run with the owner. The
cost that comes with the word: from a recognised monitor's hub that carries nothing macOS drives, the lines take a 0.8 s look at an empty other
connector about every 10.8 s for as long as nobody reports on it; with something in use on that hub there are no looks, and a hub plugged in at
the other connector is then not found until the monitor's hub is left alone.

## Board differences

Source: UniXNU-iceland (same SoC). Lines: `hwinfo/live.dts`.

| what | iceland | ours | where |
|---|---|---|---|
| controller, interrupt, SMMU stream | 0xa600000, SPI 133, 0x40 | the same | 25569, 25602 |
| USB 2 PHY, USB 3 PHY | 0x88e3000, 0x88e8000 | the same, tables too | 25656, 25673 |
| plug orientation | GPIO 60 | the same (bottom connector only) | 25600 |
| connectors | one | **two on one controller** | |
| USB 2 line switch | none | **GPIO 30**: low bottom, high side | 12380-12383 |
| repeater | PMIH0108 over SPMI, needs a clock bit | **NXP PTN3222**, I2C 0x4f, reset PMH0110 F GPIO 14: raised if found low | 24384, 25670 |
| 5 V | reads UCSI and the boost converter | nothing, the firmware does it | |
| supplies | L4F, L15B, L5B, L1D, L3D | L4F 880 mV, L15B 1800 mV, L5B 3104 mV; L1D and L3D belong to storage | 8602, 8252, 8066 |
| firmware's on/off register | not read | 0x1fc6000 | 25571 |

## What the log shows

Lines begin with `BALDUR Usb:`. Before each risky step there is a `next: …` line that is written to flash at once: **if the machine stops, the last
`next:` line names the step.**

| line | meaning |
|---|---|
| `look only: nothing was changed` | level 1 is through |
| `the repeater's reset line is LOW` | before the host: USB 2 cannot work. As found: level 2 raises it (`taken out of reset`) |
| `core reset (…) does not finish` | a PHY gives no clock |
| `SMMU: no context bank` / `no entry for the stream` | the hypervisor refuses |
| `AppleUSBXHCI is not the expected build` | the kernel collection changed: build the archive again |
| `host is up: 2 root ports` | the controller runs in macOS |
| `root port 1 (USB 2): connected, …` | something is plugged in **and has 5 V** |
| host is up, but no `connected` line after plugging in | no 5 V, or the wrong connector |
| `controller state 3, ports …, devices vvvv:pppp (…)` | macOS has read the device; the numbers behind count hubs, HID and storage |
| connected, but `devices none` | the device does not answer |
| HID count above 0, but no typing | the block is in user space |
| `SMMU refused an access to …` | a wrong address, caught |
| `the side connector: a plug (UCSI)` / `the bottom connector: a plug, a DisplayPort monitor (the DisplayPort driver)` / `… not known any more (UCSI)` | what a source reports changed, or was withdrawn (`baldur-usb-port=2`) |
| `lines to the side connector: a plug there` | the lines moved to the newest plug; other reasons: `a monitor there, for its hub`, `the plug at the bottom went`, `the bottom one is reported empty` |
| `back to the side connector: nothing answered in 3 s` | the plug the lines were tried on holds no device (a charger, a computer); it is not tried again |
| `nothing answered in 3 s on the bottom connector, and nothing asks for the lines` | the same, but the other connector holds a silent plug too: no move |
| `back to the side connector: the plug at the bottom is a monitor` | the monitor's DisplayPort report came after the lines had moved to it |
| `a plug at the bottom connector waits: a storage device is on the side one` | no move while a storage device hangs on the lines, whatever the reports say about its connector |
| `lines to the side connector: a look there, nobody reports on it` / `back to the bottom connector: nothing at the side one` | a look at an unknown connector from a monitor's hub |
| `nothing answers on the side connector, the bottom one is next` | both connectors unknown and something connected: looking at both in turn, as before kernel 128 (with nothing connected the turns are not logged) |
| `stopping: the step above failed` | undone, the controller is off |

More from Apple's side: `AppleUSBHostPort-debug=0x110 AppleUSBXHCI-debug=0x10 AppleUSBHostController-debug=0x10` in the main boot arguments.

## Shared resources

RPMh request slot 0 (audio has 1, Wi-Fi 2). In the SMMU one free entry and one free context, taken from the top. GPIO 30. The USB pages of GCC and
TCSR. Nothing goes to the SOCCP; that connection belongs to `BaldurPlatform`, which with `baldur-typec=1` asks it about the connectors for this driver.

## Sources and licence

BSD-2-Clause-Patent. UniXNU-iceland (zhangxucheng018 and mzakamin-hub) and tb322fc-unixnu-macos (5aaee9) for the method; tb323fu-linux
(joonhoekim) and this tablet's `dwc3-msm.ko` for facts only. Details and changes: `UPSTREAM` in the package.

## Not verified

- On the tablet: level 3, restart and shut-down with a running host, and of the fourth build of kernel 128's rule the parts log 196 did not reach
  (above: the look lines, the storage hold, a charger beside a keyboard, a monitor's hub with something in use on it) and the whole UCSI side (the
  `usbplugd` image: the rounds and the trust rule, now per connector). What counts as an answer, a device on the USB 2 lines found through the
  devices' speed property, is not distinguishable in log 196 either (no SuperSpeed hub was plugged). **The UCSI reader failed its first round (log 164, `usbplugb`, 28 December 13:35, the owner
  plugging):** at 61.7 s it found UCSI 2.1 and reported both connectors `nothing`, and then nothing more for the whole round, no notice and no
  connector change, while the owner's hub sat at the side; the rule took the `nothing` as a report and never looked at the side, so the monitor-first
  case failed, the hub alone at the side failed, and only the bottom worked until a charger's trial at 223 s moved the lines and the hub was found
  at the side. Changed for the third build: the reader asks both connectors' status every round and logs the raw words, a `nothing` counts as weak
  until UCSI has shown that it reports changes, and the rule looks at an unknown connector from a monitor's hub now and then ("The rule for the
  lines"); `baldur-typec` stays off by default, the everyday candidate takes the rule without UCSI. Changed for the fourth build, after the second
  GPT-6.3 Astra review of the third: a look counts only a device that went through its reset on the connector it looks at (not what macOS still lists
  of the monitor's hub, nor its USB 3 hub), the storage hold is an invariant of every move, the looks are held by anything macOS drives on the hub, a
  look whose monitor went does not return to the empty connector, a source that saw a plug go and come counts it as new even while the slower source
  still says "a plug", the reader trusts each connector on its own evidence and bounds the rounds a notice or a shown change can start. Seen working
  in log 164: the DisplayPort driver's reports, the trial and its return after 3 s, the move to a monitor's hub. **Seen working in log 196 (the
  fourth build without UCSI, 29 December): the owner's three orders**, the settle, the trial and its return, the departure move, the lines parked at
  the side with the bottom reported empty ("The rule for the lines", the paragraph on log 196).
- Keeping ports at full power without a kernel patch is our own way. If devices are found and then go silent, try
  a kernel patch in the form that works on the same SoC. It is not applied: `experiments/kernel/iokit-usb-ports-stay-on.patch`.
- macOS may ask before it accepts a new USB accessory; whether it does so here is not known.
- Restart and shut-down with a running host.

Model test: the command is at the top of `package/BaldurUsb/tests/usb_model.cpp`; it includes the rule for the lines with the three cases above.
