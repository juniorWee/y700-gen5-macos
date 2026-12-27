# baldur-bluetooth: Bluetooth (WCN7860, HCI over UART) for macOS on the Y700 Gen 5

**On the tablet level 2 works for scanning** since 2026-12-22: the first route starts the chip (`brhbtfw20.mbn`, `brhbtnv20.bin`, board id 0, 3.2 Mbit/s),
the UART's clock comes from the RCG, `BlueTool` and `bluetoothd` are started again once and stay, macOS says "State: On", and in five and a half
minutes 2,231 advertising reports came in, next to Wi-Fi. Pairing is not tested.

Checked before that: the constants against `hwinfo/live.dts`, the firmware files against the tablet's partitions, the
driver itself on this Mac against a model of the board and the chip (`package/BaldurBluetooth/tests/run.sh`), and what macOS's daemons do by reading
the code of 26C5035r. Two halves are proven elsewhere: Linux starts the chip of this very tablet the way the driver tries first (`brhbtfw20.mbn` and
`brhbtnv20.bin` at 3.2 Mbit/s; LE input devices and headsets work there), and the same HCI shim with the unmodified bluetoothd runs, by their
repositories, on the Y700 Gen 4 and the OnePlus Pad 2 Pro, with the later macOS build 26C62. The Y700 Gen 3 has it too and reports that scanning works
but pairing and reconnecting are not stable yet.

`package/BaldurBluetooth` + `scripts/build-baldur-bluetooth.py` -> `libBaldurBluetooth.a`. The driver powers the chip, starts the UART, loads the
firmware from the tablet's own partition, sets the unit's address and offers the controller as `/dev/cu.BLTH`. In between, an HCI shim answers the
Broadcom vendor commands of a Mac, so macOS's **own** bluetoothd and BlueTool can be used. Origins: `UPSTREAM` in the package; all of it is
BSD-2-Clause-Patent. iceland's Bluetooth file is not the base: with encoding 1 and no shim it needs a patched bluetoothd and another BlueTool, which
its repository does not have. Its UART and firmware findings are in here.

## Boot arguments

