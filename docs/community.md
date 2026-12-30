# What the other ports did: a running list

Read on the dates given, from the public repositories only. "Here" means this port (Y700 Gen 5, TB323FU, SM8850). The judgement says whether it is worth
taking over, not that it was.

## 2026-12-24

| Repository | What is new | Here |
|---|---|---|
| MiaM1ku/Y700-5th-Gen-macOS v0.2.5 (same tablet) | USB-C DisplayPort unplug and replug recovery in the order of the stock `msm_drm.ko` (AHB software reset, RCG parked on TCXO before the clock gate, lane parking, DPCD 0x600 wake, TPS4 → TPS3 → TPS2 fallback, swap queue drained and the vertical blank restarted on reconnect); "Open Anyway" by setting the ACM credential's SUID to any; OpenGL 3D over Metal with a GL surface broker in the kernel | The replug order is worth comparing with `BaldurDp/UPSTREAM` (part of it is already in; the rest once the owner reports a replug that fails). The ACM fix is an alternative to `baldur-securetoken=1`, still to be tried. OpenGL: ours renders 2D already; 3D (`BaldurGlSurface`) later |
| mzakamin-hub iceland-gpu-userland `test/a840-driver3` | NativeMetal patches 0195 to 0212: long AIR names, sandboxed shader store, LRZ hazard rule, single-level compressed copy, **per-draw CPU reduction**, parallel shader compilation (`nm-par`, off by default), shader packs | The next batch to rebase `patches/nm212` on. The per-draw cost matters for the window drag (a Safari-sized window composes at 87 pictures a second here, see performance.md) |
| yzddmr6/onepluspad-2pro-macos v0.15.0 "TurnipMetal" (SM8750) | Metal on Mesa's Turnip and ir3 instead of NativeMetal's own layer: scrolling 84 → 115 fps, idle power 3.9 → 3.1 W, no WindowServer crash after login; slot A marked successful (no more "stops in fastboot every 7th boot"); touch firmware reload after screen-on 2.2 → 0.6 s; speakers follow rotation | The idle power figure is the one to beat here (5.9 W on round 70's idle desktop). A Turnip route for the A840 would need Mesa's a840 bits (mzakamin's `ci/mesa-a840`); not before the heat test says where the power goes |
| yzddmr6 PR 583 (open) | Lit-panel 144/120/90 Hz switching with the DSI double-buffered timing latch and `get_block(0x41)` so WindowServer keeps the mode after wake; 144 Hz costs +4.5 % on a static desktop | Our 60/120/165 switching works without it; the +4.5 % is a hint that 165 Hz at idle is a small part of our 5.9 W |
| yzddmr6 PR 533 (open) | A second DPU pipeline (CTL1, LM4, DMA0, INTF0) for an external display, processors copy the picture, A/B flip at the frame boundary | The same design as `BaldurDpDisplay.cpp`; nothing to take |
| yzddmr6 (power commits) | Fast-charge session follows the cell temperature, not the shell thermistor beside the PMIC | Pattern for `BaldurBattery.cpp` if fast charge ever flaps |
| chenyuhao0628/legion-y700-gen4-macos toolkit 1 and 2 (Gen 4) | Hardware cursor as one DMA4 pipe staged on both mixers of the pair ("fixes right-half underruns and post-rotation flicker"); WCD9395 dual microphones; FSA4480 DP orientation probe; both cameras; an on-device ESP updater with rollback | The cursor finding is the first lead for the flickering block in the panel's corner while a monitor is attached: a DMA pipe the monitor path takes may still be staged on the panel's mixers (to be checked with the real monitor's log). Dual microphones and FSA4480 later |
| Nothing1024/y700-gen3-macos | Lock-screen typing with an entitled, trust-cached IOHIDUserDevice keyboard; CGEvent modifier latch fix | Ours uses macOS's own Accessibility Keyboard instead (confirmed); nothing needed |
| minghangfeng-maker/y700g5-macos (same tablet) | Live kernel message buffer over USB CDC | Would give the storage start lines the ring buffer loses; later |
| UniXNU/UniXNU PR 427, 429 | Charge-limit bridge for macOS 27's own setting; local accounts seeded with SecureToken tags | 427 pairs with `debug.baldur_charge_limit`; 429 only if passwords cannot be changed |
| UniXNU/UniXNU-sheng PR 291, 294 | Drain MMIO readers before gating display clocks in standby; charge-thermal to charge-only before sleep | Both for the sleep work, not before |
| mzakamin-hub UniXNU-iceland (SM8850) | Kernel c6-721: DPU, CPU, ath12k, battery, USB and DP driver refreshes, `iceram_more=1` (+425 MiB usable), 17.85 s to a picture | Diff the driver deltas against ours when the heat and drag work is done |

Nothing new since the last look: UniXNU/ShengUfs, K1ym/UniXNU-wuji, lenzhang/UniXNU-xiaomipad8pro, zhangxucheng018/UniXNU-iceland, joonhoekim/tb323fu-linux, miaoyu114514-coder/Y700-macOS.

## 2026-12-25

A deeper read than the day before; what follows from it is in `review-2026-12-25.md`. Figures are the authors' own. One correction: the branch
`ci/mesa-a840` named above does not exist, only `nm-a840-mesaup`, a build variant of 7 December.

| Repository | What is new | Here |
|---|---|---|
| yzddmr6/onepluspad-2pro-macos v0.15.0, how it works | TurnipMetal is Mesa's Turnip linked in as a library, with a reader for Apple's shader format in front of ir3. The 84 → 115 fps is against their own older translation layer; NativeMetal's port on that chip scrolled at 67 to 73, and window drags were equal (about 112). The 3.9 → 3.1 W came from memory votes by need (`e3ed9db`) and Wi-Fi, USB and button drivers on interrupts instead of polling | Mesa's Turnip knows the A840; the Metal layer and its kernel part have only run on the A830. Cost and gain of a port: end of the review. The memory votes and the end of polling are the pattern for our idle power |
| yzddmr6, GPU clock and hang limit | `A830Governor.h`: the clock follows the busy share and the cycles of a picture against its deadline (light pictures at 342 instead of 1100 MHz, still 120 fps). Issue 527: Lightroom Classic's import caused 147 GPU restarts in 7 minutes, because Core ML jobs of 0.65 to 0.71 s met a limit of 0.5 s; v0.15.0 waits 10 s | Our driver has the same rule (`NativeAdrenoSubmit.cpp`, `hangCheck`): take the longer limit before any large program is tried. The clock rule after the heat test |
| yzddmr6 `dev` (24 December) | Two hardware rings with preemption, the desktop on its own (`36ccd54`, `19c12ee`; it had waited up to 179 ms behind other jobs); an external display without a copy, "we have not had a real display on it yet"; blur shaders with `texture.read` 70 → 572 pictures a second (`eb3a33f`). PR 583 is in, PR 533 was closed for the way without a copy | The rings decide whether Photoshop or Resolve make the desktop stutter. Our GPU turn refuses to run with preemption and must be changed first |
| chenyuhao0628/legion-y700-gen4-macos toolkit 3 (Gen 4) | The panel without a copy: an upright framebuffer, WindowServer rotates, the controller scans its surface; 5,046 of 5,046 flips compressed, no underruns (`c50b182`, `ddafbe0`). The monitor without a copy: 2560 x 1440 at 60 Hz, 1,383 of 1,383 pictures compressed (`7cbb759`), one mixer, so no 4K. GPU off between frames: idle 4.26 → 3.06 W; 6 MiB of system cache for the GPU. `0c58a09`: UFS WriteBooster, 2.10 to 2.35 GB/s written in sequence; touch read by DMA, 1,058 → 219 us | The two largest ideas of this look. Both need our display controller's SMMU tables; `baldur-rotate=0` can measure the rotated composition first |
| miaoyu114514-coder/Y700-macOS (Gen 4) | TurnipMetal 0.15.0 and flips on that board: a 580 x 250 point window at 120 Hz 43.0 → 109.3 → 119.5 fps, no copies; macOS showed 60 Hz while the panel ran at 120 until the timing was published first | Same desktop as ours (1520 x 952 at 2x). Our small window already keeps up at 165 Hz |
| MiaM1ku/Y700-5th-Gen-macOS after v0.2.5 (same tablet) | `768d90d`: heat limits raised (full speed to 90 °C, board from 48 °C), copies ordered behind the panel's beam, fewer idle polls; "Built and host-tested only; not yet verified". `9835c25`: sleep by the power key on by default. `f2932c0`: the rotation helper woke 1,000 times a second in landscape. Its Metal plug-in is built on Turnip under the older translation layer, with a patch for the A840 (`userland/turnip/patches/0055`) | The cheapest way to try Turnip on this tablet. The limits not before our own heat test. The beam order only if tearing is seen. Sleep: compare when ours is taken up |
| mzakamin-hub/UniXNU-iceland (SM8850), read in full | A picture waits for the job that was newest at its swap (`icefence_own`; "91.6 % of cinst16's late frames waited for work sent AFTER the swap"); the clock rests between slow pictures (`icesw_run`; the problem cost 6.07 against 4.36 W); the monitor's pipe reads WindowServer's surface (`icedpo_direct`, no dock result yet); `iceram_more` takes four ranges the boot loader withholds | The fence rule is small and fits our display path. `icedpo_direct` is the source for our chip's SMMU windows. The memory addresses are their tablet's: only the method |
| mzakamin-hub/iceland-gpu-userland | Nothing past patch 0212. Four patches of branch `nm-a840-p3` never entered the series: `nm-fbf-elide` (fewer drains in glass passes; 4 → 1 in its host test), `nm-gmem-bw` (tiles or system memory by bandwidth), `nm-lrz12`, `nm-heap-t63`; all off by default, no figures | The first two bear on frosted glass. They only matter with `nm-force-sysmem=0`, which round 83 did not set |
| UniXNU/NativeMetal, open pull requests | 108: compute kernels with SIMD-group operations give wrong results silently, because Apple's libraries expect 32 lanes; 121: `simdgroup_matrix` arithmetic; 122: a kernel that ends the whole program; 118: crash on closing in Weather and others; 117: Safari's shader cache is lost at each start. Issue 101: Photoshop 2027 uses the GPU (A740), Camera Raw 19 refuses it | 108, 121, 122 and 118 belong in our plug-in before Photoshop or Resolve are judged. 117: check whether patch 0196 covers it |
| UniXNU/NativeMetal, main | WindowServer's third drawable is on by default (111); video planes converted on the GPU (129); then main was set back to `349bfcf` (131) | We have the third drawable (patch 0006). Do not follow main until it settles |
| UniXNU/UniXNU `4a9aab7` | Eight kernel patches made general: among them the 8 GiB shared region and the priority of swap-ins, and new ones against a null jetsam thread and for libdispatch's workloop probes | The first two are in our profile. The new ones with the next kernel update |
| UniXNU/UniXNU PR 436, UniXNU-sheng PR 308 | WindowServer's layers given to the display controller (4 layers). It froze macOS and was taken out; the fix is open | Wait for a result on hardware |
| breezeczz/UniXNU-caihong (SM8650, new on this list) | Opaque window at 144 Hz: 139.6 fps; the clock raised within 50 us of a submit; a cache flush for pages that become write-combined | The flush is in our `patches/xnu-12377/0012` already |
| deanu/NativeMetal-A830, chashaochang/NativeMetal-Adreno830 (new) | Large uncompressed glass passes in system memory instead of 22 tile loads and stores, small or compressed ones in tiles: Weather 38.7 → 6.8 ms a picture (`5f85b3c`); import of a mapped surface without the lock 1,088 → 97 us | The rule to use if `nm-force-sysmem=0` alone loses: ours is all or nothing |
| ndq2002-source/onepluspad-2pro-macos (new) | A monitor without a copy at 1080p60 and 4K at 30 Hz with two mixers | To read when our monitor path goes to 4K |
| Nothing1024/y700-gen3-macos, minghangfeng-maker/y700g5-macos, zhangxucheng018/UniXNU-iceland | Memory window back to 12.00 GiB (Gen 3), clock steps by touch; USB host and larger GPU pool; an opt-in keyboard cover (PR 2) | Nothing needed |
| K1ym/uefi-wuji, buhuisi/UniXNU-baldur, ainexur68/y700-macos, Xianbei233/omarchy-y700-gen5 (all Gen 5) | UEFI for the sister model TB324ZC; iPadOS on the TB323FU; boot diagnostics, no desktop yet; an Arch Linux desktop | Nothing to take |

Not found anywhere: DaVinci Resolve, Final Cut or Premiere results, a sustained-load temperature curve for the Gen 5, the cost of a composition
that WindowServer rotates.

Nothing new since the last look: UniXNU/ShengUfs, K1ym/UniXNU-wuji (its new macOS repository is empty), lenzhang/UniXNU-xiaomipad8pro,
joonhoekim/tb323fu-linux (documents and DisplayPort patches for Linux only).

## What is new, 2026-12-26

Every repository named above and in `review-2026-12-25.md`, fetched on 25 December 2026 between 23:35 and 23:50 (+08) and compared with what those pages
record. Nothing here has run on our tablet; figures are the authors' own, on their tablets. "Here" was looked up in our kernel patches
(`src/UniXNU-baldur/patches/xnu-12377`), our packages and the three plug-in series. Effort: small is a boot word, a changed rule or one patch; medium a
patch to carry over and test; large new driver code. What follows for performance, in order, is in `plan-performance.md`.

**Worth taking first:**

1. The system cache switched on for processors and GPU (yzddmr6 `13545f4`, `e85bb83`, `293672d`).
2. The shader compiler's fetch order (yzddmr6 `511603d`): one Mesa patch, applies unchanged to both of our newer trees.
3. SIMD groups of 32 lanes and the check for impossible work groups, now made for the A840 (mzakamin-hub 0213 and 0214).
4. A hang rule that sees whether the GPU is shading (counhopig `ffa618c`, with yzddmr6's 10 s).
5. Hardware video for programs in a sandbox (olivezane `0953c30`, `7cc1b91`) and HDR films (`ef9ea1e`).

### yzddmr6/onepluspad-2pro-macos (SM8750, A830), v0.16.0 (`99d7077`), `dev` at `e8425f3`

| What it does | Here | Effort | Risk |
|---|---|---|---|
| **Take first.** `13545f4`, `e85bb83`: the kernel activates the system cache's slices for the processors, the SMMUs and the GPU before the audio DSP starts; `293672d`: the driver tags the GPU's traffic. GPU writes to shared buffers 14.3 → 23.1 GB/s, reads 43.9 → 48.6, a partial redraw 0.13 → 0.07 ms; "Blurs, scrolling and video show no difference" | No. Nothing here activates a slice; we only vote for the cache's clock (`docs/baldur-memory-clock.md`) | Medium | A write the firmware refuses resets the tablet at the start (RAM boot only); on the Pad 4, our chip, two of the three register views abort under Gunyah |
| **Take first.** `511603d` (Mesa patch 0022): ir3 no longer fills the registers before the first texture fetch: a blur of 243 samples 26 → 0.39 ms, 129 samples 6.0 → 0.25 ms | No. `patch --dry-run` applies it cleanly to the Mesa trees of 0212 and of `nm-a840-p3`; not compiled | Small | Every shader is compiled anew; a wrong order shows as wrong pictures |
| `35d51dd`, `a8333dc`, `475653f`: memory votes by the work, also for storage: STREAM triad 34.7 → 43.2 GB/s, sequential read 1.9 → 2.8 GB/s, random reads up to 14,300 a second | Processors: `baldur-mem=2`, whose bandwidth counter is wrongly refused (see the plan). Storage: 2,050 MB/s in sequence, no vote of its own | Small | More power |
| `36ccd54`, `19c12ee`, `5da7f91`, `36f58d4`, `4ed267b`, `bcaafbf`, `f99b986`, `2fadf21`, `73bc7f8`: two hardware rings with preemption, now released: beside compute jobs of 100 ms a 120 Hz animation goes from 10 to 113-120 pictures a second | No: one ring in use, and our GPU turn refuses preemption (`BaldurGpuTurn.inc:110`) | Large | High: a new way to hang |
| `503fbf4`: structures with cleared padding stay in registers: GPUI programs 240 → 0.3 ms | Not checked in our reader of Apple's shaders | Medium | Low |
| `ed6fe82`: a kernel with barriers is compiled for its real group size: Vision's face network 1.62 s → 19 ms | Mostly: a kernel that spills is compiled again for the size it is dispatched with (`_specializedPipelineForThreadsPerThreadgroup`, in all our series), four sizes at most; a group of 1,024 gains nothing by it | Small to test | Low |
| `eb3a33f`: texture reads no longer marked as divergent, 70 → 572 pictures a second | Not our fault: `ir3_pipeline.cpp:657-730` marks only divergent handles | None | None |
| `6ea5f11`, `b1485f8`, `b2f188d`, `b228ddb`, `501af63`: an index in argument buffers and other compiler corrections | Not compared one by one | Medium | Low |
| `3c48226`, `9d17169`: OpenGL and OpenCL through macOS's own renderer, 2.9 → 410 pictures a second | OpenGL: the same way, runs on the Adreno (`docs/baldur-opengl.md`). OpenCL: not looked at | Small to look | Low |
| `a81cf47`, `7d75086`: the external display without a copy, 4K60 and 1440p144, sound included; PR 644 (5K60) is a draft | We copy each picture (2.9 to 3.7 ms at 4K) | Large | Medium: the monitor only |
| `37de7dc`: 15.26 GiB for macOS | 12.98 GiB | Medium | High: a wrong range corrupts memory |
| `32a9fa3` seeking in films; `c0db519`, `afa7904`, `7097223` a processor lost at one start in fifty; `d98fc4b` the GPU named as Apple's for Unreal; `5b9963c` macOS 27.3.1 | Seeking: ported on 28 December (`baldur-video-fix=3`). Lost processor: not seen here. We are on 27.3 | Small each | Low |
| Issues: 645 Camera Raw's denoise stops at 10 % on 0.15.0; 655 pen pressure; 657 a lock-up after the GPU slept, on battery; 364 the clock read by a trap, 170 → 40 ns; 363, PR 606 refresh rate by content; 563, PR 571 the pointer as a layer of its own | 364: no such patch found here. The pointer is drawn by macOS | Small to medium | 657 speaks for leaving the GPU's sleep off |

### mzakamin-hub (SM8850, our chip)

| What it does | Here | Effort | Risk |
|---|---|---|---|
| **Take first.** iceland-gpu-userland, branch `test/a840-driver3` (`9c4cf0e`): patch 0213 refuses work groups that can never run (NativeMetal PR 122, `e10fa26`), 0214 gives compute kernels virtual SIMD groups of 32 lanes (PR 108). Without it such kernels give wrong results silently | No. They go on top of 0212, which we have | Small to add, medium to test | SIMD operations cost two to four times |
| UniXNU-iceland installs 7.23 to 7.25 (`344ad12`, `d3c5e5f`, `80bcca2`, `ef0082b`, `c7a270c`, `48d8ed9`, `3d4dc45`): `icedpu_ubwc=1`, the panel scans WindowServer's compressed surface on display controller 13.0 with UBWC 6.0, "0 errors" | No. The first source for our controller; the panel here gets plain BGRA and a turn | Large | High: SMMU tables, black panel |
| `icedpo_direct=1` built in: the monitor's pipe reads WindowServer's own surface. Still no dock result | No | Large | Medium |
| GICv3 storm guard: an interrupt that never ends is switched off instead of eating a core | Only in two of our drivers | Small | Low |
| `sched-daemon-ecore`: background services on the small cores | No | Small | A service that the screen waits for gets slower |
| Touch: FIFO corrected, bus at 8 MHz, moves combined | Ours polls the interrupt bit, 8 ms at most with a finger down | Small | Low |
| OpenGL surface through the AGX interface (`IcelandGlSurface.h`), IOServicePM, battery messages once only, FastRPC without a lock, the Pogo keyboard | OpenGL works here without it. The others do not apply or are not needed | - | - |

### The Y700 ports

| Repository | What is new | Here | Effort | Risk |
|---|---|---|---|---|
| MiaM1ku/Y700-5th-Gen-macOS (same tablet) v0.2.6 to v0.2.8 (`56a9176`, `47e71bd`, `c294834`, `5038129`) | Cameras, torch, microSD read only, sleep after 5 minutes; then torch and camera off again because USB lost its power; a single hot sample no longer ends the session | Cameras work; torch and microSD are written, neither proven on the tablet. The USB fault is a warning for our torch | Small to read | Mostly tested on the Mac only |
| chenyuhao0628/legion-y700-gen4-macos toolkit 4 and 4.1 (`db19331`, `0fd9c72`) | `5f07be9`: storage completions on a thread of their own, random reads +36 %; clock changes at rest halved; the soak's saw-tooth 14.4 → 5.4 °C; Wi-Fi sends with one copy; 60 to 165 Hz switched in System Settings | Clocks by load and the rate switch: yes. The storage thread and the calmer clock under heat: no | Medium | Low |
| the same, `4cd76d7` | Touch read by DMA at 16 MHz, 101 us a read | No (by the processor) | Medium | Low |
| miaoyu114514-coder/Y700-macOS | `29b27ce` only, recorded above | - | - | - |
| Nothing1024/y700-gen3-macos (`0d94935`, `f78e8eb`) | Build changes | Nothing to take | - | - |
| minghangfeng-maker/y700g5-macos M4.8 to M4.9.4 (`55b0e2e` to `3e8771f`) | USB host, still being debugged | USB works here | - | - |
| ainexur68/y700-macos (`3c16ee5`, `02564ac`) | Boot diagnostics, no desktop | Nothing to take | - | - |
| buhuisi/UniXNU-baldur (`7ff60df`, `5d9fb18`) | iPadOS side | Nothing to take | - | - |

### Other tablets

| Repository | What is new | Here | Effort | Risk |
|---|---|---|---|---|
| olivezane/UniXNU-caihong (SM8650, new) | **Take first.** `0953c30`, `7cc1b91`: a small decoder plug-in, shown by the kernel in `/System/Library/Video/Plug-Ins`, gives browsers and App Store programs hardware decoding. `ef9ea1e`: Apple's formats 540 and 543, without which HDR films stay black. `6c2f37f`, `204e689`: memory while seeking | No plug-in, and neither format. Only programs outside a sandbox decode in hardware | Medium; the format patch small | One unexplained restart in their notes |
| counhopig/xiaomipad-8pro-macos-linux | **Take first.** `ffa618c`: while the GPU's busy bit (bit 22 of its status) is set a job may run 10 s, a dead one is found after 0.5 s; waiting jobs of the culprit are dropped, a program with three hangs in a minute is shut out. `930e9bd`, `d827272`, `10b7188`, `2d1eb71`: its own GPU driver, TurnipMetal as the product | Ours gives one dispatch 0.5 to 1.5 s, by the command processor's place (`NativeAdrenoSubmit.cpp:1801-1861`) | Medium | A real hang that keeps the bit set freezes the desktop for 10 s |
| mccding/Snapdragon8Elite-Hackintosh v0.7.4 (`6b68f68`) | `ae01ac7`, `55b5bfa`: 530 MiB more memory. `79d397c`, `0111b0d`: the Hexagon processor as Apple's Neural Engine. `827cd28`: hardware encoding. `4b0b8f5`: 10-bit video | Encoder in the code, untested (`baldur-video-enc=1`). No neural engine | Large (engine), small to test (encoder) | Medium |
| a414339491-source/xiaomi-pad6max-macos (SM8475) | `8b59b4b`: NativeMetal PRs 123 to 129 as separate patches; no shader is compiled up to 30 times any more (124, 126). `82e8b8a`, `850f2e3`: Wi-Fi and processor work | **Ported** (27 December, `patches/nmshader`, not run): 124 and 126 mend passes that our older NativeMetal does not have, so only their idea was taken, with a count of the compiles. What could go was each vertex shader's unread second compile (`performance.md`, "Fewer shader compiles"). The rest: no | Done | Low |
| K1ym: NativeMetal-wuji (`fd2ff08`), UniXNU-wuji-macos (`bcf5982` to `2d238b9`), `19fcbb8`; ixame/wuji (`0396cec`, `ce13142`) | The sister tablet's macOS work has begun; on iPadOS the main plug-in passes its render test on an A840 | Nothing to take yet; a second A840 to compare with | - | - |
| ht94911/UniXNU-nezha (SM8850, new; `852e5bf`, `cc39fdd`) | iPadOS 27 on another tablet with our chip | Nothing to take yet | - | - |
| TongHuaQWQ/macOS-ForUke (SM7675, new; `643641d`) | Three display layers, vertical blank from the hardware, films shown as YUV without the GPU | No | Large | Medium |
| chashaochang/NativeMetal-Adreno830 (`488aba9`, `5587b0e`), ndq2002-source/onepluspad-2pro-macos (`1086e96`, `d0369e5`, `49ed0ee`) | Small corrections | Nothing needed | - | - |

### UniXNU

| Repository | What is new | Here | Effort | Risk |
|---|---|---|---|---|
| Adreno740 `7bc4d61` (PR 43), `e28e82b` (44), `f24b2ab` (45) | Corrections to submission and preemption, 25 December | No: our copy is `0bd6c5e` of 18 December | Medium: our patches lie on it | Low |
| NativeMetal, main `13fdbea` | PRs 123 to 130 merged and taken back (131); open: 108, 117, 118, 119 (stored pipelines, not for the A840), 121, 122; branch `fuxi/ycbcr-csc-turnip` (`6b22ada`, `5683b12`, `a279414`) turns films' colours on the GPU | 108 and 122 come with 0213 and 0214; 118 and 121 are missing | Medium | Low |
| UniXNU `ccd2dc1`, PRs 429, 436 to 438, 441, 442 | 442: services on the small cores; 436: layers in the display controller; `68ce043` | Ours is `733ec93` of 21 December | Small to large | 436 froze macOS before |
| GopFramebuffer `06b3fbf` to `94af491`, PRs 25 and 27; UniXNU-fuxi `f810c7f` (59), `2d39d50` (81), `fd6d421` (79), `129baf4` (76), `b6c9fa1` (53) | Four layers handed to the display controller; films scanned without the GPU | No | Large | High until UniXNU-sheng has it back |
| UniXNU-sheng `f2e5153`, `1335723`, `4913bab`, `8b78d73`; issue 297, PRs 301 and 308 | Layers taken back after the freeze, checks added | Wait | - | - |
| ArmCpu `3c8744f`; QcomIris `aff7b7f`, `3944d59`; ShengUfs PR 24, Ath12kWifi PR 27 (open) | Corrections for other tablets | Read with the next update | Small | Low |

Nothing new since the last look: joonhoekim/tb323fu-linux, zhangxucheng018/UniXNU-iceland, lenzhang/UniXNU-xiaomipad8pro, breezeczz/UniXNU-caihong,
deanu/NativeMetal-A830, Xianbei233/omarchy-y700-gen5, J3n5en/UniXNU-babylon, wzfh001/unixnu-y700-gen3, seilent/UniXNU-tb321fu,
5aaee9/tb322fc-unixnu-macos, daisukiKaffuChino/UniXNU-pudding, UniXNU/ShengUfs (main), UniXNU/QcaBluetooth, UniXNU/AdrenoMetal. Not reached:
miner7222/gbl_root_baldur (the connection broke off). UniXNU/UniXNU-Pagani-Drivers does not exist or is private.

Still found nowhere: figures for DaVinci Resolve, Final Cut or Premiere, and an Adreno 840 with TurnipMetal on macOS.

## What is new, 2026-12-27

All 47 repositories fetched on 27 December 2026 at 18:31 (+08), two days after the last look. "Here" was looked up in the source of our kernel as it is built,
in our packages and in the plug-in series; figures are the authors' own, on their tablets. Read: every commit on the branches listed below, by title, and the
ones named here in full. **Not read:** the branches `mirror-helper` (buhuisi), `feat/ath12k-wifi` (minghangfeng-maker), `erhai-v0.17.0` (deanu) and
`y700-unixnu-step5` (seilent), open pull requests, and yzddmr6's Metal and installer commits beyond their titles.

**Taken, each behind a boot word that is off when absent** (kernel 124; tested on the Mac only, no round yet; `performance.md`, "The community's fixes of 27 December"):

| Word | What it takes over | What it does for us | Size | Risk |
|---|---|---|---|---|
| `validation_disables=0x11C44` (Apple's own boot argument, first line) | The idea of yzddmr6 `f8b058b`: a kernel without assertions starts programs 16 to 18 % faster (fork 3.19 → 2.61 ms, exec 5.94 → 5.00 ms). Ours is a DEVELOPMENT kernel with every check in it, and Apple built a switch into it, so **no new kernel is needed**. Nothing1024 already uses `0x11040` | Everything that starts programs, maps memory or enters the kernel often: opening applications, compiling, exporting | One word | A damaged kernel structure no longer stops the tablet with a panic that names it, but goes on, as on a Mac |
| `baldur-video-fix=1` | yzddmr6 `b9aef62`, `613ea53`, `a476929`, `ae66101`, `8a9d8e9`, `cc27f7d`; cyq1017 `aad0393`, `a75cb5c` | Closing one video in Chrome no longer stops all others; HEIC pictures made of tiles; a decoder no longer starts on the rest of a program's 16 KiB kernel stack; streams whose container gives another size; key frames and levels an editor asks for; a surface that could not be locked is left alone | 8 commits | Low: the video processor only |
| `baldur-bt-fix=1` | yzddmr6 `547f025` (with percyHu1997), SilverCoastR `eb2e890`, cyq1017 `5e638ed` | Bluetooth LE: a scan's filter for repeated devices was read from the wrong byte, and a scan of priority 2 asked for something the chip has to refuse; a mouse that connects again after sleep gets its fast interval; a refused scan stop is reported as one | 3 commits | Low: Bluetooth only |

`b9aef62` and the Bluetooth event mask are not word for word theirs: a second model (GPT-6.3 Astra) reviewed the port and found cases in which a caller still hung or a message was lost
(`baldur-video.md`, "Corrections of 27 December"). Read in the source, not tried: `b9aef62` itself has the same cases (answers are only counted, the wait has no end, a refused message is dropped).

**Worth taking next, in this order:**

1. `b564a44`, `5f9fe0b`, `c23b2ad`, `db5285e` (yzddmr6): the monitor's link no faster than the picture needs, no spread clock announced that is not there, HBR3's current, no second read of the EDID at a change of mode. Another PHY than ours: compare register by register first.
2. `2ae812f`, `4cd6dac` (yzddmr6): a hang of the GPU takes only its queue, not the whole program; `a0d964f`: every program gets its share of the GPU. For long exports beside the desktop.
3. `ec07de4` (minjeg): the tablet's temperature and battery sensors as a Mac's; monitoring programs and 3DMark find them. Ours has none.
4. `4609745`, `1d74f0f`, `efaf434`, `15bc727` (yzddmr6): a still picture is refreshed 30 times a second, 0.87 W less on their panel. Whether ours goes below 60 Hz without a flicker is not known.
5. NativeMetal `100be55` (PR 137): films' colours on the GPU for the A840 as well, and one stored cache for shaders and pipelines (`air-v3`, `pso-v1`). Large; it replaces our `nmhdr` and `nmshader`.

### yzddmr6/onepluspad-2pro-macos (SM8750, A830), v0.17.0 (`8ba1bac`), `dev` at `9bf2fb5` (339 commits)

| What it does | Here | Effort | Risk |
|---|---|---|---|
| `f8b058b`: the kernel without assertions and start-up self-tests | **Taken** as Apple's switch, see above. The self-tests are in our kernel and never run without `kernPOST`: nothing to gain | - | - |
| `bb625f3`: the rest of the options a Mac's kernel has | Partly: `config_appledouble` and `config_arm_pfz` are in; the scheduler's option for joining threads is not | Small, new kernel | Low |
| `6b9e294`, `f30a19b`, `039621f`, `7932920`, `8b33428`, `8b97e74`: 64-bit programs get 16 KiB pages, as on a Mac | No: 4 KiB pages, addresses aligned to 16 KiB (`0124`). Fewer page faults and TLB misses for large programs | Large | High: every program, every driver that maps memory |
| `6fe42da`: an empty USB-C port no longer wakes the tablet | Not compared | Small | Low |
| `0d74c15`: the video core starts again after a failure | Yes, in our own way, three times a boot | - | - |
| `7434912` (Kkverse404): a refused encoder session no longer restarts the core and with it every film | No. Left until the encoder has run once here (`baldur-video-enc=1`, the video121 round) | Medium | Low |
| `6664aae`: a line buffer of the HEVC encoder | Not our fault: VPU 3.3; ours has VPU 4's sizes | - | - |
| `e91190e`: the driver judges less of a stream and leaves the rest to the firmware | No. The way out if a film is refused as "bad data" | Large | Medium |
| `28042d8` low-latency rate control, `bbeef22` encoding up to 8K | No, after the encoder's first round | Medium | Low |
| Bluetooth: `4e93768` (wuyi-levard) wide-band speech; `6ee1416` the controller comes up again when it fails; `bf737b4` a frame begun before a sleep is sent whole | `4e93768` needs their newer code for headsets; `6ee1416`: ours tries a failed start three times, a crash later needs a restart; `bf737b4` is not our fault, our driver stops nothing for a sleep | Medium | Low |
| `80c0c3d` (wuyi-levard) Night Shift's white, `5e7578b` (cyq1017) the speakers' rounding, DisplayPort's extended capabilities | Right here already | - | - |
| `8c5a351` 5K, `eb17a7c`, `94d3ce3` compression on the monitor's link | No; needs a 5K monitor | Large | Medium: the monitor only |
| `d342011` (stmtc233): the pointer moves on while a picture waits for the GPU; `757a6e4`, `5ca2df5` rules for hangs and long compute jobs | The pointer is part of our picture; our own hang rule | Medium | Medium |
| `c371ca1` (stmtc233) AirPlay to a Mac shows a picture; `90273fc` a start 30 s shorter | Both are changes to their system image; the start: our own order of drivers, not compared | Small to look | Low |
| `9ecc7cc`, `c0426f8`, `67acb65`, `93fa393`, `25c95c6`, `688ca69`: Wi-Fi keys, rejoining, power | Another Wi-Fi driver (we use Ath12kWifi) | - | - |
| Metal 4, ray tracing, mesh shaders, sparse textures | A different plug-in (TurnipMetal) | - | - |

### mzakamin-hub (SM8850, our chip): UniXNU-iceland installs 7.26 to 7.29 (`61ecc9f`)

| What it does | Here | Effort | Risk |
|---|---|---|---|
| 7.29: the speakers' tuning in the audio DSP; USB-PD 27 W; volume keys that follow the rotation; a floor for the backlight; the radio comes back after a crash in sleep; a shutdown waits 3 s at most | Not compared; the DSP's tuning needs their tablet's file | Small each | Low |
| 7.28: launch checks and key store calls for macOS 27.3.1 (26C91); a bit map of checked pages is not used for the system's changed pages; DisplayPort 0x2200; Bluetooth's private addresses for Continuity | We are on 27.3 (26C5035r). The bit map: our fix-ups are seen working in every start. 0x2200: yes | Large for 27.3.1 | - |
| 7.26, 7.27: AirDrop's interface, a fix for Chromium, WindowServer's surfaces without a copy, more vnodes (78,848) | AirDrop: `baldur-awdl=1`. Vnodes: 65,536 (`0106`) | - | - |
| iceland-gpu-userland: branches `prep/wave731-gpu-and-music`, `test/auth-macos-w728` | No patch after 0214 | - | - |

### The Y700 ports

| Repository | What is new | Here | Effort | Risk |
|---|---|---|---|---|
| MiaM1ku/Y700-5th-Gen-macOS (same tablet) v0.2.9 and v0.2.10 (`cf89f02`) | `8f6ff41`: Activity Monitor shows the system's share of the processors again; a charge limit; USB devices plugged in at the start; one monitor's quirk. `8d78916`: **AirDrop's interface at full duty slows Wi-Fi**, their script holds it down | System's share: ours says 0.0 % for the same reason (`config_skip_precise_user_kernel_time`); taking it back costs a clock read at every entry into the kernel. AirDrop: ours is on (`baldur-awdl=1`): measure Wi-Fi with and without | Small | Low |
| chenyuhao0628/legion-y700-gen4-macos toolkit 5.0 to 5.4 (`f8c46e0`) | `f03cbd2`: the display controller scales instead of the GPU, in every scaled resolution at 60 to 165 Hz; `83aa233`: pointer pictures that a newer one replaces are dropped | No: GPU | Large | Medium |
| minghangfeng-maker/y700g5-macos (`875f363`) | Wi-Fi, Bluetooth and sound now, from the wuji and baldur code | Works here | - | - |
| buhuisi/UniXNU-baldur (`a1f5aaa`) | iPadOS, firmware tools | Nothing to take | - | - |
| seilent/UniXNU-tb321fu, branch `y700-unixnu-step5` (`6f5e7ad`) | Work on the Gen 3 | Not read | - | - |

### Other tablets, and UniXNU

| Repository | What is new | Here | Effort | Risk |
|---|---|---|---|---|
| UniXNU/Adreno740 (`9bf9160`) | `8518725` (PR 47): the ring is proven empty before the processor changes its page table while jobs are replayed; `b19dad6`, `5541832`: a preemption that never ends; `320bac6`, `f91b71b`: waiting for the display | No: ours is `0bd6c5e`, and it neither replays that way nor preempts | Medium | Low |
| UniXNU/NativeMetal (`6e484f5`) | `100be55` (PR 137), above; `f1194d1` | No | Large | Medium |
| UniXNU/UniXNU (`e839161`) | `e1a0c0b` (PR 450): generic kernel patches collected, submodules renewed | Two are new to us: an error while decrypting a page, entitlements by team | Small | Low |
| UniXNU/GopFramebuffer (`526b52c`), UniXNU-sheng v1.0.1 (`9214e84`) | `0e2a917`, `7c485ee`, `82b9ecf`, `e734d66`: sleep, display and standby put in order | Our own display driver | - | - |
| UniXNU/UniXNU-fuxi (`5ab6168`, 48 commits) | Cameras of an SM8550 | Ours work | - | - |
| counhopig/xiaomipad-8pro-macos-linux (`f4e8ce2`) | **Its own guides and tests are now under MITNC-1.1 ("MIT + No Capture"): the whole licence stays with every copy, and some companies that train AI models are excluded; a file's own notice decides.** `feat/turnipmetal` was rewritten (`b827c79`) | Take nothing newer from it without a look at the licence | - | - |
| olivezane/UniXNU-caihong (`f74e49e`) | `2f389de`: touch read by DMA, Wi-Fi's power saving, battery cycles | Touch: by the processor | Medium | Low |
| a414339491-source/xiaomi-pad6max-macos (`568ccea`) | 1.4 W at rest, hardware encoding, NativeMetal 11 to 14 | Our rest is in `baldur-idle.md` | - | - |
| mccding/Snapdragon8Elite-Hackintosh v0.7.5 (`7e83fa0`) | Face ID, camera processing, a boot menu | No | Large | - |
| TongHuaQWQ/macOS-ForUke v1.0.0 (`4864aad`), K1ym/UniXNU-wuji-macos (`76fd3da`), NativeMetal-wuji (`8fb4da5`), chashaochang (`ade3784`) | First release; macOS on the sister tablet; small corrections | Nothing to take | - | - |

Nothing new since the last look: J3n5en, K1ym/UniXNU-wuji, K1ym/uefi-wuji, Nothing1024, UniXNU's AdrenoMetal, ArmCpu, Ath12kWifi, QcaBluetooth, QcomIris and
ShengUfs (main), Xianbei233, ainexur68, breezeczz, ht94911, ixame, joonhoekim, lenzhang, miaoyu114514-coder, ndq2002-source, zhangxucheng018, 5aaee9,
daisukiKaffuChino, miner7222 (reached this time), wzfh001.

## What is new, 2026-12-28

All 42 repositories of which we have a copy fetched on 28 December 2026 at 10:58 (+08), 16 hours after the last look: 277 new commits in 21 of them. Five
repositories are new here (end of this section). "Here" was looked up in our sources and in our logs. Figures are the authors' own. Read: every new commit by title; the four taken in full, the others by their messages and in the places a line names.
The patches and this table were read by a second model (GPT-6.3 Astra); what it changed is in each folder's README (`0002`), and in the order and the wording here.

**Taken** (tested on the Mac only, **no round on the tablet yet**: the third column says what is expected, not what was seen; one folder each in `work/drivers/`, with the proof to look for; all four are in kernel 127 as rebuilt on 28 December at 12:12, the first three in 130 and 131 too; 128 and 129 lack their `0002`):

| Folder, word | What it takes over | What it does for us | Size | Risk |
|---|---|---|---|---|
| `wifi-cancel`, no word | UniXNU/Ath12kWifi `eb9c033` (lihaoyun6) | **Our own fault as well:** 10 of the last 54 lab runs that shut down ended with `bug at Ath12kWifi/shim/src/lx_rt.c:249` and a stopped radio. Harmless there. By the code it can also happen if the network's daemon crashes and is started again: then Wi-Fi would stay away until the next restart. Not with the switch in the menu | 1 commit and 1 correction | Low: a halt becomes a line in the log. Read through: nothing the waiting job uses is freed meanwhile |
| `video-room`, `baldur-video-fix=2` | olivezane `96eca05` | Films of some sizes (640x480 seen here, 854x480 upstream) should be written straight into the player's surface instead of being copied by a processor. Whether CoreVideo of 27.3 honours the size is to be seen on the tablet | 1 commit | Low: a surface up to two pages larger |
| `video-jump`, `baldur-video-fix=3` | yzddmr6 `32a9fa3` | A jump in an HEVC film with open groups (cameras, most downloads) should no longer end the decoder's session; a damaged picture should cost one picture. The mark of a jump was read by upstream on 27.3.1, ours is 27.3 | 1 commit and 1 correction (its count of surfaces could stop a film, upstream's too) | Medium: the decoder's books of surfaces |
| `dp-mixers`, no word, for the dp-direct session, in kernel 127 (12:12) | The finding of MiaM1ku `73aedc2` (same tablet) | 2560x1440 at 120 Hz and more was a red screen: one layer mixer is too slow for it. Ours chose by width alone and has the same fault, by the code. What two mixers cannot draw either (above 1,064 MHz: 4K at 120 Hz with short blanking) is refused | Three lines and a test | Low: only pictures above 478.8 MHz change |

**Worth taking next, in this order:**

1. `b3a3e7f` (yzddmr6, the same as TurnipMetal `f08e456`): programs that draw an opaque layer through RenderBox ask for pixel formats 542 and 523 (surface `_RB4`) and **stay black** if they are refused. Ours refuses them (read in `nmdayg`; it knows 540 and 543 only). For the plug-in series. Which programs: their issue 913.
2. A look, not a change: `4f034b6` (GuangYiDing, end of this section). On the OPPO, single bits of a storage transfer flipped while the memory ran at a vote their driver had lowered (4.8 GB/s), and an APFS volume was damaged. Ours never lowers what the firmware asked for, `baldur-mem=2` only adds to it, so it should not be exposed. To confirm in one round: the memory's real clock during a long write after a minute of rest, and `diskutil verifyVolume` on the tablet.
3. `3c328f5` (olivezane): Wi-Fi requests wait while the radio's firmware restarts, instead of a panic after a long sleep. Its patch fits our core in part (3 of 8 places need work). No firmware crash is in our logs.
4. `e52c9fc` (GuangYiDing), `6ee1416` (yzddmr6), `6e4a5c7` (mzakamin): Bluetooth comes back by itself after its firmware crashed; ours logs it and needs a restart. Never seen here.
5. `ae02a6b` (zhangxucheng018), the ring's half: the cache flush of every submission moved to the part that only runs after a reset, three words fewer in each. Ours still flushes and invalidates each time (`NativeAdrenoRing.cpp:183-215`). Small; to be measured, no licence file.
6. deanu's A830 series (below): one submission without a heap allocation, compute inline, tile memory for blended layers. Ideas for the plug-in, no licence file.

Before `baldur-cpuidle=2` or `3` is ever the default: `3d36353` (yzddmr6, table below), a guard, not a gain.

### The monitor scanned out without a copy: newer than the three sources in use

| Source | What it adds |
|---|---|
| minghangfeng-maker/y700g5-macos `48e242e`, `51c5267`, `cab1290`, `30000f4`, `275d8b4`, `c1305fd` (27 and 28 December), `package/BaldurGopDisplay/BaldurDpu.c`, `BaldurDpuPresent.cpp` | **The same tablet and display controller 13.0**, the panel scanned out directly. Their lessons: the panel's SMMU entry (0x800) does not translate at the start; the boot picture (0xfc800000 to 0xff300000) has to be mapped one to one, or the monitor's pipe (DMA 0) stops; read only the banks that an entry points to (an unused one panicked); address-space numbers from 192 up, under one lock with Wi-Fi's; watch 100 ms for faults and go back if there is one; no direct scan-out while the picture is turned. No licence file: facts only |
| MiaM1ku `73aedc2` | Two mixers above 479 MHz, see `dp-mixers`; such a picture needs both pipes with half a surface each |
| yzddmr6 `317c6d5` | At 60 and 90 Hz a wait shorter than one refresh was read as "the vertical blank is dead" |
| GuangYiDing/OPPO-Pad-Mini-macOS-Release `a1e653c` | The hardware's vertical blank of interface 1 on controller 13.0 (interrupt SPI 83, shared) |
| zhangxucheng018 `ae02a6b`, mzakamin 7.30 to 7.33r2 | Four layers scanned out at once, on the panel |

UniXNU-iceland's `icedpo_direct`, chenyuhao0628 `7cbb759`, yzddmr6 `a81cf47` and `7d75086` themselves did not change.

### The USB 2 lines between the two connectors, and a Bluetooth mouse after sleep

- **USB 2:** chenyuhao0628 `7852d82` (`EldenUsbMux.h` in the Gen 4's patch 06, BSD-2-Clause-Patent) has three rules, automatic (the long edge first), long, short. **Nobody has "the newest plug wins".**
  Worth copying from it: a charger that only gives power never claims the lines; the last state stays while a connector is being read; the lines are switched only while the controller is
  released, value before output, read back, 2 ms; both sides are stopped first.
- **Mouse:** nothing newer than SilverCoastR's `eb2e890`, which is our `baldur-bt-fix=1`. olivezane `586bfc7` is about a program of its own for its keyboard.

### yzddmr6/onepluspad-2pro-macos v1.0.0 (`4c19514`, 22 commits) and TurnipMetal (`49d06f6`)

| What it does | Here | Effort | Risk |
|---|---|---|---|
| `b3a3e7f` RenderBox's surfaces | No, see "next" | Medium | Low |
| `9bf2fb5`, `def7af6`: a queue's thread sleeps in the kernel until the next value; an empty submission 39 → 27 us | Another plug-in; idea | Medium | Low |
| `317c6d5` a wait of one refresh; `0a3206a` a USB wake takes back a sleep request | The first: told to dp-direct. The second: no sleep here | Small | Low |
| `3d36353`: no processor is switched off during a call into the secure world | Cannot happen with `baldur-cpuidle=1`. **Needed before 2 or 3 is ever the default** | Small | - |
| `7b32eb4`: no kernel function may use more than 2 KiB of stack | Measured in our archives: 16 are above it, the largest `refKeyCall` (key store) 6,960 bytes and `needsAcquireWorkScoped` (GPU) 5,152 of 16 KiB. No overflow was ever seen | Small each | Low |

### The Y700 ports

| Repository | What is new | Here |
|---|---|---|
| MiaM1ku/Y700-5th-Gen-macOS (`0cb3f6e`) | `73aedc2`, above. `0cb3f6e`: a storm of refused Bluetooth advertisements | The storm: the command is answered with 00 here (round 154) |
| minghangfeng-maker/y700g5-macos (`c1305fd`) | Direct scan-out, above; `30000f4` AppleSMC no longer spins | The spin: have it |
| chenyuhao0628/legion-y700-gen4-macos (`bd1ca64`, toolkit 5.6) | Port of yzddmr6's v1.0.0, a trackpad program, glide typing, haptics after a wake, the lock screen after sleep | Nothing needed |
| buhuisi, wenchen98 (new, `123ee33`) | wenchen98: NativeMetal V2 on this tablet on top of MiaM1ku v0.2.14, "the desktop lights up", 16 GiB of GPU addresses. No licence file | Behind ours |

### Other tablets, and UniXNU

| Repository | What is new | Here |
|---|---|---|
| mzakamin-hub/UniXNU-iceland 7.30 to 7.33r2 (`bfd9263`) | macOS 27.3.1 (26C91), Bluetooth crash recovery, four-layer display, battery at 3.3 A | We are on 27.3. DisplayPort 0x2200 (`cd7b736`): have it. A second read of the monitor's data at a new training and the release of the hold on four lanes: not compared |
| olivezane/UniXNU-caihong (`bcb858d`, 27 commits) | `96eca05` taken, `3c328f5` next. `08dae4b`, `9b669f5`, `7c11951`, `ae4f57b`, `f0208e1`, `e7a2c6c` | The six: have them. `427b10a` (a VP9 or AV1 film that changes its size): not supported here. `b78c914`: ours too takes a random Bluetooth address as set before the chip has accepted it; 94 of 94 were accepted here, so not taken. `5ec106b`: not compared |
| zhangxucheng018/UniXNU-iceland (`38dd211`) | `ae02a6b`; ordinary programs, not only the desktop, prefer the two large cores, and leave a small core as soon as a large one is free | The ring: "next". The cores: our kernel patch 0008 keeps the two for the desktop; not without a measurement. `vm16k`: not read |
| UniXNU/Ath12kWifi (`eb9c033` on `feat/sheng-dpu4-latest`; main `73de387`) | Taken. `73de387` changes what a scan reports to the driver | Changes both sides, gains little |
| UniXNU/NativeMetal (`19d7e70`) | `f1194d1`, `86fd9f7`, `80333c5`: corrections of `100be55` (PR 137); `19d7e70`: Adreno 740 only | Come with PR 137 if it is ever taken. The frozen film they mend is not ours: our `nmhdr` stores nothing between pictures |
| deanu/NativeMetal-A830 (`21085c2`, 28 commits, no licence file) | `35c46da` small constants in an arena, `8e003cf`, `4f4fb50`, `88f0859` one submission without the heap, `21085c2` compute inline, `7adadd2` tile memory for blended layers | Read by their messages; "next", 6 |
| UniXNU/UniXNU (`44ed3bf`), UniXNU-fuxi (`ad6af74`, cameras), UniXNU-sheng (`698dc1a`), GopFramebuffer (`082b3c8`), K1ym/UniXNU-wuji-macos (`c251f57`), mccding (`eaee204`), a414339491-source (`af28615`), TongHuaQWQ (`9947ab2`) | Submodules, cameras, their own boards | Nothing needed |

**New here:** `GuangYiDing/OPPO-Pad-Mini-macOS-Release` (`a522146`, SM8845P, BSD-2-Clause-Patent) and `GuangYiDing/NativeMetal` (`13fdbea`, branch `opd2515`), `yzddmr6/TurnipMetal` (`49d06f6`), `wenchen98/Y700-5th-Gen-macOS-NativeMetalV2`,
`Melo-ops-7/UniXNU-baldur-macos27` (`e62e771`, builds only). Of the OPPO's fixes:

| What it does | Here |
|---|---|
| `ba67e4d`: a line buffer too small for upright 10-bit HEVC films | Large enough here: 4,868,608 bytes for one pipe, the firmware asks for 4,396,288. An upright 10-bit film was never tried on the tablet |
| `4f034b6`: writes to the storage keep the memory's clock up, because bits flipped at the lowest vote | Ours takes no vote away, see "next", 2 |
| `39927c0` the USB-C controller's session starts again after a timeout; `23a885e` the monitor's data is read again behind HDMI adapters; `abd7d89` the boost with dead sensors | Not compared; ideas |
| `ecd2cfe` the video core off before a sleep; `48158b0`, `540180b` power | Not needed while the tablet only idles |
| NativeMetal `opd2515`: `82a6fb1` submitting without the device's lock, `e55cc76` a shader cache inside the sandbox, compiler patches 0013 and 0014 | Read by their messages; for the plug-in |

**Licences that changed. Nothing newer may be taken from these two, and they were not read further:** breezeczz/UniXNU-caihong (`55c808a`) is under "NC-NR-MITNC-1.0" and counhopig/xiaomipad-8pro-macos-linux (`507411a`) under
PolyForm Noncommercial and MITNC-1.1; both exclude Claude and its maker by name. breezecz's earlier work inside UniXNU and NativeMetal stays under BSD.
MiaM1ku, minghangfeng-maker, zhangxucheng018, deanu, wenchen98 and Ath12kWifi have no licence file at their top.

Nothing new since the last look: J3n5en, K1ym/UniXNU-wuji, K1ym/uefi-wuji, K1ym/NativeMetal-wuji, Nothing1024, UniXNU's Adreno740, AdrenoMetal, ArmCpu, QcaBluetooth, QcomIris and ShengUfs, Xianbei233, ainexur68,
chashaochang, ht94911, ixame, joonhoekim, lenzhang, miaoyu114514-coder, ndq2002-source, mzakamin's iceland-gpu-userland. Not fetched, because we have no copy: seilent, 5aaee9, daisukiKaffuChino, miner7222, wzfh001. Seen
and not fetched: ttals141/Y700-5th-Boost, InternetBugs/OPDTouchKit, Weverses/TurnipMetal-A829, juniorWee/y700-gen5-macos.

## What is new, 2026-12-28, afternoon, and the base

All 47 repositories of which we have a copy fetched again at 13:30 (+08), eight of them new. Figures are the authors' own.

### Our base: UniXNU 733ec93 (21 December) to 44ed3bf (28 December)

41 commits, 51 files outside their documentation. **`src/` stands on 44ed3bf since the afternoon of 28 December** (kernel 133; `kernel.macho` `b5e0c7cae44c3179…`, image `base133` `7245d44ef2458b20…`). Two unattended rounds passed: `base44` from a copy (log 168) and `base133` from `src/` (log 175).

**The verdict:** twice ten minutes of macOS, the desktop, a clean restart and no new crash report, read against day109 on the old base (log 156). In log 175 the Photos widget's icon is cut at the top in every picture, in none of the 28 earlier rounds that show it; seen once, not explained. The Data volume is now known to macOS as the system's own, and macOS renews its list of networks after our scans. No session's work had to be changed for the move. The everyday candidate is `day110` (kernel 133, day109's words); it waits for the owner's checks and a night of use.

**The owner's checks on day110** (in full: `work/unixnu-next/README.md`): System Settings > General > Storage shows the volumes; `f=/bin/ls; ls -li $f /.vol/$(stat -f %d $f)/$(stat -f %i $f)` in Terminal gives the same number twice; the picture lifts over the docked keyboard with 26 keys; the hub at the side connector works and comes back after a pull; the monitor at the bottom connector, hub first, then the other order; the Photos widget is whole; a night of use. Not covered by the two rounds: all of these, sleep, films, games.

| What it brings | For us |
|---|---|
| A guard for a panic at shutdown; a page that cannot be decrypted ends the program instead of asking for ever | Corrections of paths we use |
| System Settings > Storage shows the volumes; the system and data volumes appear as one group. The file numbers a program sees change once | Replaces our `0125`; Spotlight and the like may look at everything again |
| Entitlements and team of programs signed again on the tablet | Which program here needs it was not looked at |
| Processor interrupts sent another way (`armcpu-spi-ipi`, now on), USB devices as power children (`platform-pm-tree`, new and on) | **Both off**, by a patch of ours that makes off the default (`patches/unixnu/0006`): each its own trial later |
| Two jobs at the start: secure token off, Spotlight off | Both off in our `board.toml`: the first would end our own secure token |
| GopFramebuffer `526b52c`, Adreno740 `9bf9160` | **Held at the old versions**: 28 of the display's text edits no longer fit |

### Taken

| Folder, word | What it takes over | What it does for us | Risk |
|---|---|---|---|
| `work/drivers/wifi-scanlist`, no word | The idea of Ath12kWifi `73de387`, sheng PR 328, a414339491 `c35f199` | In kernel 132. Reviewed by GPT-6.3 Astra: five corrections, two of them to older faults of our own scan code. macOS is told that the list of networks is new when it has read it after a scan. Without the message location services have to ask for scans of their own. **Seen in log 168** (our own message also in log 175)**:** the system's Wi-Fi service took the message and renewed its list; whether the place is found sooner was not measured | Low: one message per scan |

### The same tablet: bobsixsixsix-boop/legion-y700-macos (`a4b00eb`, 25 December, new here)

yzddmr6's v0.16.0 brought to TB323FU, macOS 27.3.1, BSD-2-Clause-Patent. Its `docs/baldur-*.md` hold measurements on **our panel, processor and storage**, which makes them worth more than any other port's.

| What they found | Here |
|---|---|
| **Both processor clusters at 2.4 GHz or more while storage commands run, and the memory's full vote for a stream of them** (`baldur-cpu-storage=1`, `baldur-gpu-storage=1`): one thread reads 2.19 instead of 0.88 GB/s, 12,500 instead of 6,400 small pieces a second; a still desktop takes no more | No. **The next candidate** (28 December), not started. No word for the storage in our processor and GPU power code |
| A still picture at 30 Hz runs on this panel | Answers the open question of "next" 4 of 27 December: it can go below 60 Hz |
| The desktop's drawing on a ring of its own (`baldur-gpu-rings=2`): 117 to 120 frames a second beside endless computing, instead of 9 to 38 | No; our `baldur-gpu-turn=2` shares one ring. Large |
| Chrome's page runs on at 60 Hz after the finger has left, because AppKit's timer says 1/60 s; their plug-in sets the panel's rate (`TouchScroll.h`) | Not compared. Small, for the plug-in |
| A lower memory vote on a lit, still desktop: tried by them and **taken back**, 64 MiB copies went from 8 to 19 ms and no gain was sure | Do not try again |
| Four colour profiles for this panel, from Lenovo's calibration (`tools/baldur-profiles.py`) | Not compared |
| A start counts as good only after ten minutes; a trial image goes back by itself (`boot-confirm`) | Ours starts from the computer; idea |

### The others

| Repository | What is new | Here |
|---|---|---|
| fxxx23333/y700-gen5-macos-bugfixes (`c98fc86`, new, 12 commits, no licence file: facts only) | Scripts for this tablet on MiaM1ku's system: Wi-Fi beside AirDrop, power levels, the USB host's power domain that stays off after a restart from Android, a start menu, a menu bar monitor | The power domain: to compare with `baldur-usb-port`, never seen here. The rest: ours in its own way |
| yishisanren/wuji-macos (`332812a`, new) | The sister tablet TB324ZC, macOS beside Android, 0.3.1: shutdown mended | Built from ixame and UniXNU; nothing needed |
| K1ym/UniXNU-wuji-macos (`2210e9a`) | Wi-Fi memory on pages above the first window | Covered by our `0114` and the wider window |
| a414339491-source/xiaomi-pad6max-macos (`5da0410`, 7) | `c35f199`, above; microphones of an SM8475; the reason of a restart | The rest is their board |
| GuangYiDing/OPPO (`b89d078`, 2), TongHuaQWQ/macOS-ForUke (`e30f9b9`, 5), UniXNU-fuxi (`6096fe6`, 3), chenyuhao0628 (`7f95e3b`, 7), mccding (`467ef50`, v0.7.6.1) | Their own boards, a 16 KiB kernel | Nothing needed |
| UniXNU/NativeMetal (`19d7e70`) | `86fd9f7`: windows that flash black when a picture's compressed copy is dropped too early; `80333c5`: films, wide colour | Come with PR 137 (28 December, above) |
| UniXNU/ShengUfs (`d9cdb02`), Mu-Silicium (`afbb34f`) | `4d086a9`: a command's list is written straight into its place, no large stack; Mu-Silicium: other chips only | The first: a candidate, our own changes are in the same file. The second: no need to move |
| mzakamin's iceland-gpu-userland (`45cb1b6`, "7.31") | Its builds; no patch after 0214. Its music part is copy protection and is not taken | - |
| Weverses/TurnipMetal-A829 (`0692e23`), ttals141/Y700-5th-Boost (`2ebb413`, a page only), both new | Another chip; no source | - |

**Not read, by their licence:** counhopig/xiaomipad-8pro-macos-linux (`85fa3ae`, 5 new commits). Only the fact that it moved is written down.

Nothing new since the morning: MiaM1ku, Nothing1024, buhuisi, UniXNU-iceland, minghangfeng-maker, yzddmr6 (one branch in TurnipMetal), seilent, 5aaee9, daisukiKaffuChino, miner7222, wzfh001. Seen by name and not fetched: ck66/y700-macos-build,
Tonywusuowei/y700-macos-field-report, PolCPP/unixnu-y700-gen3, liangshuobo/tb321fu-macos-ci, NurdyansaWink/legion-y700-gen3-macos-pcmode, paijipao123/y700-macos-asphalt, wf1nder/drakenfruit, xin1104/oneplus-pad-pro-macos.

## What came in, 2026-12-29: the first pull requests

simonpham, who runs the port on a Y700 Gen 5 of their own, sent two requests to BaldurVideo on 28 December (16:57 UTC): the power-off's four resets held
together for 400 us as Qualcomm's own driver does (a film could stop the whole tablet with a quiet chip), and a message's IOSurface numbers taken from
the call instead of the shared debugging list (two programs at once could swap pictures and overrun a stack array). Both were checked (the Qualcomm
sequence read, GPT-6.3 Astra's review, 21 host tests, lab round 184) and merged as their commits on 29 December; the table is in docs/baldur-video.md,
the checks in work/drivers/video-pr/README.md. The owner's rule for contributions: a reasonable change is merged as the contributor's commit, a change
with a real problem gets the problem written on the request; nothing of theirs is re-committed as ours. The lab's `src/` carries the same diffs so that
the export matches the merged tree.

## What is new, 2026-12-29

Since the look of 28 December. Every repository of which we have a copy fetched again, eleven copied for the first time; sources only. Figures are the authors' own unless it says "here". Facts only were taken from
repositories without a licence and from GPL files. Ranked by the owner's order: desktop composition, the monitor's zero copy, the panel's turn, big software, daily reliability.

**Our base stays on 44ed3bf.** UniXNU `45d3308` and the ten commits before it are the Touch ID add-on, newer submodules and small build changes; nothing here needs them.

### Taken: a plug-in, no new kernel

`work/drivers/community` (sources, authors, licences, host tests, what the round must show). GPT-6.3 Astra read the four patches of the plug-in and found no defect. Built as `work/nmcomm`; **not yet run on the tablet**. Image `day110comm-work`, day110's words, kernel 141.

| What | From | For us | Risk |
|---|---|---|---|
| Nine corrections of the shader compiler | TurnipMetal's Mesa patches, yzddmr6 (7), wuyi-levard (2), MIT | Of 4044 functions of Apple's own libraries three come out differently here: the two box filter scans of MPSImage and a scan of mlx, whose threads could wait for ever. The rest protects programs with shaders of their own | Low; every shader is compiled anew once |
| Scratch memory at the first dispatch | UniXNU/NativeMetal `03486a2`, rpone | Here: a compute pipeline costs 0.2 instead of 24.2 MiB until it runs; up to 192 MiB for each size and process | Low |
| Each shader library parsed once | NativeMetal `ea36095`, `48c5549`, rpone (branch `night/gpu-turnip`, not merged there) | Here: a look into the shader cache 1.4 to 0.015 ms for Apple's MPSCore, 5.8 to 0.013 ms for mlx. First starts of large programs; small libraries gain little | Low |
| Vertex attributes beyond 4095 bytes | The idea from TurnipMetal `3d8da0e`, `20f5184`, wuyi-levard and yzddmr6; our code | Such draws were left out whole (skinned figures of RealityKit) | Low: other draws are the same to the word |
| Commands never across two 4 GiB ranges | NativeMetal `aaafc75`, rpone | A precaution for programs with 4 GiB of GPU memory, while `baldur-gpu-turn` preempts | Low |

### Worth taking next, in this order

| What | From | Here | Size, risk |
|---|---|---|---|
| **1. The panel's own interrupt for a new picture** instead of a timer that guesses (INTF1 bit 27, interrupt SPI 83; off by itself after 64 stray ones) | minghangfeng-maker `0cd7dea`, `7d90dea` (facts only); UniXNU-iceland `ae02a6b` (BSD-2-Clause-Patent, code may be taken) | `PanelScan.cpp` reads the line counter by a timer. Serves composition and the panel's turn | Medium; a kernel round with the panel watched |
| 2. Memory for tiles kept 15 s instead of 2 | chenyuhao0628 `802ed5eb`: first picture after a pause 43.2 to 5.4 ms, SM8750 | Our pools let go after 1.5 s. To be measured first: only a pass that keeps tile memory in main memory gains | Small; costs memory |
| 3. The GPU's caches emptied at a change of program only | UniXNU-iceland, `emitPrologue` | Ours at every submission (`NativeAdrenoRing.cpp`) | Small, behind a word; a wrong picture if some path relies on it |
| 4. The GPU's start registers as in the maker's configuration | PiPiGaui `f25f3737`, `1e6e12ea` | Ours have the older values (`IcelandA840HwInit.h:131`) | Small, behind a word; no effect named by the author |
| **5. 4K at 120 Hz on the monitor** | PiPiGaui: a higher clock of the display; yzddmr6 `a54ec2d0`: compression (large) | `BaldurDpModes.h` refuses the mode by a clock of 532 MHz, while `PanelScan.cpp` already goes up to 600. A lead for the monitor's session | Small to try, needs the monitor |
| 6. A picture layer and the pointer by the display on the monitor | UniXNU-iceland (four layers), PiPiGaui `734a818c`, `3d969072` | The monitor's direct scan-out has one. Not for the turned panel, whose layers are all in use | Medium |
| **7. Matrix arithmetic in shaders** (`simdgroup_matrix`), the part of our benchmark's `lanes` that is still wrong | NativeMetal `0f69533` (18 December, rpone), BSD-2-Clause-Patent. Not new, but never compared: our base is older | Shaders that use it do not compile here. Used by programs with their own networks, mlx among them; whether Photoshop or Resolve need it is not known. About 300 lines by themselves, on the 32 lanes our plug-in already pretends | Medium; `lanes` is the test |
| 8. 634 MiB of memory below 4 GiB | MiaM1ku `7035055`, `d33823b` | Left out by our `0135`. The cleanest piece is 314 MiB at `0xDFE00000` | High: a wrong page is a panic at any time |
| 9. macOS does not wait 30 s for a program that ended while the tablet falls asleep | PiPiGaui `e7fe0162` (30.0 to 1.1 s), XNU patch | The fault is Apple's, so ours, too; the daily images do not sleep (no `baldur-sleep`). To be taken with the sleep | Small |
| 10. Drivers that share a vote for a supply overwrite each other's | GuangYiDing `4b1440d` | Not compared; worth an hour of reading | - |
| 11. The Wi-Fi's real width told to macOS | GuangYiDing `6ad2c18` | Ours always says 20 MHz (`BaldurWifiNet.cpp:698`); a display only | Tiny |

### Read and already here

| What they changed | Ours |
|---|---|
| UniXNU `2521bdf`; ArmCpu `eac4e92`, more slots for interrupts between cores (`armcpu-spi-ipi`) | Off here by our patch `0006`; its own trial |
| Ath12kWifi `247804b`, `73de387` | `wifi-cancel` and `wifi-scanlist` |
| NativeMetal `86fd9f7` (windows that flash black) | Comes with PR 137, as written on 28 December; not taken by itself |
| GuangYiDing `e46e92d`, `6c5af86`, `0c1f86f`, `c3467856`, `4c3cec8`, `f0248f4`, `2e9f51f`; QcomIris `3769fa5` (films in half pictures go to the processor) | `baldur-video-fix=1`, `fwQuiesced`, simonpham's two requests, the charge limit; our decoder refuses such films, too |
| joonhoekim `178a071`, power of the Wi-Fi by interface | The same correction |
| PiPiGaui `a776d643`, a single picture does not raise the clocks | `iceland-gpu-burst-busy=20` does it another way |
| PiPiGaui R60, slower loading of shaders on purpose taken out | Never was in our plug-in |
| Adreno 840: six groups, 4096 threads each for scratch memory (TurnipMetal) | The same numbers here, checked |

### Not taken

| What | Why |
|---|---|
| TurnipMetal's Mesa patch 0027 (loads in an argument buffer done once, -6.3 % waits by its author) | Compiled here: not one of Apple's functions changes, because our plug-in reads argument buffers another way |
| Its 0018 (a thread's lane number from the hardware) | Lanes on the Adreno 840 have their own history here; the benchmark is right in this without it |
| NativeMetal's some thirty commits for the Adreno 740 (branch `night/gpu-turnip`) | For another chip or behind its number |
| **Raised heat limits, processor steps above the sustained ones (UniXNU-iceland); whatever of ttals141 goes beyond the maker's table** | Not here. Only the fact is written down |
| UniXNU-iceland `cce9804`, K1ym `d53b843`, UniXNU-sheng (`e734d66`, `7c485ee`, `68001ad`, `e342411`, `0a97659`, `4b528fd`) | A keyboard cover we do not have; OpenGL here has its own way; a display controller of generation 9 and four speakers. Ideas only |
| UniXNU-iceland's 16 KiB pages | Large, high risk |
| QcomIris' new encoder (`656db11` 10 bit, `27de26b` colours, `d450de6` quality) and `4fb6f54` (a film that changes its size on the way) | Our own driver; facts for the day the encoder is switched on. `d6faedd` of GuangYiDing is a warning for `baldur-video-fix=3`: jumps in one session run out of buffers |
| MiaM1ku, wenchen98, PiPiGaui: installers, start pages, `boot_b`; add-ons for the lock screen, for copy protection and for forged proofs of the device | The rules of this project |

**One thing to keep an eye on:** UniXNU-iceland says never to write the register `CB_TLBIALL` (0x618) of the GPU's address unit; ours does (`VideoSmmu.h:343`, `IcelandGpuPower.cpp:794`). No fault known here.

yzddmr6's correction for a second interface (`c2646ec6`): in none of our 103 logs with `awdl0` did it get an address of the wrong kind, so the fault is not here.

### New here

PiPiGaui/UniXNU-baldur (this tablet; parts BSD-2-Clause-Patent, parts MIT, nothing at the top), TongHuaQWQ/UniXNU-uke-macOS, Allenwdk/UniXNU-uke, liang1228/UniXNU-violin (all three BSD-2-Clause-Patent), limingerf/UniXNU-tb710fu
(no licence), InternetBugs/OPDTouchKit (BSD-2-Clause-Patent), wanwei1028/UniXNU-infiniti and UniXNU-sm8850-common (**our chip**: compressed pictures shown directly and the display's share of the system cache; a good reference for the
monitor), ttals141 (no licence). Nothing to take from the others now. juniorWee/y700-gen5-macos is this project's own repository.

**Not read, by their licence:** breezeczz/UniXNU-caihong, counhopig/xiaomipad-8pro-macos-linux and, new, zus12873/unixnu-huanmeng ("no Claude"). Only the fact that they exist or moved is written down.

Not reached: Melo-ops-7. Nothing for us in: a414339491, UniXNU-babylon, UniXNU-fuxi, deanu, chashaochang, zhangxucheng018, fxxx23333, mzakamin's iceland-gpu-userland (one commit), AppleKeyStoreState, GopFramebuffer (`799f355`, `9c23b50`:
ours is held at `53f49cd`), Adreno740 (`561839f`).

## What is new, 2026-12-30

Since the look of 29 December. The base stays: UniXNU's `main` only moved its NativeMetal, by commits of an author whose licence keeps us from reading them.

### Taken: kernel 159, day113

Tried on the tablet on 30 December, over ssh with pretended presses and then by the owner with the real buttons: the picture is taken. The owner also found a fault of ours: afterwards
Shift and Command counted as held, so a click in the Dock showed the program in the Finder instead of opening it. Corrected in kernel 160 and confirmed by the owner on day115 (
`baldur-platform.md`). Not tried yet: Control twice for Dictation, and Activity Monitor's own window. The code comes to this repository with the next push of `src/`.

| What | From | Here |
|---|---|---|
| **Power and volume down together take a picture of the screen** | yzddmr6/onepluspad-2pro-macos [`99d2b9a`](https://github.com/yzddmr6/onepluspad-2pro-macos/commit/99d2b9a), based on [Diagebulandu’s PR 940](https://github.com/yzddmr6/onepluspad-2pro-macos/pull/940), BSD-2-Clause-Patent. The rule for recognizing a chord (`KeyCombo.h`) | The rule adapted, with corrections found in review. The rest is ours: the buttons' report has a bit for it, the keyboard program reads that and types Shift-Command-3, so what happens then is macOS's and its settings'. `baldur-platform.md` |
| **A modifier tapped twice on the on-screen keyboard is pressed twice** | The idea: yzddmr6 `292fbec` | It only locked before, and macOS saw one press; Control twice for Dictation needs two |
| **Activity Monitor sees the GPU** | The fact that macOS reads it from the driver: MiaM1ku `ae81666`, fxxx23333 `cd32f9c`; no code | Our own (`GpuUse.cpp`), after what a Mac with an Apple GPU shows in `ioreg`. `baldur-gpu-display.md` |

GPT-6.3 Astra reviewed both parts twice; its nine findings are corrected.

### xqy272/AsterPad: new, this tablet with 12 GB, BSD-2-Clause-Patent

Nine patches on MiaM1ku's port, with host tests. Good, careful work; compared one by one as far as the table goes, and nothing has to be taken:

| Patch | Ours |
|---|---|
| 01 quiet samples are lost by rounding toward zero | Our volume is computed in floating point and dithered (`ShengAudioVolume.h`) |
| 02 a finished storage command is looked for before a timeout is declared; less stack in the interrupt | Our driver looks at the doorbell first and at the clock after it (`TransferPoll.h`). The stack: another design |
| 04 only the changed part of a GPU page table is written back | Our GPU reads the tables through the processors' caches: nothing is written back |
| 03, 05 to 09: storage and USB asleep, USB's idle polling (32 to 10 a second; its author saw no saving of power) | Not compared in depth; to be read when sleep is worked on |

### Worth taking next

1. yzddmr6 `c457af4`: **a higher GPU clock while a program waits for short pieces of work** and no picture is due (571 instead of 323 pieces a second in its model). Large programs work like that. Behind a word, and measured here first.
2. yzddmr6 `ab1b60a` (stmtc233): Night Shift's colours computed in linear light. Only with Night Shift, which is off here.
3. yzddmr6 `b8dd03f`: every queued picture is programmed, against a pointer that stays behind. Not seen here.

## Requests to this repository, 29 December, afternoon

carlosqwqqwq sent two, both merged as their own commits (kernel 153): **8**, following the sensor could miss a turn at the moment it is switched on (`PanelTurn.cpp`), and **10**, a restart of the GPU could begin while the clock thread talks to the GMU
(`IcelandGpuPower.cpp`). In both, a store and the load after it had release and acquire, which do not order the two; they have `__ATOMIC_SEQ_CST` now. Checked in the kernel's own object code, by an experiment with two threads (both sides missed the other in
27 of 5,000,000 cases before, in none after), by the host tests, and by two starts: a GPU hang made on purpose was recovered in 21 ms, and 15 minutes of GPU load ran without a hang and without a loss of speed.

The 13 corrections of the community round are **not** taken as they are: with them, computing on the GPU was slower (three of the benchmark's tests by a third). Which one it is, is open.

**11** (simonpham, evening, merged as their own commit): the two test cases request 3's review had asked for, a CLOSE nobody answers and a second film that plays on while the
first one hangs. Only `stream_host.cpp` changes, so no round on the tablet. Three faults put into the driver on purpose: the new tests catch all three, the old ones only one.

## December 30 evening review

The 19:16 UTC+8 check covered 66 public repositories, including their default and development branches and latest releases.
One older repository name now points to the Uke port. Two repositories did not answer the public API. This repository had no open pull requests.
The following are local changes under test. The tablet still runs day116 while these checks proceed.

| Project and reference | What matters on the TB323FU | Evidence and limits |
| --- | --- | --- |
| [yzddmr6, OnePlus Pad 2 Pro, c457af4](https://github.com/yzddmr6/onepluspad-2pro-macos/commit/c457af4) | Separate short GPU jobs from steady display updates. This board already scales clocks aggressively. A local experiment adds a bounded floor after both displays go quiet. | Off by default. Kernel 163 linked. Host checks cover the decision, real switch, lab order and Metal results. The other board’s throughput figures do not predict performance here. |
| [M1nt-Ch0c0, OPPO Pad Mini, d54abbecc](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release/commit/d54abbecc) | A wildcard alongside named networks can still cause a wide scan during an AirDrop transfer. The local guard requires a recent actual transfer and a fresh survey. | Off by default. Kernel 164 excludes the connected access point from proof of freshness and invalidates in-flight cache updates on disconnect. The host tests pass. Transfer and discovery with a peer remain open. |
| [Songyt1110, OPPO Pad Mini, 6ad2c18](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release/commit/6ad2c18) | Report the connected channel’s width to System Information. The local worker can read the actual mac80211 channel context. | Kernel 164 linked. Simulated disconnects, expired updates and the Apple80211 flags pass. The behavior of System Information on the tablet still needs confirmation. |
| [TongHuaQWQ, Uke, 423539226](https://github.com/TongHuaQWQ/UniXNU-uke-macOS/commit/423539226) | This port already sends event 55 and provides channel information. A missing or unsupported frequency could still yield a bogus channel number. | The local conversion now rejects missing frequencies and guards the 4900–4999 MHz range. Host checks cover the boundaries and valid round trips. |
| [MiaM1ku, Y700 Gen 5, v0.2.26](https://github.com/MiaM1ku/Y700-5th-Gen-macOS/commit/9a65b2831) | Passing a const object to an IOKit property setter could select the Boolean overload and stall WindowServer. | Reviewed the two comparable DisplayPort property writes here. Their objects are mutable. No matching failure found. |
| [lenzhang, Xiaomi Pad 8 Pro, 7524d6c](https://github.com/lenzhang/UniXNU-xiaomipad8pro/commit/7524d6c36) | That port extended the initial GPU hold to 128 ms. The TB323FU already holds a qualifying series of frames for 260 ms. | Retained the local duration. A change needs local frame times and power readings. |
| [lenzhang, f76f262](https://github.com/lenzhang/UniXNU-xiaomipad8pro/commit/f76f262e9) | Avoid duplicate AppKit calls for identical keyboard geometry. The lifted keyboard needs an exact comparison. | A hidden panel test passed in three layouts. |
| [lenzhang, bf78f15](https://github.com/lenzhang/UniXNU-xiaomipad8pro/commit/bf78f15a4) | Renew a touch hint on movement. Here the existing driver already renewed every report, even with a stationary finger. | Optional mode 3 keeps the 200 ms interval and limits renewals to once every 64 ms. Host tests only. |
| [OPPO Pad Mini, 9c67c72](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release/commit/9c67c72a3) | The number of busy CPU cores affects the efficient clock on SM8845P. | No table changes here. The voltage and power measurements are specific to that SoC. |
| [yzddmr6, 34fcef15](https://github.com/yzddmr6/onepluspad-2pro-macos/commit/34fcef15) | End a high voltage charging session before restarting. The TB323FU firmware owns that negotiation. | Eleven kernel logs show normal channel closure. The input voltage at the instant of reset is unknown. No charger change. |

The baseline stays pinned. A change for Adreno 740 alone is insufficient reason to move the Adreno 840 userspace stack.
The tests cover code paths individually. No result in this table establishes a speedup on the tablet.

### More TB323FU reports

[simonpham’s port for this tablet](https://github.com/simonpham/legion-y700-gen5-macos/commit/f787acacc)
reports stale data when copying a newly cleared render target with a row pitch of 1,028 bytes.
In our day116 sources, the large buffer copy already orders the command processor against the caches.
The unaligned linear texture copy, small buffer copies and the edges of a larger 2D copy could miss part of that sequence.
Of 20 local command-stream checks, 15 detected missing ordering in the original build. All 20 passed with a local
experiment using the existing bulk-copy sequence, also with bulk DMA disabled. These checks examine commands.
Pixel comparisons on the tablet are still pending. The same report’s findings about texture views and surface locks
need separate tests.

[izhyvaiev’s draft for Ath12kWifi](https://github.com/UniXNU/Ath12kWifi/pull/34) enables optional station power saving.
The measurement came from a WCN7850 laptop. Our WCN7860 advertises the capability too. Leave it off here until
multicast reception and wake behavior can be checked, including the concern raised in
[PR 27](https://github.com/UniXNU/Ath12kWifi/pull/27).
