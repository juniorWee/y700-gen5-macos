# Touch screen: NT36536 on SPI

`package/BaldurTouch`. Works: ten fingers as macOS's own direct touch, five fingers held for 1.5 s switch to a pointer and back. The pen is written
and not tried (it wants an AP500U and the panel at 120 Hz).

| file | what |
|---|---|
| `BaldurTouch.cpp` | clocks, pins, start, the loop that reads and reports |
| `BaldurGpiSpi.cpp` | SPI through the GPI DMA engine |
| `BaldurNvtProtocol.c` | the controller: firmware download (it has no flash), the report's layout |
| `TouchNative.h`, `TouchScreenHid.h` | contacts as a HID touch screen |
| `TouchGesture.h`, `TouchHid.h` | contacts as a pointer |
| `TouchLatch.h` | when the controller has to be read at all |

Boot arguments are listed at the top of `BaldurTouch.cpp`. The firmware comes out of the tablet's own vendor partition and is not in this repository.

## Reading only when there is news

The loop used to read the controller at every turn: 67 bytes at 4.8 MHz, about 0.14 ms with a processor waiting for it, 250 times a second at rest and up to
900 times with a finger down. That was most of what the kernel did on an idle tablet (4 % of a core).

The controller pulses its interrupt pin (GPIO 158) for each new report. The pulse is too short to be seen by looking at the level, but the pin controller can
keep it: with detection set to both edges and the raw status enabled (register +8), an edge sets bit 0 of the status (register +0xc) until 0 is written there.
The interrupt itself stays disabled, so nobody has to handle one. The loop looks at that bit, which costs one register read, and reads the controller only when
it is set. At least every 8 ms with a finger down and every 48 ms without one it reads anyway.

It does not take this on trust. Until 200 changed reports were announced by the bit, with at most one in a hundred that was not, everything is read as
before. Three unannounced changes in a row later on switch it off until the next start. `tests/touch_latch.cpp` plays a good pin, a dead one, one whose bit is
always set and one that dies half way.

Log: `BALDUR Touch: announcements believed: N changes announced, M not; R reads, S spared`. Off with `baldur-touch-latch=0`.

`baldur-touch-chunk=N` (default 64, as before; up to 4096): bytes per SRAM write of the firmware download. 4096 means one DMA transfer per
write and saves about 290 ms of the 720 ms download (host test: 56 instead of 966 transfers); the log line `firmware ... in N ms, 4096-byte writes`
shows it. Build 87 tries it in the lab image first.

**State 2026-12-23: host tests only, not yet run on the tablet.**

## The on-screen keyboard

While the picture is lifted above the keyboard the driver splits the fingers: those on the keyboard go to it alone, those above it to the row that is
seen there. See `docs/baldur-keyboard.md`.

## The lock screen

The password field of the lock screen takes keys only from keyboards macOS trusts. Ours typed nothing into it, neither as an `IOHIDUserDevice`
(rounds 59, 60: Secure Event Input ignores an unentitled user-space keyboard; Nothing1024's port makes one work with the
`com.apple.developer.hid.virtual.device` entitlement and a trust-cache entry) nor as the kernel's own HID keyboard (`TB323FU Keys`, rounds 62 to 64:
the same keyboard types into TextEdit; the field had the focus and stayed empty). A USB keyboard works. So since build 90 the lock screen gets
macOS's own Accessibility Keyboard (`UAVirtualKeyboardSetEnabled` and `launchctl kickstart gui/UID/com.apple.AssistiveControl`, as the Gen 4 port's
`nativeOnce` does), ours leaves with the lock and comes back with the desktop (`package/BaldurDesktop/osk/baldur-osk.m`, `appleAtLock`). Round 66
showed it on the lock screen, and the owner confirmed on the tablet that the password typed on it unlocks.

The kernel keyboard's first key opened Keyboard Setup Assistant ("Your Novatek device cannot be identified") until tune.sh seeded
`/Library/Preferences/com.apple.keyboardtype.plist` with `20566-6900-0` and `20566-6900-33` = 40 (ANSI), keyed product-vendor-country code.