| argument | effect |
|---|---|
| `baldur-bt` | 0/absent: nothing at all. 1: look (clocks, pins, UART registers if clocked, rails). 2: everything. 3: like 2, but goes on after a refused rail vote |
| `vmm-hide=bluetoothd,BlueTool` | **required with 2.** Without it bluetoothd takes the tablet for a virtual machine and leaves the controller alone |
| `baldur-bt-try=1..4` | one way of starting the chip only: 1 as Linux, 2 iceland's, 3 the Gen 4's (8 Mbit/s), 4 slow (115200, 30 s). Default: 1, then the others |
| `baldur-bt-nvm=<id>` | this board id's NVM file instead of the reported one, if the range is bad: 0 = `brhbtnv20.bin` (what Linux uses here), 0x2e, 0x34 ... |
| `baldur-bt-raw=1` | no shim, for the patched bluetoothd (last section) |
| `baldur-bt-fix=1` | three corrections from yzddmr6's tree (kernel 124, not run yet; absent: as before): a scan's filter for repeated devices is read from its own byte (the byte beside it was the scan's priority), "connection updated" always stays among the events the chip reports when it reports connections (after a sleep macOS left it out, and a mouse that came back stayed at its slow interval), a refused scan stop leaves the scan on. Details: `UPSTREAM` |
| `baldur-bt-delay=<s>` | wait before the hardware is touched (at most 120) |
| `icebt_le_fast=0` | leave the connection intervals macOS asks for (default: 7.5 to 8.75 ms, for less lag of keyboards and mice) |

The start function returns at once. The log is flushed to storage before each step that can hang ("step 201" to "step 303").

## Differences to iceland (OnePlus Pad 3 Pro, same SoC)

| what | iceland | here | where |
|---|---|---|---|
| UART, wrapper, interrupt | 0x1994000, 0x19c0000, 619 | the same | live.dts 25087: SPI 587 |
| GCC votes, clock source | 0x152018 bits 8-11, 17; 0x1a8640 | the same; votes checked again after 20 us | gcc-kaanapali.c |
| pulls of CTS, RTS, TX, RX (gpio24-27) | down, down, up, up | none, down, up, none | live.dts 1362 on, pinctrl-1 |
| BT_EN | pmh0104@9 gpio5 | the same, by `BaldurWcnPower.cpp` | live.dts 40219 |
| antenna rail | - | L6K_E1 1800 mV, by `BaldurWcnPower.cpp` | live.dts 40207, 40215 |
| patch | `brhbtfw20.tlv` | `brhbtfw20.mbn`, then the TLV (it timed out under Linux here) | tb323fu-linux patch 0030 |
| NVM | always `.bin` | by board id as Android: `.b2e`, `.b34` ..., else `.bin` | Linux btqca.c |
| firmware from | files in `/private/var/ngpu` | the partition `bluetooth_a/_b`, then `modem_a/_b`, then that folder | GPT |
| address | the NVM's default, the same on every unit | locally administered, from `/chosen unique-chip-id` | - |
| `transport-encoding` | 1 | **3** | below |
| vendor commands | patched bluetoothd | HCI shim | - |
| SW_CTRL (gpio18) | configured here | only read, it is Wi-Fi's | docs/baldur-wifi.md |

From the Gen 4: the chip's wake byte 0xfd is answered with 0xfc at any time, also while the firmware loads and while TME-L is awaited;
peripheral-side bytes are taken out of the stream for good; 0xfce2, 0xfc4d, 0xfd1b, 0xfd21, 0xfe07, 0xfe64 are answered with status 01 and two bytes more; 0xfe6e with status 00, its first byte and 16 bytes in all.

## What the image needs

1. Archives `build-baldur-bluetooth.py` **and** `build-baldur-wifi.py` (power sequencer), the latter also when Wi-Fi is off.
2. Boot arguments `baldur-bt=2 vmm-hide=bluetoothd,BlueTool`. Only one `vmm-hide` list is read (255 characters).
3. `dts/baldur.dts`, node `bluetooth`: `transport-encoding = <3>`. The driver writes 3, the speed and the address into the node as well, but later
   than bluetoothd's first start; so it has daemons that ran before it started again (SIGKILL, launchd restarts them) when the controller is up.
4. The user-space files below. No firmware file has to be placed anywhere.

Why 3: bluetoothd has BlueTool "boot" and "init" a UART controller. For encoding 1 BlueTool needs a script for the platform and has none for ours.
For 3 it only looks for newer firmware for a Mac's flash chip, finds none and answers 10; bluetoothd then ends itself, launchd starts it again, and
the second request is answered with 0. The empty file below makes BlueTool answer 0 at once.

## Firmware

`brhbtfw20.*`, `brhbtnv20.*`, `brhperifw20.*`, `brhperinv20.*` and `tmel_peach_20.elf` lie in the tablet's `bluetooth_a/_b` (FAT12) under `image/`.
The driver reads them through the UFS driver, read only. Copies for the tests: `local/bluetooth-fw/` (private, mode 600). `brhbcscal20.bin` is not
sent; neither Linux nor the other ports do. The board id is in no Android log: the line `controller: board id` says it. If the range is only
centimetres, try `baldur-bt-nvm=0`, then `0x2e`: on the Xiaomi Pad 8 Pro the chip reports id 0, the generic file made it
nearly deaf and `.b2e` was the cure. Shortly after an Android start, `logcat -d | grep -i brhbtnv` as root may name the file Android takes.

## User space

`python3 package/BaldurBluetooth/userland/build.py --out DIR` adds to a tree laid out like that of `build-baldur-desktop-tools.py`:

| file | what |
|---|---|
| `/private/var/ngpu/bin/baldur-bt-pair` | starts Apple's setup assistant in its automatic mode, or ends it; `baldur-bt-pair settings` opens the settings |
| `/private/var/ngpu/bin/baldur-bt-status` | a report for a test nobody watches (root; addresses blanked) |
| `/Library/LaunchDaemons/org.unixnu.baldur-bluetooth.plist` | at each start: the empty `/private/etc/bluetool/SkipBluetoothAutomaticFirmwareUpdate`, and a GATT MTU of 512 for keyboards with a touchpad |

All three are text: nothing to sign, no trust bundle entry. Nothing on the system volume changes.

## Pairing the first keyboard or mouse with only a touch screen

1. Y700 menu > "Pair Bluetooth Keyboard/Mouse" (runs `baldur-bt-pair`), then put the keyboard or mouse into pairing mode.
2. Apple's assistant turns Bluetooth on, looks for keyboards, then for mice, and pairs with the first one that is in pairing mode. Nothing has to be
   clicked or typed on the screen. If a code appears, type it **on the new keyboard** and press Return. The menu item again ends the assistant.
3. If it does not start: System Settings > Bluetooth > "Connect" next to the device, by touch. A USB mouse on the USB-C port does as well.

Have only one device in pairing mode, close to the tablet. The assistant quits while the screen is watched or shared. macOS keeps the link keys in the
system keychain: with a Data volume that is thrown away at each start the pairing goes too. Gestures of a Magic Trackpad or Magic Mouse need
AppleBluetoothMultitouch, which is not in our prelink closure; pointer and buttons do not.

## Shared pieces

- GCC vote word 0x152018: one register for the touch SPI (bits 22-26), the PCIe code (31) and this driver (8-11, 17), without a common lock. This
  driver writes with interrupts off, checks its own bits after 20 us and repeats up to eight times. Another driver's bit could still be lost if
  both write within the same fraction of a microsecond (this driver writes the word once per start of the chip). A common lock would end that.
- gpio16 and gpio18 are read only. The rails stay on after a failure; only BT_EN goes low.

## After a failure

The driver logs the step and the chip's last answer, takes BT_EN low, parks the pins, and leaves Bluetooth off. The next program that opens the device
starts it again; after three failed starts in a row it stays off. "WARNING: nobody has opened /dev/cu.BLTH" means that the chip is up and macOS does
not come: look at `vmm-hide` and at the daemons in `baldur-bt-status`.

## Not verified

The assistant, the range, how long the first connection takes, pairing across restarts, sleep.
