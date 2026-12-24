# baldur-camera: the front and rear camera of the Y700 Gen 5 under macOS

**24 December, build 80, used by hand: Photo Booth shows the camera's picture.** It looks mirrored; the driver turns nothing (register 0x0101 is 0), and Photo
Booth mirrors its preview on every Mac. A saved photo of some text will tell for certain.

Status 2026-12-23: **both sensors work on the tablet.** Each answers with its right number, and their built-in colour bars arrive whole in memory: 88
frames in 3 s from the front one, 84 from the rear one, none damaged. macOS accepted the camera extension. **No program has shown a real picture yet**,
so colours, exposure, direction, focus and the green dot are not judged. Package `package/BaldurCamera`, archive `libBaldurCamera.a`, build `scripts/build-baldur-camera.py`.
Photo Booth closed at once when it was opened by hand (2026-12-23): Core Image compiles its older filters at run time and needs `CIKernelMetalLib.h`,
which the Metal plug-in did not find for it, so the list of effects was empty. `patches/nm/0004-core-image-kernel-headers.patch` (from NativeMetal upstream)
is meant to cure that; not tried again yet.
`baldur-camera` is 0 unless a boot argument says otherwise. The flash is not supported.

## What it does

1. Kernel, level 1: gives each sensor power for some milliseconds, asks it for its number over its own two wires, takes the power away.
2. Kernel, level 2: the service `BaldurCamera`. When a program wants a camera: sensor on, sensor -> CSIPHY -> CSID 0 -> TFE 0 -> memory as raw 10 bit
   pixels, 30 frames a second. No image processor block and no camera firmware takes part. Exposure, gain and the rear lens follow the picture.
3. User space: `BaldurCameraExtension`, a CoreMediaIO camera extension, makes pictures of the raw frames on the CPU and gives macOS two devices,
   "Front Camera" and "Rear Camera" (in Chinese on a Chinese system), the front one first: 1280x720, 1920x1080, 1280x960, 640x480.

| camera | sensor | raw picture | lens |
|---|---|---|---|
| front | GalaxyCore GC08A8 | 3264x2448, RGGB | fixed |
| rear | Samsung S5KJNS | 4080x3072 (2x2 binned), GRBG | motor GT9764, contrast search |

## Privacy

- A sensor has power only while a program shows its picture, and for the question at boot. Program gone, crashed or closed: power off.
- macOS asks for each program ("... would like to access the camera"). The kernel's service opens only for the extension (entitlement).
- **The green dot**: the extension has the same right as macOS's own USB camera assistant to report "camera in use", so macOS should show it. Not
  seen yet: check it in the first round with a program. If it does not appear, nothing else on the screen says that a camera is on.
- Buffers are wiped at every stop. Test rounds log mean values only.
- **`baldur-shots` stores pictures of the panel in flash.** With a camera program open these are pictures of the room: use `baldur-shots=0` then.

## Boot arguments

| argument | effect |
|---|---|
| `baldur-camera=0` or absent | nothing: no thread, no log |
| `baldur-camera=1` | asks both sensors who they are, then off. The camera's clocks and power domains are not touched |
| `baldur-camera=2` | works |
| `baldur-camera-which=1/2/3` | front, rear, both (3) |
| `baldur-camera-test=1/2/3` | at boot three seconds of the sensor's colour bars; mean values in the log |
| `baldur-camera-live=1` | that test with real frames; brightness and contrast in the log, no picture kept |
| `baldur-camera-pattern=1` | programs get colour bars |
| `baldur-camera-stop=1..12` | a start ends after this step and is undone |
| `baldur-camera-mains=60/0` | exposure times for 60 Hz lamps, or any (default 50) |
| `baldur-camera-turn=0/2` | not turned, or turned by 180 degrees, if the calculated way is wrong |
| `baldur-camera-focus=0` | the rear lens rests |
| `baldur-camera-bus=1` | also asks for MM0 and SH1, if frames arrive torn |

## What the log shows

Lines begin with `BALDUR Camera:`. During the first start of each camera every risky step writes `next: N ...` to flash first: **if the machine stops,
the last one names the step.** Later starts log only a summary and what goes wrong.

