# macOS 27.3 on the Lenovo Legion Y700 Gen 5 (TB323FU)

[简体中文](README.md) | English

![macOS desktop on the tablet, drawn by the Adreno 840](docs/images/desktop.png)

*The tablet's own picture, taken by the display driver on 24 December 2026. The account's name and the serial number are painted over.*

Bare-metal macOS 27.3 (26C5035r) on the Lenovo Legion Y700 Gen 5 (TB323FU, "baldur", Snapdragon SM8850P, 16 GB), without a virtual machine. Boot chain: UEFI (Mu-Silicium) → [UniXNU](https://github.com/UniXNU/UniXNU) → DarwinBoot → XNU. Android stays on the tablet; macOS starts from RAM and **no boot partition is flashed**.

This is a hobby experiment, still in development. Read [Risks and limits](#risks-and-limits) first.

- You have the same tablet: [from a stock tablet to the desktop](docs/from-zero.md), step by step, with what is not proven.
- You port another device: [taking single drivers](docs/reuse.md), with what each one drives and what has to be changed.
- You want to help or report something: [CONTRIBUTING.md](CONTRIBUTING.md).

## Progress

As of 24 December 2026, macOS starts, logs in by itself and shows a landscape desktop at the panel's own resolution and 165 Hz, drawn by the GPU. Touch, a tablet-style on-screen keyboard (Chinese and English), Wi-Fi, speakers, hardware video decoding, the power and volume keys, battery, clock and brightness work. The picture follows the way the tablet is held, or stays locked.

![The on-screen keyboard over a text window](docs/images/keyboard.png)

*The on-screen keyboard made for this port. It has nine keys for pinyin too.*

<img src="docs/images/portrait.png" width="420" alt="The desktop held upright, with the keyboard">

*Held upright, the desktop turns with the tablet.*

### Status

"Verified" means it ran on this tablet. "Partly" means some of it did, see the notes. "In progress" means it is being written and has never run on the tablet.

| Part | State | Notes |
| --- | --- | --- |
| UEFI, UniXNU, XNU | Verified | Mu-Silicium platform package `baldurPkg` |
| Storage (UFS) | Verified | The macOS image is one pinned file inside Android's data partition. Transfers without cache maintenance, several reads at once: 2.0 GB/s in one thread, 4.5 GB/s with four, writing 1.5 GB/s; 962,432 blocks written, read back and compared without an error. Data volume 380 GiB (file 431 GiB, about 16 GB left to Android), without reinstalling or touching the partition table ([docs/baldur-storage.md](docs/baldur-storage.md)) |
| Display | Verified | 1904 x 3040 panel, turned to landscape by the driver, one picture pixel per panel pixel. No notch: the menu bar runs across the whole width |
| Colours | Verified | White is set to D65 from the factory calibration that the tablet carries, or from the vendor's typical values; it can be switched off in the Y700 menu. The menu app installs a colour profile with the panel's real primaries (about P3), and macOS converts sRGB pictures to it |
| Refresh rate | Verified | 165 Hz, measured 166.9 Hz with no late frame, three buffers without tearing. Slows down while nothing moves. Heavy pictures get a second refresh, so small animations of windows have 0.1 % late pictures instead of 5 %. A window going to full screen still loses pictures ([docs/baldur-gpu-display.md](docs/baldur-gpu-display.md)) |
| Automatic rotation | Verified | The accelerometer turns the picture over when the tablet is held the other way round, with a short animation. The Y700 menu in the menu bar locks it. Upright too, once "Allow Portrait" is chosen there: all four directions passed in an automatic test, 0.2 to 0.5 s each; nobody has used it by hand yet |
| Adreno 840 graphics (Metal) | Verified | Up to 1200 MHz, lower when it gets warm. When it hangs it is restarted: with a hang made on purpose, noticed after 1.4 s and running again 22 ms later, with the desktop and all programs still there |
| OpenGL | Partly | macOS's own OpenGL 4.1 runs through Metal on the Adreno, in windows too. In an automatic test 11 of 12 checks were right; depth came out wrong because two parts converted it; that is corrected, not tried again yet. Off by default (`baldur-gl`), then the processors draw it ([docs/baldur-opengl.md](docs/baldur-opengl.md)) |
| Touch | Verified | Published as a native ten-finger touch screen. New, not run yet: the controller is only read when it announces something, which should take most of the idle load off the processors ([docs/baldur-touch.md](docs/baldur-touch.md)) |
| On-screen keyboard | Verified | Our own: 26 keys or nine, pinyin with candidates and English, opens in text fields or from a button. It stays at the bottom and moves a covered window up. Drag its handle to change the height; it can also float as a small keyboard and be resized at the corners (used by hand). Each key gives a short vibration. It stays away while a USB keyboard is attached. The lock screen's password field takes nothing from our keyboard (tried as a user-space HID device and as a kernel keyboard): it trusts only keyboards macOS knows. So at the lock screen macOS's own Accessibility Keyboard is brought up instead (as the Gen 4 port does) and ours comes back with the desktop; confirmed on the tablet: the Accessibility Keyboard comes up on the lock screen and the password typed on it unlocks (2026-12-24) |
| Speakers | Verified | Both amplifiers. For safety 16 to 20 dB below Android's level. The vendor's measured correction for these speakers, when you give the build your own tablet's file |
| Sound effect | Partly | Runs in the audio service on the tablet; nobody has judged its sound yet. Our own, in place of Android's Dolby processing: virtual bass, wider stage, clearer voices, three-band compressor, limiter. Off, music or film in the Y700 menu |
| Power and volume keys | Verified | The power key turns the screen off and on, held for a second and a quarter it opens macOS's window with Restart and Shut Down. The volume keys change the volume |
| Sleep | Partly | Only the screen goes off, also when idle (time chosen in the menu bar). A real sleep in the manner of Linux's s2idle is written ([docs/baldur-sleep.md](docs/baldur-sleep.md)) and off by default. In its first test the kernel stopped before it slept (a loop counted more cores than the chip has); that is corrected, not tried again yet |
| Battery | Verified | Level, charging state, voltage, temperature |
| Date and time | Verified | From the PMIC's counter and Android's stored offset; nothing is written |
| Screen brightness | Verified | macOS's own brightness control, up to the panel's 600 nits |
| Processor clocks and temperature | Verified | Full clocks when needed, taken back above 93 C and when the battery gets warm. The clocks follow the work: in an automatic test the chip had about 50 C on average instead of 60 C |
| Memory clock | Partly | The memory answers our requests: 69 GB/s with several cores at the highest clock, 41 GB/s without a request, Android has 77. The mode that follows the work reaches 47 so far. Off by default (`baldur-mem`, [docs/baldur-memory-clock.md](docs/baldur-memory-clock.md)) |
| Wi-Fi (WCN7860) | Verified | Joins networks from macOS's own menu and by itself after a start; 573 Mbit/s link rate seen, an address about 3 s after the radio's start. Access points that announce a power limit now work too |
| Network shares (SMB) | Not tried yet | macOS's own SMB client is in the kernel collection now, as in UniXNU since 11f8d60 |
| USB host | Partly | On the connector at the short edge: a hub, keyboards and an Ethernet adapter are recognized; not each of them was used |
| Bluetooth (WCN7860) | Verified | macOS's own bluetoothd runs on it; used by hand with a real device |
| AirDrop | Verified | Used by hand with a real device |
| Memory | Verified | macOS gets 13 GB of 16 GB |
| Restart into Android | Verified | File systems are written first. See the note on Android's start below |
| External display (USB-C DisplayPort) | Partly | On the connector at the long edge. A 4K monitor shows the whole desktop at 3840 x 2160 and 60 Hz (used by hand). Open: another resolution cannot be chosen in System Settings yet, and while the monitor was attached a small coloured block flickered now and then in a corner of the tablet's own screen |
| Sound over the external display | Not tried yet | A second output named after the monitor, 48 kHz stereo ([docs/baldur-dp-audio.md](docs/baldur-dp-audio.md)), off by default (`baldur-dp-audio`) |
| Processor idle states | Partly | One retention state below WFI. Runs without trouble; the power it saves is not measured yet, so it is off by default |
| Apple Account | Verified | Signing in works, with password and verification code. macOS's account programs must not see a virtual machine for this (`vmm-hide`), and the serial numbers must be the tablet's own random ones |
| "Open Anyway" for programs Apple has not checked | Not tried yet | Today it fails whatever password is typed. A password check that macOS accepts for it is written ([docs/baldur-securetoken.md](docs/baldur-securetoken.md)), off by default (`baldur-securetoken`); read there what it costs before you switch it on |
| Vibration | Verified | Two AW86937 motors; used by the on-screen keyboard, can be switched off in the Y700 menu |
| Torch | Not tried yet | The rear camera's LED, three levels, from the Y700 menu ([docs/baldur-torch.md](docs/baldur-torch.md)), off by default (`baldur-torch`) |
| Ambient light sensor | Verified | macOS sees it as its own light sensor and can adjust the brightness by itself. Small changes are kept from it, because each one started a fade that made animations stutter |
| Video decoding in hardware | Verified | H.264, HEVC (8 and 10 bit, up to 4K), VP9 and AV1 through VideoToolbox. All six test clips came out bit for bit as from software, at 296 pictures per second in 4K and 618 to 978 below that. Protected films do not play |
| Microphones | Partly | Both record and appear as an input. Their level in a quiet room is plausible; nobody has judged a recording yet |
| Cameras | Partly | One front and one rear sensor, about 30 frames per second. Photo Booth shows the picture (used by hand). Colour and exposure are simple so far |
| microSD | Partly | The driver runs; no card has been tried yet |
| Battery charge limit | Partly | 80 % in the Y700 menu; not observed over a full charge yet |
| Starting without a computer | Not yet | Every start needs `fastboot boot` |

### Known problems

- Android can stop on its boot screen when it is started with a USB hub on the connector at the short edge. It did so after four macOS sessions, each time with the same hub connected, and once a second restart did not help. The processor that looks after battery and USB-C answers for about three seconds and then no more, and Android waits for it. At least one start with the hub was normal, and so were more than 20 without it. **Unplug the hub before you restart into Android.** If it hangs, `adb` with root usually works already, and `tools/to-fastboot.sh` leads on to the next `fastboot boot`. macOS closes its connection to that processor before a restart, which was not enough.
- `adb reboot bootloader` often ends in Android instead of fastboot. Before every restart Android tells the same processor that the system goes, and the power chips then lose their supply for a moment, together with the reason for the restart. `tools/to-fastboot.sh` restarts without that message and was in fastboot after 15 seconds at the first try.
- A few apps may open by themselves after login.
- System Settings > Displays takes one or two seconds to open. Most of that is one small picture of the wallpaper: macOS 27's default wallpaper is stored as HEVC 4:4:4, which the chip's decoder cannot do, so macOS decodes it on the processors. It takes 1.2 s, 2 s the first time.
- The first start of an app is slow, because its graphics shaders are compiled then. Later starts take them from a cache, now also in sandboxed apps and System Settings pages.

### Next

1. The GPU core sleeping between pictures: works in three tests, stays off until a longer one has passed.
2. Other resolutions on the USB-C monitor.
3. Less heat: clocks of processor and GPU that follow the work.
4. Colour and exposure of the cameras done properly.
5. Idle states of the processor, then real sleep.
6. Starting macOS without a computer.

## Measured performance

Measured on the tablet on 2026-12-24 (image `meas85-lab`, panel at 165 Hz, no monitor, after the clock policy settled); method, every
figure and the shortcomings are in [docs/performance.md](docs/performance.md). What is counted is every picture the display driver
really received and put on the panel, not an estimate.

- A 580 × 250 point window dragged by a finger: **164.9 pictures a second**, 0.1 % later than 1/120 s, longest gap 12 ms. The same window
  moved by the program: 159.3 a second, 2.8 % late, with 18 to 30 ms gaps at the same moments in every run (cause open).
- Text under a finger, a window opening, a notification leaving: 160 to 165 a second, 0 to 3 % late.
- The weak ones: full screen in and out reaches only 80 to 96 a second with one gap of about 100 ms every time; Mission Control has one
  of 55 ms; a notification coming one of 85 ms; the System Settings and Safari lists under a finger settle at 120 a second (every
  second frame takes two refreshes: the programs' layout time, not the display path).
- Two optimisations tried, freed GPU memory given back on a thread of its own and a larger WindowServer texture pool, changed nothing
  measurable; the pool also doubled WindowServer's memory, so both stay at their defaults.
- The set again with the processor at its highest and the memory clock fixed (round 67): the window and sheet animations lose
  almost all late pictures, text under a finger has none, the lists' late frames drop to a third; but full screen's 115 ms, Mission
  Control's 54 ms and a notification's 85 ms do not move by a millisecond. Those are WindowServer's cost of composing that one frame,
  not a clock ramp. Round 70 tried a boost only under a finger and at the start of an animation (`baldur-cpu-boost=1`): no
  difference, and it turned out the switch had never been registered (the sysctl entry lacked `oid_version`, which the kernel drops silently).
  Round 72, with the switch corrected and the boost counted in force 1494 times, still lands within the spread of the two "as it is" runs:
  the long gaps are not the clocks, and the boost stays off. Next: what WindowServer draws in full screen's long frame.
- A Safari-sized window (1400 x 900 points) drops frames while dragged, on the tablet alone (rounds 71 and 72): 10.7 ms from
  WindowServer's swap to the panel against 3.2 ms for the small window, with the GPU at its top clock (the rounds' rates, 87 and 68 a
  second, were the test's own ceiling, see below). Rounds 74 to 80 took that frame apart: the frosted glass of the test window costs 5 ms of GPU a picture (the same window
  opaque: 5.0 ms from the swap to the panel), the Metal plug-in's commit 0.27 ms, the kernel's cache maintenance a few milliseconds a
  second, the GMEM planner override nothing; WindowServer itself runs at 11 % of a processor and waits. Its main thread sat 26 % of
  its time inside our display driver's swap call, where the processors turned the picture for the upright panel; with the GPU turning it
  behind WindowServer's own work (`baldur-gpu-turn=2`, in the everyday image from day104) every picture reaches the panel 1 ms sooner,
  fewer are late and the kernel's share of a processor while anything moves falls from 37 to 8 %. The large window's "89 a second" of
  rounds 71 to 83 turned out to be the test's own ceiling, found by a review on 2026-12-25 (docs/review-2026-12-25.md): the measuring tool
  moved a 1400-point window on a 1520-point screen, so it had nowhere to go and the same path with no rendering at all gives 89.2. What
  stands: a forced processor boost changes nothing (round 82), mzakamin-hub's newer plug-in series changes nothing (round 83), the GPU
  takes 8 to 9 ms a picture of frosted glass at 1200 MHz (over one refresh of 6.06 ms) and about 4 ms opaque, with the fence wait off
  WindowServer's thread. With the test repaired (round 84) the tablet's own numbers are: an opaque Safari-sized window under a finger holds the
  panel's full 165 a second with no late picture (3.6 ms from the swap to the panel); the frosted-glass one makes 132 to 134 a second,
  bound by the GPU at 7 ms a picture, 3 to 11 % of its pictures later than a 120 Hz refresh. Letting WindowServer's passes use the GPU's
  tile memory (round 85, `nm-force-sysmem=0`) loses on every row, so the system-memory rule stays. The glass frame pass by pass (round 88,
  the newer series' pass profiler with GPU timestamps): 6 to 7.6 ms in 45 to 50 passes, and one full-screen framebuffer-fetch pass is 45 %
  of it (2.7 to 3.6 ms); the opaque frame is 2.5 ms in 37 passes. Only those fetch passes in tile memory (round 91) loses again. On that
  newer series the glass window made only 82 a second with every picture late and the GPU half idle (rounds 86 to 90): its patch 0142
  takes every linear `BGRA` write in WindowServer for a screenshot and waits for the GPU at commit, and this panel takes only plain
  `BGRA` swaps; the 0212 series had already fixed that in its patches 0178 to 0183, which the branch lacks. With the rule off (round
  92), with a local patch that exempts the swapchain (96) or with the 0212 series' own fix (98), and on the 0212 series as it is (97),
  every row equals the series in use, provided the tablet is cool: rounds run back to back reach a battery of 41 °C, the GPU is held
  at 826 to 902 MHz and the glass window falls to 117 to 120 a second (93 to 95). So the newer series gives composition nothing; its
  worth is the compute and hang-rule patches the large programs need. What is left of the glass window's cost is one full-screen pass
  (docs/performance.md, rounds 86 to 98).
  With a 4K monitor attached the small window's finger drag falls from 165 to 139 a second and the large one does not change; on the
  monitor itself the window moves at the monitor's 60 Hz and loses a picture now and then: the copy of a 4K picture takes 3 to 5 ms on
  four threads as on one (bound by the memory path), and a path without any copy is the next piece of work there.
- Against the Gen 4 port [miaoyu114514-coder/Y700-macOS](https://github.com/miaoyu114514-coder/Y700-macOS): they report the same
  program-moved window at 120 Hz going from 43 to 109 FPS (mean). Ours, same test, is 159 at 165 Hz, 165 when a finger drags it. The
  panels run at different rates, so this is not yet the same test under the same conditions; round 69 ran the same
  test with the panel switched to 120 Hz (the kernel log confirms the frame clock): **118.5 pictures a second** moved by the program,
  4 of 473 later than 1/60 s, longest gap 24.9 ms; 120.0 a second dragged by a finger, none later than 1/60 s. At 60 Hz: 59.8 and 60.0.
  Their figure is a mean over the run and ours a count at the display driver, so the two are close to, not exactly, the same measurement.

## Risks and limits

- For the **TB323FU** only. For other models see the projects under [Credits](#credits).
- Needs a bootloader that accepts `fastboot boot`, and root in Android. You will lose data and may brick the tablet. At your own risk.
- **Never** relock the bootloader, and never write `efisp`, `abl` or `xbl` by hand. (The usual way to root this tablet lets the tool LTBox write `efisp`; see step 1 of [docs/from-zero.md](docs/from-zero.md).)
- `ShengUfs` needs a table (`PinnedExtentsTable.h`) that says where the macOS image lies on **your** flash. Another tablet's table makes the driver write into foreign data, so it is not here. Make your own: [docs/from-zero.md](docs/from-zero.md), step 9.
- An image with automatic login holds the password in reversible form. Never share one.

## What is not here

No Apple files, no Lenovo or Qualcomm firmware, no bootable images and no keys, now or later. Take the firmware from your own tablet and macOS from Apple, and check for yourself what Apple's licence and your local law allow.

## Layout

| Path | Content |
| --- | --- |
| `src/UniXNU-baldur/` | The UniXNU board repository: configuration, kernel patches, drivers |
| `src/UniXNU-baldur/package/Baldur*`, `adreno840` | Driver sources; `UPSTREAM` in each folder names origin and licence |
| `patches/ShengUfs.patch` | Changes to the storage driver |
| `tools/` | Scripts that fetch the sources and your tablet's files, build, boot, fetch logs and check images |
| `docs/` | [from-zero.md](docs/from-zero.md): the whole way. [reuse.md](docs/reuse.md): for porters. One page per driver: boot arguments, log lines, what is verified |
| `experiments/` | Kernel patches that are in no image, and tests that run on a Mac |

## Building

The whole way, with every command: [docs/from-zero.md](docs/from-zero.md). It is not a one-click recipe, and nobody has repeated it on a second tablet yet. It needs an Apple silicon Mac with Xcode and about 100 GB of free space.

In short:

1. `bash tools/setup-sources.sh` fetches all sources at the right versions and applies our patches.
2. `bash tools/pull-firmware.sh` copies the firmware and calibration files from your own rooted tablet. It only reads there; `--dry-run` shows the list.
3. You make what cannot be here: macOS's kernel and system image from Apple's restore file, a volume with your account, a place for them on your tablet, and the table that says where that is.
4. `bash tools/build-nm-bundle.sh` builds the Metal plug-in (from [iceland-gpu-userland](https://github.com/mzakamin-hub/iceland-gpu-userland) and [NativeMetal](https://github.com/UniXNU/NativeMetal)).
5. `bash tools/build-m3-image.sh logs/build.log`, then `bash tools/boot-image.sh IMAGE`. The first build makes up serial numbers for your tablet and keeps them in `local/identity`.

Every driver has a boot argument where 0 is off and 1 only looks at the hardware. Start new ones at 1.

## Lessons that may save you time

- C code in an arm64e kernel needs `-mkernel`. Without it function pointers are signed differently, and the first call from C++ panics. `tools/check-pac.py` finds such objects.
- The NativeMetal plug-in gives Metal no device unless a file named `NativeAdrenoMetal.publish` lies beside its bundle. WindowServer then aborts after 30 seconds without saying why.
- The DSP's router (QRTR) stops after ten packets until it gets a RESUME_TX that names the receiving port, not the sender's. The copy of the router code found in several ports names the wrong one.
- ath12k writes the power limit that an access point announces for the whole radio. After that the WCN7860 hears nothing: joined, no address, link lost with reason 4. Give the limit to the link (`package/BaldurWifi/ath12k/0012`, found by the linux-perpetua project).
- An address handed to the display controller looks "not taken" while any other flush of the same path is pending. Do not conclude from one look that it has stopped listening.
- Compare boot UUIDs, not times: without a clock driver every boot starts at the same time.

## Credits

This port stands on other people's work. The full list with licences is in [THIRD_PARTY.md](THIRD_PARTY.md).

UniXNU and UniXNU-sheng, K1ym/UniXNU-wuji, minghangfeng-maker/y700g5-macos (the same tablet), zhangxucheng018/UniXNU-iceland, mzakamin-hub/UniXNU-iceland and iceland-gpu-userland, Nothing1024/y700-gen3-macos, chenyuhao0628/legion-y700-gen4-macos, 5aaee9/tb322fc-unixnu-macos, ixame/wuji, lenzhang/UniXNU-xiaomipad8pro, yzddmr6/onepluspad-2pro-macos, joonhoekim/tb323fu-linux, Project-Silicium/Mu-Silicium.

## License

Our own code is BSD-2-Clause-Patent, see [LICENSE](LICENSE). Files with another notice keep theirs, and patches follow the licence of the project they change. A kernel built with the Wi-Fi driver (or the video decoder) contains GPL-2.0 code together with parts that cannot be combined with it for distribution: build it for yourself, do not pass it on.

Not affiliated with Apple, Lenovo or Qualcomm. macOS is a trademark of Apple Inc.
