# baldur-video: hardware video decoding on the Y700 Gen 5 under macOS

Status 2026-12-24: **H.264, HEVC, VP9 and AV1 work on the tablet** through VideoToolbox, HEVC in 8 and 10 bit and up to 4K: six test clips came out bit for bit
as from software (log 55), at 296 pictures a second in 4K and 618 to 978 below that. 18 test programs pass on the Mac against models. Before that, another port ran
this core with the same firmware file on the same tablet model (MiaM1ku, two pictures of 4K 10-bit HEVC through VideoToolbox; its own status file still
says "debugging"). Package `package/BaldurVideo`, archive `libBaldurVideo.a`, build `scripts/build-baldur-video.py`. `baldur-video` is 0 unless a boot
argument says otherwise.

The code is for H.264, HEVC, VP9 and AV1, up to 16 sessions; what works is said above. Encoding is in the package and switched off; it was corrected on
27 December and has never run ("Video for sandboxed programs and the encoder").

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
| `baldur-video-plugin=0` | leaves out the plug-in for programs in a sandbox (kernel 121; shown when absent) |
| `baldur-video-fix=1` | the corrections of 26 and 27 December from yzddmr6's tree (kernel 124; in the everyday image): last section |
| `baldur-video-fix=2`, `=3` | 2: and the players' surfaces are large enough to be written directly. 3: and a jump in a film keeps its session (kernels 127, 130 and 131, not run yet; kernels up to 126 read both as 1): last section |
| `baldur-lab-video=1` | with `baldur-lab=900`: the test round for all of this, `video_round` in `lab.sh` |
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
- Nothing in user space, except for programs in a sandbox (last point here).
- **A program asks once.** One that asked before the driver started keeps decoding in software until it is started again. As the last of the late
  drivers it starts about 110 s after macOS (`baldur-drivers-late=50` and the pauses of the others); once proven it should start early.
- Programs with a sandbox of their own that does not allow this class (yzddmr6 names Chrome, Firefox and App Store programs) need a plug-in in
  `/System/Library/Video/Plug-Ins`. Kernel 121 has it, not run yet: "Video for sandboxed programs and the encoder".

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
  Seen by the owner on 28 December: on the memory round's image (`mem123b-lab`, `baldur-video-plugin=0`, no `baldur-video-fix=1`) a 180 MB film plays in
  QuickTime Player but freezes when the progress bar is dragged; the log shows `ParavirtualizedVideoDecoder_FinishDelayedFrames` 259 times, so QuickTime
  decoded on the virtual machine's decoder, not ours. The same drag on day109 (plug-in and fix on) works, seen by the owner at 11:25: that image is the
  memory test's, not a fault of the decoder.
- System sleep with an open decoder: the core is off by then if nothing played for 1.5 s; nothing handles a sleep in the middle of a film.
- Protected films (FairPlay) are refused.

## Video for sandboxed programs and the encoder

Status 2026-12-27: **built and tested on the Mac, never run on the tablet.** Item 6, steps b, c and d, of `plan-performance.md`. Kernel 121 and
`images/baldur-m3-video121-lab.img`; what the round must show is in `performance.md`, "The video round".

### Programs in a sandbox

App Store programs and the media processes of Chrome and Firefox may not open the driver. VideoToolbox then asks Apple's `VTDecoderXPCService`. That service may
open the driver, but skips every decoder it calls paravirtualized, ours included, unless one is asked for by name. So there is a small plug-in:

1. `BaldurVideoService.bundle` (`userland/service`, built by `userland/build-service.py`) is listed as an ordinary hardware decoder for the four codecs. Its rating is
   300, below the driver's own 400: a program that may open the driver keeps doing so itself.
2. When the service picks it, it asks for `paravirtualized:org.baldur.sm8750video.decoder.<codec>` and hands that decoder over. If the driver is not there, it says "not found".
3. VideoToolbox takes a plug-in without Apple's signature from `/System/Library/Video/Plug-Ins` only. The boot files put it into `/private/var/ngpu/video`, and the kernel
   shows that directory there, read-only and in addition to Apple's (`patches/xnu-12377/0134`). Only when this start's boot files carry it: a copy that an older image left on
   the Data volume is not shown.

Its list of codecs, profiles and levels is made from the driver's own code at every build, and the build stops if the names differ. The way is yzddmr6's
(`userland/video-service`); olivezane (`0953c30`, `7cc1b91`) has it running on an OPPO Pad with all four codecs and Firefox. There, H.264 went from 35 to 23 % of a core, HEVC from 52
to 23, VP9 from 34 to 24, AV1 from 36 to 24. **Olivezane's first start with it ended in a restart after about 40 s that nobody explained** and that did not come back.

A program that asked for a decoder before the driver was there (about 110 s after macOS) stays with software until it is started again, also through the service.

### HDR films

macOS reads an HDR film's picture through one Metal texture of a private format, 540 (8 bit) or 543 (10 bit). Our Metal plug-in did not know them, gave no texture, and the film stayed
black. `patches/nmhdr/0008` adds both, after olivezane `ef9ea1e`. The order of the channels (red Cr, green Y, blue Cb) was measured on this Mac's Apple GPU, for
8 and 10 bit. The plug-in is `work/nmhdr`: the series in use with this one patch; its shader cache stays valid.