| last line, or line | meaning |
|---|---|
| `... does not answer on its bus` with `clock high, data high` | supplies are there, sensor is silent: reset, clock or address |
| the same with `LOW` | I2C pull-ups without power, or a stuck line |
| `supply ... NOT GOOD` / `NOT switched on` | the power controller refused, or gave another voltage |
| `next: 1` ... `next: 4` | the bus vote or the camera's power domain |
| `PLL... does not lock`, `clock ... stays off` | clock controller values |
| `next: 9` | first access to CSID, TFE, PHY |
| `next: 11`, `next: 13` | the camera's way to memory |
| `no frame ... starts 0, receiver 00000000` | nothing arrives: PHY supply, lanes, settle count, or the sensor does not send |
| `no frame ... starts 0, receiver` not 0 | something arrives, damaged: settle count, link rate, PHY |
| `no frame ... starts N, ends N` | frames arrive, nothing is stored: write master, bus |
| `SMMU: the camera was refused ...` | wrong address or entry |
| `N not whole` in the summary | bus too slow: `baldur-camera-bus=1` |

## Board differences

Lines: `hwinfo/live.dts`.

| what | iceland | ours | where |
|---|---|---|---|
| front sensor | own, I2C on QUP2 SE1, GPIO 4/5 | GC08A8, 0x31, GPIO 115/116 | `qcom,cam-sensor1`, 27675 |
| rear sensor | own | S5KJNS, 0x56, GPIO 109/110; lens 0x0c | `qcom,cam-sensor0`, 27430 |
| reset pins | PMH0110-G 13, 14 | PMH0110-I 12 (front), 11 (rear) | 27657, 27411 |
| sensor clock pads | PMK8850 1, 2 | PMK8850 8 (front), 1 (rear) | 10095 |
| front supplies | L2F 1.8, L1F 1.2, L14B 2.8 V | L10B 1.8, L18B 1.304, L16B 2.904 V | 8156, 8306, 8270 |
| rear supplies | | L10B 1.8, L11B 1.072, L7B 2.848, L6B 2.8 V | 8156, 8174, 8102, 8084 |
| PHY | CSIPHY 5, 0x952d000 | CSIPHY 2, 0x9527000 (front); 3, 0x9529000 (rear) | 27213, 27239 |
| PHY supply | L3I 0.9 V | L3D 0.88 V (front), L3I 0.88 V (rear), L1D 1.2 V | 8442, 8754, 8382 |
| CAMCC, CSID 0, TFE 0, stream | 0x956d000, 0x9253000, 0x9151000, 0x1c00 | the same | 9493, 28673, 28696, 27727 |

## Files

No firmware. Two private inputs are read at build time from `ref/joonhoekim_tb323fu-linux` (or `BALDUR_CAMERA_LINUX`):

- `kernel/patches/0045-*S5KJNS*.patch`: the sensors' registers, into `build/baldur-camera/BaldurCameraTables.h`. Without it: level 1 only, no pictures.
- `userspace/platform/libcamera/ipa-patched/softisp/{gc08a8,s5kjns}.yaml`: colours, lens shading. Without them (or without Python's yaml module, which the lab's venv has): pale colours, dark corners.

In macOS:

- `/Library/Application Support/UniXNU/Camera/BaldurCameraExtension.systemextension` (ad-hoc signed; its CDHash must be in the image's trust list)
- `/Library/LaunchDaemons/org.baldur.camera.extension.plist`

This is how macOS starts its own USB camera assistant: no System Settings approval, no activation. Nothing goes into the privacy database; macOS asks.

## Shared with other drivers

- RPMh request slot 0: BaldurVideo, BaldurSd and the cameras take turns by `sm8750_rpmh_drv2_owner`. The USB driver uses it once at its start, without.
- Multimedia bus MM1, MXC, MMCX: BaldurVideo and the cameras keep book in `sm8750_mm_votes`. Anyone else who switches MM1 off stops the machine.
- L11B is the panel's supply too: never switched off. L3I also feeds PCIe (Wi-Fi) and USB 3: switched on if off, never off.
- SMMU: one free entry and one free context bank, given back at every stop.
- 60 MB of memory from the first use on.

## Not known until it has run

- L3I and L1D must give the PHYs full current (mode 7). The camera asks for it at each start; the Wi-Fi driver asks for mode 5 when PCIe comes up, and
  the later word counts. If Wi-Fi restarts while a camera runs, the picture may break until the camera is started again.
- The settle counts (31 front, 29 rear) are calculated by Linux's formula, not measured under macOS.
- How much CPU it takes. On this Mac one picture costs 14 ms (front, 720p) to 29 ms (rear, 1080p) of one processor. The tablet is slower; the
  extension spreads the work over six strips. The kernel also cleans 10 to 15 MB of cache for each frame.
- Turned upright only for landscape. In portrait the picture lies on its side.
- White balance is an estimate from what looks grey in the picture; colours will be plain, not Android's.
- System sleep with a camera on is not handled.
