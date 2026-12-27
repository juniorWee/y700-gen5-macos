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
| `32a9fa3` seeking in films; `c0db519`, `afa7904`, `7097223` a processor lost at one start in fifty; `d98fc4b` the GPU named as Apple's for Unreal; `5b9963c` macOS 27.3.1 | Seeking: not compared. Lost processor: not seen here. We are on 27.3 | Small each | Low |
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