Olivezane found two faults in the driver's handling of picture buffers at the same time: every buffer kept until the session ends, and one refused buffer making all later ones
fail. **Ours has neither**: a buffer is held from the reply that names it until its picture is out, and a refusal ends that session with a line in the log
(`vt: surface N refused to pid ..`).

### The encoder

Read against the Linux driver and against ht94911's `UniXNU-nezha`, a port to a phone with this chip, whose README reports HEVC encoding as tried on the device (it says nothing of H.264).
**As it was, it would hardly have started** (concluded, not seen): the firmware works out how large each buffer must be and refuses to start when one is smaller.

| Fault | Before | Now |
|---|---|---|
| BIN buffer halved, which Linux does only for more than two pipes. We have two | 10.7 MB at 1080p, 42.9 at 4K | 20.8 and 83.1 MB |
| BIN, and COMV for HEVC, worked out from the picture instead of the size rounded up to whole blocks | 1080 lines | 1088 |
| COMV, NON_COMV and LINE below the vendor's values for this chip, as nezha has them | HEVC at 4K: 1.8, 0.46 and 2.13 MB | 8.4, 6.5 and 2.14 MB |
| Bit rate, peak rate and distance of key pictures sent to the output's port | the firmware may ignore them | to the input's port, as Linux does |
| Everything sent at once, then one wait for both starts. Nezha found that this chip's firmware drops a bit rate that comes before the input has started | bit rate possibly lost | input's settings, start, answer, then the output's |

No fault found in: the layout of the buffer message (16 words), the property numbers and types, the stopping order, the levels. B pictures must stay at 0, or this firmware stops.
The host test `tests/enc_host.cpp` now holds the sizes against figures that do not come from this code (Linux's own helpers, and nezha's), checks that everything up to 4096 x 2160 in
10 bit fits the 256 MiB of a session (it does, with nothing to spare), and compares all 38 commands of a start with a list written from Linux: number, port, type, value, order.

Open: the first full-range picture sends new colour information after the start, which the firmware may refuse. Nezha also sends limits for the quantiser; we do not. The 10-bit
sizes have no second source.

Without this encoder macOS has only a very slow one for HEVC: `hevc.vcp` made 4 to 5 pictures a second at 1080p on this Mac.

### The test programs

`baldur-video-test --sandbox` is the comparison above from inside a sandbox that forbids the driver. It enters the sandbox first: a program that has asked VideoToolbox once
keeps the answer, and the result would mean nothing. `baldur-film-test` makes a long film from a short clip (`--long`), encodes with one kind of encoder and no other
(`--encode`), reads two films back with the software decoder and compares every picture (`--compare`), measures watts while a command runs (`--meter`), and tests the HDR formats and
a movie layer (`--layers`). **`avconvert` copies a film that already has the wanted codec and size**, so an HEVC source would pass without any encoder; the
round therefore starts from H.264 and from 4K, and `--compare` calls a copied film a failure. On this Mac all of it passes with Apple's hardware.

## Corrections of 27 December, `baldur-video-fix=1`

Status 2026-12-27: **built (kernel 124) and tested on the Mac, never run on the tablet.** From yzddmr6/onepluspad-2pro-macos, whose driver this one comes from; the patch is
`work/drivers/video/patches/0001-baldur-video-fix.patch`, the commits stand in `UPSTREAM`. Without the word every path is the old one.

