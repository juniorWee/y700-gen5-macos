# baldur-torch: the camera's LED as a torch (Y700 Gen 5)

Status 2026-12-23: **written and tested on the host, not yet on the tablet.** The LED itself works under Linux on this tablet (tb323fu-linux).

    menu "Torch" or sysctl debug.baldur_torch -> BaldurTorch -> PMIC arbiter (bus 0) -> PMH0101, flash LED block 0xee00 -> outputs 1 + 4 -> LED

## Which hardware

The PMH0101 (PMIC address 1) has Qualcomm's flash LED block with four outputs. The device tree describes three LEDs, the board has one:

| device tree | outputs | who uses it | on this board |
|---|---|---|---|
| `led-0` | 1 and 4 | `qcom,camera-flash1` of the rear camera | **the white LED** (Linux lights it as `white:flash`) |
| `led-1` | 2 and 3 | the same node | nothing there: writing it lights nothing (tb323fu-linux, on this tablet) |
| `led-2` | 1 to 4 | nobody | the same block once more |

So only outputs 1 and 4 are ever switched on. On the sister tablet with SM8750 the second pair always reported "open", and a driver that took this
for a fault switched everything off; here "open" is logged and nothing more.

| what | value | where |
|---|---|---|
| limits of `led-0` | torch 500 mA, flash 2 A for 1.28 s | `led-max-microamp`, `flash-max-microamp`, `flash-max-timeout-us` |
| our levels | 50, 120, 250 mA for both outputs together | half of the torch limit at most; checked when compiled |
| current steps | 5 mA (torch), 12.5 mA (flash): a bit for each output | register 0x49; the reason why it goes back last |
| the block's own limit for a torch | set to 125 mA for each output while lit | register 0xed |
| arbiter | version 8, core 0xc400000, bus 0; peripheral 0x1ee, owner table 0xc42a000 | `arbiter@c400000`, `spmi@c426000` |
| the camera's strobe pins, pinctrl, interrupts | none in the device tree for this block; the strobe is set to "by software" | |
| temperature beside the LED | converter channel 0x145, `flash-led-ntc`, trip at 125 °C | not read: that needs the PMIC's converter, which other firmware uses too |

## What it does (`package/BaldurTorch`)

On: look first (an output already on, or a fault: nothing is written), note what sixteen registers hold, then steps, limit, currents, strobe by
software, no timer, the block, and the outputs last. Every write is read back, every read is repeated until it says the same twice. Off: outputs,
block, and only when the outputs are off for certain the rest, each as it was found.

It goes off by itself, with the reason in the log:

- ten minutes after the last wish; within a quarter of a second of a dark panel (power key, idle, macOS);
- before sleep, restart and power off: macOS waits for it;
- too hot, supply too low (looked at four times a second, as is everything below);
- a short circuit at output 1 or 4: then it stays off until the next start;
- a register that no longer holds what was written, or two unanswered looks in a row.

If the PMIC does not answer when it should go off, it is tried every second until it is off for certain, and no new "on" is taken. A current limit
that the block keeps by itself only means less light and is logged. **After a panic the LED stays as it is** (250 mA at most) until the restart
resets the PMIC or the next start with level 2 finds it on and puts it out.

## Boot arguments

| argument | meaning |
|---|---|
| `baldur-torch=0/1/2` | nothing / look: owner, type, status, settings; nothing is written to the PMIC and there is no switch / the switch |
| `baldur-torch-test=1` | with 2: outputs 1, 2, 3, 4, each alone for a second at 10 mA, and what the block finds there |

No firmware, no files, no kext from the prelink list.

## User space

`sysctl debug.baldur_torch=0..3` (off, low, middle, high); read, it says what the light is at now. Root may set it and the user who is logged in at
the screen, from any of that user's programs; others get EPERM. EAGAIN: the panel is dark or macOS goes to sleep. EIO: the PMIC refused or reports a
fault, see the log. EBUSY: an output is on that is not ours. The name exists only when the block was found, is ours and can be written.

Y700.app has "Torch" (手电筒) with Off, Low, Middle, High. It is hidden while the kernel has no such name, and always shows the real state.

## Trying it on the tablet

1. **`baldur-torch=1`.** Nothing is written. Wanted: `belongs to execution environment 0, ours`, `type 18.07`, `outputs 00`. With another owner or type
   stop here: level 2 would do nothing either.
2. **`baldur-torch=2 baldur-torch-test=1`**, somebody looks at the LED while the drivers start (this one is the last). Wanted: a weak light, a
   pause of about three and a half seconds, a weak light. The four `test: output` lines say the same from the block's side.
3. `sudo sysctl debug.baldur_torch=1`, then 0; then 2; then 3 for two minutes with a finger beside the lens: warm is fine, hot is not. Not into eyes.
4. The menu entry as the logged-in user; from another account it must be refused.
5. What ends it, each with the light on: the power key, macOS's sleep, a restart. At last ten minutes at "high", with the time in the log.
6. Take a picture with the rear camera afterwards: the settings the camera had are back (it does not use the LED under macOS).

## The log, in order (all `BALDUR Torch: …`)

| line | when it is the last one or missing |
|---|---|
| `level 2` | not in the driver table, or no boot argument |
| `channel … is for peripheral 1ee and belongs to execution environment …` | `none is for the flash LED block`: the arbiter's table names it otherwise |
| `PMIC block 1ee: type 18.07 revision …: a flash LED block with four outputs` | `cannot be read (-5)`: the arbiter refuses (rights); `(-110)`: no answer; `NOT THE EXPECTED`: another map, nothing is written |
| `at the start: status … , live …` | a fault that stands here without light: the bits mean something else while the block is off, compare with step 3 |
| `outputs …, block …, timers …` | what is put back later |
| `our own channel says type …` | reads work, writes go somewhere else: nothing is written |
| `outputs … were on from before this start` | the kernel before stopped with the light on |
| `test: output 1: … an LED is here` (1 and 4), `open, no LED here` (2 and 3) | anything else: `kFitted` in TorchHw.h is wrong for this board. All four "an LED" but only two seen: the block sees no open output at 10 mA |
| `ready: debug.baldur_torch 0 to 3: …` | the thread ended before: the line above says why |
| `low, 50 mA at outputs 1 and 4 together`, `lit: status …` | `refused: THE PMIC DID NOT TAKE A SETTING` with the register; `lit` but dark: the map is wrong in spite of the reading back |
| `changed while lit: status …` | the first 20 changes |
| `off after … s: …; every register is back` | `NOT ALL OF IT IS BACK`: then `off for certain … at try …` must follow |

## Shared with other drivers

Nothing. The arbiter gives each peripheral channels of its own, and nobody else writes to this one. BaldurCamera does not use the LED.

## Not verified

Everything on the tablet, above all: who owns the block (the device tree cannot say), whether this PMIC's status bits lie where Linux has them for the
four-output block, whether they are quiet while the block is off (else "on" is refused, with the raw values in the log), and how warm the LED gets at
250 mA in ten minutes. A photo flash is not planned here.

Tests: `package/BaldurTorch/tests/run.sh` (the whole driver against a model of arbiter and block), `package/BaldurDesktop/tests/torch_switch.c`.
