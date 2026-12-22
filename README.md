# macOS 27.3 on the Lenovo Legion Y700 Gen 5 (TB323FU)

![macOS desktop on the tablet, drawn by the Adreno 840](docs/images/desktop.png)

*The tablet's own picture, taken by the display driver on 22 December 2026.*

Bare-metal macOS 27.3 (26C5035r) on the Lenovo Legion Y700 Gen 5 (TB323FU, "baldur", Snapdragon SM8850P, 16 GB), without a virtual machine. Boot chain: UEFI (Mu-Silicium) → [UniXNU](https://github.com/UniXNU/UniXNU) → DarwinBoot → XNU. Android stays on the tablet; macOS starts from RAM and **no boot partition is flashed**.

This is a hobby experiment, still in development. Read [Risks and limits](#risks-and-limits) first.

## Progress

As of 22 December 2026, macOS starts, logs in by itself and shows a landscape desktop drawn by the GPU. Touch works, and System Settings, Safari and Chess open. The Wi-Fi menu lists the networks around, and Bluetooth is on and sees nearby devices. Joining a network and pairing a device are the next tests.

### Status

"Verified" means it ran on this tablet. "Partly" means some of it did, see the notes. "Hardware looked at" means the driver has read the hardware's state on the tablet without switching anything on. "Untested" means it compiles and has never run on the tablet.

| Part | State | Notes |
| --- | --- | --- |
| UEFI, UniXNU, XNU | Verified | Mu-Silicium platform package `baldurPkg` |
| Storage (UFS) | Verified | The macOS image is one pinned file inside Android's data partition |
| Display | Verified | 1904 x 3040 panel, turned to landscape by the driver, 60 Hz so far. 120 Hz and a picture enlarged by a third (easier to hit with a finger) are in the next test |
| Adreno 840 graphics (Metal) | Verified | Capped at 902 MHz for now; no recovery yet when the GPU hangs |
| Touch | Verified | Published as a native ten-finger touch screen; gestures with several fingers are not confirmed |
| On-screen keyboard | Partly | macOS's Accessibility Keyboard. It does not open by itself in text fields yet; a floating button for it is in the next test |
| Battery | Verified | Level, charging state, voltage, temperature |
| Date and time | Verified | From the PMIC's counter and Android's stored offset; nothing is written |
| Screen brightness | Verified | macOS's own brightness control |
| Restart into Android | Verified | File systems are written first |
| Power and volume keys | Partly | The driver starts; the keys are not confirmed one by one |
| Thermal levels | Partly | The service starts; no hot tablet has been tested |
| Wi-Fi (WCN7860) | Partly | macOS's own Wi-Fi menu lists the networks (2.4 and 5 GHz); joining one is not tested yet |
| USB host (keyboard, mouse, storage) | Partly | The host controller runs on the side connector; nothing has been plugged in yet |
| Speakers | Hardware looked at | Both amplifiers answer; no sound yet |
| Bluetooth (WCN7860) | Partly | macOS's own bluetoothd runs on it and finds nearby devices; pairing is not tested yet |
| Memory | Verified | macOS gets 12 GB of 16 GB |
| Cameras, microphones, sensors | Not started | |
| Starting without a computer | Not yet | Every start needs `fastboot boot` |

### From the last test

One boot of about ten minutes on 22 December 2026, with 12 GB of memory, Wi-Fi, Bluetooth and the USB host on:

- Wi-Fi: 31 scans, between 24 and 64 networks each, no error. Nobody could type a password, because the on-screen keyboard did not come up.
- Bluetooth: the controller's firmware loaded at 3.2 Mbit/s, bluetoothd reported "On" and took in more than 2,200 advertising reports in about five minutes.
- Display: turning a frame for the panel takes 1.7 ms on average with four threads. macOS never received a refresh tick, so it kept to 60 frames a second.
- macOS wrote no crash report, and the tablet went back to Android by itself.

### Next

1. Join a Wi-Fi network, pair a Bluetooth keyboard.
2. 120 Hz, a larger picture and faster touch reports.
3. USB keyboards, mice and storage on the side connector.
4. The speakers.
5. The panel's 144 and 165 Hz modes and switching between rates. They need the panel's clock and commands, which macOS has no driver for here.
6. GPU recovery after a hang, and the clock levels above 902 MHz.
7. Starting macOS without a computer.

## Risks and limits

- For the **TB323FU** only. For other models see the projects under [Credits](#credits).
- Needs a bootloader that accepts `fastboot boot`, and root in Android. You will lose data and may brick the tablet. At your own risk.
- **Never** relock the bootloader, and never flash `efisp`, `abl` or `xbl`.
- `ShengUfs` needs a table (`PinnedExtentsTable.h`) that says where the macOS image lies on **your** flash. Another tablet's table makes the driver write into foreign data, so it is not here. Make your own with `tools/pinfile.c` and `src/UniXNU-baldur/tools/pinned-extents-header.py`.
- An image with automatic login holds the password in reversible form. Never share one.

## What is not here

No Apple files, no Lenovo or Qualcomm firmware, no bootable images and no keys, now or later. Take the firmware from your own tablet and macOS from Apple, and check for yourself what Apple's licence and your local law allow.

## Layout

| Path | Content |
| --- | --- |
| `src/UniXNU-baldur/` | The UniXNU board repository: configuration, kernel patches, drivers |
| `src/UniXNU-baldur/package/Baldur*`, `adreno840` | Driver sources; `UPSTREAM` in each folder names origin and licence |
| `patches/ShengUfs.patch` | Changes to the storage driver |
| `tools/` | Scripts that build, boot, fetch logs and check images |
| `docs/` | One page per driver: boot arguments, log lines, what is verified |

## Building

This describes how the author builds. It is not a one-click recipe: several inputs have to be made by you, and nobody has repeated it on a second tablet yet. The scripts expect this repository at `~/Y700-macOS-lab` on an Apple silicon Mac with Xcode.

1. Check out next to the board repository:
   - `src/UniXNU`: [UniXNU](https://github.com/UniXNU/UniXNU) at `733ec93c`, with `src/UniXNU-baldur/patches/unixnu/` applied
   - `src/Mu-Silicium`: [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) at `08e225d`, with `src/UniXNU-baldur/firmware/mu-silicium/` copied in (`baldurPkg` to `Platforms/Lenovo/`, `baldur.toml` to `Resources/Configs/`, the BootShim patch applied)
   - `src/ShengUfs`: [ShengUfs](https://github.com/UniXNU/ShengUfs) at `31f953f`, with `patches/ShengUfs.patch` applied
   - `work/drivers/wifi/Ath12kWifi`: [Ath12kWifi](https://github.com/UniXNU/Ath12kWifi) at `1846d2d`
2. Make `local/` (private, ignored by Git): `unique_chip_id`, and `gpu-fw/` (`gen80200_*`), `touch-fw/`, `wifi-fw/` and `audio-fw/` from your tablet's vendor partitions. `docs/` says which files each driver takes.
3. Follow UniXNU's guide for the macOS kernelcache, the root image and the Data seed.
4. Build the Metal plug-in with `tools/build-nm-bundle.sh` (from [iceland-gpu-userland](https://github.com/mzakamin-hub/iceland-gpu-userland) and [NativeMetal](https://github.com/UniXNU/NativeMetal)).
5. `bash tools/build-m3-image.sh logs/build.log`, then `bash tools/boot-image.sh IMAGE`.

Every driver has a boot argument where 0 is off and 1 only looks at the hardware. Start new ones at 1.

## Lessons that may save you time

- C code in an arm64e kernel needs `-mkernel`. Without it function pointers are signed differently, and the first call from C++ panics. `tools/check-pac.py` finds such objects.
- The NativeMetal plug-in gives Metal no device unless a file named `NativeAdrenoMetal.publish` lies beside its bundle. WindowServer then aborts after 30 seconds without saying why.
- Compare boot UUIDs, not times: without a clock driver every boot starts at the same time.

## Credits

This port stands on other people's work. The full list with licences is in [THIRD_PARTY.md](THIRD_PARTY.md).

UniXNU and UniXNU-sheng, K1ym/UniXNU-wuji, minghangfeng-maker/y700g5-macos (the same tablet), zhangxucheng018/UniXNU-iceland, mzakamin-hub/UniXNU-iceland and iceland-gpu-userland, Nothing1024/y700-gen3-macos, chenyuhao0628/legion-y700-gen4-macos, 5aaee9/tb322fc-unixnu-macos, ixame/wuji, lenzhang/UniXNU-xiaomipad8pro, yzddmr6/onepluspad-2pro-macos, joonhoekim/tb323fu-linux, Project-Silicium/Mu-Silicium.

## License

Our own code is BSD-2-Clause-Patent, see [LICENSE](LICENSE). Files with another notice keep theirs, and patches follow the licence of the project they change. A kernel built with the Wi-Fi driver contains GPL-2.0 code together with parts that cannot be combined with it for distribution: build it for yourself, do not pass it on.

Not affiliated with Apple, Lenovo or Qualcomm. macOS is a trademark of Apple Inc.
