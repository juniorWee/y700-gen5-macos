# Taking single drivers to another tablet

For people who port macOS or iPadOS with UniXNU to another Snapdragon device. Everything here was read from the code and from tests on **one** tablet,
the Lenovo Legion Y700 Gen 5 (TB323FU, SM8850P). None of these packages has been tried on another device by us. "Not tried" means exactly that; a
guess is marked as one.

All paths in the tables start at `src/UniXNU-baldur/package/`, unless they begin with `src/`, `docs/` or `scripts/`.

- [How a driver is put together](#how-a-driver-is-put-together)
- [What each package drives](#what-each-package-drives)
- [What belongs to this board, and where it stands](#what-belongs-to-this-board-and-where-it-stands)
- [Which other chips it may fit](#which-other-chips-it-may-fit)
- [Testing one alone](#testing-one-alone)
- [Tied to one macOS build](#tied-to-one-macos-build)
- [Things that cost us days](#things-that-cost-us-days)

## How a driver is put together

- A driver is a static library, linked into the kernel. `scripts/build-baldur-NAME.py` makes `build/baldur-NAME/libBaldurNAME.a`; helpers for these
  scripts: `scripts/baldur_archive_util.py`. The script has to be listed in `board.toml` (`archives`), the library in `configs/baldur_macos_defconfig`
  (`CONFIG_XNU_EXTRA_LD_ARCHIVES`). Three packages have no library of their own: `BaldurDrivers` and `BaldurLab` go into `BaldurMacos27Services`,
  `BaldurPower` goes into `BaldurTouch`'s library.
- `BaldurQcom` holds the shared Qualcomm code (I2C engine, SMEM, GLINK, SMP2P, QMP, RPMh, firmware loader, AudioReach, QRTR, FAT reader), unchanged
  from UniXNU-sheng. Take it first; no other library may define the same names.
- `BaldurDrivers` starts the drivers one after another when macOS is up, and writes each name to the log before it starts, so a log that ends early
  names the culprit. `BaldurDrivers/BaldurDriverDefaults.c` has weak stand-ins, so drivers you leave out do not have to be replaced. Something has to
  call `baldur_drivers_start()`; here `BaldurMacos27Services/Macos27Services.cpp` does.
- The arguments below are read from the kernel's boot arguments. `patches/xnu-12377/0112-baldur-more-boot-args.patch` adds a second line for them
  (`baldur-boot-args` in `board.toml`), because Apple's own is short.
- C files need `-mkernel` on arm64e. Without it the first call from C++ panics; `tools/check-pac.py` finds such objects.

**Levels.** Almost every driver has one main argument: `0` or absent does nothing at all, `1` looks at the hardware and changes nothing or next to
nothing, `2` works. Exceptions stand in the table. Start at 1.

## What each package drives

State on this tablet: **works**; **partly** (see README); **unproven** (runs, but the last step was never tried). "Needs" names other packages beside
`BaldurQcom` and `BaldurDrivers`.

| Package | Hardware or firmware interface | Needs | Argument | State | Licence |
| --- | --- | --- | --- | --- | --- |
| `adreno840` | Adreno 840, its GMU (HFI), GPU clock controllers, SMMU, zap shader through TrustZone. User space is NativeMetal: `src/UniXNU-baldur` does not contain it, `tools/build-nm-bundle.sh` builds it | `BaldurMacos27Services`, `BaldurPower` (temperature) | `baldur-gpu`: 0 off, 1 self test, 2 on | works | BSD-2-Clause-Patent; `GpuTurn*`, `BaldurGpuTurn.inc` MIT |
| `BaldurGopDisplay` | Display controller (DPU) on top of the picture UEFI set up; panel NT36523 at 165 Hz; turning, colours, pacing | `BaldurMacos27Services`; the turn by the GPU also `adreno840` | `baldur-gop` | works | BSD-2-Clause-Patent |
| `BaldurTouch` | Novatek NT36536 on GENI SPI with GPI DMA: firmware download, ten fingers, pen | `BaldurGopDisplay` (direction of the picture) | `baldur-touch`, `baldur-pen`, `baldur-touch-latch`; not in the start table | works; pen not tried by us | BSD-2-Clause-Patent; parts Apache-2.0 (`LICENSE.PianoTouch`) |
| `BaldurWifi` | WCN7860 on PCIe with Linux's ath12k core; also the power sequence that Bluetooth uses | sources of Ath12kWifi (`tools/setup-sources.sh`), kernel patch 0114 | `baldur-wifi`: 1 look, 3 link, 4 firmware and a scan, **2 everything**; `baldur-awdl=1` AirDrop's interface | works, AirDrop too | mixed: BSD-2-Clause-Patent, ath12k BSD-3-Clause-Clear, mac80211, cfg80211, MHI and QRTR GPL-2.0. **A kernel with it is for private use** |
| `BaldurBluetooth` | WCN7860 over a GENI UART (HCI H4); answers the vendor commands Apple's own bluetoothd sends to a Broadcom chip | `BaldurWifi` (power) | `baldur-bt` (3 goes on after a refused rail), `vmm-hide=bluetoothd,BlueTool` | works | BSD-2-Clause-Patent |
| `BaldurAudio` | Audio DSP (loader through TrustZone, GLINK, GPR, AudioReach), two Awinic AW88461 on I2C, I2S; microphones on WCD9395 over SoundWire; sound to a monitor (not run yet) | none; the monitor: `BaldurDp` | `baldur-audio` (3: amplifiers held in reset), `baldur-adsp` stops early, `baldur-mic`, `baldur-dp-audio` | speakers work; microphones partly | BSD-2-Clause-Patent |
| `BaldurSensors` | Accelerometer and light sensor behind the DSP's sensor domain (FastRPC file service, QRTR, SSC) | `BaldurAudio` (starts the DSP and owns its link), `BaldurGopDisplay` | `baldur-sensors`, `baldur-light` (3: own loop) | works | BSD-2-Clause-Patent |
| `BaldurHaptics` | Two Awinic AW86937 on I2C | called by the on-screen keyboard | `baldur-haptics`, `baldur-haptics-test=1` | works | BSD-2-Clause-Patent |
| `BaldurTorch` | Flash LED block of the PMH0101 over the SPMI arbiter version 8 | none; switched from `BaldurDesktop`'s menu | `baldur-torch`: 1 looks only, 2 switch | **unproven: not run yet** | BSD-2-Clause-Patent |
| `BaldurBacklight` | Awinic AW99706 on two bit-banged pins; Apple's backlight service | none; tells `BaldurGopDisplay` and `BaldurPlatform` | `baldur-backlight` | works | BSD-2-Clause-Patent |
| `BaldurClock` | PMK8850's counter over the SPMI arbiter version 8; Android's offset from the `persist` partition (ext4) | none | `baldur-clock` | works | BSD-2-Clause-Patent |
| `BaldurPlatform` | Battery through the SOCCP (GLINK, battery manager), power and volume keys, restart by PSCI, SysCfg, thermal levels, charge limit, software ACM (`acm/`) | `BaldurTouch` (HID device) | `baldur-battery`, `-buttons`, `-poweroff`, `-syscfg`, `-thermal`, `-charge` | works; charge limit partly, ACM not tried | BSD-2-Clause-Patent |
| `BaldurPower` | Processor clocks by SCMI, following the work (`BaldurPower/LoadPolicy.h`), temperature sensors; requests for the memory's clock (`BaldurMemory.cpp`); the system cache's slices (`BaldurLlcc.cpp`) | none | `baldur-cpu` (percent), `baldur-cpu-load`: 0 always the highest, 1 count, 2 on; `baldur-mem`; `baldur-llcc`: 1 reads, 2 the processors' slices, 3 the GPU's too | works, the memory's clock too; the system cache not run yet | BSD-2-Clause-Patent |
| `BaldurUsb` | DWC3 as host with Apple's own AppleUSBXHCI, M31 eUSB2 PHY, QMP USB 3 PHY | none | `baldur-usb`: 2 side connector (USB 2), 3 bottom connector (USB 3) | partly: hub, keyboards, network adapter recognised; 3 not tried | BSD-2-Clause-Patent |
| `BaldurDp` | DisplayPort controller, combo PHY, FSA4480 switch, plug messages from the SOCCP; a second display for macOS | `BaldurPlatform` with `baldur-battery=2`, `BaldurGopDisplay` | `baldur-dp` | in work: macOS on a 4K monitor, seen on its left half; changed since, not tried again | BSD-2-Clause-Patent |
| `BaldurVideo` | Iris video decoder VPU 4.0 through VideoToolbox: H.264, HEVC. VP9 and AV1 are in the code with test clips, not run here yet; encoder switched off | none | `baldur-video`, `baldur-video-step` | works | BSD-2-Clause-Patent, TrustZone client MIT, `VideoGeometry.h` **GPL-2.0-only** |
| `BaldurCamera` | Sensor, CSIPHY, CSID, TFE, raw frames to memory; no image processor. Camera extension for macOS makes the picture on the CPU | shares power requests with `BaldurVideo` | `baldur-camera` | partly: whole frames, listed by macOS, no app has shown a picture | BSD-2-Clause-Patent; sensor tables GPL-2.0, taken from tb323fu-linux while building |
| `BaldurSd` | sdhci-msm host controller with ADMA, 1.8 V and tuning | UniXNU's storage classes | `baldur-sd`: 1 read a little, 2 read only, 3 write | **unproven: no card tried yet** | BSD-2-Clause-Patent |
| `BaldurIdle` | Processor retention by PSCI, GPU at rest with a dark panel | kernel patch 0115; `BaldurPlatform` | `baldur-cpuidle` 0 to 4, `baldur-gpuidle` | partly: runs, saving not measured; level 4 dangerous; the first sleep did not end | BSD-2-Clause-Patent |
| `BaldurMacos27Services` | Not hardware: what macOS expects and this board lacks (key store, AES, first Ethernet interface, a software GPU as fallback), and the start of everything else | UniXNU's components | `aks`, `baldur-soft-gpu` | works | BSD-2-Clause-Patent |
| `BaldurSoftMetal` | Metal plug-in without a GPU, enough for WindowServer to start | none | | works | BSD-2-Clause-Patent |
| `BaldurDesktop` | User space: menu bar program, on-screen keyboard (`docs/baldur-keyboard.md`), rotation, settings for a slow start | `BaldurGopDisplay`, `BaldurHaptics` | `baldur-osk-lift` 0, 1 | works; the lifted picture is **not run on the tablet yet** | BSD-2-Clause-Patent; `LICENSE.y700-gen3-macos` |
| `BaldurWorkbench` | User space: `baldur-workbench`, a benchmark for work on the graphics driver, every result compared with the processors' | none | `baldur-lab-work` | **not run on the tablet yet** | BSD-2-Clause-Patent |
| `BaldurLab` | Test help: pictures of the panel and reports into the log area, restart after some seconds | `BaldurGopDisplay` | `baldur-lab`, `baldur-shots` | works | BSD-2-Clause-Patent |

Outside this folder: the UEFI platform (`src/UniXNU-baldur/firmware/mu-silicium/baldurPkg`), the storage driver's map of a pinned file
(`patches/ShengUfs.patch`; useful on every Android device whose data partition is F2FS; [baldur-storage.md](baldur-storage.md)), and the kernel patches in
`src/UniXNU-baldur/patches/xnu-12377/` (`series` there says in short what each one is for).

## What belongs to this board, and where it stands

"Firmware" lies in `local/`, never in the repository. `docs/` has a page for most drivers with the lines of the device tree that each number was taken
from. The device tree itself is not in the repository; get yours from a running Android: `adb exec-out "su -c 'cat /sys/firmware/fdt'" > live.dtb`,
then `dtc -I dtb -O dts live.dtb`. It holds serial numbers: keep it private.

| Package | Where the board's facts are | What is there | Firmware |
| --- | --- | --- | --- |
| `adreno840` | `adreno840/IcelandGpuBoard.h` | GPU 0x03d00000, clock controllers 0x03d90000 and 0x03d68000, SMMU 0x03da0000; table of clocks and voltages for the speed bin of this chip | `gen80200_sqe.fw`, `gen80200_aqe.fw`, `gen80200_gmu.bin`, `gen80200_zap.mbn` (signed for the maker's devices) |
| `BaldurGopDisplay` | `BaldurGopDisplay/GopDisplayLayout.h`, `BaldurGopDisplay/PanelTiming.h`, `BaldurGopDisplay/GopDisplaySupport.cpp` | 1904 x 3040 panel, its line and frame times, the display path UEFI left running (0x0ae01000) | none |
| `BaldurTouch` | `BaldurTouch/BaldurTouchBoard.h`, `BaldurTouch/Nt36532.h` | SPI engine 0x01a80000, wrapper 0x01ac0000, pins 48 to 51, interrupt 158, reset 66; size of the sensor | `novatek_ts_fw.bin` |
| `BaldurWifi` | `BaldurWifi/BaldurWcnPower.cpp`, `BaldurWifi/BaldurWifiPcie.cpp`, `BaldurWifi/BaldurPciePhyTable.h`, `BaldurWifi/BaldurWifiInternal.h` | Rails and pins of the radio, PCIe 0 at 0x01c00000, PHY table, memory at 0xb0000000 that nobody else uses. `docs/baldur-wifi.md`, "Differences to iceland", is the list of what changed from another tablet with the same chip | `amss20.bin`, `phy_ucode20.elf`, `aux_ucode20.elf`, `bdwlan.elf`, `regdb.bin` |
| `BaldurBluetooth` | `BaldurBluetooth/BtHw.h` | UART 0x01994000, wrapper 0x019c0000, interrupt 587 + 32, clock table | read from the tablet's own partition at run time |
| `BaldurAudio` | `BaldurAudio/BaldurAudioBoard.h` | DSP memory 0xa1400000, shared memory 0x81d00000, doorbells 0x01106000, I2C engine 0x00a90000, amplifiers 0x34 and 0x37 with resets 114 and 71, I2S pins 122 to 125, a free piece of low memory 0xac000000 | `aw882xx_acf.bin` (this tablet's loudness and protection limits: **another speaker can be damaged with it**); DSP image read at run time |
| `BaldurSensors` | `BaldurSensors/BaldurSensorsSmmu.h`, `BaldurSensors/BaldurSensorsTurn.h`, `scripts/build-baldur-sensors.py` | Window 0x10000000 for the DSP, how the sensor sits in the case, the list of settings files, the chip and board numbers the DSP asks for | Android's sensor settings and calibration |
| `BaldurHaptics` | `BaldurHaptics/HapticsBus.cpp`, `BaldurHaptics/HapticsBus.h`, `BaldurHaptics/Aw86937.h` | I2C engine 0xa98000, addresses 0x5a and 0x5b, 8500 mV limit of these motors | none |
| `BaldurTorch` | `docs/baldur-torch.md`, `BaldurTorch/` | Arbiter 0x0c400000, block 0xee00 of PMIC 1, outputs 1 and 4, 250 mA at most | none |
| `BaldurBacklight` | `BaldurBacklight/BaldurBacklight.cpp`, `BaldurBacklight/Aw99706.h`, `BaldurBacklight/PanelCurve.h` | Pins 208 and 209, address 0x76, brightness curve | none |
| `BaldurClock` | `BaldurClock/BaldurClock.cpp` | Arbiter 0x0c400000, Android's file with the offset | none; offset measured by `BaldurClock/measure.py` |
| `BaldurPlatform` | `BaldurPlatform/BaldurBattery.cpp`, `BaldurPlatform/BaldurButtons.cpp` | Shared memory 0x81d00000, doorbells 0x1106000, client 13; which key is on which pin (101) | none |
| `BaldurPower` | `BaldurPower/BaldurCpuFreq.cpp` | SCMI mailbox 0x19980000, shared memory 0x81f08000, temperature sensors 0x0c22a000 and 0x0c22c000 | none |
| `BaldurUsb` | `BaldurUsb/BaldurUsbBoard.h`, `BaldurUsb/BaldurUsbRails.h` | Controller 0x0a600000, PHYs 0x088e3000 and 0x088e8000, SMMU stream 0x40, the pin that switches between the two connectors | none |
| `BaldurDp` | `BaldurDp/BaldurDpBoard.h`, `BaldurDp/BaldurDpSwitch.h` | Controller 0x9ad2000, PHY 0x88e8000, FSA4480 | none |
| `BaldurVideo` | `BaldurVideo/VideoHw.h`, `BaldurVideo/BaldurVideo.cpp` | Two profiles: SM8750 and SM8850; interrupt 174 + 32, TrustZone number 9 | `vpu40_2v.mbn`, compared with a fixed checksum |
| `BaldurCamera` | `BaldurCamera/BaldurCameraBoard.h` | Both sensors, their rails and pins, CSID 0x09253000, TFE 0x09151000, clocks 0x0956d000 | none |
| `BaldurSd` | `BaldurSd/BaldurSdBoard.h` | Controller 0x08804000, SMMU stream 0x540, card pin 55, rails `L9B_E0` and `L8B_E0` | none |
| `BaldurIdle` | `BaldurIdle/BaldurIdle.cpp`, `BaldurIdle/IdlePolicy.h` | PSCI number 0x00000004 and the times of the state | none |

Things all of them share on this chip, to be changed together: pin registers at 0x0f100000, clock controller 0x00100000, power firmware's request
block 0x18920000 with its three slots (0 USB, video, camera, card; 1 audio; 2 Wi-Fi), command database 0x81c60000, system SMMU 0x15000000.

## Which other chips it may fit

Reasons are given; the word "tried" is used only where somebody else says so in the repository named.

| Chip and devices | What speaks for it | What to expect |
| --- | --- | --- |
| **SM8850, SM8850P**: Y700 TB324ZC ([UniXNU-wuji](https://github.com/K1ym/UniXNU-wuji)), OnePlus Pad 3 Pro ([UniXNU-iceland](https://github.com/zhangxucheng018/UniXNU-iceland)) | The same SoC. GPU, Wi-Fi, Bluetooth power, battery, USB, camera path and DisplayPort started from iceland's code, audio from wuji's | Addresses stay; pins, rails, amplifiers, sensors and panel change. TB324ZC has AW88480 amplifiers and the same two vibration chips. Those projects have drivers of their own: compare before you take ours |
| **SM8750, SM8750P**: Y700 Gen 4 TB322FC ([legion-y700-gen4-macos](https://github.com/chenyuhao0628/legion-y700-gen4-macos)), OnePlus Pad 2 Pro ([onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos)), Xiaomi Pad 8 Pro ([UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro)) | `BaldurVideo` comes from there and still holds the SM8750 profile. Bluetooth's shape and the sensor protocol come from there. The Y700 Gen 4 has the same backlight chip | Other addresses for clocks and pins; Adreno 830 instead of 840: take their GPU driver. Our SM8750 branches were never run by us |
| **SM8650**: Y700 Gen 3 TB321FU ([y700-gen3-macos](https://github.com/Nothing1024/y700-gen3-macos)) | Menu, rotation and keyboard follow the same macOS rules | User space first; for hardware use their drivers. Not tried |
| **SM8550**: Xiaomi Pad 6S Pro ([UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng)) | `BaldurQcom`, the Wi-Fi core and the audio path come from there | Older SPMI arbiter (version 7), other radio generation. Not tried |
| Any device with the same part | Drivers of single chips know little of the SoC: AW86937 (`BaldurHaptics/Aw86937.h`), AW99706 (`BaldurBacklight/Aw99706.h`), AW88461 (`BaldurAudio/BaldurAudioAmp.c`), NT36532/36536 (`BaldurTouch/BaldurNvtProtocol.c`), GC08A8 and S5KJNS (`BaldurCamera`) | Keep the chip file, write the bus and pin file anew |
| Any device with macOS 27.3 on UniXNU | `BaldurDesktop`, the turning and tile code (`BaldurGopDisplay/PanelTurn.h`, `BaldurGopDisplay/PanelTiles.h`), the clock logic, the test programs | No hardware in them |

## Testing one alone

**On the Mac, without a tablet.** All of them, about nine minutes: `bash src/UniXNU-baldur/scripts/run-host-tests.sh`. With a part of a name behind it,
only those: `run-host-tests.sh BaldurDp`. It says what it leaves out and why. Or one by one:

These ran from a fresh clone of this repository on an Apple silicon Mac with Xcode; none needs a kernel build.
"Skips" means the part that needs a private file is left out and says so.

| Package | Command, from `src/UniXNU-baldur` | From a fresh clone |
| --- | --- | --- |
| `BaldurAudio` | `bash package/BaldurAudio/tests/run.sh` | passes; skips what needs the amplifier file |
| `BaldurBluetooth`, `BaldurCamera`, `BaldurDp`, `BaldurHaptics`, `BaldurSd` | `bash package/NAME/tests/run.sh` | pass |
| `BaldurSensors` | the same | passes; skips the tablet's own files. A few minutes |
| `BaldurVideo` | the same | passes; skips the film clips. A few minutes |
| `BaldurWifi` | the same, after `tools/setup-sources.sh` | passes |
| `BaldurUsb` | `xcrun clang++ -std=c++20 -DBALDUR_USB_MODEL -I package/BaldurUsb package/BaldurUsb/tests/usb_model.cpp -o /tmp/t && /tmp/t` | passes |
| `BaldurGopDisplay` | `xcrun clang++ -std=c++20 -O2 -I package/BaldurGopDisplay package/BaldurGopDisplay/tests/panel_turn.cpp -o /tmp/t && /tmp/t`; also `panel_color`, `panel_pace`, `panel_tiles`, `panel_timing` | pass |
| `BaldurBacklight`, `BaldurClock`, `BaldurIdle`, `BaldurPlatform`, `BaldurDesktop`, `adreno840` | single files in each `tests/` folder; the command stands at the top of the file or is as above. `gpu_turn_driver.cpp` of `adreno840` is an exception: it needs files that are not here | pass |
| `BaldurTouch` | `package/BaldurTouch/tests/touch_host.cpp` with `package/BaldurTouch/BaldurNvtProtocol.c` | needs `novatek_ts_fw.bin` as argument |

**One library against a built kernel tree**, without linking a kernel. In `bash`, from the top folder:

    source tools/driver-env.sh                                   # sets $L, $UNIXNU_DEVICE and more, and goes into the kernel tree
    cp $UNIXNU_DEVICE/scripts/build-baldur-NAME.py scripts/
    python3 -B scripts/build-baldur-NAME.py
    python3 $L/tools/check-undef.py build/baldur-NAME/libBaldurNAME.a

The last one must say `0 missing`.

**On the device**, for each new driver:

1. Level 1 alone, all newer drivers at 0. Read the log.
2. Compare every number it prints with your device tree and with Android running.
3. Level 2. Give the driver its place at the end of the start table, so that the log names it if it hangs.
4. `baldur-lab=<seconds>` restarts into Android by itself, so a test needs nobody at the tablet: `tools/lab-run.sh`.

Amplifiers, supply rails and camera supplies can be damaged by wrong values. Android's own live registers are the reference, not this table.

## Tied to one macOS build

These hold addresses or offsets of **26C5035r** (macOS 27.3). For another build they have to be made again, or the build stops, or the driver switches
itself off:

| File | What it describes |
| --- | --- |
| `scripts/legacy-display-26C5035r.json` | the display class our display replaces; also used by `BaldurDp` |
| `scripts/net-ether-26C5035r.json` | the Ethernet class for `en0` and `awdl0` |
| `scripts/baldur_hid_abi.py`, `scripts/baldur_light_abi.py` | read the HID classes out of the kernel file at build time |
| `BaldurVideo/iosurface-26C5035r.json` | IOSurface |
| `BaldurDp/BaldurDpDisplay.cpp` | the place of one display function |
| `src/UniXNU-baldur/board.toml`, `text_fixups` | two places in WindowServer's libraries |

## Things that cost us days

- The device tree says the pins start at 0x0f000000. They start at 0x0f100000, and reading the first address hangs the machine
  (`src/UniXNU-baldur/soc/sm8850/README.md`).
- Do not read the display block at 0x09800000 before its clocks are on. The same goes for every block whose power domain is off: each driver here asks
  the domain first.
- Several drivers send requests to the power firmware. Two that use one slot at the same time lose requests without an error. See the slots above.
- Only one driver may talk to each processor (DSP, SOCCP). The others go through it: sensors through audio, DisplayPort through the battery driver.
- A DSP that has been started must not be stopped. Here that took the whole chip down.
- The rest is in the README under "Lessons that may save you time" and in each page of `docs/`.