| What went wrong | What the word does |
|---|---|
| A program that closed a film while pictures were on their way hung for ever; in Chrome all other films stopped with it, because one thread closes them all | `dinv` (VideoToolbox's "end this session") first completes every frame, waits until the program has taken them, ten seconds at most, and answers then |
| HEIC pictures made of tiles did not decode in hardware | The first message to the program has room for its property list (2048 bytes, 1024 were too few) |
| The first film after a start brings the whole video core up on what is left of the calling program's 16 KiB kernel stack | It happens on a kernel thread of its own |
| A film whose container names another size than the stream was refused | Only the codec has to match |
| An editor's request for a key frame was not seen; HEVC levels below 3.1 and above 5.2 were refused as encoder settings | The right name; all thirteen levels |
| A surface that IOSurface would not lock was written all the same | It is left alone, and the picture reported as failed |
| A session that had ended with an error could take the core with it when it was closed | It closes, the core goes on |

The first of these was reworked after a review by a second model (GPT-6.3 Astra, 27 December): in yzddmr6's form a program that does not answer, answers twice, or drops the session while it waits
could still leave a caller hanging, and a full message queue lost the last pictures. New here: every answer is matched to its own request, the wait has an end, a full queue is tried again for two seconds.
What stays: a program that empties its queue for none of that time hangs itself, as without the word.
`tests/vt_dec_host_session.cpp` has a case for each.

The round: `performance.md`, "The community's fixes of 27 December".

### Two more levels, 28 December: `baldur-video-fix=2` and `=3`

Status 2026-12-28: **tested on the Mac (20 of 20 tests), never run on the tablet.** Both are in kernel 127 as rebuilt on 28 December at 12:12, and in 130 and 131. Kernels 128 and 129, and the first 127 (11:51), have level 3 without its correction (`video-jump/0002`: the count of surfaces, which could stop a film after a damaged picture): do not judge 3 with those. Each level contains the ones below it. Patches and proofs: `work/drivers/video-room/`, `work/drivers/video-jump/`.

| Level | What went wrong | What it does | Proof in the log |
|---|---|---|---|
| 2 (olivezane `96eca05`) | For some sizes CoreVideo gives a surface a little smaller than the decoder's picture, and a processor copies the whole film. Seen here with H.264 at 640x480 (logs 125, 140, 148): 0.24 ms a picture | Asks for the surface with the size the decoder needs | `vt: copy stats ... zc-refused 0 last-refusal none`, no `copy-fallback partial-last-frame`; the `osk-lift-lab` image plays that film by itself |
| 3 (yzddmr6 `32a9fa3`) | After a jump in an HEVC film with open groups of pictures the firmware reports damaged data; the session ended and the film stood still until macOS had a new one | The first picture after the jump starts a new sequence; a damaged one costs one picture | 20 jumps, one `vt: dsta native session` line. Needs a camera's film: none of our six test films has open groups |

## Two fixes from outside, 29 December: the power-off's resets held together, a film's own pictures

The public repository's first pull requests, by simonpham, who runs the port on a Y700 Gen 5 of their own
([pull request 1](https://github.com/juniorWee/y700-gen5-macos/pull/1), [pull request 2](https://github.com/juniorWee/y700-gen5-macos/pull/2); the
checks in work/drivers/video-pr/README.md). Both merged as their commits, in kernel 135 and every kernel after it.

| | What was wrong | What changed | What proved it |
|---|---|---|---|
| The power-off's four resets | At every power-off the driver pulled the four resets (GCC AXI0 and AXI1, the two free-running clocks) for 1 us each, one after the other, as Linux does. Qualcomm's own driver for this chip (`msm_vidc_iris4.c`, `__power_off_iris4_controller`) holds all four together for 400 to 500 us; with 1 us a bridge to the memory's network could stay half reset, which showed only at the next film's first access, and only with a quiet chip (power savings on): the bus stopped, the kernel panicked, the screen stayed black. | `VideoPower.h` `resetWaysSm8850()`: assert AXI1, AXI0, MVS0C free-running, MVS0 free-running, hold `kResetHoldUs` = 400 us, release in reverse; the bring-up model fails any release before 400 us with all four held. | The contributor's count, one decoder start a second with a power-off between: sequential 1 us stopped after 7 to 177 starts, together 1 us about 285, together 400 us never in 300. Here: the Qualcomm sequence read and matched, 21 host tests, and round 184 (`videopr-lab`, kernel 135, the film round, 900 s): 1,628 pictures, none dropped, one power-off with the four reset lines, no panic, no crash file. Not reproduced here: the lab has no quiet-chip round of hundreds of starts. |
| A film's own pictures | `message()` wrote a message's IOSurface numbers into `baldur_video_vtpv_log`, a debugging list shared by every program, and read them back from there: two programs at once gave one the other's numbers, and both counting in one entry could run the copy past `ids[5]` on the kernel's stack. Seen as a film failing to start now and then when several programs play at once. | `Sm8750VideoVTParavirt.cpp`: the numbers are taken from the call into a local array first, the sequence number with an atomic add, the list is only written. New test `vt_user_client_host`: the real file with 8 threads, 320,000 messages; it stopped at once without the change. | The contributor's count, 8 programs each starting `av1-720p60` again and again: 512 starts and 20 failures before, 384 and 0 after. Here: the path read (no lock across clients; the snapshot private; the capture under its own lock; after the change only diagnostics are shared), the test and the round above. |

**Three more the same day, by the same contributor**, all merged as their commits:

- [Pull request 3](https://github.com/juniorWee/y700-gen5-macos/pull/3), with `baldur-video-fix=1` and up: a film whose picture does not come within 5 s is
  closed alone. It used to count as dead firmware and took every other film with it. Firmware that does not answer the film's STOP or CLOSE still does.
- [Pull request 4](https://github.com/juniorWee/y700-gen5-macos/pull/4), tests only: the model checks the order of the four resets, both ways.
- [Pull request 5](https://github.com/juniorWee/y700-gen5-macos/pull/5), tests only: `vt_dec_host_session` waits for the right signal, 147 s before, 8 s here now.

Round 198 (kernel 140, 900 s) had no panic, no crash file and no decoder failure. No film stalled in it, so request 3's new path has run in the host model only.
Safari dropped 1 of 1628 pictures, the first in the film rounds on record; the decoder gave back all 1898 it was given, so the loss came after it. The same image once more (round 202, 900 s): 1628 pictures, none dropped; the one of round 198 stays unexplained.

The contributor also found, in the host model, that `baldur-video-fix=3` covers the film with one missing picture better than their own change would have
(12 of 12 pictures against 11 of 12 with `=1`), so that one was not sent.
