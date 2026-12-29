# Plan: more real performance for daily work (2026-12-26)

What can still make this tablet faster at real work (Photoshop, DaVinci Resolve, a monitor on the desk, hours of load), in the order to try it. Written
from the code, the logs of rounds 80 to 98 and the community's work of the last days (`community.md`, section 2026-12-26). **Nothing in this plan has
been built or run.** Where a gain is called an estimate, nobody has measured it on this tablet.

"Series in use" is `patches/nm`; "0212" is `patches/nm212`; "the profiler branch" is `nm-a840-p3` with the capture fix, `patches/nmp3u`.

## Where the time goes today

| Limit | What is known | Source |
|---|---|---|
| **Heat rule** | From 40.5 °C of battery the GPU is held at 902 MHz, from 42.5 at 826, of 1200. In rounds 84 to 98 that rule, not the GPU's own heat (56 to 82 °C), held 53 of 99 busy looks. One round fell to 500 MHz, with the GPU at 62 °C and the battery at 44.5. Drags take 9 to 14 W, the idle desktop 3.9 | `performance.md`, "The thermal rules"; `IcelandGpuPower.cpp:1606-1642`; `baldur-idle.md` |
| **Memory path** | One access costs 138 to 170 ns, under Android 90. One core reads 41 to 54 GB/s, under Android 70. The system cache in front of the memory was never switched on; since 28 December the lab switches every slice on (rounds 133 and 134), the everyday image not yet | `baldur-memory-clock.md`; `performance.md`, "Rounds 133 and 134" |
| **Frosted glass** | 7 ms of GPU a picture, so 132 a second instead of 165. One full-screen framebuffer-fetch pass is 45 % of it | `performance.md`, round 88 |
| **Large programs** | No test of one. Known: wrong results from kernels with SIMD groups, a GPU restart after a dispatch of 0.5 to 1.5 s, at most 4 GiB of GPU memory a program, no argument buffers | `review-2026-12-25.md` part B; `NativeAdrenoSubmit.cpp:1801-1861` |
| **Monitor** | Every picture copied by the processors: 2.9 to 3.7 ms at 4K, 2 GB/s | `baldur-dp.md`, round 74 |
| **Memory size** | macOS gets 12.98 GiB, Linux 15.24 | `board.toml:418-422`; the tablet's own memory map |

Opaque windows already reach 165 a second under a finger (round 84), and the main windows of Photoshop and Resolve are opaque. For those programs heat,
memory and compute come before composition, and the plan is ordered so.

**How much of the glass frame follows the GPU's clock.** The fence wait is 7.0 / 7.4 ms at 1200 MHz (round 84), 7.9 / 8.2 at 902 (93) and 8.1 / 8.4 at 826
(94). Fitted as a / clock + b, the clock's part at 1200 MHz is about 2.5 ms and the fixed part about 4.7: some 60 % of the frame waits for something other
than the GPU's core. The memory clock is at its highest in all three (`minBw`, `IcelandGpuPower.cpp:1678-1681`). So for glass fewer bytes and fewer flushes
count for more than a higher clock. A calculation from three rounds, whose clock moved a little (1050 to 1200 MHz in the cool ones), not a measurement.

## The order

| | Change | What it should give | Effort | Risk |
|---|---|---|---|---|
| 1 | The new heat rule, `iceland-gpu-thermal=2` | 1050 to 1200 MHz where it is 826 to 902 today: up to a third more GPU under long load | Small, written | Medium: heat |
| 2 | Memory: the bandwidth counter repaired (2a), the system cache switched on (2b) | Processors nearer to Android's figures; GPU reads and writes of shared buffers | Small; medium | Low; medium |
| 3 | A plug-in for large programs: 0212, 0213, 0214, the ir3 order patch, a longer hang rule, and a work benchmark | Right results, no restarts, some blurs many times faster | Medium | Medium |
| 4 | The 45 % pass, draw by draw | Decides how glass gets under 6 ms | Small | Low |
| 5 | macOS told to draw less: Reduce Transparency | Glass as cheap as opaque: 7 → 2.6 ms | None | None |
| 6 | Video: sandboxed programs, HDR formats, the encoder, Resolve itself | Films and exports off the processors | Medium | Low |
| 7 | Upright framebuffer, measured with `baldur-rotate=0` | Up to 1 ms of GPU a picture | Small to measure | Low |
| 8 | The monitor: no polling, then no copy | 3 ms of processor and 2 GB/s a picture at 4K | Medium; large | Medium |
| 9 | 892 MiB more memory | Less swapping in large documents | Medium | High |
| 10 | Less heat made in the first place | Longer at full clock | Small | Low |
| 11 | Two hardware rings | A smooth desktop beside a long export | Large | High |
| 12 | Panel scanned directly | No turn, no second buffer | Large | High |

1, 4, 5 and 7 need no new driver code.

## 1. The heat rule

- **Hypothesis.** The present cap follows the battery, 23 °C and more below anything the GPU's own limit asks for. A rule by the chip's temperature, with the
  battery as the last guard from 45 °C, keeps 1050 to 1200 MHz through long work.
- **Change.** `iceland-gpu-thermal=2`, described in `performance.md` ("The new rule"); the image is `meas117-lab`. When this was written its header
  `GpuThermal.h` was still a draft and not in `package/adreno840`.
- **Measured by.** The rounds described there: the 900 s lab back to back until the battery passes 40.5 °C, two more, then the old image as the control. Read
  the `[iceland-gpu] live` and `cap:` lines and the glass drag (131 a second against 119).
- **Also needed: a steady load.** No lab mode keeps the GPU busy for long: 1750 measures the idle desktop, and the 900 s lab is mostly pauses. Add one that repeats
  item 3's benchmark (or the glass drag) for 20 minutes and writes a line a minute: GPU clock, watts, GPU, CPU and battery temperature. The clock of minute
  15 to 20 is the figure that matters for exports.
  Written 2026-12-26, not run yet: `baldur-lab-work=20`, image `workbench-lab` (`performance.md`, "The work benchmark").
- **Expected.** 902 → 1200 MHz is a third more for work that only waits for the GPU's core; glass gets a tenth. How long it lasts is unknown: the case can give
  off only so much, and after this change the battery reaches its guard sooner.
