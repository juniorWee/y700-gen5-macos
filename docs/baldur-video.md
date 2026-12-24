# baldur-video: hardware video decoding on the Y700 Gen 5 under macOS

Status 2026-12-24: **H.264, HEVC, VP9 and AV1 work on the tablet** through VideoToolbox, HEVC in 8 and 10 bit and up to 4K: six test clips came out bit for bit
as from software (log 55), at 296 pictures a second in 4K and 618 to 978 below that. 18 test programs pass on the Mac against models. Before that, another port ran
this core with the same firmware file on the same tablet model (MiaM1ku, two pictures of 4K 10-bit HEVC through VideoToolbox; its own status file still
says "debugging"). Package `package/BaldurVideo`, archive `libBaldurVideo.a`, build `scripts/build-baldur-video.py`. `baldur-video` is 0 unless a boot
argument says otherwise.

The code is for H.264, HEVC, VP9 and AV1, up to 16 sessions; what works is said above. Encoding is in the package and switched off.

## Where it comes from, and the licence

Base: yzddmr6/onepluspad-2pro-macos (SM8750, the mature version). On top: MiaM1ku's SM8850 changes. MiaM1ku's tree alone is an older state of the same
driver, without the later fixes for seeking, direct output and session handling; iceland's has GPL parts and no sign of having run. Details: `UPSTREAM`.
BSD-2-Clause-Patent, the TrustZone client MIT, and **`VideoGeometry.h` is GPL-2.0-only** (Linux's buffer sizes): matters if a kernel is passed on.

## Boot arguments

| argument | effect |
|---|---|
| `baldur-video=0` or absent | nothing: no thread, no log |
| `baldur-video=1` | looks: clocks, the core if it is on already, the SMMU's entries. Loads only |
| `baldur-video=2` | gives VideoToolbox the decoder; the hardware stays off until a program opens it |
| `baldur-video-step=2..5` | with `=2`, once before that: 2 power on and off; 3 + firmware; 4 + handshake, SMMU, sleep and wake; 5 + one built-in H.264 picture checked by SHA-256. A failure is logged and VideoToolbox is not told |
| `baldur-video-vt=0` | ready but not given to VideoToolbox; `sysctl kern.baldur_video_vt=1` does it later |
| `baldur-video-idle-ms=1500` | sleep this long after the last picture |
| `baldur-video-enc=1` | offers the encoders too (untested here) |
| `baldur-video-delay=<s>`, `-cycles`, `-hold-ms`, `-resumes`, `-stop`, `-mmcx-floor`, `-cc`, `-smmu`, `-carveout`, `-repeat`, `-samples` | upstream's; also as `sm8750-video-...` |

## Firmware

`vpu40_2v.mbn`, from the tablet's `/vendor/firmware` (2474696 bytes, SHA-256 `2e6f3df0...b5ce44`), private in `local/video-fw`. The build script puts it
into the archive, as Wi-Fi's; TrustZone checks its signature. Without it the driver reads `/Library/Firmware/BaldurVideo/vpu40_2v.mbn`. The archive and
`build/baldur-video` therefore hold Lenovo's file: not for passing on. `vpu40_2v_v1.mbn` is for the first chip revision and not used.

## How VideoToolbox finds it

On a virtual Mac, VideoToolbox looks for the IOKit class `AppleVideoToolboxParavirtualizationDriver`, opens it (type 0) and sends requests as messages.
The driver provides that class. What this needs:

- `kern.hv_vmm_present` = 1, for sandboxed programs: Apple's sandbox rules open this class only on a virtual Mac. The kernel says 1 here.
  VideoToolbox itself does not read it. `vmm-hide` hides it only from the daemons it lists, and does not touch the sandbox's own check.
- `com.apple.iokit.IOSurface` as prelink root: in `board.toml` already. No other Apple kext, no patch.
- Nothing in user space.
- **A program asks once.** One that asked before the driver started keeps decoding in software until it is started again. As the last of the late
  drivers it starts about 110 s after macOS (`baldur-drivers-late=50` and the pauses of the others); once proven it should start early.
- Programs with a sandbox of their own that does not allow this class (yzddmr6 names Chrome, Firefox and App Store programs) need a plug-in in
  `/System/Library/Video/Plug-Ins` (yzddmr6 `userland/video-service`). Not taken over.

## Power

Off until the first decoder. On: MXC and MMCX by need (never below 384, what the display asked for at boot), the multimedia bus MM1, GCC's video branches,
VIDEO_CC with four PLLs and five domains. 1.5 s after the last picture, also with a paused player: firmware asleep, everything off, MM1 off, MXC/MMCX back
at the display's level. No DDR bandwidth is ever voted; that keeps the promise about DDR and is a risk for 4K at 60 pictures a second.

## Board differences

Lines: `hwinfo/live.dts`. "Base" is SM8750.

| what | base | ours | where |
|---|---|---|---|
| core | 0xaa00000, VPU 3.5, 4 pipes | **0x2000000**, 0xf0000 bytes, VPU 4.0, **2 pipes** | 38957 |
| interrupt | SPI 174 | the same (INTID 206), level | 38968 |
| VIDEO_CC | 0xaaf0000 | **0x20f0000**, 4 PLLs, 5 domains (controller, codec, vpp0, vpp1, apv) | 9572, `power-domain-names` 38957 ff. |
| GCC AXI1, XO | 0x32028, 0x32038 | **0x3202c, 0x32040** | not in live.dts: Linux gcc-kaanapali |
| streams, not secure | 0x1940, 0x1947 | **0x1940, 0x1943, 0x1944, 0x1a20**, no mask, coherent | 38987, 38998 |
| SMMU ACTLR | | 0x103 for them | 25776 |
| firmware memory | 0x9c300000 | **0x9a600000**, 8 MiB | 562 |
| RPMh | DRV 2 at 0x16520000 | DRV 2 at **0x18920000**, version 4 (read by the Wi-Fi driver) | 7700, 7710 |
| rails, command database | mxc, mmcx; 0x81c60000 | the same | 7846, 7880; 423 |
| firmware | vpu35_4v | vpu40_2v, PAS 9 | |

## What the log shows

Lines begin with `BALDUR Video:`. Each `stage N:` line of the first bring-ups is on flash before the stage starts: **if the machine stops, the last one
names the step.** Good:

    start: baldur-video=2 step=5 ... firmware-in-kernel 2474696 bytes ...
    summary: ...                                         (what was on before)
    step 5: writes start here ...
    stage N: ...                                         (rails, clocks, domains, firmware, SMMU, handshake, picture, off)
    smc: ...: ok (...)                                   (TrustZone)
    step 5 ok: V4 ok: kernel AVC decoded 1 checksum PASS ...
    step 5: ... power off, memory freed
    VideoToolbox service published (0) ...
    vt user client opened by pid N                       (a program asks)
    core up for the first session: V5 native core ready ...
    vt: worker close session ... status 0 ... / vt: copy stats session ... zc-frames N ...
    idle: asleep, power and votes off, sessions kept N

Bad: `FAILED at stage N: <why>` with `failure raw:` lines (the registers, only of blocks that have power); `step FAILED`; `rpmh: FAILED`;
`core FAILED: ... out of service`. After a failure that ended with everything off, the next decoder tries again, three times a boot. Otherwise programs
get "not available now" and decode in software. `ioreg -c BaldurVideo -r -l` has `baldur-video-stats`, `-bringup`, `-diag`, `-first-error`.

## Test without a person

`package/BaldurVideo/userland/build.py --out DIR` adds `bin/baldur-video-test` and four clips (4 MB; drawn and encoded on the Mac: H.264 720p, HEVC 1080p,
HEVC 10-bit 1080p and 4K, 60 pictures each). The program asks for the hardware decoder and compares every sample with macOS's software decoder. Per clip:
all pictures, speed, a pause of 3 s in the middle (sleep and wake), two sessions at once, a start from the second key picture. Last line:
`video test: all ok`. On the Mac all of it passes with the Mac's own decoder. `tests/run.sh` also sends the clips through this driver's parsers.
VP9 and AV1: macOS has no encoder for them, so a Chromium browser makes the clips (`userland/make-clips/`: `get.py` serves `make.html`, `pack.py` writes the `.clip` files). They bring
the browser's check sum of every picture along; on a Mac with an M3 its own hardware decoder gives the same pictures.

Order: 1. `baldur-video=2 baldur-video-step=5` with the test in `lab.sh`. 2. the same without `step`. 3. a film in QuickTime Player, by hand: seek, pause,
full screen, sleep.

## Not verified

- All of it on the tablet. TrustZone accepting PAS 9 from this kernel, the SMMU under Gunyah with four streams, the interrupt, the clock plan.
- That slot 0 of the RPMh interface is free enough: USB uses it once at its start without the shared word; the driver waits 100 ms for it.
- 4K at 60 pictures a second without a DDR vote. VP9 and AV1 on this core. More than two sessions. Sandboxed programs, Safari and QuickTime Player.
- System sleep with an open decoder: the core is off by then if nothing played for 1.5 s; nothing handles a sleep in the middle of a film.
- Protected films (FairPlay) are refused.
