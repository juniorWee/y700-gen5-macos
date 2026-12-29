# baldur-ring: the light ring around the rear camera (Y700 Gen 5)

Status 2026-12-29: **it lights, and the colours are right** (seen by the owner). Round 1 (log 204) found the chip held in reset and stopped there, as it had to. Since kernel 145 the
driver may raise the reset pin. Round 2 (log 206): all 12 steps of the self-test good, the pin put back as it was found, the bus held for 10.9 ms at most. In round 207
the slow colour cycle was chosen from the Y700 menu and switched off again. It is not in the everyday image yet. No other macOS port drives the ring as far as we know; under Linux it works on this tablet
(tb323fu-linux, whose patches are where the chip's facts are from).

    menu "Camera Light Ring" -> service BaldurRing -> two pins moved by software -> AW22127 (its own processor draws) -> nine RGB LEDs

## Which hardware

| what | value | where |
|---|---|---|
| chip | Awinic AW22127, I2C address 0x6a, chip number 0x27 | `aw22xxx_led@6a`; number: tb323fu-linux |
| bus | `i2c@a94000`, GPIO 52 (data) and 53 (clock); an engine that Android shares with other processors (`qcom,shared`) | `qupv3_se5_i2c` |
| neighbours on the bus | FSA4480 side-band switch 0x43 (BaldurDp), its second half 0x42, NXP USB repeater 0x4f (nobody of ours talks to it) | same node |
| reset | PMH0110 with PMIC address 3, GPIO 11 (block 0x392, type 0x10.0x12), high: works. macOS finds it as an input with output 0: in reset | `led_reset_ctrl_default`; log 204 |
| interrupt | TLMM GPIO 3: not used | `irq-gpio` |
| current | the vendor's device tree: code 3 = 15 mA, brightness 0x80 of 0xff; its software goes to 30 mA | `aw22xxx,imax`; codes: tb323fu-linux |
| ours | code 0x0b = 10 mA at most for each colour of each LED, levels to 128 of 255 | `RingHw.h`, checked when compiled, before each write and by reading back |

The effects are a program in the chip's own flash. The host leaves it a command of 37 to 58 bytes in a mailbox; `RingCommand.h` has the two layouts.
This driver never touches the flash, loads no firmware and refuses every register and value that is not in the list in `RingHw.h`.

## What it does (`package/BaldurRing`)

The bus is not driven by its engine: BaldurDp already moves the two pins by software to turn the monitor's side-band switch, and that works on this
tablet. The ring does the same, eight register writes at a time (2 to 3 ms by calculation), under a lock that both drivers take (`baldur_side_bus_take` in
BaldurDrivers); then the pins have their old setting back. A command takes about 50 to 70 ms, and the ring is dark meanwhile: the chip's processor is
stopped to take it. So a command goes out only when the look changes, and borders between colours have some play.

| mode | what the ring shows |
|---|---|
| 0 off | nothing; the standard until somebody chooses |
| 1 one colour | steady |
| 2 battery | red to 15 %, orange to 35, yellow to 65, light green to 89, green from 90. Charging: breathes slowly (4.8 s). Full, held at the limit or on battery: steady |
| 3 temperature | the battery's, which the kernel reads every 20 s: blue below 28 °C, cyan, green from 32, yellow from 36, orange from 40, red from 44 |
| 4 slow colour cycle | all LEDs through six colours |
| 5 rotating colours | nine colours around the ring, a turn in about 3 s |

There is no timer. The driver's thread sleeps until a choice, the panel, or, where the look depends on it, the battery driver's readings wake it. Of
several wishes only the newest counts, five commands a second at most.

Dark: with the panel (not in battery mode while it charges), before sleep (also then: nobody could change it), restart and power off, and after any fault.
The first transfer that fails is the last one, but for up to three attempts to go dark; then nothing is sent until the next start. Before sleep, restart and
power off everything shares one deadline, counted from power management's first message: the bus for 1 s, the PMIC for 1.3 s, and power management waits
1.5 s. What a sleep cut short is done after it.

**The reset pin.** If the chip does not answer at the start, and the pin is ours, of the known kind, switched on, and either an input with output 0 or a working
low output, the driver raises it for each look, with the values of `led_reset_ctrl_default`: supply (0x41) 1, strength (0x45) 2, level (0x44) 0x80, mode (0x40) 1, pull
(0x42) 5, in this order, each read back. When the ring goes dark, the chip is switched off and then the five registers get back what was found, the level
first. In any other state of the pin the ring is left alone. If the chip answers at the start, the PMIC is never written. No other PMIC register is ever
written. Where each value is from: `work/drivers/ring/README.md`.

**After a panic, a watchdog or a hard reset the ring stays as it is** (10 mA at most, half brightness), and so may its pin, until the next start with level 2
puts it out: nobody tells the driver. The lab's timed restart is an orderly one; only its way out when that hangs for 60 s is a hard reset.

## Boot arguments

| argument | meaning |
|---|---|
| `baldur-ring=0/1/2/3` | nothing / look: reset pin, chip number, registers; nothing is written to chip or PMIC, no switch / the ring / the same after a self test of about 50 s, whose first setting that does not hold ends the driver |

No firmware, no files, no kext from the prelink list. Without `baldur-battery=2` modes 2 and 3 stay dark.

## User space

Service `BaldurRing`, `IORegistryEntrySetCFProperties`, for root and the user at the screen: `BaldurRingMode` 0..5, `BaldurRingColour` 0xRRGGBB,
`BaldurRingOnlyOnCable` (boolean: dark unless a charger is attached). Together or alone; one bad value and none counts. The same names read back what is
chosen; `BaldurRingReady` turns false when the driver gave up. By hand: `/Applications/Y700.app/Contents/MacOS/Y700 --tell BaldurRingMode 4`.

Y700.app has "Camera Light Ring" (摄像头灯环) with the modes, eight colours and "Only While Charging" (仅充电时亮), hidden while the kernel has no ring. The
choice is kept in the app's settings and told to the kernel after each start.

## The log, in order (all `BALDUR Ring: …`)

| line | when it is the last one or missing |
|---|---|
| `level 3` | not in the driver table, or no boot argument |
| `channel … is for peripheral 392 and belongs to execution environment …` | `none is for the ring's reset pin`: the arbiter's table names it otherwise; the chip is asked all the same |
| `reset pin (PMIC block 392) is LOW OR OFF: type 10.12 mode 00 supply … pull … out 00 strength … enable 80 status 00, ours` | as in log 204; `is high`: the chip is awake, the PMIC will not be written |
| `as found: nobody at 0x6a: no answer (-6)` | in reset, as expected; `the bus was never free`: another processor uses it, or a line is held |
| `reset pin raised: supply 01, strength 02, out 80, mode 01, pull 05, each read back` | `its pin is not one that this driver may raise: left alone. NO RING`: the line before says what is odd; `reset pin NOT RAISED: …, register xx said yy; the pin is as found` |
| `out of reset: chip 0x27 at 0x6a: an AW22127` | `nobody at 0x6a`: raised, but silent: no supply, or it needs longer than 10 ms. The pin is put back |
| `out of reset: enable … processor … task … interrupts … current … pst …` | the chip's registers before anything is written |
| `the chip was on from before this start` | only after a panic, or if the boot loader or Android left it on |
| `dark, the reset pin as found again; it is raised for each look` | `the reset pin untouched: the chip was awake before this start` |
| `self test 1/12: red: steady ff0000, 37 bytes in … ms; … : good` to `12/12`; steps 4 and 12: `off: dark in … ms; reset pin mode 00 out 00 …, asked for its number the chip gives: no answer: good` | `NOT AS SET`, `NOT AS FOUND`, `NOT IN RESET`, `FAILED` with the reason: the test and the driver end there |
| `self test done: 12 of 12 good, 10 commands sent, the bus held for … us at most, the ring is dark` | `self test broken off`: sleep or restart |
| `ready: service BaldurRing, off until somebody chooses; 10 mA at most` | `no service`: the class did not register |
| `battery: breathing ffb000 in … ms (panel lit, battery 60%, charging, on the cable, …)` | each change, the first 60 |
| `STOPPED …: …. The ring is dark, its reset pin as found` | `NOT KNOWN TO BE DARK`: neither the chip nor its pin listened any more; `its reset pin NOT AS FOUND`: dark by the chip's own switch |
| (nothing at a sleep or restart) | `NOT KNOWN TO BE DARK before …`, `NOT DARK in 1500 ms before …`: the bus or the PMIC was not free in time |

"Good" means that the chip took the command and holds the settings. **Whether light came out, and in which colour, only an eye or a camera can say.**

## Shared with other drivers

- GPIO 52 and 53 with BaldurDp: `baldur_side_bus_take`/`_give` (BaldurDrivers). BaldurDp waits 100 ms at most for it and tries three times, as before.
- `TorchSpmi.h` of BaldurTorch now takes the PMIC block as an argument; the torch uses it as before.
- BaldurPlatform tells of the panel and of new battery readings, and has `baldur_platform_battery_charge()`.

## Not verified

The battery and temperature looks, and the direction of the turn; that the ring is dark before the screen at a restart, and with the panel; the current itself (nobody measured it: the codes are the
Linux author's). A charger is noticed with the next battery reading, up to 20 s later.

Tests: `package/BaldurRing/tests/run.sh` (the whole driver against a model of pins, chip and PMIC), `package/BaldurDesktop/tests/ring_menu.m`.
