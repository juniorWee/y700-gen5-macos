# baldur-clock, baldur-backlight: time and screen brightness for macOS on the Y700 Gen 5

Status 2026-12-22: **both work on the tablet at level 2.** The calendar was right to within 0.3 s from the first second on, and macOS's own brightness
requests reach the backlight chip. The rest of this page was written before that test.

## Clock (`package/BaldurClock`)

What was wrong: without a platform clock macOS starts at the kernel's build date minus one day (2026-12-20 15:17:37 UTC for the images so
far), so at the same instant every time.

The PMK8850 counter counts seconds and Android keeps "UTC minus counter" in `/mnt/vendor/persist/time/ats_2`. **That offset is not a
constant of the tablet:** each restart forced with the keys sets the counter back to 0 (15 new offsets in two days); `adb reboot bootloader`
keeps it. An old offset therefore always gives a time that is too early, never too late. So the driver takes the latest of all candidates and
only ever moves the calendar forward:

1. `IOKitInitializeTime`, before any process: counter + the offset in the image (or the boot argument).
2. From its own thread, normally before launchd: counter + Android's offset, read (never written) from the `persist` partition through our UFS driver.

What the jump does: step 1 comes before every process, step 2 normally before launchd, so no service sees it. Files already on the Data volume
are older than the new time, none comes "from the future". The first boot with the right date runs overdue maintenance once; certificates stop
being "not yet valid". The PMIC is never written; a time that macOS sets itself (network time, System Settings) lasts until the next boot.

Known gap: forced restart, then straight to fastboot and macOS without Android in between. Nobody knows the new offset then, and the time is too
early by about the length of the last session until network time corrects it. Starting Android once, or passing the boot argument, avoids it.

Private input: `local/clock/rtc-offset.json` (600), written by `python3 package/BaldurClock/measure.py` while the tablet runs Android. Run it
shortly before an image build. Without the file the driver builds and relies on step 2.

Time zone: Android uses `Asia/Shanghai`. The kernel only knows UTC. macOS takes the zone from the link `/etc/localtime` on the Data volume (in the
27.3 template it points to `US/Pacific`): `private/etc/localtime -> /var/db/timezone/zoneinfo/Asia/Shanghai`, in the Data seed, or later with
`sudo systemsetup -settimezone Asia/Shanghai`. `/var/db/timezone/zoneinfo` is already there and points to `/usr/share/zoneinfo.default`. Not done.

## Backlight (`package/BaldurBacklight`)

One AW99706 at I2C 0x76, driven through its two pins in software, so no clock or power domain is involved. Level 1 reads and logs the
registers. Level 2 also publishes a service that macOS takes for its own `AppleARMBacklight`; that is what the slider works on.

- Only the brightness code (0x04/0x05) is ever written, from 48 (8 nits, the darkest point of Android's own table) to 2815 (552 nits; Android goes
  to 600, and to 560 when hot; macOS has no temperature feedback here). Code 0 to 34 is refused a second time in the chip layer.
- "Off" from macOS becomes 8 nits. Register 0x0d (the real switch), the current and the bias chip at 0x3e are never written.
- Fault bits are read twice, the second reading counts. If a read fails, the id is not 0x07 or the chip is switched off, nothing is written.
- If somebody else switches the chip off and on again, the brightness is written again afterwards.
- The pull-ups were never measured, so the bus waits until a line is really high, checks each incoming bit at both ends of the clock pulse, and
  slows down after an error (100, 50, 25, 12 kHz).

In macOS: CoreBrightness (`CBLEManager`) and IOMobileFramebuffer both subscribe to new backlight services (26C5035r, by disassembly), so the slider
should appear although `BaldurDrivers` starts this 45 s into the boot. The reference boards publish theirs before WindowServer; if no slider
appears, start it earlier. Expect a visible change of brightness at that moment: macOS applies its own stored value. Brightness keys need a keyboard
that sends the brightness usages. Automatic brightness needs a light sensor service, a dark screen in display sleep needs 0x0d bit 7: neither exists.

## Board differences

| what | iceland (SM8850P) | TB323FU | live.dts |
|---|---|---|---|
| SPMI arbiter | v8, core 0x0c400000, map 0x0c403000, owner 0x0c42a000, observer 0x0c4c0000 | the same | `arbiter@c400000`, `spmi@c426000`, `qcom,ee = 0` |
| RTC | not used | pmk8850 SID 0, 0x6100: ppid 0x061 | `pmk8850@0/rtc@6100` |
| time source | none | persist `/time/ats_2`, image, boot argument | |
| backlight chip | two KTZ8869 at 0x11 | one AW99706 at 0x76, id register 0x11 = 0x07 | `i2c@890000/bl@76` |
| pins | GPIO 8/9 and 12/13 | GPIO 208 data, 209 clock | `qupv3_se12_i2c_*_active` |
| brightness bits | 0x04 low 4, 0x05 high 8 | 0x04 high 4, 0x05 low 8 | |
| range | up to 3542 | 48 to 2815 | Android's display table |

## Boot arguments

| argument | meaning |
|---|---|
| `baldur-clock=0/1/2` | off / log only / set the time. Read very early: works in `kernel_args` and in `baldur-boot-args` |
| `baldur-clock-offset=<s>` | UTC at counter 0, as `measure.py` prints it. Wins over everything, so use it for one boot only, never in `board.toml` |
| `baldur-backlight=0/1/2` | off / log only / brightness control |

Firmware: none. User space: nothing beyond the time zone link. Sources and licences: `UPSTREAM` in each package (both BSD-2-Clause-Patent).

## Tests on the Mac

`package/BaldurClock/tests/clock_host.c`: the arithmetic, and the ext4 reader on 400,000 damaged volumes and on real blocks of the partition.
`package/BaldurBacklight/tests/backlight_host.cpp`: bus and chip logic against a model with broken transfers, stuck lines and weak pull-ups.
