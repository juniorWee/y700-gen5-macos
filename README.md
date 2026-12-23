# macOS 27.3 on the Lenovo Legion Y700 Gen 5 (TB323FU)

English | [简体中文](README.zh-CN.md)

> **中文简介：** 在联想拯救者 Y700 五代（TB323FU，骁龙 SM8850P）上直接运行 macOS 27.3，不是虚拟机。目前可用：显卡加速桌面、165 Hz 原生分辨率、触摸、中英文屏幕键盘、Wi-Fi、扬声器、视频硬解、电池和按键；画面可跟随平板方向翻转，也可锁定；外接显示器正在开发。完整的功能状态、已知问题和风险见[中文说明](README.zh-CN.md)。

![macOS desktop on the tablet, drawn by the Adreno 840](docs/images/desktop.png)

*The tablet's own picture, taken by the display driver on 22 December 2026.*

Bare-metal macOS 27.3 (26C5035r) on the Lenovo Legion Y700 Gen 5 (TB323FU, "baldur", Snapdragon SM8850P, 16 GB), without a virtual machine. Boot chain: UEFI (Mu-Silicium) → [UniXNU](https://github.com/UniXNU/UniXNU) → DarwinBoot → XNU. Android stays on the tablet; macOS starts from RAM and **no boot partition is flashed**.

This is a hobby experiment, still in development. Read [Risks and limits](#risks-and-limits) first.

## Progress

As of 23 December 2026, macOS starts, logs in by itself and shows a landscape desktop at the panel's own resolution and 165 Hz, drawn by the GPU. Touch, a tablet-style on-screen keyboard (Chinese and English), Wi-Fi, speakers, hardware video decoding, the power and volume keys, battery, clock and brightness work. The picture follows the way the tablet is held, or stays locked.

![The on-screen keyboard, nine keys for pinyin](docs/images/keyboard.png)

*The on-screen keyboard made for this port, here with nine keys for pinyin.*

### Status

"Verified" means it ran on this tablet. "Partly" means some of it did, see the notes. "In progress" means it is being written and has never run on the tablet.

| Part | State | Notes |
| --- | --- | --- |
| UEFI, UniXNU, XNU | Verified | Mu-Silicium platform package `baldurPkg` |
| Storage (UFS) | Verified | The macOS image is one pinned file inside Android's data partition |
| Display | Verified | 1904 x 3040 panel, turned to landscape by the driver, one picture pixel per panel pixel |
| Colours | Verified | White is set to D65 from the factory calibration that the tablet carries, or from the vendor's typical values; it can be switched off in the Y700 menu. The menu app installs a colour profile with the panel's real primaries (about P3), and macOS converts sRGB pictures to it |
| Refresh rate | Verified | 165 Hz, measured 166.9 Hz with no late frame, three buffers without tearing. Slows down while nothing moves |
| Automatic rotation | Verified | The accelerometer turns the picture over when the tablet is held the other way round, with a short animation. The Y700 menu in the menu bar locks it |
| Adreno 840 graphics (Metal) | Verified | Up to 1200 MHz, lower when it gets warm. A restart after a hang is written and armed, but not tried yet |
| Touch | Verified | Published as a native ten-finger touch screen |
| On-screen keyboard | Verified | Our own: 26 keys or nine, pinyin with candidates and English, opens in text fields or from a button. It stays at the bottom and moves a covered window up. Drag its handle to change the height; it can also float as a small keyboard and be resized at the corners. Each key gives a short vibration. It stays away while a USB keyboard is attached |
| Speakers | Verified | Both amplifiers. For safety 16 to 20 dB below Android's level. The vendor's measured correction for these speakers, when you give the build your own tablet's file |
| Sound effect | Partly | Runs in the audio service on the tablet; nobody has judged its sound yet. Our own, in place of Android's Dolby processing: virtual bass, wider stage, clearer voices, three-band compressor, limiter. Off, music or film in the Y700 menu |
| Power and volume keys | Verified | The power key turns the screen off and on, the volume keys change the volume |
| Sleep | Partly | Only the screen goes off, also when idle (time chosen in the menu bar). The tablet itself does not sleep yet |
| Battery | Verified | Level, charging state, voltage, temperature |
| Date and time | Verified | From the PMIC's counter and Android's stored offset; nothing is written |
| Screen brightness | Verified | macOS's own brightness control, up to the panel's 600 nits |
| Processor clocks and temperature | Verified | Full clocks, taken back above 93 C and when the battery gets warm |
| Wi-Fi (WCN7860) | Verified | Joins networks from macOS's own menu and by itself after a start; 573 Mbit/s link rate seen, about 12 s from the driver's start to an address. One kind of 5 GHz access point is a [known problem](#known-problems) |
| USB host | Partly | On the connector at the short edge: a hub, keyboards and an Ethernet adapter are recognized; not each of them was used |
| Bluetooth (WCN7860) | Partly | macOS's own bluetoothd runs on it and finds nearby devices; pairing is not tested yet |
| AirDrop | Partly | Its services and the `awdl0` interface run; no file has been sent yet |
| Memory | Verified | macOS gets 13 GB of 16 GB |
| Restart into Android | Verified | File systems are written first. See the note on Android's start below |
| External display (USB-C DisplayPort) | Partly | On the connector at the long edge. The driver runs and macOS has the second display; no monitor has been connected yet |
| Processor idle states | Partly | One retention state below WFI. Runs without trouble; the power it saves is not measured yet, so it is off by default |
| Apple Account | Partly | Password and verification code are accepted; the iCloud step after them failed. The likely cause is found and changed, signing in again is still to be tried |
| Vibration | Verified | Two AW86937 motors; used by the on-screen keyboard, can be switched off in the Y700 menu |
| Ambient light sensor | Verified | macOS sees it as its own light sensor and can adjust the brightness by itself |
| Video decoding in hardware | Verified | H.264 and HEVC, 8 and 10 bit, up to 4K, through VideoToolbox. Four test clips came out bit for bit as from software, at 293 to 967 pictures per second. AV1 and VP9 are not done, and protected films do not play |
| Microphones | Partly | Both record and appear as an input. Their level in a quiet room is plausible; nobody has judged a recording yet |
| Cameras | Partly | One front and one rear sensor send whole frames at about 30 per second: their colour bars arrived without a damaged frame. The camera service for macOS's apps is written, no app has shown a picture yet |
| microSD | Partly | The driver runs; no card has been tried yet |
| Battery charge limit | Partly | 80 % in the Y700 menu; not observed over a full charge yet |
| Starting without a computer | Not yet | Every start needs `fastboot boot` |

### Known problems

- With some 5 GHz access points the tablet joins, gets no address and drops the link after 12 seconds, up to four times before it takes another one. The cause is known (a power limit written for the whole radio instead of for the link, found by the linux-perpetua project on the same chip). The fix is in this repository and still has to prove itself on the tablet.
- After two macOS sessions Android stopped on its boot screen; one more restart cured it. The processor that looks after battery and USB-C keeps running through a restart and no longer answered. macOS now closes its connection to it before restarting. Android came up normally after the first session with that change, which is one test and no proof.
- A few apps may open by themselves after login.
- The first start of an app is slow, because its graphics shaders are compiled then. Later starts take them from a cache, now also in sandboxed apps and System Settings pages.

### Next

1. Smoother small animations; the GPU turns the pictures instead of the processors.
2. A monitor on USB-C.
3. AirDrop and Bluetooth pairing with real devices.
4. Cameras in macOS's apps, with colour and exposure done properly.
5. Idle states of the processor, then real sleep.
6. The test of the GPU's recovery after a hang.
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
2. Make `local/` (private, ignored by Git): `unique_chip_id`, and `gpu-fw/` (`gen80200_*`), `touch-fw/`, `wifi-fw/`, `bluetooth-fw/`, `audio-fw/`, `backlight-fw/`, `sensors-fw/`, `sd-fw/`, `video-fw/` and `camera-fw/` from your tablet (`sensors-fw` also holds its calibration). `docs/` says which files each driver takes.
3. Follow UniXNU's guide for the macOS kernelcache, the root image and the Data seed.
4. Build the Metal plug-in with `tools/build-nm-bundle.sh` (from [iceland-gpu-userland](https://github.com/mzakamin-hub/iceland-gpu-userland) and [NativeMetal](https://github.com/UniXNU/NativeMetal)).
5. `bash tools/build-m3-image.sh logs/build.log` (the first time it makes up serial numbers for your tablet and keeps them in `local/identity`), then `bash tools/boot-image.sh IMAGE`.

Every driver has a boot argument where 0 is off and 1 only looks at the hardware. Start new ones at 1.

## Lessons that may save you time

- C code in an arm64e kernel needs `-mkernel`. Without it function pointers are signed differently, and the first call from C++ panics. `tools/check-pac.py` finds such objects.
- The NativeMetal plug-in gives Metal no device unless a file named `NativeAdrenoMetal.publish` lies beside its bundle. WindowServer then aborts after 30 seconds without saying why.
- The DSP's router (QRTR) stops after ten packets until it gets a RESUME_TX that names the receiving port, not the sender's. The copy of the router code found in several ports names the wrong one.
- An address handed to the display controller looks "not taken" while any other flush of the same path is pending. Do not conclude from one look that it has stopped listening.
- Compare boot UUIDs, not times: without a clock driver every boot starts at the same time.

## Credits

This port stands on other people's work. The full list with licences is in [THIRD_PARTY.md](THIRD_PARTY.md).

UniXNU and UniXNU-sheng, K1ym/UniXNU-wuji, minghangfeng-maker/y700g5-macos (the same tablet), zhangxucheng018/UniXNU-iceland, mzakamin-hub/UniXNU-iceland and iceland-gpu-userland, Nothing1024/y700-gen3-macos, chenyuhao0628/legion-y700-gen4-macos, 5aaee9/tb322fc-unixnu-macos, ixame/wuji, lenzhang/UniXNU-xiaomipad8pro, yzddmr6/onepluspad-2pro-macos, joonhoekim/tb323fu-linux, Project-Silicium/Mu-Silicium.

## License

Our own code is BSD-2-Clause-Patent, see [LICENSE](LICENSE). Files with another notice keep theirs, and patches follow the licence of the project they change. A kernel built with the Wi-Fi driver (or the video decoder) contains GPL-2.0 code together with parts that cannot be combined with it for distribution: build it for yourself, do not pass it on.

Not affiliated with Apple, Lenovo or Qualcomm. macOS is a trademark of Apple Inc.