- **Next limit after it.** The processors have their own battery rule, 78 % of the clock from 42 °C and 55 % from 44.5 (`BaldurCpuFreq.cpp:52, 359-361`). It is
  left alone in this round on purpose. It will be the next thing an export meets.
- **Risk.** A hot case and an older battery. The limits to stop at are in `performance.md` (46 °C of battery, 100 °C of GPU).

## 2. The memory path

**Built on 26 December; the first round ran on 27 December (round 106):** the counter counts and its averages are plausible, its 2 ms peak is wrong (above the bus), and the
cache's lines were lost to the kernel's ring, now 1 MiB. The three `baldur-lab=880` images are built; the first ran on 27 December (round 122) and passed: the counter is usable, and mode 2 of the benchmark reads 64 to 65 GB/s with several cores against 65 for the fixed clock (46.6 before). Steps 2 and 3 (the cache's slices) ran on 28 December (rounds 133 and 134): every slice switches on and stays on, the GPU's tag is written; with `=3` mode 2 of the benchmark reads 7 % more, one access of 24 MiB takes half the time and the glass window makes 3 to 4 % more pictures; mode 1 (no request) loses 6 to 17 %, because the counter stands behind the cache and misses its hits. `=3` is the level to keep; before an everyday image: the counter's blind spot and a round with the screen off and on. How it is used, what to read and when to stop: `performance.md`, "The memory path", "Rounds 133 and 134".
It is a driver of our own (`package/BaldurPower/BaldurLlcc.*`), not a kernel patch as written below.

### 2a. The bandwidth counter counts, and is refused

- **Finding.** All 18 kernel logs that have the driver's own check say `counter: 48 MB read ... it counted 50331696 MB ... NOT usable`. The code divides the
  register by 16 (`BaldurMemory.cpp:78-100`), so the register held 0x30000300 to 0x3000030f. Its low 12 bits are 768 units of 64 KiB: **48 MiB, exactly
  what was read.** Something else stands in the upper bits. Linux's driver for this generation (`icc-bwmon.c`, BWMON v5) uses bits 0 to 11 of its count fields
  and a window of 20 bits; ours writes 24. So the counter is probably good and only the mask is missing.
- **What it costs.** `baldur-mem=2` runs without the bandwidth (every report says `0 MB/s on average`) and skips the part of its policy that raises the memory by
  the traffic (`MemoryPolicy.h:55-59`). It is a likely part of why mode 2 stays far below mode 3: 46.6 against 69.1 GB/s with several cores.
- **Change.** `BaldurMemory.cpp:78-100` and `:184-188`: mask the value; at the start read 16, 48 and 400 MB and print the raw register each time, which shows how wide
  the field is. If it is 12 bits it is full at 256 MiB, 5 ms at 50 GB/s, and the looks 100 ms apart need the counter's own window instead.
- **Measured by.** `baldur-membench` in modes 1, 2 and 3 (`debug.baldur_mem`), the `BALDUR Memory: 20 s by the work` lines, and the watts of the same stretch.
- **Expected.** Mode 2 near mode 3 under load (estimate). **Risk.** Low: more power when it asks for more. `baldur-mem=0` stays the way back.

### 2b. The system cache

- **Hypothesis.** The chip has a cache between everything and the memory. Linux switches its slices on at the start (`llcc-qcom.c`, `kaanapali_data`, activate_on_init);
  nothing under macOS does, so all traffic goes to the memory. That fits the long access time.
- **Change.** After yzddmr6 `13545f4`, `e85bb83` and `293672d`. A kernel patch behind a new word, `baldur-llcc`, in steps:
  1. `=1` only reads the state of slices 1, 9, 11, 18 and 31 through the broadcast-OR view at 0x34800000 (`live.dts:7612-7616`).
  2. `=2` activates the processors' slices: 1 (5120 KiB), the SMMUs' 18 (768 KiB) and 31 (512 KiB).
  3. `=3` also the GPU's, 9 (5632 KiB) and 11 (512 KiB), and tags its traffic with slice 9 in the two `GBIF_SCACHE_CNTL` registers.
- **What is different here.** Same chip as the OnePlus Pad 4, where the OR view can be read, and the AND view stops with an abort under Gunyah
  (`hakios_iceland_llcc.c` in UniXNU-iceland). yzddmr6 uses the AND view to see that every bank has finished and a bank's own page to count them. Here the OR
  view must do, and the number of banks (four) comes from the device tree. All writes belong before the audio DSP starts; after that they end in an SError.
- **Measured by.** `baldur-membench` (access time, one core, several cores), the glass drag's fence wait, item 3's benchmark; `baldur-llcc=1` and `=3` in turns.
- **Expected.** On their tablet: GPU writes 14.3 → 23.1 GB/s, reads 43.9 → 48.6, a partial redraw 0.13 → 0.07 ms, and **no gain for blurs, scrolling or video**. So
  hope for large pictures and buffers shared between processor and GPU, not for glass.
- **Risk.** Medium. Whether Gunyah lets the writes through on our chip is not known; if not, the tablet resets at the start. Boot from RAM only.

## 3. A plug-in for Photoshop and Resolve

- **Status, 27 December.** Image A ran (round 107): `5 of 8 tests right`, the three expected failures (`lanes`, `kernel3`, `kernel8`) and no other; the figures are the
  baseline in `performance.md`, "Round 107". B, C, D and Dh follow tonight.
- **Hypothesis.** The large programs are not limited by composition but by what the compute side gets wrong or stops. The series question of rounds 84 to 98 is
  open only here: on drags all series are the same.
- **First a benchmark for work.** The lab has nothing that measures it. One tool that uses only what macOS brings: a chain of Core Image filters on a
  24-megapixel picture, MPS convolutions, Vision's face detection, a film decoded, scaled and encoded again, one kernel of 3 s and one of 8 s. For each the
  time, the GPU clock and a comparison with the same work on the processors. Without the comparison silent errors stay silent.
  Written 2026-12-26, not run on the tablet yet: `baldur-workbench` (`performance.md`, "The work benchmark"); `workbench-lab` is image A below.
- **Change, one image after another.**

| Image | Contents | Question |
|---|---|---|
| A | Series in use | The base |
| B | 0212 with 0213 and 0214 of `test/a840-driver3` (`9c4cf0e`) and our 0002 to 0007 as they are rebased for 0212 | Are the results right? What do the 32 lanes cost? |
| C | B with yzddmr6's Mesa patch 0022 (`511603d`) | Blurs with many samples; the glass pyramid too |
| D | C with the new hang rule in the kernel | Ran 28 December as round 129: the 3 s and 8 s kernels right in all ten minutes, 7 of 8, no restart |
| E | D with `NATIVE_METAL_TIER2_ARGBUF=1` | Argument buffers, which both programs ask for (untested) |

- **The compiler patch.** ir3 fills the registers before the first texture fetch and then has to spill. On the A830 a blur of 243 samples went from 26 to 0.39 ms.
  It applies to the Mesa trees of 0212 and of the profiler branch without a conflict (dry run); it has not been compiled. How many of macOS's shaders are of this kind here
  is not known.
- **The hang rule.** Ours judges by the command processor's place every 500 ms: a single dispatch gets 0.5 to 1.5 s, any job 1.5 to 2.5 s (`NativeAdrenoSubmit.cpp:1801-1861`),
  and after 32 restarts in one start the GPU is given up (`BaldurGpuRecover.h:80-82`). yzddmr6 gives 10 s since 0.15.0, after Core ML jobs of 0.7 s had caused 147 restarts in 7 minutes. counhopig `ffa618c` is better: while the
  status says the GPU is shading, 10 s; when it is not, 0.5 s; then only the culprit's jobs are dropped. Check the bit on our chip first (theirs is bit 22 of `RBBM_STATUS`).
  `baldur-gpuhang=<s>` must still recover.
  **Status, 2026-12-28.** Our rule of that kind, `baldur-gpuhang-mode=2` with a cap of 30 s (kernel 126; `performance.md`, "The hang rule"), passed round 129: 28 jobs of
  2.5 to 8 s that the old rule would have restarted finished, none restarted, 7 of 8 tests right; it goes into day107's first boot line.
- **Measured by.** The benchmark in each image; then Photoshop (a large blur, Camera Raw, a filter gallery) and Resolve (a 4K timeline with a grade, an export) by the
  owner, with the kernel log read for `hang` afterwards.
- **What stays limited.** No indirect command buffers, no ray tracing, and 4 GiB a program because each one's addresses lie between 4 and 8 GB
  (`NativeAdrenoMetalV2.mm`, `recommendedMaxWorkingSetSize`). For Resolve the last one is the first to be raised, but only once the rest holds.
- **Risk.** Medium. All shaders are compiled anew. Round 60's green area came up with the newer series: look at the screenshots. The profiler branch must not go into daily use without its
  capture fix (rounds 86 to 91).

## 4. The 45 % pass

**What is known (round 88).** The test window is 1400 x 900 points of `NSVisualEffectView`, 2800 x 1800 pixels, 87 % of the screen. One frame under a finger: a pass at 370 x 223 makes
the blurred small copy (0.6 ms), then a full-screen pass with 6 draws takes 2.7 to 3.6 ms. The opaque window has neither. The pass's largest shader is tiny:
`fs=02082005` means at most 5 full registers, about 64 instructions, framebuffer fetch, no spilling (`pm4_a740_cabi.h:227`). So arithmetic is not what costs 3 ms.

**What it draws**, by inference: the blurred copy scaled up to the window, then the material's colour layers on top, each reading what is already there.

**Three explanations**, each with its test. All on the profiler branch with `nm-prof=1 nm-prof-every=64`:

| | If this is the cause | Test | Then |
|---|---|---|---|
| a | Memory: each draw reads and writes every pixel. Six draws over the whole window would be 242 MB; at the memory's limit (85 GB/s) that is 2.8 ms, which is what is measured. But the frame moved by the program has 16 draws in the same time, so not all are large | Per draw: time, area, shader. Print the pass's flags, which are collected already but not shown (compressed or not, loads, stores) | Tiles for this one pass; compression |
| b | The drains between the draws | `nm-fbfetch-drain=0` (`emitter.cpp:439-460`): the whole price of the drains, with trails allowed for this one test. Round 86 left out some and gained nothing | Merge draws; drain only where they overlap |
| c | The overlap mode, which flushes and overwrites | `NATIVE_METAL_FB_FETCH_SPM=1` (`sysmem_3d.cpp:786-805`), never tried; it needs a boot word for WindowServer, as our patch 0008 did for the profiler | Keep it if the pictures stay right |

**Tiles, looked at again.** They lost three times (rounds 85, 87, 91), but no pass in tiles was ever profiled. Round 91 moved the opaque window's framebuffer-fetch passes too, and those have
few draws to save on. The screen is 23.2 MB and the tile memory 18 MiB, so two tiles should do, and a pass with six full-size draws needs one load and one store instead of six of
each. Run `nm-fbf-gmem=1` with the profiler and compare this one pass: 2.9 ms in system memory against its time in tiles. If it wins there, the rule is "tiles only above so many
covered pixels a pixel of the target", in `rust/metal-plan/src/batch_builder.rs`.

- **Built 27 December, not run:** four images that time every draw of the pass, one for each test above and one with the profiler alone; how to read them and the rule if tiles win:
  [performance.md](performance.md), "The 45 % pass, draw by draw". The boot word for (c) is `nm-fbf-spm=1`; (b) needed none.
- **Change.** `native-metal-v2-ffi/src/lib.rs:10761-10840`: print the flags. `emitter.cpp:81`: a timestamp behind each draw of a pass over 2 million pixels, with scissor and shader number.
- **Expected.** If (a) and tiles hold, the pass falls to 1 ms or less and glass to about 5 ms a picture, near 165 a second (estimate). If none holds, item 5 is the answer.
- **Risk.** Low; RAM boots with the profiler, never daily use. Each armed submit waits for the GPU.
- **Status, 27 December (rounds 116 to 119, `performance.md` "Rounds 116 to 119").** (a) holds: the large draws run at the bus, 0.095 to 0.150 ns a pixel, with or without
  reads; the gaps are 0.5 % of the pass, so (b) is out and the drain-less round changes nothing; reads cost what blends cost, so (c) is out and the overlap round changes nothing.
  Tiles win the one pass they were meant for, 2.97 → 1.34 ms for the 16-draw pass, and lose everywhere else, because every pass in tiles loads the whole linear target (0.7 ms):
  the small 6-draw pass (2.3 to 2.6 times the target) 0.73 → 0.87 ms, the passes of many small draws 0.1 to 0.4 → 0.9 ms; the large 6-draw pass (4.4 to 6 times) 2.9 → 1.26 ms. The drag's pictures a second did not move in any round. So the rule "tiles only above so many covered
  pixels a pixel of the target" is the next build (`nm-fbf-gmem=2`, twice the target), with compressed full-screen targets as the other lever; and the finger's pass is 80 % one
  draw, WindowServer repainting the whole backdrop, which is item 5's question, not this one's.
  `nm-fbf-gmem=2` and `=3` (at least 2.0 and 3.0 times the target) ran on 28 December as rounds 132 and 131: the two heavy passes go to tiles and halve, but so does every pass of
  many small draws without a scissor (one target a draw by the rule), each losing 0.4 to 0.7 ms; the finger's drag stays at 131 a second with 3 and falls to 126 with 2. Neither word
  goes into the everyday image. Next: tiles by the record, a pass's signature and its last measured time (`performance.md`, "Rounds 131 and 132").
- **Built 28 December, run as round 144, every condition met: tiles by the record, `nm-fbf-gmem=4`** (`patches/nmgmem` 0016; `images/baldur-m3-pass45g4-lab.img`, 72,253,440
  bytes, from `local/scripts/pass45-lab.sh I`; its words are those of `pass45g3` with a 4).
  - *Why the time and not the area.* In rounds 116, 118 and 119, all in system memory, a signature (target size, draws, the fragment shader of each draw) was either always above
    1.5 ms (348 passes, 1.7 to 3.7 ms) or always below 0.92 (353 passes). One was both: 11 draws, nine times in rounds 116 and 119, 0.87 and 1.7 ms.
  - *The rule.* Only WindowServer, only targets of more than 2 million pixels. A new signature stays in system memory; after two times above 1.5 ms it goes to tiles; after two times there
    that are no shorter it comes back. Two times and not one, because a single pass can be held up (one of 2.6 ms in round 131 with a median of 0.85). One pass in 256 of a signature
    above the limit runs in the other memory, because the GPU's clock (342 to 1200 MHz) makes an old time worthless. `nm-fbf-gmem-us=N` sets another limit; the image does not use it.
  - *What it costs.* Each such pass has a timestamp before and behind it in every submit; nothing waits for them, but the barrier behind the second is a full one. The
    times per draw are off, they would lengthen the passes they judge.
  - *Expected (estimate).* Round 131's passes with the light ones back in system memory: 6.1 → 4.8 ms of GPU time a picture in the middle; round 116, all in system memory, had 6.5.
  - *Passes the round if*, in `prof-glass-2.txt` (`python3 -I tools/glass-rec.py FILE` checks the first two):
    1. the 16-draw pass and the large 6-draw pass say GMEM, about 1.3 ms, `rec=` about 2900/1300, but for the first two or three and the lines with `retry`;
    2. every other pass on the full target says SYSMEM, with a first time in `rec=` under 1500: the backdrop 0.7 to 0.8 ms, the passes of many small draws 0.2 to 0.5
       (a rare pass of 11 to 13 draws that takes over 1.5 ms may go to tiles as well);
    3. both drags reach pass45's pictures a second (131 by a finger, 130 by the program) and at most its share of late ones (12 to 14 % by a finger);
    4. the photographs show no block or line that pass45 does not have.
  - **Status, 28 December (round 144, `performance.md` "Round 144").** All four hold: the two heavy passes in tiles at 1.27 and 1.33 ms, every other pass in system
    memory, the drag 160 a second by a finger (1.4 to 1.9 % late) and 147 to 151 by the program (7 %), against 132 and 130 before; a profiled submit's GPU time 3.7 ms in
    the middle against 5.1 to 5.5. Next: the rule's patches onto the everyday series (`work/nmdayg`: nmday + the profiler's words 0008, the per-draw times 0013, the overlap
    word 0014, 0015, 0016), then the day check, the drag round without the profiler and the 900 s round on the candidate before it replaces day107. What they watch is
    listed at the end of the round's section; the drag round passes at 150 a second by a finger with at most 5 % late, 140 and 10 % by the program, the swap at most 7 ms
    (GPT-6.3 Astra's numbers). A monitor beside the panel and sleep cycles need the owner.
  - **Built 28 December, 04:25; its three rounds 149 to 151 passed at 05:20; the everyday image since: day108** (docs/performance.md "The everyday image day108": the drags at 162 pictures a second by a finger with none late, 153 by the program with 4.7 % late, swap 6.0 to 6.8 ms, commit time 350 us with none over 8 ms; the animations the same or better than round 98's; the table of 256 signatures was full before the first drag, 554 made and 298 dropped by the end of the round, judged below) (`local/scripts/d108.sh`: day107's words on `work/nmdayg`, `nm-fbf-gmem=4` on the first line, which
    had no room at its limit of 1000 bytes until `baldur-gop-sample=1`, a diagnostic of the splash picture, left it) and its three rounds `day108-check-lab` (600 s),
    `day108-drag-lab` (480 s, the two drags without the profiler, `baldur-pace=1` and no `baldur-lab-apps=0`) and `day108-anim-lab` (900 s), in the twelfth night queue.
  - **The full table of signatures, judged 28 December: no change to day108; no coarser signature.** The counting line stands 13 times in round 150's whole log (the report shows only its last minutes):
    - *Where the signatures come from.* The table was full before the first drag began (277 made, 183 of them in the 36 s before it, while windows came and went). The first drag made 162, the change
      of windows between the drags 50, the second drag over the same path 1 in 19,900 passes. Not the dragging: what is new on the screen.
    - *Why so many.* The light passes: in round 118 one of them has the same three fragment shaders in 119 passes, but 17 different lengths of their runs. The two heavy ones always draw the same (16
      draws, 54 of 54 passes; 6 draws, 61 of 61).
    - *What a dropped record costs.* A light one nothing: a signature without a record goes to system memory, where it was. A heavy one is dropped only after 256 other signatures without a use, and
      learns again in 5 passes with three pictures under way (simulated), about 8 ms of GPU time in all. Round 150 has `to_tiles=5` in 55,288 passes, first learning included. In the second drag 20.5 %
      of the passes went to tiles and the look-backs came at 1 in 256 of those, as they should: nothing was learned again there.
    - *Why not coarser.* By round 144's sample, steps of powers of two put the 16 draws (2.9 ms) with a light pass of 24, and no draw count at all puts 70 heavy passes with 77 light ones of 0.11 ms (by
      the profiler's shader statistics, not the shaders themselves). The shorter of two times counts, so such a mixed signature stays in system memory: 1.6 ms lost in every picture, for good.
    - *If a new series is built for another reason:* 1024 records instead of 256 (48 KB; the search 0.37 us a pass instead of 0.12 on the Mac, about 1 us a commit of 350), the size in the log line from the
      constant, and a count of the passes over the limit in system memory that were no look-back: a heavy pass whose signature is new every time is not seen by today's counters. Not "drop the light
      ones first": simulated, a table full of heavy records that never come back then keeps a new heavy pass from ever being learned.
    - *When it would be worth a build of its own:* a day's log with more than one `to_tiles` in 500 `passes` (1 % of the passes slow while learning; round 150: one in 11,000).
  - **The everyday series, 28 December: `patches/nmdayg`, built as `work/nmdayg`, not run.** nmday's 0001 to 0009 unchanged, then 0010 (nmgmem 0008), 0011 (0013), 0012 (0015),
    0013 (0016) and 0014, which is new. nmgmem 0014 (`nm-fbf-spm`) is not needed and not in it. Every header says what differs; 0013's answers the points to watch.
    - *What the port found.* The everyday base (9a11129) is 51 upstream patches older than round 144's. There the barriers that `nm-fbf-gmem` puts into system-memory passes, and a fence inside
      a tile, invalidate the colour and depth caches without a clean: what the draws before them left there is lost. Round 144's base has upstream's 0156 against that. 0014 brings 0156's
      barrier, only with the words 2, 3 and 4. `nm-fbf-gmem=1` has the fault on this base, in nmday too: do not use it there.
    - *Also in 0014.* The records start again after a GPU recovery; the first look back of a signature comes at a time of its own; one line in WindowServer's unified log at most every 10 s,
      `nmv2-pass-emit-fbf signatures=14/256 made= dropped= to_tiles= to_sysmem= retries= passes= tiles_asked= restarts=` (`plug-in.txt` of the lab has it). For the day check: `dropped` 0,
      `to_tiles` + `to_sysmem` small against `retries`, `restarts` 0 without a recovery.
    - *Checked on the Mac.* Without the word the 878 command streams of the emitter's tests are nmday's, word for word. With it, a full-screen pass with a fence, with the light barrier and
      with neither gives the same packets as round 144's series, in tiles and in system memory.
    - *Not checked.* Anything on the tablet: times and pictures on the older base first of all, then a recovery, sleep, a second display, a day's signatures.
    - *For nmday itself.* 0156 also cleans before a compute or blit barrier into a colour target behind a draw. The plug-in in daily use does not; that is a change for every picture and wants its own round.
  - **29 December: the jobs of 50 to 98 ms at the first full screens with the monitor (round 210) are most likely not this rule's doing**, and the logs cannot say what they are: WebKit has them too, without the rule.
    No first-time rule was built; `nm-fbf-gmem=5` (`patches/nmslow` 0015) is the rule and a record of what a long job is made of. Evidence, pass conditions and the terms of a first-time rule: [slow-gpu-jobs.md](slow-gpu-jobs.md).

## 5. macOS told to draw less

- **Hypothesis.** System Settings > Accessibility > Display > Reduce Transparency makes these materials opaque, so neither the small copy nor the full-screen pass is drawn.
- **Change.** None in code. Set it by hand on the tablet. `BaldurDesktop/tune.sh` sets three animation defaults and nothing about transparency; writing the `com.apple.universalaccess` domain
  from a script may be refused.
- **Measured by.** The glass drag of the 900 s lab with the setting on: fence wait and pictures a second against 7.0 ms and 132. Then the menu bar, a menu over a picture, the
  Dock and Mission Control by eye.
- **Expected.** The opaque window's 2.6 ms and 165 a second (estimate; that macOS 27 still honours it for this material has to be seen). It also saves heat, which item 1
  turns into clock.
- **Risk.** None for the system; a matter of taste, so an entry in the Y700 menu and the owner's choice, not a default.

## 6. Video for DaVinci Resolve and the browsers

What works: H.264, HEVC, VP9 and AV1 in 8 and 10 bits to 4K in hardware, 296 pictures a second in 4K (`baldur-video.md`, log 55).

| Step | Change | Source | Measured by |
|---|---|---|---|
| a | Resolve itself, with an H.264 and an HEVC film. The driver appears about 110 s after macOS and a program started earlier stays with software: start it later | - | The driver's session lines in the kernel log; processor load while playing |
| b | A decoder plug-in for programs in a sandbox (App Store programs, Chrome, Firefox), shown by the kernel in `/System/Library/Video/Plug-Ins` | olivezane `0953c30`, `7cc1b91`; yzddmr6 `userland/video-service` | A 4K film in Safari, Chrome and Firefox with the session lines beside it |
| c | Formats 540 and 543 in the plug-in, without which HDR films are black | olivezane `ef9ea1e` | An HDR10 film |
| d | The encoder, `baldur-video-enc=1`, already in our code and never run | `baldur-video.md:27` | An HEVC export with `avconvert`: time, watts, the file compared |
| e | A memory vote while decoding | yzddmr6 `35d51dd` for the pattern | 8K or several streams, if ever short |

- **Expected.** Playing and exporting without the processors, which are the hottest part of the chip. ProRes, 4:2:2 and HEVC 4:4:4 stay in software: for Resolve use optimised media in HEVC or
  H.264 4:2:0.
- **Risk.** Low for a to c. The encoder has never run: a wrong command stops the video processor, not macOS (expected, not proven).
- **Status, 27 December (round 115, `performance.md` "The video round").** b and c pass: the plug-in decodes in hardware from inside a sandbox, Safari played 1,628 pictures in 56 s with
  none dropped, formats 540 and 543 are right. d: the encoder works, 240 pictures/s at 1080p, 55.6 dB (8 bit) and 61.2 dB (10 bit), the 720p export in 4.5 s; the 4K to 1080p export
  takes 37 s for 20 s of film because the scaling between decoder and encoder is software (no `AppleM2ScalerParavirtDriver`). So the plug-in goes into the day image (kernels from 121 on
  have it on), `nmhdr/0008` joins the plug-in series, `baldur-video-enc=1` waits for a scaler. a and e: not run.

## 7. The upright framebuffer, measured first

- **Hypothesis.** Our GPU turn costs 0.95 to 1.2 ms a picture. If WindowServer draws upright itself, that pass goes, and the panel could scan its picture (item 12).
- **Change.** `baldur-rotate=0` (`PanelTurn.cpp:414`), and landscape set by `baldur-rotated` or System Settings. No build. Not run yet (`review-2026-12-25.md`, A4, 3).
- **Measured by.** The GPU's busy share and the fence wait for the opaque and the glass drag against round 98. No port has published what the rotated composition costs.
- **Expected.** Between nothing and 1 ms a picture. **Decides** whether item 12 is worth building.
- **Risk.** Low: an odd login screen, touches turned.

## 8. The monitor

- **8a, small.** `BaldurDpDisplay.cpp:598-609` waits for the GPU by asking every 50 us for 2 ms and then every millisecond. Wake it by the fence interrupt and the
  controller's vertical blank. Measured by `kernel_task` and watts with the 4K monitor attached and nothing moving, then a film.
  Written 2026-12-27, not run yet: `baldur-dp-wait=2`, in `images/baldur-m3-dp120-lab.img` (`performance.md`, "The monitor's waiting and the GPU's floor"). The controller has no
  interrupt in this port, so the refresh comes from its line counter. The wait for the refresh, not the one for the GPU, was the larger.
- **8b, large.** The monitor's pipe reads WindowServer's surface. For our display controller the source is UniXNU-iceland, `hakios_iceland_dpu.c:2926-2946`
  (`icedpo_direct=1`, no dock result yet); on other chips it runs: chenyuhao0628 `7cbb759` (1440p60, 1,383 of 1,383 pictures), yzddmr6 `a81cf47` and `7d75086` (4K60). The monitor needs no turn, so it is easier than
  the panel, and it teaches the SMMU part of item 12. The copy stays for every picture that does not fit.
  **Status 28 December, 11:10: started, the owner's call.** The first attended day109 (log 153, a 4K60 monitor attached) measured the copy at `made in 4723 us on
  average (the copy itself 4207), the longest 13912 us` a picture, and Safari's drags and resizes stutter on the monitor; the owner asked for this item next. The
  dp-direct session builds it as `work/drivers/dp-direct/` on kernel 127 (`local/scripts/kernel127.sh`), behind `baldur-dp-direct=1`, off by default, with
  `images/baldur-m3-dpdirect-lab.img` for a 600 s round with the owner's monitor; the acceptance is the same line without the copy, every picture shown, no
  underrun.
  **Status 28 December, 15:20: second version built, not run.** The first image ran as log 162: the picture was there but every one was copied, because the
  touch driver (and Wi-Fi, audio) route their streams to the display's SMMU bank 2, so translation there was refused (`SMMU: entry 0 shares the display's
  bank 2`). Second version: the stream gets a bank of its own (77 on the tablet), the reason of a refusal is in the log; image
  `images/baldur-m3-dpdirect2-lab.img` (kernel 127 of 15:19). Before that: `work/drivers/dp-direct/` (three patches, README), host tests pass on the Mac
  (`tests/run.sh`: the SMMU register sequence, the move of the stream and the latch against the model, the table walked as the SMMU would); two reviews by
  GPT-6.3 Astra folded in. Design and what to watch: `baldur-dp.md`, "Direct scan-out". Kernel 127 (`logs/kernel127.log`) = `src/` as it stood (kernel
  129's three patches, corrected forms; the USB-plug series) + `dp-mixers/0001` and `0002` + the series; first image
  `images/baldur-m3-dpdirect-lab.img` (600 s, nobody drives, collection at 500 s; words checked). Proof wanted in the log: `the copy itself 0`, `scanned directly:
  300 pictures`, `0 looks with underruns`, no `given up`, no `the SMMU refused`.

  **Status 28 December, 15:58: third version built, not run.** The second image ran as log 166: refused again, by the driver's own verification this
  time. Bank 77 took every word but bit 12 of the control word (ASIDPNE, 0x1127 written, 0x127 read), which this SMMU does not keep (the USB driver's bank
  reads 0x27 for its 0x1027 too); the 0x400 in the fault word is the read-only FORMAT bit. The third version requires back only the bits the hardware keeps
  (M, TRE, AFE, CFRE, and CFCFG clear), still writes the whole word, writes the TLB sync words all ones (Linux's dummy on Qualcomm chips), never retries a
  route move that was not confirmed, re-reads the entry right before the write, and pins the non-global leaves with a static assertion; two reviews taken
  into it (`work/drivers/dp-direct/README.md`). Kernel 127 of 15:57, `images/baldur-m3-dpdirect3-lab.img` (15:58, sha256 2a6631ad841d…), host tests and the
  compile check pass. The next monitor round waits for the owner.

  **Status 29 December, 10:30: engaged; zero-copy proven on the 4K monitor (log 195).** The third image ran with the owner: the stream translates on
  bank 77 (`control 00000127, ASID 78`), every picture at 2560x1440 and 3840x2160 was pointed to and none copied, through an unplug and a replug: `made in
  142 to 3268 us on average (the copy itself 0)`, `a processor busy for 279 to 491 us each` against the copy path's 4723 us made and 3611 copied (log
  153); `taken up 9 to 13 ms after the flush on average, 17.2 ms at most, 0 later than one and a half refreshes`, the wait for the next refresh, which is
  the hardware's and WindowServer's, nothing to tighten; `6 surfaces mapped, 0 SMMU faults`, `0 looks with underruns` over 5688 pictures at 4K. The round
  ended at 412 s with an orderly restart macOS asked for, 9 s after the owner's unplug and a reversed replug without DisplayPort; the display's lines show
  nothing wrong before it, the cause is open. Dragging on the monitor feels fine to the owner; enlarging to full screen still drops frames, which is
  composition (the GPU's zoom of a 4K layer), to be measured in the resize lab's round with the monitor (`docs/baldur-dp.md`, "The frame drops when
  enlarging"). For the everyday image: the default turned on in the code (the words have no room), the panel's start check taught the display's bank or
  the translation made to wait for the panel's start, the bank re-read at every mode when sleep comes, then the three everyday rounds with the monitor
  and a night (`docs/baldur-dp.md`, "For the everyday image").

  **Status 29 December, 11:10: fourth version built for the everyday image, not run.** On by default (`baldur-dp-direct=0` the way back; the everyday
  words have no room for a word), the panel's start check accepting the display's own bank (a monitor attached at boot keeps the panel's three buffers;
  three host cases, one with the real table), the picture lines split (the GPU's wait apart from the mapping, hand-over gaps, the take-up in refreshes);
  `work/drivers/dp-direct/patches/0004`, reviewed, both drivers' host tests pass. Kernel 141 (`kernel.macho` dc1b243b63e8…); images on day110's words:
  `images/baldur-m3-day110dp-check-lab.img` (the day check, 600 s, unattended tonight) and `images/baldur-m3-day110dp-anim-lab.img` (the 900 s round of
  animations, the owner with the monitor). To watch: the day check as day110's, with `direct scan-out (baldur-dp-direct=1): table at` at 70 s and the
  panel's `three buffers`; the monitor round with `scanned directly` every look and the copy itself 0, the panel's `translates, the two gigabytes below
  4 GiB one to one` if the monitor is attached at boot, and the new lines saying where the enlarge-to-full-screen drops are (`waited for the GPU … over a
  refresh`, or `handed over: … gaps`). Then the bank re-read when `baldur-sleep` comes, the drag round, a night.
- **Expected.** 3 ms of processor a picture and 2 GB/s at 4K60 gone, and with them some of the heat the owner feels with the monitor attached.
- **Risk.** Medium, for the monitor only: underruns, a picture shown before it is finished.

## 9. More memory

- **Finding.** macOS starts at 0x8c0000000 and gets 12.98 GiB. Two runs of the same bank below it are plain memory to Linux: 759 MiB at 0x880000000 and 133 MiB at 0x8b0000000,
  **892 MiB** together. Below 4 GB there are more pieces, but our monitor buffers, the video firmware and the splash picture live there.
- **Change.** The method of UniXNU-iceland (`iceram_more`, `patches/xnu-12377/0014`) and mccding (`ae01ac7`, `55b5bfa`): add the runs behind a word and test every page before macOS gets it. First
  only read and compare a pattern (one start), then hand over the smaller run, then both.
- **Measured by.** `hw.memsize`, the page test's line, a night of use without a panic; swap figures with a large document.
- **Status, 2026-12-27.** `baldur-more-memory` in kernel 123; the first image `images/baldur-m3-mem123-lab.img` with `=1` (tests, gives nothing) ran as round 121 and passed: the 133 MiB at `0x8b0000000` hold their contents for 13 minutes under macOS, `tested .. ok` twice, no panic (`performance.md`, "Round 121"). Two clean rounds of three: round 127 on kernel 124 the same, no page wrong ("Round 127"); the third (`memvideo-lab`, a film under the test, kernel 126) ran as round 130 and gave no result: the ring had lost the test's first lines and no later one came ("Round 130"); `memvideo2-lab` (round 143) showed why: the image lacked the loader's table of free memory (`owned_memory_outside_ranges`), which only `mem123-lab.sh` added, so the test refused as it must; `memvideo3-lab` has it and passed as round 147 (`tested 133 MiB .. ok` twice, before and after the film, 0 pages differ): three of three. Next: `=2`, the round that gives macOS the 133 MiB (`performance.md`, "Who owns what there", step 2). **The 759 MiB run is
  out:** its first 96 MiB are `lcp_dare_region`, which the hypervisor lends to protected owners. The 133 MiB run has no other owner. So item 9 is 133 MiB for now (1 %), and 796 (6 %) if the 663 MiB
  behind the reservation are ever taken as a run of their own. Owners, log lines and the rule from `=1` to `=2` to `=3`: `performance.md`, "More memory".
  **Status, 2026-12-28, 11:25.** Step 1 done (rounds 121, 127 and 147 clean) and step 2 done: round 155, `mem123b-lab` with `=2`, the owner at the tablet
  with a 180 MB film: macOS got all 34,048 pages and used 16,086 of them, `hw.memsize` +133 MiB, the page test ok, no panic. Step 4 under way: rounds 157
  to 159 (the film round under `=2` twice, the quiet round once, 900 s each) clean, macOS using 22 to 52 % of the pages; the night goes on with the
  animations' tests under `=2` (`mem2anim-lab`) and the film round in turns (`tests/night16.sh`) before the word comes near an everyday image.
  **Status, 2026-12-28, 17:50.** Step 4 met: rounds 169 to 172 (the animations' tests and the film under `=2`, twice each) clean, eight rounds of `=2`
  in all without a fault. The word goes into an everyday candidate of its own after the base move's candidate (day110 on kernel 133, then day111 with
  `=2` and the table line), so that a fault can be told from the base's.
- **Expected.** 7 % more memory with both runs, 1 % with the smaller alone. It helps when memory is short and otherwise not at all.
- **Risk.** High: a page that somebody else owns corrupts data, perhaps files. Never on the owner's daily data before the test has passed several times.

## 10. Less heat made

Each of these gives item 1 more room. Measured by watts and battery temperature over the 20 minutes of item 1.

| | Change | Why |
|---|---|---|
| a | `debug.baldur_cpu_floors=1` during drags | While pictures move, the processors are kept at 58 % of their top level, though the busiest core is 12 to 40 % busy in most looks. 30 % may do. At rest it changed nothing (round 75). Watch the late pictures: clocks held high did help small animations (round 67) |
| b | `baldur-charge-limit=80` with the cable in | Charging warms the battery, the very sensor the rule reads. In the lab the battery is always full, so this is a matter of daily use. The limit has not been seen working yet (`baldur-platform.md:50-51`) |
| c | The GPU's floor of 902 MHz while pictures move, however little there is to do (`IcelandGpuPower.cpp:1430`) | Opaque drags need 2.6 ms of 6. Try 726 MHz as the floor (a build). Written 2026-12-27, not run yet: `iceland-gpu-floor=726`. By the logs and a model it lowers the clock of light pictures only; an opaque drag is at the top by the demand rule |
| d | What repaints about 16 times a second on an idle desktop (`baldur-idle.md`) | 5.9 against 3.9 W |
| e | A driver for `quiet-therm`, the sensor on the board that Android goes by | The case's real temperature instead of the battery's (`performance.md`, "What the tablet's own files say") |

## 11. Two rings

- **Hypothesis.** With one ring the desktop waits behind every long job. yzddmr6's animation beside 100 ms compute jobs: 10 pictures a second with one ring, 113 to 120 with two and preemption.
- **Change.** Their nine commits (`36ccd54` to `73bc7f8`, listed in `community.md`), after UniXNU/Adreno740's corrections of 25 December (`7bc4d61`, `e28e82b`, `f24b2ab`), which our copy of 18 December does not have.
  Our GPU turn refuses to run with preemption (`BaldurGpuTurn.inc:110`) and would have to move to the desktop's ring.
- **Measured by.** The drag beside item 3's 3 s kernel. Before building, run it as things are: it shows how bad it is today, and whether the turn falls back to the processors after three late pictures (`PanelTurn.cpp:79, 210-217`).
- **Risk.** High. After items 1 to 4.

## 12. The panel without a turn

Only if item 7 shows a gain and 8b runs. `icedpu_ubwc=1` in UniXNU-iceland is for our display controller ("0 errors" on their tablet); chenyuhao0628 `b2eb8a9`, `c50b182` and `ddafbe0` show the
upright desktop on the same panel size. It would save the turn (0.95 to 1.2 ms of GPU), a second buffer, and with compression part of the memory traffic of every picture. Large and risky: a black panel until it is right.

## Small things on the way

- **Fewer shader compiles.** Ran 27 December (round 120, `performance.md` "Fewer shader compiles"): passes, no shader compiled twice in any of 36 programs, so the 30-compiles question is closed for our series; the plug-in goes into the everyday image. Was: `images/baldur-m3-shader-lab.img`. NativeMetal PRs 124 and 126 stop compiling one shader up to 30 times, but the passes that did so came after the NativeMetal
  we use; ours compiles each shader once, and each vertex shader twice, which the port ends. Little to gain (15 to 20 % of the compile time at best, 1 % over all); the new count in the log shows whether anything is compiled again.
- **Services on the small cores.** UniXNU PR 442, `sched-daemon-ecore` in UniXNU-iceland (their `0016-scheduler-ipc-debug.patch`, about 120 lines). Looked at on 27 December, not taken: our kernel does it already.
  `0008-sm8850-amp-edge-scheduler.patch` gives the ordinary and background work of every group, services and programs alike, to the six cores of the first cluster, nothing changes that later (Apple's
  controller, which would, does not run here), and a fast core may take such work only while it has none. Their code would do something else here: it moves the ordinary work of
  every program that is *not* a service to the two fast cores. On UniXNU-iceland it is not even compiled (`CONFIG_SCHED_EDGE` needs `__ARM_AMP__`, which their board leaves out), so their "PASS" says nothing about it.
  What it would take to go further: first measure how much time services spend on the fast cores (`proc_pid_rusage`, `ri_user_ptime` and `ri_system_ptime` against the whole, under the 20-minute load). Only if that is
  more than a few per cent: forbid the fast cores to take a service's work (the steal path in `sched_clutch.c`, by `trp_apptype`), about 40 lines behind `baldur-ecore-daemons=1`.
- **The kernel's own checks off.** Found on 27 December (`community.md`): `validation_disables=0x11C44` on the first boot line switches off what a DEVELOPMENT kernel checks and Apple's does not. yzddmr6 got
  16 to 18 % off every program start by leaving the assertions out. Ran 27 December as rounds 123 and 124 (`performance.md`, "The kernel's checks"): forks 12.7 %, program starts 11 %, system calls 8 % and
  fresh memory 12 % faster, nothing else changed; in day107's first boot line (`local/scripts/d107.sh`).
- **The clock read without a trap.** yzddmr6 issue 364: 170 → 40 ns. No such patch was found in our tree; measure with a small loop first.
- **Storage completions on their own thread.** chenyuhao0628 `5f07be9`: random reads +36 %. Ours reads 4 KiB in 55 us and 2,050 MB/s in sequence, so late in the list.

## Not now

TurnipMetal on the A840 (nobody has it; it is the fallback if item 3 fails, see the end of the review); layers in the display controller (froze macOS); a boost of the processors for
animations (no gain in rounds 72 and 82); the GPU's sleep between pictures (yzddmr6 issue 657, a lock-up on battery) before item 1 is settled; the Hexagon processor as a neural engine (mccding).

## Rules for the rounds

1. One change a round, the control in the same session, and the battery's temperature beside every figure. Cool means under 35 °C (rounds 96 to 98); item 1 is the only one that wants heat.
2. The figure comes from the drag report or the benchmark, the reason from the kernel log.
3. New `nm-*` words have to stand on the first line of boot arguments, which is nearly full (`board.toml:400-413`); check that the word was read before believing a result.
4. The first three to run: **1** (the image is described and nearly ready), **2** (2a and `baldur-llcc=1` in one kernel, then `=2` and `=3`), **3** (the benchmark with image A, then B and C). Items 4, 5 and 7
   need little and can fill any free round.
