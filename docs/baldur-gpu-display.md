# Display turn by the GPU, GPU sleep, GPU recovery, even pictures

Additions to `package/BaldurGopDisplay` and `package/adreno840`. All are off unless a boot argument says otherwise.

## Turning the picture

macOS draws in landscape, the panel is portrait, so every picture is turned by 90 degrees before it is shown. The processors do that by default
(1.4 to 1.6 ms a picture). The display controller of this chip cannot rotate.

| argument | meaning |
|---|---|
| `baldur-turn-diff=1` | write only the 16 x 16 tiles that changed. It still has to read the whole picture |
| `baldur-gpu-turn=1` | the GPU turns the picture and the display's thread waits for it |
| `baldur-gpu-turn=2` | the GPU does it right behind WindowServer's own work |
| `baldur-gpu-turn=5`, `6` | as 1 and 2, and also looks into the processors' caches; only if stale pixels show |

Measured (tests 36, 39, 40): the GPU needs 1.2 ms a picture, done 1.3 to 3 ms after it was given to it. But it stands in line behind the programs' own
work, so more pictures miss their refresh than with the processors (8 % instead of 5 %). The processors stayed the default until round 79
(2026-12-24, docs/performance.md): with a Safari-sized window moving, the processors' turn runs inside the swap call on WindowServer's own
thread (26 % of that thread's time), while `baldur-gpu-turn=2` takes it off the thread, shortens every picture's way to the panel by about 1 ms
(3.9 against 4.1 to 4.5 ms on average), leaves fewer pictures late (10.9 % against 11.6 to 19.5 %) and saves 30 % of a processor while
anything moves (kernel_task 37 % to 8 %). From day104 the everyday image carries `baldur-gpu-turn=2`.

Log: two `BALDUR Turn:` lines every 10 s at first, then every 5 minutes; `BALDUR GpuTurn: ...` for the GPU. After a lost, wrong or late picture the
processors take over for the rest of that start.

## GPU sleep

`baldur-gpupower=1` only measures (`BALDUR GpuPower: <s>s busy=...% gaps=...`), 2 lets the GPU core lose its power between pictures while the panel is
dark, 3 also while it is lit, 4 also stops its controller on a dark panel. Levels 2 to 4 need `baldur-gpuidle=1` for the panel's state.

Level 3 in tests 45 and 46: the GPU lost its power whenever nothing moved for 0.2 s, was back after 0.2 ms each time (0.24 ms at most), and no picture came
later for it. In test 41 it had slept only once per start: the driver took the last picture for unfinished work for ever. What it saves is not measured yet.

## Even pictures

`baldur-pace=1` gives root `/dev/baldurpace`, the time at which each picture is handed to the panel. `sudo launchctl asuser 501
/private/var/ngpu/bin/baldur-smooth --user 501` opens a window, taps ten times on and beside its round buttons and prints how evenly the pictures came;
`--watch 60` measures whatever moves in the next minute. Times only, no pictures.

| test | what differs | animation of the round buttons, first tap left out |
|---|---|---|
| 43 | light sensor without the filter | 96 pictures a second, 56 % later than 1/120 s, first one after 405 ms |
| 42 | light sensor with the filter (`baldur-light-calm`, see baldur-light.md) | 165 a second, 0.6 % later, first one after 19 ms |
| 46 | macOS has no light sensor | 164 a second, 1.0 % later, first one after 16 ms |

With `baldur-gpu-calls=1` the graphics driver keeps the time of every call programs make (`package/adreno840/GpuCalls.h`), and `baldur-smooth --full` prints
which of them fell into the longest gap, and whose. For images made to measure: the record takes 8 MB, and any program may read those times.

So it was the fades of the brightness that made small animations stutter. Two more things were tried and changed nothing we can measure, so they are off:
`baldur-turn-async=1` (a thread of its own turns the pictures; `2` alternates every 512 pictures for a comparison) and `iceland-gpu-burst-busy=<percent>`
(pictures in a row raise the GPU's clock only when it is that busy). `patches/nm/0003-windowserver-texture-pool.patch` keeps WindowServer's blur textures for
30 s instead of 1.5 s, so a second tap finds them; it is on.

**A second refresh for heavy pictures** is on. WindowServer has one refresh, 6 ms at 165 Hz, from the start of the drawing to the panel. With Core Animation's own
option CA_FORCE_TRIPLE_BUFFERED_LATENCY it has two. UniXNU's Metal plug-in switches it on for every tablet since 5a3b1bf;
`patches/nm/0006-windowserver-triple-buffering.patch` makes it a switch for a running system: `notifyutil -s org.baldur.triple 2 -p org.baldur.triple` for off,
1 for on. Log 55 measured both ways: pictures of a small button animation that came later than 1/120 s went from 5.1 % to 0.1 %, and the first picture after a tap
came no later than before. For the change to full screen the two runs are not comparable (macOS drew different animations), so there is no result.

**The change to full screen still loses pictures.** In log 55 it has gaps of 40 to 130 ms. WindowServer's main thread is not the reason: it waits for messages in two
thirds of the samples. In one change the graphics calls that free memory take 110 to 130 ms together, allocations about 55 ms (some 570 MB) and mappings 30 ms.
Freeing later and keeping textures for the next picture are the next things to try.

## Slow pages in System Settings

Opening Displays kept that page's main thread waiting 0.8 to 2 s for one thing, a small picture of the wallpaper (logs lab49 to lab52). The default wallpaper of
macOS 27 is HEVC 4:4:4 in 40 tiles of 512 x 512. Qualcomm's decoder has no 4:4:4, so Apple's software decoder does it, about 33 ms a tile, with one GPU step for
each. An M3 needs about 2.4 ms a tile on its processors. Looking up shaders in the cache is not the cause (0.03 to 0.3 ms each on a Mac), nor are the GPU's commits
(0.07 ms on average on the tablet).

`/private/var/ngpu/bin/baldur-steps --picture FILE` and `--gpu` time the steps one by one: the picture as the page makes it, an empty GPU command after pauses of
0 to 250 ms, a copy into a shared picture and reading it back, and a Core Image step with and without a new context. The lab images run it (steps.txt, and
steps-samples.txt.gz with what the threads were doing). Log 55: a small picture of the default wallpaper takes 1.18 s (2.09 s the first time), one of Sonoma Horizon
1.16 s, both in the software decoder; a Core Image step takes 1.6 ms, 17 ms with a new context. So the decoder is the whole delay. A wallpaper that the
video decoder can read (4:2:0) avoids it.

## WindowServer waits for the display

WindowServer looks for displays once, 0.1 s after its start. When the display driver was not registered by then, macOS drew on a virtual display and the
panel kept the kernel's text (test 44; the two were never more than half a second apart). XNU patch 0126 holds WindowServer's start until the driver is
there, ten seconds at most. Log: `baldur: WindowServer waited ... ms for the display`.

## No notch

The profile's Mac17,11 has a camera notch and an OLED panel, so macOS drew a black pill into the middle of the menu bar and shrank an upright desktop to
leave room for it. `partially-occluded-display = 0`, `oled-display = 0` and `supports-burnin-mitigation = 0` in board.toml did **not** change that (seen by
hand on 2026-12-23). The other two places are `artwork-device-subtype` (1986 in the profile, the height of a phone's screen with a notch or island; now 0)
and `has-round-cornered-mac-display` (now 0). macOS keeps no copy of these answers ("No persisted cache on this platform" in its log). Checked by eye on 2026-12-23: the pill is gone from the menu bar.

## Recovery after a hang

`baldur-gpurecover=1` writes the registers to the log, 2 restarts the GPU, 3 also its controller. The program that hung it gets an error for that one
piece of work, everything else goes on (`patches/nm/0002-lost-fence.patch` in the Metal plug-in). `baldur-gpuhang=<s>` makes one hang on purpose:
`BALDUR GpuRecover: restart done ...`, then `hang test verdict: ... PASS`.

Test 40 with level 2: the hang was noticed after 1.4 s and the GPU ran again 22 ms after that. WindowServer, the programs and the video decoder went on.

## How busy the GPU is

Since kernel 159 the driver says so where every Mac's does: `PerformanceStatistics` on the accelerator (`Device Utilization %` and its two companions, all three the same number here)
and `AppUsage` on each program's connection (nanoseconds of GPU time since it was opened). Activity Monitor and similar programs read these. The times are those the driver takes of every finished job
anyway; they are told once a second while there are jobs, and nothing runs without them. A job counts when it ends. `baldur-gpu-use=0` switches it off.
Source `package/adreno840/GpuUse.cpp`, host test `tests/gpu_use.cpp`.

## Page tables

Every program has a GPU address space of its own. `baldur-gpu-aperture` (default 1) asks the secure world once to let the GPU write its own page table
register, so it changes from one program to the next by itself; without that the processors do it and wait for an idle GPU each time. The driver tests
one change before it relies on it. Log: `BALDUR Gpu: page tables switched by the GPU itself`.
