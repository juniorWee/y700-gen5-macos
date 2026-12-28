# baldur-usb: keyboards, mice, hubs and sticks for macOS on the Y700 Gen 5

Status 2026-12-22: it compiles (`check-undef.py`: 0 missing) and the register sequences are tested on the Mac against a model of the hardware.
**On the tablet level 2 starts the host** (2026-12-22): AppleUSBXHCI runs, two root ports, the repeater is out of reset, the SMMU entry is taken.
A hub, keyboards and a network adapter are recognised at the side connector; not each was used. Level 3 has not been tried. Package `package/BaldurUsb`, archive `libBaldurUsb.a`. Firmware: none. User space: nothing to install.

## What to plug in where

| | level 2 (first test) | level 3 (later) |
|---|---|---|
| connector | **the side one** | the bottom one (the adb connector) |
| speed | USB 2 (480 Mbit/s and slower) | USB 3 too |
| adb / charger cable | may stay in the bottom one: its data lines are not touched, it only charges | must be unplugged |

- **5 V.** The tablet's Type-C firmware (SOCCP) switches it on by itself when a device is plugged in. Linux on this tablet relies on that. Two things
  are not known: whether the firmware also does it under macOS, and whether it gives 5 V at the side while the bottom one is charging.
- **Safest first try:** a USB-C hub or dock with its **own USB-C power supply plugged in**, and a wired keyboard or mouse behind it. The 5 V then
  come from the dock. A hub with its own power brick but no USB-C power input is not the same: it still waits for the tablet's 5 V.
- Next: a wired keyboard straight into the side connector. If it stays dark, unplug the bottom cable and try again.
- Not an Apple keyboard at first: those want Apple's own drivers.
- **Charging.** The driver has no charger and no VBUS register, so it cannot put 5 V on a connector that a charger feeds, nor change the charging.

## Boot arguments

| argument | effect |
|---|---|
| `baldur-usb=0` or absent | nothing: no thread, no log |
| `baldur-usb=1` | look only. Nothing is written except the PMIC arbiter's read command |
| `baldur-usb=2` | host, USB 2; the USB 3 PHY is left alone |
| `baldur-usb=3` | host, and USB 3 on the bottom connector |
| `baldur-usb-port=N` | USB 2 lines to 0: bottom, 1: side, 2: both in turn until a device answers. Default 1 at level 2, 0 at level 3 |
| `baldur-usb-rails=0` | no supply votes |

`baldur-usb-port=2` moves the bottom connector's data lines every 2 s. A charger there can notice that, so it is not the default.

**The order of plugging matters with `=2` (28 December, the owner, day109).** The USB 2 lines go to one connector at a time, and `=2` stops looking as soon as a
device answers. Monitor first at the side, then a hub with keyboard and mouse at the bottom: the lines stay at the side (the monitor's own hub answered there) and
the keyboard stays dark. Keyboard first at the bottom, then the monitor at the side: both work, since DisplayPort needs no USB 2 lines. The kernel log of that day
(log 153) shows the owner's hub (`05e3:0610` with a keyboard, a receiver and a network adapter) once at the bottom, once at the side. What is missing is a rule for
a plug at the other connector while the lines are busy: move to the newest plug, and come back if nothing answers there within a few seconds, so that a charger
cannot take the lines away. The plug itself is seen at the bottom (GPIO 60 and the charger) and at the side (the DisplayPort connector's side-band switch), but not
yet by this driver. Until then: plug the keyboard and mouse first, or into the monitor's own hub.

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
| `stopping: the step above failed` | undone, the controller is off |

More from Apple's side: `AppleUSBHostPort-debug=0x110 AppleUSBXHCI-debug=0x10 AppleUSBHostController-debug=0x10` in the main boot arguments.

## Shared resources

RPMh request slot 0 (audio has 1, Wi-Fi 2). In the SMMU one free entry and one free context, taken from the top. GPIO 30. The USB pages of GCC and
TCSR. Nothing goes to the SOCCP; that connection belongs to `BaldurPlatform`.

## Sources and licence

BSD-2-Clause-Patent. UniXNU-iceland (zhangxucheng018 and mzakamin-hub) and tb322fc-unixnu-macos (5aaee9) for the method; tb323fu-linux
(joonhoekim) and this tablet's `dwc3-msm.ko` for facts only. Details and changes: `UPSTREAM` in the package.

## Not verified

- Everything on the tablet itself.
- Keeping ports at full power without a kernel patch is our own way. If devices are found and then go silent, try
  a kernel patch in the form that works on the same SoC. It is not applied: `experiments/kernel/iokit-usb-ports-stay-on.patch`.
- macOS may ask before it accepts a new USB accessory; whether it does so here is not known.
- Restart and shut-down with a running host.

Model test: the command is at the top of `package/BaldurUsb/tests/usb_model.cpp`.
