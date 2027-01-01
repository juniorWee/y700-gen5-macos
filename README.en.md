# macOS 27.3 on the Lenovo Legion Y700 Gen 5 (TB323FU)

[简体中文](README.md) | English

<p align="center"><img src="docs/images/desktop.png" width="75%" alt="macOS desktop on the tablet, drawn by the Adreno 840"></p>
<p align="center"><sub>The tablet's own picture, taken by the display driver on 24 December 2026. The account's name and the serial number are painted over.</sub></p>

Bare-metal macOS 27.3 (26C5035r) on the Lenovo Legion Y700 Gen 5 (TB323FU, "baldur", Snapdragon SM8850P, 16 GB), without a virtual machine. Boot chain: UEFI (Mu-Silicium) → [UniXNU](https://github.com/UniXNU/UniXNU) → DarwinBoot → XNU. Android stays on the tablet; macOS starts from RAM and **no boot partition is flashed**.

This is a hobby experiment, still in development. Read [Risks and limits](#risks-and-limits) first.

- You have the same tablet: [from a stock tablet to the desktop](docs/from-zero.md), step by step, with what is not proven.
- You port another device: [taking single drivers](docs/reuse.md), with what each one drives and what has to be changed.
- You want to help or report something: [CONTRIBUTING.md](CONTRIBUTING.md).
- You want to know what is being done and why: the [performance plan](docs/plan-performance.md), the [measurements round by round](docs/performance.md), and what was [learnt from the other ports](docs/community.md).

## Progress

As of 30 December 2026, macOS starts, logs in by itself and shows the desktop at the panel's own resolution and 165 Hz, drawn by the GPU. Touch, our own on-screen keyboard (Chinese and English), Wi-Fi, Bluetooth, AirDrop, speakers, microphones, cameras, hardware video decoding, the power and volume keys, battery, clock, brightness, automatic rotation and a 4K monitor work.

<p align="center">
<img src="docs/images/keyboard-lift.png" width="40%" alt="The whole picture moves up while typing, so the keyboard never covers the insertion point">
<img src="docs/images/keyboard.png" width="40%" alt="The keyboard floating">
<img src="docs/images/portrait.png" width="15.7%" alt="The desktop held upright, with the keyboard">
</p>
<p align="center"><sub>Our own on-screen keyboard. Left: while you type the whole desktop moves up, Dock included, and the place you write in stays in view. Middle: it can float as a small keyboard. Right: held upright, the desktop turns with the tablet. Click a picture to enlarge it.</sub></p>

<p align="center"><img src="docs/images/start-menu.png" width="75%" alt="The menu that starts macOS or Android"></p>
<p align="center"><sub>Our own start menu: a short press of Volume Up switches, a long one starts at once. The picture is the menu program's own output.</sub></p>

<p align="center"><img src="docs/images/y700-menu.png" width="75%" alt="The Y700 menu in English, with the light ring, battery, torch, sound effect and orientation submenus"></p>
<p align="center"><sub>Our own Y700 menu in the menu bar. Left: the whole menu. Right: its submenus for the light ring, battery, torch, sound effect and orientation. It follows the system's language, English or Chinese. Taken from the panel on 31 December 2026 and arranged into one picture; what has been tried of it is in the table below.</sub></p>

### Status

"Verified" means it ran on this tablet. "Partly" means some of it did, see the notes. "Not tried yet" means the code is in the image and nobody has used it. Every driver has a page of its own (`docs/baldur-*.md`): boot arguments, log lines, what is verified.

| Part | State | Notes |
| --- | --- | --- |
| UEFI, UniXNU, XNU | Verified | Mu-Silicium platform package `baldurPkg` |
| Storage (UFS) | Verified | The macOS image is one pinned file inside Android's data partition. 2.0 GB/s read in one thread, 4.5 GB/s with four, 1.5 GB/s written; 962,432 blocks written, read back and compared without an error. Data volume 380 GiB, without reinstalling or touching the partition table ([docs/baldur-storage.md](docs/baldur-storage.md)) |
| Display | Verified | 1904 x 3040 panel, turned to landscape by the driver, one picture pixel per panel pixel; the menu bar runs across the whole width. The GPU turns the picture behind WindowServer's own work (`baldur-gpu-turn=2`): the kernel's share of a processor while anything moves fell from 37 to 8 % |
| Prioritize Desktop Smoothness | Optional, off by default | Enable in the Y700 menu before starting GPU-heavy apps. This can improve desktop responsiveness at the cost of application throughput. It has little effect on a saturated queue. Restarting restores the boot setting. [Measurements and limits](docs/desktop-queue.md#application-submission-budget) |
| Colours | Verified | White is set to D65 from the factory calibration the tablet carries; it can be switched off in the Y700 menu. The menu app installs a colour profile with the panel's real primaries (about P3) |
| Refresh rate | Verified | 165 Hz, measured 166.9 Hz; three buffers without tearing; slows down while nothing moves. A window going to full screen still loses pictures ([docs/baldur-gpu-display.md](docs/baldur-gpu-display.md)) |
| Automatic rotation | Verified | The picture turns over with an animation when the tablet is held the other way round; the Y700 menu locks it. Upright too, once "Allow Portrait" is chosen there (passed in an automatic test; nobody has used it by hand yet) |
| Adreno 840 graphics (Metal) | Verified | Up to 1200 MHz, lower when it gets warm. When it hangs it is restarted with the desktop and all programs still there: in the everyday image noticed after 1.4 s; the new rule notices after 0.5 s while the GPU is idle and waits up to 30 s while it works (`baldur-gpuhang-long`), so long compute jobs are no longer killed; passed (rounds 112 and 129: 28 jobs of 2.5 to 8 s that the old rule would have killed, none restarted), into the next everyday image |
| OpenGL | Partly | macOS's own OpenGL 4.1 runs through Metal on the Adreno, in windows too; 11 of 12 checks right, depth was converted twice, corrected, not tried again yet ([docs/baldur-opengl.md](docs/baldur-opengl.md)) |
| Touch | Verified | Published as a native ten-finger touch screen; reading the controller only when it announces something is written, not run yet ([docs/baldur-touch.md](docs/baldur-touch.md)) |
| On-screen keyboard | Verified | Our own: 26 keys or nine, pinyin with candidates and English; opens in text fields and moves the whole desktop up with it in 0.2 s, and taps still land where they should (or only the window makes room, if you prefer; the nine-key layout does not lift yet); height and size by hand, or floating; a short vibration per key; stays away while a USB keyboard is attached. On the lock screen it is macOS's own Accessibility Keyboard, since only keyboards macOS knows are trusted there ([docs/baldur-keyboard.md](docs/baldur-keyboard.md)) |
| Speakers | Verified | Both amplifiers; for safety 16 to 20 dB below Android's level. The vendor's measured correction for these speakers, when you give the build your own tablet's file |
| Sound effect | Partly | Our own, in place of Android's Dolby processing: virtual bass, wider stage, clearer voices, three-band compressor, limiter; off, music or film in the Y700 menu. Nobody has judged its sound yet |
| Power and volume keys | Verified | The power key turns the screen off and on, held for a second and a quarter it opens macOS's Restart and Shut Down window; the volume keys change the volume |
| Sleep | Partly | Only the screen goes off, also when idle. A real sleep in the manner of Linux's s2idle is written ([docs/baldur-sleep.md](docs/baldur-sleep.md)); in its first test the kernel stopped before it slept, corrected, not tried again yet; off by default |
| Battery | Verified | Level, charging state, voltage, temperature; a charge limit of 80 % in the Y700 menu (not observed over a full charge yet) |
| Date and time | Verified | From the PMIC's counter and Android's stored offset; nothing is written |
| Brightness and ambient light | Verified | macOS's own brightness control, up to the panel's 600 nits; the ambient light sensor appears as macOS's own and adjusts it |
| Processor clocks and temperature | Verified | Full clocks when needed, taken back above 93 °C and when the battery gets warm; the clocks follow the work, the chip at about 50 °C on average in an automatic test |
| Memory clock | Verified | Follows the memory controller's real traffic (kernels from 118): the traffic counter is verified (round 122), and the mode that follows the work reads 64 to 65 GB/s with several cores, the same as the clock held at its highest (44 to 50 without a request, Android 77); the everyday image uses `baldur-mem=2`. Both levels of the system cache (LLCC) switch on in the lab and stay on (rounds 133 and 134): at the third level the mode that follows the work reads 68 to 70 GB/s (7 % more), one access of 24 MiB falls from 95 to 40 ns and the glass window gains 3 to 4 % of pictures; the mode without a request loses 6 to 17 %, because the traffic counter stands behind the cache and misses its hits. Before an everyday image: the counter, then a round with the screen off and on ([docs/baldur-memory-clock.md](docs/baldur-memory-clock.md)) |
| Memory | Verified | macOS gets 13 GB of 16 GB. Another 133 MiB are verified safe to use (rounds 121, 127 and 147 clean, the last under a film), not given to macOS yet |
| Wi-Fi (WCN7860) | Verified | Joins networks from macOS's own menu and by itself after a start; 573 Mbit/s link rate seen; access points that announce a power limit work too |
| Network shares (SMB) | Not tried yet | macOS's own SMB client is in the kernel collection |
| USB host | Partly | On the connector at the short edge: a hub, keyboards and an Ethernet adapter are recognized; not each of them was used |
| Bluetooth (WCN7860) | Verified | macOS's own bluetoothd runs on it; used by hand with a real device. The community's corrections of the HCI shim (`baldur-bt-fix=1`) are verified to reach the kernel and switch on (round 142); into the everyday image after a mouse test by hand |
| AirDrop | Verified | Used by hand with a real device |
| Restart into Android | Verified | File systems are written first. See the note on Android's start below |
| External display (USB-C DisplayPort) | Partly | On the connector at the long edge. A 4K monitor shows the whole desktop at 3840 x 2160 and 60 Hz (used by hand). Open: another resolution cannot be chosen in System Settings; while the monitor is attached a small block flickers now and then in a corner of the tablet's own screen ([docs/corner-block.md](docs/corner-block.md)); a window dragged with a USB mouse on the monitor jerks and the first full screens stutter, causes still being looked for ([docs/baldur-dp.md](docs/baldur-dp.md), [docs/slow-gpu-jobs.md](docs/slow-gpu-jobs.md)). The path without a copy has run on a 4K monitor, used by hand, with no picture copied (round 195); it is not in the everyday image yet |
| Sound over the external display | Not tried yet | A second output named after the monitor, 48 kHz stereo ([docs/baldur-dp-audio.md](docs/baldur-dp-audio.md)) |
| Processor idle states | Partly | One retention state below WFI; runs without trouble, the power it saves is not measured yet |
| Apple Account | Verified | Signing in works, with password and verification code. macOS's account programs must not see a virtual machine for this (`vmm-hide`), and the serial numbers must be the tablet's own random ones |
| "Open Anyway" for programs Apple has not checked | Not tried yet | Today it fails whatever password is typed. A password check that macOS accepts is written ([docs/baldur-securetoken.md](docs/baldur-securetoken.md)), off by default; read there what it costs before you switch it on |
| Vibration | Verified | Two AW86937 motors; used by the on-screen keyboard, can be switched off in the Y700 menu |
| Torch | Not tried yet | The rear camera's LED, three levels, from the Y700 menu ([docs/baldur-torch.md](docs/baldur-torch.md)) |
| Light ring around the camera | Partly | Nine colour LEDs around the rear camera: one colour, battery, temperature, a slow colour cycle, rotating colours, chosen in the Y700 menu. It lights and the colours are right (seen by hand); the battery and temperature looks have not been tried, and it is not in the everyday image yet ([docs/baldur-ring.md](docs/baldur-ring.md)) |
| Video decoding and encoding in hardware | Verified | H.264, HEVC (8 and 10 bit, up to 4K), VP9 and AV1 through VideoToolbox; all six test clips came out bit for bit as from software, at 296 pictures a second in 4K. Sandboxed programs decode in hardware too: Safari played 1,628 pictures in 56 s with none dropped, and HDR films' 10-bit formats are right (round 115); the community's eight video corrections pass the same tests (round 126) and go into the next everyday image with it. The encoder works, 240 pictures a second at 1080p, off by default (`baldur-video-enc`); a 4K to 1080p export is slow because the scaling between them is still software ([docs/baldur-video.md](docs/baldur-video.md)). Protected films do not play |
| Microphones | Partly | Both record; their level in a quiet room is plausible, nobody has judged a recording yet |
| Cameras | Partly | One front and one rear sensor, about 30 frames a second; Photo Booth shows the picture (used by hand). Colour and exposure are simple so far |
| microSD | Partly | The driver runs; no card has been tried yet |
| Start menu (macOS / Android) | Verified | Volume Up chooses the system at power-on; after 8 s without a press macOS starts, with no text on the screen up to the Apple logo. It is in the flash: no computer is needed, and macOS is there about 50 s after a restart. From macOS to Android: "Restart into Android" in the Y700 menu, about a minute and a half, no key to press ([docs/boot-menu.md](docs/boot-menu.md)) |

### Known problems

- Android can stop on its boot screen when it is started with a USB hub on the connector at the short edge: the processor that looks after battery and USB-C answers for about three seconds and then no more. **Unplug the hub before you restart into Android.** If it hangs, `adb` with root usually works already, and `tools/to-fastboot.sh` leads on to the next `fastboot boot`.
- `adb reboot bootloader` often ends in Android instead of fastboot: before every restart Android tells that processor that the system goes, the power chips lose their supply for a moment, and the reason for the restart with it. `tools/to-fastboot.sh` restarts without that message and was in fastboot after 15 seconds at the first try.
- A few apps may open by themselves after login.
- System Settings > Displays takes one or two seconds to open: macOS 27's default wallpaper is HEVC 4:4:4, which the chip's decoder cannot do, so its thumbnail is decoded on the processors.
- The first start of an app is slow, because its graphics shaders are compiled then; later starts take them from a cache, in sandboxed apps and System Settings pages too. Every shader is compiled once per program (checked in round 120).

### Next

1. The glass window's full-screen pass: bound by memory bandwidth (rounds 116 to 119); a rule that sends only the large passes to the GPU's tile memory ran (rounds 131 and 132): the two large passes halve, but the rule measures cover by scissor and also sent every pass of small draws without one, each 0.4 to 0.7 ms slower, and the drag's rate did not move; the rule that picks passes by their measured time (`nm-fbf-gmem=4`, round 144) meets all four conditions: the two large passes in tile memory, everything else in system memory, the drag from 132 to 160 pictures a second (the panel is 165 Hz), late pictures from 10 to 38 % down to under 2 %, a frame's GPU time 28 to 33 % less. The rule is on the everyday image's plug-in series now and passed its check, drag and animation rounds (149 to 151): in the everyday image, with the drag at 162 pictures a second by a finger and 153 by the program without the profiler, and no animation worse than before.
2. The external display: the jerks of a mouse drag, the stutter of the first full screens; the path without a copy into the everyday image; other resolutions.
3. The 133 MiB given to macOS (all three clean rounds have passed; the next round gives them); the counter's fix and a sleep round before the system cache's third level goes into the everyday image.
4. The GPU core sleeping between pictures: works in three tests, stays off until a longer one has passed.
5. Idle states of the processor, then real sleep; colour and exposure of the cameras.

## Measured performance

Measured on the tablet; method, every figure and the shortcomings are in [docs/performance.md](docs/performance.md), round by round, the plan in [docs/plan-performance.md](docs/plan-performance.md). What is counted is every picture the display driver really received and put on the panel, not an estimate.

- A small window (580 × 250 points) dragged by a finger: **164.9 pictures a second**, 0.1 % later than 1/120 s; moved by the program: 159.3. Text under a finger, a window opening, a notification leaving: 160 to 165 a second.
- An opaque Safari-sized window (1400 × 900 points) under a finger: the panel's full 165 a second with no late picture. The same window of frosted glass: 132 to 134 a second, bound by the GPU at 7 ms a picture.
- The glass frame is 45 to 50 passes, and one full-screen framebuffer-fetch pass is 45 % of it. Timed draw by draw (rounds 116 to 119) it is bound by memory bandwidth: every large draw runs at the bus (0.1 ns a pixel), and neither the drains between draws nor the overlap mode is the cause. The GPU's tile memory cuts it from 2.97 to 1.34 ms but slows the small passes; a rule by covered area (rounds 131 and 132) picks the two large passes and, wrongly, every pass of small draws without a scissor; the rule by measured time (round 144) picks those two alone, and the drag reaches 160 a second: the first change that moves the glass drag itself.
- The weak ones: full screen in and out at 80 to 96 a second with one gap of about 100 ms every time; Mission Control 55 ms; a notification coming 85 ms. The processor and memory clocks held at their highest do not move them by a millisecond (rounds 67 to 72): they are WindowServer's cost of composing that one frame.
- Tried without gain: freed GPU memory given back on a thread of its own, a larger WindowServer texture pool, a forced processor boost, mzakamin-hub's newer plug-in series (rounds 83 to 98). Compare only on a cool tablet: rounds run back to back reach a battery of 41 °C, the GPU is held at 826 to 902 MHz and the glass window falls to 117 to 120 a second.
- With a 4K monitor attached the small window's finger drag falls from 165 to 139 a second; on the monitor itself the window moves at its 60 Hz and loses a picture now and then: a 4K picture takes 3 to 5 ms to copy, bound by the memory path.
- Against the Gen 4 port [miaoyu114514-coder/Y700-macOS](https://github.com/miaoyu114514-coder/Y700-macOS): they report the program-moved window at 120 Hz going from 43 to 109 FPS (mean). The same test with our panel switched to 120 Hz (round 69): 118.5 a second moved by the program, 120.0 dragged by a finger, none later than 1/60 s; at 165 Hz 159 and 165. Theirs is a mean over the run and ours a count at the display driver, close to but not exactly the same measurement.

## Risks and limits

- For the **TB323FU** only. For other models see the projects under [Credits](#credits).
- Needs a bootloader that accepts `fastboot boot`, and root in Android. You will lose data and may brick the tablet. At your own risk.
- **Never** relock the bootloader, and never write `efisp`, `abl` or `xbl` by hand. (The usual way to root this tablet lets the tool LTBox write `efisp`; see step 1 of [docs/from-zero.md](docs/from-zero.md).)
- `ShengUfs` needs a table (`PinnedExtentsTable.h`) that says where the macOS image lies on **your** flash. Another tablet's table makes the driver write into foreign data, so it is not here. Make your own: [docs/from-zero.md](docs/from-zero.md), step 9.
- An image with automatic login holds the password in reversible form. Never share one.

## What is not here

No Apple files, no Lenovo or Qualcomm firmware, no bootable images and no keys, now or later. Take the firmware from your own tablet and macOS from Apple, and check for yourself what Apple's licence and your local law allow.

## Building

The whole way, with every command: [docs/from-zero.md](docs/from-zero.md). It is not a one-click recipe, and nobody has repeated it on a second tablet yet. It needs an Apple silicon Mac with Xcode and about 100 GB of free space.

In short:

1. `bash tools/setup-sources.sh` fetches all sources at the right versions and applies our patches.
2. `bash tools/pull-firmware.sh` copies the firmware and calibration files from your own rooted tablet. It only reads there; `--dry-run` shows the list.
3. You make what cannot be here: macOS's kernel and system image from Apple's restore file, a volume with your account, a place for them on your tablet, and the table that says where that is.
4. `bash tools/build-nm-bundle.sh` builds the Metal plug-in (from [iceland-gpu-userland](https://github.com/mzakamin-hub/iceland-gpu-userland) and [NativeMetal](https://github.com/UniXNU/NativeMetal)).
5. `bash tools/build-m3-image.sh logs/build.log`, then `bash tools/boot-image.sh IMAGE`. The first build makes up serial numbers for your tablet and keeps them in `local/identity`.

Every driver has a boot argument where 0 is off and 1 only looks at the hardware. Start new ones at 1.

## Layout

| Path | Content |
| --- | --- |
| `src/UniXNU-baldur/` | The UniXNU board repository: configuration, kernel patches, drivers |
| `src/UniXNU-baldur/package/Baldur*`, `adreno840` | Driver sources; `UPSTREAM` in each folder names origin and licence |
| `patches/` | The change to the storage driver (`ShengUfs.patch`) and the Metal plug-in's patch series: `nm` in use, `nmshader` fewer shader compiles, `nmp3v` the per-draw profiler, `nmgmem` tile memory for large passes only |
| `tools/` | Scripts that fetch the sources and your tablet's files, build, boot, fetch logs and check images |
| `docs/` | [from-zero.md](docs/from-zero.md): the whole way. [reuse.md](docs/reuse.md): for porters. One page per driver. [performance.md](docs/performance.md): the measurements round by round. [community.md](docs/community.md): what was taken from the other ports |
| `experiments/` | Kernel patches that are in no image, and tests that run on a Mac |

## Lessons that may save you time

- C code in an arm64e kernel needs `-mkernel`. Without it function pointers are signed differently, and the first call from C++ panics. `tools/check-pac.py` finds such objects.
- The NativeMetal plug-in gives Metal no device unless a file named `NativeAdrenoMetal.publish` lies beside its bundle. WindowServer then aborts after 30 seconds without saying why.
- The DSP's router (QRTR) stops after ten packets until it gets a RESUME_TX that names the receiving port, not the sender's. The copy of the router code found in several ports names the wrong one.
- ath12k writes the power limit that an access point announces for the whole radio. After that the WCN7860 hears nothing: joined, no address, link lost with reason 4. Give the limit to the link (`package/BaldurWifi/ath12k/0012`, found by the linux-perpetua project).
- An address handed to the display controller looks "not taken" while any other flush of the same path is pending. Do not conclude from one look that it has stopped listening.
- Compare boot UUIDs, not times: without a clock driver every boot starts at the same time.
- The development Mac's disk ignores case: two image names that differ only in case are one file.

## Credits

This port stands on other people's work. The full list with licences is in [THIRD_PARTY.md](THIRD_PARTY.md).

UniXNU and UniXNU-sheng, K1ym/UniXNU-wuji, minghangfeng-maker/y700g5-macos (the same tablet), zhangxucheng018/UniXNU-iceland, mzakamin-hub/UniXNU-iceland and iceland-gpu-userland, Nothing1024/y700-gen3-macos, chenyuhao0628/legion-y700-gen4-macos, 5aaee9/tb322fc-unixnu-macos, ixame/wuji, lenzhang/UniXNU-xiaomipad8pro, yzddmr6/onepluspad-2pro-macos, joonhoekim/tb323fu-linux, Project-Silicium/Mu-Silicium.

## License

Our own code is BSD-2-Clause-Patent, see [LICENSE](LICENSE). Files with another notice keep theirs, and patches follow the licence of the project they change. A kernel built with the Wi-Fi driver (or the video decoder) contains GPL-2.0 code together with parts that cannot be combined with it for distribution: build it for yourself, do not pass it on.

Not affiliated with Apple, Lenovo or Qualcomm. macOS is a trademark of Apple Inc.
