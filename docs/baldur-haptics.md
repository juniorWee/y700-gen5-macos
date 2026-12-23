# baldur-haptics: a click under the finger (Y700 Gen 5)

Status 2026-12-23: **works on the tablet** (level 2): both motors click for the keys of the on-screen keyboard. No other macOS port has this yet as far as
we know; UniXNU-wuji has an iPadOS driver for the same chips.

    touch -> BaldurTouch -> HID report -> baldur-osk (0.03 to 0.04 ms, measured in tests 28 to 30) -> "BaldurClick" -> BaldurHaptics -> 2 x AW86937

## Which hardware

Two Awinic AW86937 at 0x5a and 0x5b on `i2c@a98000`; Android's driver `haptic_hv` is bound to both and names the chip. The Qualcomm block
`qcom,hv-haptics@f000` in the device tree is the reference design's: its driver loads, but Android vibrates through the Awinic pair, and Linux
(tb323fu-linux) proved both motors by hand. "_l" (0x5a) is the RIGHT motor in landscape with the bottom USB-C port down, "_r" (0x5b) the left.

| what | ours | where |
|---|---|---|
| bus | QUP wrapper 1, engine 6, 0xa98000, FIFO, 400 kHz (DT: 1 MHz) | `qupv3_se6_i2c` |
| wires | GPIO 56, 57: function 1, 2 mA, pull-up and strong I2C pull-up | `qupv3_se6_i2c_sda/scl_active` |
| reset | GPIO 216 (0x5a), 215 (0x5b), low: reset | `reset-gpio`, `vib_reset_l/_r` |
| interrupt | GPIO 99, 95: not used, all sources masked | `irq-gpio` |
| clocks | GCC vote 0x52008 bits 18 to 21 and 28; branch 0x18644, source 0x18654 | Linux gcc-kaanapali.c; DT `clocks = <gcc 0x5d>` |
| boost | 8500 mV, never more | `aw8693x_bst_vol_default`, Android's vmax |
| resonance | 170 Hz | `f0_pre` |
| rated voltage | 1.0 V rms, for the heat budget | `aw8693x_cont_lra_vrms` |

Iceland (same SoC, other maker) has other motor chips; nothing to compare.

## What it does (`package/BaldurHaptics`)

At the start: pins, clocks, engine; each chip out of reset, identified, settings, two waves into its memory (read back), armed. A click then checks
six registers and writes one: about 0.6 ms for both motors on the model at 400 kHz, 0.9 ms when the strength changes. Together with the way through
the keyboard about 1 ms, far below the 10 ms aimed at. So the kernel does not need to know the keys: a list of key places in the touch driver would
save 0.05 ms and cost a second truth about the keyboard. (`baldur_haptics_click()` is there for the kernel should that change.)

The waves are short on purpose: one period of drive, one turned round that stops the mass (11.8 ms); for a long press 1.5 + 1 (14.7 ms). Strength:
key 31/44/62 %, long press 50/75/100 % of Android's.

Safety: a wave plays once and ends in the chip; the endless modes are never selected. 60 ms after its start a motor that still plays is stopped,
before 100 ms its chip is in reset. Average heat never above the rated voltage's: about 18 key clicks a second for ever, strong long presses 2 a
second, 3 s worth of heat at once. Any error: chip into reset, set up again, three times, then off. Restart and power off: both chips into reset.

## Boot arguments

| argument | meaning |
|---|---|
| `baldur-haptics=0/1/2` | off / look: pins, clocks, bus; asks a chip for its number if its reset line is high; no motor register written / clicks |
| `baldur-haptics-test=1` | with 2: right, left, both, both strong, half a second apart, right after the setting up |

No firmware, no files, no kext from the prelink list.

## User space

Service `BaldurHaptics`, `IORegistryEntrySetCFProperties`: `BaldurClick` = 1 (key), 2 (long press); `BaldurHapticStrength` = 0..3 (read it back there).
By hand, with the patched Y700.app: `/Applications/Y700.app/Contents/MacOS/Y700 --tell BaldurClick 1`. The keyboard clicks when a finger lands on a
key and when a long press takes effect, not when it slides on and not for repeats; the menu gets "Keyboard Vibration".

**NSHapticFeedbackManager** (AppKit of macOS 27): `performFeedbackPattern` does not touch a device. It sends the pattern to WindowServer
(`SLSActuateDeviceWithPattern`), which sets it as a property on its HID event system (read by disassembly, SkyLight of 27.2). How it gets from there
to the trackpad's actuator (`AppleActuatorDevice`, AppleActuatorDriver.kext) was not traced; it looks like the trackpad that sent the current event is
picked by its multitouch id, which touches of a touch screen do not carry. Serving it would then take a whole Apple trackpad with actuator. An own HID
service that receives the property could be a shorter way, not examined. Programs use it for snapping guides and force clicks only; nothing is served.

## The log, in order (all `BALDUR Haptics: …`)

| line | when it is the last one or missing |
|---|---|
| `level 2, strength 2` | not in the driver table, or no boot argument |
| `pins (setting/level): …; clock votes …` | machine stops: a pin page that is not ours (not expected) |
| `clock branch … stays off`, `clock vote not taken` | `no bus (-110)`: somebody overwrites the votes all the time |
| `i2c engine: firmware 0x3…` | `no bus (-19)`: UEFI left no I2C firmware in this engine; then nothing works without loading one |
| `right motor (0x5a): AW86937 revision … ready, 8500 mV at most`, the same for left | `not set up (-5)`: no answer: reset pin or bus; `(-84)`: memory or voltage did not read back; `(-19)`: another chip, see id |
| `test: right, left, both, both strong`, `test done: 4 of 4 played` | played but nothing felt: compare with Android before raising anything |
| `ready: service BaldurHaptics` | `no service`: the class did not register |
| `20 clicks: … us from the wish to the motors` | then every 200. Times only: single clicks are never logged, they would give away typing |
| `has forgotten its setting`, `went on playing`, `reports a fault (…, events …)` | events: 2 hot, 4 over-current, 20 supply low, 40 boost high, 80 boost short. 40 is no fault: the chip reports it after nearly every click, under Android as well |

## Shared with other drivers

GCC's vote register 0x52008: Wi-Fi's PCIe, BaldurAudio and this driver change it without a common lock. This one only adds bits, checks them and looks
again before every transfer. A common helper with one lock would be better. TLMM pages of 56, 57, 215, 216 and engine 6 belong to nobody else.

## Not verified

Everything on the tablet: that UEFI leaves I2C firmware in engine 6 (Linux needs no loading there, a good sign), that the pins of the reset lines
work as claimed, how the clicks feel, whether both motors are equally strong (Android keeps a frequency trim for each, not used here), whether
the click can be heard more than felt.

Tests: `package/BaldurHaptics/tests/run.sh`.
