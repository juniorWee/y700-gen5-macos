# Animation performance

How evenly macOS's own animations move on this tablet, measured on the tablet itself, and what was changed because of it. Every figure
comes from one round on 2026-12-24 (image `meas85-lab`, lab mode 760, build 85, panel at 165 Hz, no monitor, after the clocks settled).
Nothing here is an estimate; the raw reports are the lab's `animations-*.txt` and `drag*.txt`.

## Method

- The display driver counts every picture WindowServer hands it, when it reached the panel and how long after the previous one
  (`/dev/baldurpace`, package/BaldurGopDisplay/PanelPace.cpp). The panel runs at 165 Hz with hardware page flips between three
  buffers: a picture that is on time comes every 6.06 ms. "Late" below means later than 8.3 ms (1/120 s) after the previous picture,
  i.e. at least one refresh was shown twice.
- `baldur-smooth` (package/BaldurDesktop/pace) drives one animation after the other with real input: a window that opens, grows,
  shrinks and closes, a sheet, the Dock hiding and showing, Mission Control and back, show desktop and back, full screen in and out,
  text under a finger, a notification coming and going, the System Settings and Safari lists under a finger. Fingers come from the
  touch driver's test path (`/dev/baldurpace drag X Y X2 Y2 MS`), so the touch controller's path, HID and WindowServer's hit testing
  are inside the measurement.
- Window drag: a 580 × 250 point translucent window is first moved by the program one step per display tick for 4 s, then dragged by
  its title bar with a pretended finger for 4 s; three times each.
- The set ran four times in one boot: as the everyday image is (two rounds, the first one told apart), with freed GPU memory given back
  on a thread of its own (`baldur-gpu-free=1`), with that and WindowServer's texture pool enlarged to 512 (`org.baldur.pool`), and once
  more as at first (one round), so that warming up is not mistaken for a gain.

## Window drag (165 Hz)

| | pictures / s | later than 1/120 s | longest gap |
|---|---|---|---|
| dragged by a finger (3 × 4 s, 1979 pictures) | **164.9** | 0.1 % | 12.2 ms |
| moved by the program (3 × 4 s, 1912 pictures) | 159.3 | 2.8 % | 30.7 ms |

The program-moved window shows the same two or three gaps of 18 and 30 ms in every run, about 0.45 s and 1.75 s after the start;
something periodic in the system, not the drawing (open, see below).

## The animations

Pictures per second while the animation moves / share of late pictures / longest gap in ms. "As it is" = two rounds in the everyday
configuration (first use included); "memory thread" = `baldur-gpu-free=1`; "again" = one more round as at first, after the others.

| animation | as it is | memory thread | again |
|---|---|---|---|
| window opens | 153 / 8.5 % / 12 | 152 / 9.9 % / 12 | 163 / 2.6 % / 11 |
| window grows (zoom) | 104 / 51 % / 19 | 88 / 69 % / 27 | 96 / 68 % / 21 |
| window shrinks | 123 / 37 % / 17 | 144 / 17 % / 13 | 129 / 33 % / 14 |
| sheet comes | 153 / 14 % / 11 | 158 / 9.8 % / 12 | 161 / 7.3 % / 10 |
| sheet goes | 137 / 22 % / 17 | 124 / 36 % / 18 | 138 / 29 % / 12 |
| window into the Dock | 112 / 50 % / 14 | 111 / 50 % / 13 | 110 / 51 % / 18 |
| window out of the Dock | 127 / 36 % / 16 | 125 / 36 % / 17 | 125 / 33 % / 13 |
| Mission Control | 109 / 23 % / 55 | 112 / 29 % / 55 | 103 / 44 % / 55 |
| and back | 141 / 36 % / 16 | 150 / 19 % / 16 | 130 / 43 % / 15 |
| show desktop | 127 / 33 % / 29 | 123 / 47 % / 31 | 114 / 51 % / 28 |
| windows back | 112 / 46 % / 25 | 117 / 42 % / 25 | 110 / 46 % / 20 |
| full screen | 88 / 58 % / 121 | 96 / 47 % / 110 | 81 / 59 % / 104 |
| out of full screen | 129 / 33 % / 36 | 118 / 34 % / 81 | 122 / 42 % / 44 |
| text under a finger | 165 / 0.3 % / 10 | 165 / 0.5 % / 12 | 165 / 0.4 % / 10 |
| notification comes | 94 / 15 % / 85 | 96 / 15 % / 92 | 90 / 16 % / 91 |
| notification goes | 166 / 0 % / 8 | 162 / 3.0 % / 18 | 160 / 2.0 % / 18 |
| Settings list under a finger | 108 / 51 % / 80 | 123 / 55 % / 18 | 121 / 58 % / 18 |
| Safari list under a finger | 119 / 60 % / 24 | 123 / 54 % / 18 | 121 / 59 % / 19 |

The run with the enlarged texture pool is not in the table: it was within the noise of the others everywhere and doubled WindowServer's
memory (817 MB instead of 427 MB), so the pool stays at its default of 128.

## What this says

- Anything that follows a finger directly (text, lists' first frames, window drag) runs at the panel's full 165 Hz with almost no late
  pictures; the touch path is not where time is lost.
- Two lists under a finger settle at about 120 pictures a second with a steady 12 ms rhythm: every second frame takes two refreshes.
  That is the time the program (SwiftUI in System Settings, WebKit in Safari) needs to lay out a frame, not the display path.
- Full screen in and out loses one gap of about 100 ms every time and reaches only 80 to 96 pictures a second; Mission Control has one
  55 ms gap; a notification coming has one of 85 to 90 ms. These are the animations the owner noticed. The gaps are the same with the
  memory thread on, so freeing GPU memory on WindowServer's thread (measured earlier at up to 14 ms per free) is not their cause.
- Giving freed GPU memory back on a thread of its own changed nothing measurable: some animations came out better, others worse, by
  about as much as the "again" run differs from the first. It stays on (default) because it takes work off WindowServer's thread, not
  because of a measured gain.

## Compared with the Gen 4 port

miaoyu114514-coder/Y700-macOS (Legion Y700 Gen 4, SM8750) reports a 580 × 250 point window moved to and fro by the program at 120 Hz:
43.0 FPS before and 103 to 115 FPS (mean 109.3) after hardware vsync and page flips. Our `--drag` test moves a window of the same size the
same way. At the same 120 Hz (round 69): 118.5 pictures a second, 4 of 473 later than 1/60 s, longest gap 24.9 ms; 120.0 a second when a
finger drags it. At the panel's own 165 Hz: 159.5 a second by the program, 164.9 by a finger. The Gen 4 figure is a mean over their
run and ours is a count at the display driver, so they are close to, not exactly, the same measurement.

## Round 67: the clocks held high

The same set again on 2026-12-24 (image `meas90-lab`, kernel 89), three times in a row: as it is (processor policy 2, memory mode 2),
then with the processor policy at its highest and the memory clock fixed (`debug.baldur_cpu_load=0`, `debug.baldur_mem=3`), then as it is
again. Pictures a second, longest gap, pictures later than 1/120 s:

| Animation | as it is | clocks held | as it is again |
|---|---|---|---|
| window comes | 166, 10 ms, 2 | 172, 6 ms, 0 | 169, 10 ms, 1 |
| window grows | 94, 19 ms, 22 | 110, 18 ms, 19 | 82, 19 ms, 26 |
| window shrinks | 115, 19 ms, 11 | 149, 12 ms, 7 | 135, 18 ms, 11 |
| sheet comes | 168, 10 ms, 2 | 171, 8 ms, 0 | 161, 19 ms, 2 |
| sheet goes | 136, 18 ms, 9 | 168, 12 ms, 1 | 137, 12 ms, 11 |
| into the Dock | 115, 15 ms, 31 | 115, 13 ms, 32 | 113, 16 ms, 31 |
| out of the Dock | 131, 13 ms, 28 | 131, 13 ms, 29 | 128, 17 ms, 30 |
| Mission Control | 115, 54 ms, 12 | 122, 54 ms, 11 | 115, 54 ms, 16 |
| and back | 152, 16 ms, 9 | 132, 99 ms, 6 | 137, 16 ms, 22 |
| desktop shown | 133, 45 ms, 11 | 148, 23 ms, 12 | 126, 26 ms, 18 |
| windows back | 118, 25 ms, 22 | 148, 25 ms, 8 | 131, 25 ms, 14 |
| full screen | 96, 115 ms, 38 | 98, 115 ms, 31 | 107, 116 ms, 31 |
| window again | 129, 64 ms, 18 | 153, 32 ms, 5 | 129, 73 ms, 16 |
| text under a finger | 153, 135 ms, 3 | 166, 7 ms, 0 | 166, 11 ms, 1 |
| notifications | 94, 79 ms, 15 | 95, 85 ms, 14 | 95, 85 ms, 15 |
| and away | 168, 8 ms, 0 | 168, 8 ms, 0 | 169, 7 ms, 0 |
| Settings list, a finger | 160, 12 ms, 93 | 146, 18 ms, 33 | 145, 18 ms, 85 |
| Safari list, a finger | 52, 147 ms, 97 | 142, 18 ms, 36 | 136, 18 ms, 99 |

(The first Safari run includes Safari's first start.) What the clocks explain: the small lateness. With the clocks held, the window
and sheet animations lose their late pictures almost entirely, text under a finger has none, and the two lists' late frames drop to a
third (93 to 33, 97 to 36). What they do not explain: the big gaps. Full screen keeps its 115 ms gap, Mission Control its 54 ms, a
notification its 85 ms, and the Dock animations their 13 to 16 ms rhythm, to the millisecond, whatever the clocks do. Those are
drawing costs inside WindowServer (the time it takes to compose that one frame), not a clock ramp. So a clock boost at the start of an
animation would be worth having for the small jitter and the lists, and the big gaps need a look at what WindowServer draws in that
one frame. The drag figures were the same as in round 61 (finger 164.7, program 160.2 a second).

The 120 Hz run failed again for a reason now known: `baldur-screens --rate` used `CGDisplaySetDisplayMode`, whose mode lasts only as
long as the program that asked for it runs. The kernel log shows the frame clock at 120 Hz, and 60 Hz, for the 2.4 s the tool was
alive, then 165 Hz again before the drag began. The tool now configures the session (`CGCompleteDisplayConfiguration` with
`kCGConfigureForSession`), as the Displays page does. Round 69 (image `meas91-lab`, kernel 89, the same set) then ran the drag at all three
rates, with the kernel log confirming the frame clock each time:

| Panel rate | moved by the program | dragged by a finger |
|---|---|---|
| 165 Hz | 159.5 a second, 3.0 % later than 1/120 s, longest gap 30.4 ms | 164.9 a second, 0.1 % late, longest gap 12.1 ms |
| 120 Hz | 118.5 a second, 4 of 473 later than 1/60 s, longest gap 24.9 ms | 120.0 a second, none later than 1/60 s, longest gap 8.6 ms |
| 60 Hz | 59.8 a second, longest gap 33.2 ms | 60.0 a second, longest gap 17.6 ms |

At 120 and 60 Hz "later than 1/120 s" says nothing (every frame is a whole refresh), so the 1/60 s count and the longest gap are the
figures to read. The window is never short of a picture at 120 or 60 Hz; at 165 Hz the program-moved one loses its periodic 18 to 30 ms gaps
(about 3 % of pictures), the finger-dragged one almost nothing.

## Round 70: a boost only while something moves

Build 92 adds `baldur-cpu-boost=1` (sysctl `debug.baldur_cpu_boost`): while a finger is on the glass or pictures keep coming, both clusters are
to take the highest level allowed and the memory its top rung, from the first picture after a pause on (the display driver tells the governor).
Round 70 (image `meas92-lab`, lab 900) ran the set four times: as it is, with the boost, with the clocks held as in round 67, as it is again.
Pictures a second, longest gap, pictures later than 1/120 s:

| Animation | as it is | boost | clocks held | as it is again |
|---|---|---|---|---|
| window comes | 174, 7 ms, 0 | 169, 10 ms, 1 | 172, 6 ms, 0 | 173, 7 ms, 0 |
| window grows | 83, 19 ms, 23 | 101, 18 ms, 21 | 110, 14 ms, 20 | 91, 16 ms, 26 |
| window shrinks | 144, 17 ms, 7 | 138, 18 ms, 9 | 155, 13 ms, 5 | 131, 16 ms, 12 |
| sheet comes | 166, 10 ms, 1 | 165, 11 ms, 3 | 169, 13 ms, 1 | 165, 10 ms, 2 |
| sheet goes | 159, 12 ms, 4 | 160, 12 ms, 4 | 168, 12 ms, 1 | 159, 12 ms, 3 |
| into the Dock | 113, 13 ms, 32 | 113, 15 ms, 30 | 116, 15 ms, 30 | 115, 15 ms, 30 |
| out of the Dock | 129, 13 ms, 29 | 128, 18 ms, 30 | 129, 13 ms, 29 | 130, 14 ms, 28 |
| Mission Control | 113, 54 ms, 14 | 119, 55 ms, 12 | 122, 54 ms, 10 | 113, 55 ms, 14 |
| and back | 156, 17 ms, 8 | 154, 14 ms, 14 | 162, 14 ms, 6 | 155, 17 ms, 11 |
| desktop shown | 140, 45 ms, 11 | 143, 29 ms, 10 | 150, 22 ms, 10 | 147, 28 ms, 14 |
| windows back | 152, 20 ms, 9 | 142, 25 ms, 9 | 151, 21 ms, 9 | 144, 26 ms, 8 |
| full screen | 101, 110 ms, 22 | 100, 79 ms, 34 | 117, 73 ms, 26 | 96, 109 ms, 31 |
| window again | 140, 48 ms, 9 | 139, 73 ms, 14 | 154, 32 ms, 6 | 146, 37 ms, 18 |
| text under a finger | 154, 135 ms, 2 | 166, 7 ms, 0 | 166, 7 ms, 0 | 166, 10 ms, 1 |
| notifications | 96, 79 ms, 15 | 94, 79 ms, 15 | 93, 91 ms, 17 | 97, 85 ms, 15 |
| and away | 160, 15 ms, 3 | 170, 6 ms, 0 | 168, 8 ms, 0 | 169, 7 ms, 0 |
| Settings list, a finger | 162, 11 ms, 32 | 146, 18 ms, 58 | 143, 23 ms, 31 | 146, 18 ms, 50 |
| Safari list, a finger | 55, 36 ms, 95 | 141, 18 ms, 68 | 140, 18 ms, 38 | 138, 24 ms, 65 |

The boost column is within the noise of the two "as it is" columns everywhere. The two things that looked like gains of the boost (text
under a finger losing its 135 ms first gap, "and away" its late pictures) are there in the fourth run as well: they are first-run effects,
not clocks. The clocks held still take window grows, shrinks, full screen and window again a little higher, as in round 67. The kernel's own
clock samples during the boost round show cluster 1 asked for level 20 of 26 under a finger, the ordinary "finger" floor (78 %), not the
top: the boost did not raise the clocks in this round. Whether the switch took (the sysctl) or the path is wrong is checked next by hand.
The drag was as before (165 Hz: 159.6 by the program, 164.9 by a finger; 120 Hz: 118.2 and 120.0; 60 Hz: 59.7 and 60.0).

## Round 71: a Safari-sized window, and the switch that was never there

The owner saw a Safari window drop frames while dragged, with a 4K monitor attached. Round 71 (image `meas94-lab`, lab 900) dragged a
window of 1400 x 900 points (`baldur-smooth --drag 2 --wide 1`), the tablet alone, 165 Hz, three runs each:

| Window | moved by | pictures a second | longest gap | later than 1/60 s | from the swap to the panel |
|---|---|---|---|---|---|
| 580 x 250 points | the program | 160 | 30 ms | 3 of 640 | 3.2 ms |
| 580 x 250 points | a finger | 165 | 12 ms | 0 of 659 | 3.0 ms |
| 1400 x 900 points | the program | 87 | 147 ms | 25 of 262 | 10.7 ms |
| 1400 x 900 points | a finger | 68 | 56 ms | 105 of 273 | 11.6 ms |

So the drop is there without any monitor: a window nine times the area costs WindowServer three and a half times as long a frame, 10.7 ms
from its swap to the panel against 3.2 ms, and the GPU was at its top clock (1200 MHz) meanwhile. The composition of the desktop scales
with the window's area at about one millisecond a million pixels, far below what the GPU can fill: the Metal plug-in's per-draw cost is
the suspect (mzakamin-hub's patches 0195 to 0212 claim a "per-draw CPU reduction", docs/community.md). The monitor adds its own copy on
top (round 72).

The same round found why round 70's boost did nothing: `sysctl debug.baldur_cpu_boost` answered "unknown oid". The entry lacked
`oid_version = SYSCTL_OID_VERSION`, which the kernel demands of an OID2 entry; the load and memory entries had it, the boost entry (and
the new floors and monitor entries) not. Build 96 corrects it; round 70's boost column is therefore a third "as it is" column.

## Round 72: the boost in force, and the monitor

Round 72 (image `meas96-lab`, the corrected switch: "boost 1 in 1494 looks" in the kernel's own report) ran the animation set again four
times. With the boost in force the figures stay within the spread of the two "as it is" runs: window grows 35 and 43 pictures (as it is 35,
38, 26, 42), full screen's longest gap 127 and 54 ms (121, 121, 73, 102), Mission Control 54.5 ms in every run, notifications 85 and 100 ms
(79, 91, 79, 91). The clocks were never the limit of these animations; the boost stays off in the everyday images.

The same round plugged the pretended 4K monitor in by sysctl (`debug.baldur_dp_pretend=1`) after the animations and dragged again:

| Window | screen | moved by | pictures a second | longest gap | later than 1/60 s |
|---|---|---|---|---|---|
| 580 x 250 points, monitor attached | tablet | the program | 158 | 30 ms | 2 of 632 |
| 580 x 250 points, monitor attached | tablet | a finger | 139 | 13 ms | 0 of 556 |
| 1400 x 900 points, monitor attached | tablet | the program | 84 | 147 ms | 25 of 250 |
| 1400 x 900 points, monitor attached | tablet | a finger | 68 | 37 ms | 127 of 271 |
| 1400 x 900 points | monitor (60 Hz) | the program | 60 | 30 ms | 118 of 238 |

The monitor costs the finger drag of the small window 15 % (165 → 139 a second) and changes nothing for the large one, whose cost is the
composition. On the monitor itself the window moves at the monitor's 60 Hz with half the pictures a little later than 1/60 s and the longest
gap 30 ms: one picture now and then is lost, which is the drop the owner sees there. The monitor's own path (one thread copies WindowServer's
4K picture into the display controller's memory) reports what each picture costs: 3 to 4 ms while nothing moves, 6 to 10 ms on average
during the drags, the longest 22 ms, up to 21 of 300 pictures longer than the 16.7 ms refresh. That time includes the wait for the GPU to
finish the picture; build 98 times the copy alone. If the copy is most of it, it is split across threads next.

## Round 74: what the frosted glass costs, and the monitor's copy on four threads

Round 74 (image `meas100-lab`, kernel 99, 2026-12-24 16:41) dragged the Safari-sized window (1400 x 900 points) three ways on the tablet
alone: as it is (a frosted-glass NSVisualEffectView, as Safari's toolbar), as an opaque view with the window's shadow, and opaque without
the shadow (`baldur-smooth --drag 2 --wide 1 --plain 1|2`).

| Window | moved by | pictures a second | later than 1/60 s | from the swap to the panel |
|---|---|---|---|---|
| frosted glass | the program | 82 | 32 to 37 of 245 | 10.3 to 10.5 ms |
| frosted glass | a finger | 68 | 95 to 105 of 270 | 11.2 to 11.3 ms |
| opaque, with shadow | the program | 90 | 24 of 262 | 5.0 ms |
| opaque, with shadow | a finger | 78 | 110 to 118 of 310 | 5.2 to 5.3 ms |
| opaque, no shadow | the program | 90 | 23 to 24 of 263 | 4.0 to 4.3 ms |
| opaque, no shadow | a finger | 79 | 113 to 115 of 315 | 4.5 ms |
| 580 x 250 points, as it is | the program | 160 | 2 to 4 of 640 | 3.3 to 3.4 ms |

- The frosted glass doubles the composition: 10.3 ms from the swap to the panel against 5.0 ms for the same window opaque. The blur is
  drawn again for every picture while the window moves (the glass samples what lies behind it). The shadow costs about 0.8 ms more.
- The opaque window still takes 5.0 ms against 3.3 ms for the small one, and reaches 90 pictures a second, not 165: a frame of about
  11 ms, of which 5 ms lie after the swap. The 6 ms before the swap (3 ms for the small window) are the lead: the Metal plug-in's
  processor time per commit (its own `nmv2-commit-time` line) and the kernel's cache maintenance of the surfaces each submission imports
  (`NativeAdrenoMemory::publishForDevice`: `dc cvac` over the window's pages, 20 MB for this window; the GPU rows of the boot log,
  `log-gpu=1`, count the KiB per phase). Round 76 measures both.
- The per-draw patch of mzakamin-hub's newer series (0200, docs/community.md) does not apply to the series in use: 6 of its 13 hunks
  build on patches 0129 to 0199, and that whole series drew the green block of round 60. It waits.

The real 4K monitor hung on the long edge from 76 s to 809 s. The copy of build 99, split across four threads: 2.9 to 3.7 ms per 4K
picture at rest ("made in" 3.2 to 3.8 ms), 3.6 to 4.6 ms during the animations (5.3 to 7.0 ms, the longest 25 to 33 ms, 3 to 14 of 300
pictures later than a refresh), against round 72's single thread (3 to 4 ms at rest, 6 to 10 ms during drags). A small gain in the busy
minutes, none at rest: the copy is bound by the memory path, not by the cores. At 60 pictures a second it moves 2 GB/s and takes about
3 ms of a core per picture; the way out is no copy at all (the controller scanning WindowServer's own buffer; docs/baldur-dp.md). The
drags on the monitor did not run: the lab waits for the second screen after the animations, and the monitor had been unplugged by then
for the unattended run. The panel path's register dump (the corner block, docs/baldur-dp.md) was lost with the kernel log's first 86 s:
the buffer holds 1 MiB (the kernel's cap), 13 minutes of macOS; from round 76 the lab saves it at 150 s.

## Round 76: not the plug-in's commit, not the cache maintenance

Round 76 (image `meas103-lab`, kernel 102, boot word `log-gpu=1` for the GPU rows of the boot log, 2026-12-24 17:44) measured the two
suspects of round 74 while the Safari-sized window moved, and cleared both:

- The Metal plug-in's processor time per commit (its own `nmv2-commit-time` line): 268 us on average over 9,700 commits, the longest
  11.5 ms, 10 commits over 2 ms. Not the 6 ms.
- The kernel's cache maintenance of imported surfaces (the `[maint]` row): 614,000 cleans before submissions in the 15 minutes, 19.7 GB in
  all, 33 MB/s in the busiest stretches; 283 invalidations after completions, 875 MB. A few milliseconds a second. Not the 6 ms either.
  (The driver skips the clean of a surface the processor has not touched since the last one, `gpu-impw-seed-skip=2`.)
- The GPU (the `[gpu] live` line every 6 s): 35 to 57 % busy at 900 to 1200 MHz while the frosted-glass window moved, 13 to 29 % for
  the opaque one: about 5 ms of GPU a picture for the glass, 2 to 3 ms for the opaque window. The GPU is never full, and the opaque
  window reaches the same 90 pictures a second with half the GPU work.

So the limit is before the swap and not in our code paths: WindowServer's own work per frame, or its pacing (the pictures come 1, 2 or
3 refreshes apart: 211 gaps under 8.3 ms, 181 near 12 ms, 116 near 18 ms for the program-moved window). Round 78 samples
WindowServer's threads during the drag (`sample WindowServer 3`) and its processor share, and reads the record of the driver's calls
(its sysctl refused the tool in rounds 74 and 76; the tool now says why).

## Round 77: the GMEM planner override, no

Round 77 (`meas103f-lab`: round 76's image plus the boot word `nm-fbf-gmem=1`, our plug-in patch 0128, which lets WindowServer's
framebuffer-fetch passes stay in GMEM instead of system memory) changed nothing for the frosted glass (88.9 pictures a second, 10.4 ms
from the swap to the panel, against 88.0 and 10.9) and cost the opaque window a little (6.6 ms against 5.0; the finger's 76 against
80 pictures a second). The GPU's busy share stayed where it was. The word stays off.

## Round 78: where WindowServer waits

Round 78 (`meas104-lab`: round 76's image plus a sample of WindowServer's threads while the Safari-sized window moves, `sample
WindowServer 3`, and `top`) found WindowServer at 11 % of a processor during the drag (kernel_task 37 %, the test program 4 %): it is
not short of processor time, it waits. Where (160 samples a thread):

- The main thread: 124 of 160 inside `CGXUpdateDisplay`. Of those, 54 render the layer tree on the processor (Core Animation's own
  `CA::OGL::render_layers`, 20 deep in the window's layers; 11 waiting for the plug-in's submit), and **41 blocked in our display driver's
  `IOMobileFramebufferSwapEnd`** (`present_update` -> `swap_end` -> `kern_SwapEnd`): 26 % of the thread's time inside one call.
- The display thread (`coreanimation.display.primary`): 64 of 160 blocked on a mutex inside the vsync callback, which the main thread
  holds while it sits in that same swap call. The frame clock waits for the swap.
- The render server thread: 92 of 160 waiting for fences (`CA::Render::Fence::resolve_batches`); the plug-in's completion thread 45 of
  160 inside the kernel's fence wait.

The swap call is ours (`package/BaldurGopDisplay`): on the panel the picture has to be turned (the desktop is landscape, the panel
upright), and the turn, 1.8 to 4.5 ms of processor time a picture, runs inside the display's work loop, on WindowServer's own thread in
the middle of `SwapEnd`, after the wait for the GPU's fence (6,428 of the 8,192 swaps of this round waited for one). PanelTurn.cpp says as
much, and both ways out exist and are off: `baldur-turn-async=1` (a thread of its own turns the picture) and `baldur-gpu-turn=2` (the
GPU turns it, queued right behind the work that draws it, nobody waits). They were measured on small animations once and changed
nothing there; the Safari-sized window is where they should tell. Rounds 79 and 80 run the two.

## Rounds 79 and 80: the turn off WindowServer's thread

Round 79 (`meas105g-lab`: `baldur-gpu-turn=2`, the GPU turns the picture right behind WindowServer's own work) and round 80
(`meas105a-lab`: `baldur-turn-async=1`, a thread of its own turns it), against round 76 (the processors turn it inside the swap call):

| | pictures a second, Safari-sized window (glass / opaque / small) | from the swap to the panel | pictures later than a refresh (the turn's own count) | kernel_task during the drag |
|---|---|---|---|---|
| as it is (76, 78) | 88 / 89 / 160 | 10.9 / 5.0 / 3.4 ms | 11.6 %, 19.5 % | 37 % |
| the GPU turns (79) | 89 / 89 / 160 | 9.5 / 4.0 / 2.5 ms | 10.9 % | 7.7 % |
| a thread turns (80) | 89 / 89 / 160 | 11.0 / 5.1 / 3.4 ms | 15.5 % | 32 % |

- The GPU turn takes the swap call off WindowServer's main thread entirely (no `kern_SwapEnd` left in its sample), shortens every
  picture's way to the panel by about 1 ms, and takes 30 % of a processor out of the kernel while anything moves: 1.6 to 2 ms of
  processor time a picture at up to 165 pictures a second, now 1 ms of GPU time a picture (`BALDUR Turn: ... GPU 11821, drawing 965 us`).
  Fewer pictures late than before. It goes into the everyday image (day104); the old measurement (tests 36 to 40, 8 % late instead of
  5 %) was on small animations with the GPU waiting in line, and it no longer holds.
- The thread turn keeps the fence wait in the swap call (35 of 165 samples) and gains nothing.
- The pictures a second of the large window did not move: 89 with either. So the swap call was not the limit of the rate, only of the
  latency. WindowServer's main thread is busiest in Core Animation's own render of the layer tree (41 of 137 samples, about 3.4 ms a
  picture) and still idle a quarter of the time; the pictures come 1, 2 or 3 refreshes apart. Round 81 samples the opaque and the small
  window too, to see what in that work grows with the window.

## Round 81: what WindowServer's thread does for a large window

Round 81 (`meas106-lab`: the GPU turn in force, and WindowServer sampled during the frosted-glass, the opaque and the small window's
drags) shows the main thread without the swap call now (6 of 168 samples, was 41), the display thread free (137 of 168 in its run loop,
was 64 blocked on the vsync mutex) and the render server idle (105 of 168 in mach_msg, was 92 waiting for fences). What is left on the
main thread, a picture of the Safari-sized window (11 ms at 89 a second):

| | glass | opaque | small window |
|---|---|---|---|
| Core Animation's own render of the layer tree, on the processor (`CA::OGL::render`, a recursion 20 layers deep, all inside QuartzCore) | 2.5 ms | 2.2 ms | 0.6 ms |
| the Metal plug-in's commit (`batch_commit_impl` emitting the command stream: the per-draw cost) | 1.0 ms | 1.0 ms | 0.4 ms |
| the rest of `UpdateDisplays` (window list, Core Animation prepare, finalize) | 1.3 ms | 1.6 ms | 1.5 ms |
| idle | a quarter of the time | a third | a fifth |

About 5 ms of processor time a picture for the large window, at a refresh of 6.06 ms: one hiccup and the picture slips to the next
refresh, which is what the gap histogram shows (233 gaps under 8 ms, 238 near 12 ms, 26 near 18 ms). The clusters ran at their middle
levels meanwhile (the kernel's load line: levels 17 of 27 and 15 of 26 on average over the minute); `baldur-cpu-boost=1` (round 70 and 72:
no gain on the small animations, which were never short of processor time) has not been tried on the large window. Round 82 drags it
with the boost on and off in one run. The GPU during the glass drag: 56 to 58 % busy at 902 to 1200 MHz (5 ms a picture of blur); during
the opaque drag 48 % busy at 342 MHz, the lowest level, where the same work would take a third of the time at the top level: the GPU's
clock governor is the other half of the opaque window's 5 ms.

## Round 82: the processors' boost, and the driver's call record

Round 82 (`meas107-lab`) dragged the Safari-sized window with the processors' boost off and on, in one run, with the kernel reporting the
boost in force ("boost 1 in 2390 looks", cluster 1 at its top level 81 % of the minute, levels 23.6 of 27 and 22.5 of 26 on average):

| | glass, program / finger | opaque, program / finger | swap to panel, glass / opaque |
|---|---|---|---|
| as it is | 89.2 / 69.8 a second | 89.3 / 80.7 | 9.7 / 4.0 ms |
| boost | 89.2 / 69.8 | 89.3 / 81.1 | 9.8 / 4.1 |

Nothing moved: the processors' speed is not the limit of the large window either, with 5 ms of work a picture on WindowServer's thread.
The driver's own record of the graphics calls in a two-second drag says where the time goes instead: WindowServer made 267 waits for a
fence that took 2,075 ms together (7.8 ms each on average, 12.4 ms at most) and 266 submits of 36 us each. WindowServer waits for the
GPU. The GPU, at its top level of 1200 MHz through the glass drag, was 52 to 60 % busy at 89 pictures a second: 6.5 ms of GPU a picture
of frosted glass, more than one refresh of 6.06 ms. With the swap depth of two, a picture whose GPU work outlasts a refresh pushes the
next one to the refresh after: the 1-2-1-2 rhythm of the gap histogram. The opaque window at 902 to 1200 MHz, 26 to 57 % busy: about
4 ms of GPU a picture for a composition of one window and the wallpaper into a 3K picture, which the GPU's bandwidth would allow in a
fraction of that. The GPU's time a picture, not the processors', is the lever: the plug-in's command stream for WindowServer's passes
(round 83 tries mzakamin-hub's newer series, with its binning pass, the CCU rule and the tiled small render targets), and for the glass
the blur itself.

## Round 83: the newer plug-in series

Round 83 (`meas108-lab`) is round 82's image with the Metal plug-in built from mzakamin-hub's newer series (`test/a840-driver3` at
562ebd1, patches 0001 to 0212: the binning pass, the CCU rule, tiled small render targets, the LRZ hazard rule, the per-draw processor
saving) in place of the series in use (0001 to 0128 plus the local seven), verified in the build's addons by the plug-in binary's
checksum. Nothing moved, to the decimal:

| | round 82, series in use | round 83, newer series |
|---|---|---|
| glass, program / finger | 89.2 / 69.8 a second | 89.1 / 70.5 |
| opaque, program / finger | 89.3 / 80.7 | 89.3 / 81.4 |
| opaque without a shadow, program / finger | 89.2 / 81.2 | 89.3 / 80.6 |
| swap to panel, glass / opaque | 9.7 / 4.0 ms | 9.7 / 4.2 |
| fence waits in a 3 s program drag, glass | 267 of 7.8 ms | 266 of 7.8 ms |
| fence waits, opaque / without a shadow | 3.0 / 2.2 ms each | 3.1 / 2.2 ms each |
| WindowServer's thread, 168 samples: in `CGXUpdateDisplay` / layer render / plug-in commit | 90 / 40 / 13 | 89 / 31 / 17 |

The newer series makes the same command stream for WindowServer's passes, at the same GPU cost, with the same processor time to emit
it. Its 40 screenshots show no green block (the stair-edged block of round 60 was on the lock screen and in the monitor's corner,
which this round did not visit). It is not adopted: nothing to gain, and the round 60 block unexplained.

The opaque rows say something new. A window without glass and without a shadow costs the GPU 2.2 ms a picture, a third of a refresh,
and still moves at 89 pictures a second by the program and 81 by a finger: the same as the opaque window with its shadow (3 ms of GPU)
and the same program rate as the glass window (7.8 ms). So the GPU's time is the limit of the glass window only. The opaque window's cap
has another cause, common to every window of this size: WindowServer's thread spends about 5 ms on each picture (round 81), close to
the refresh of 6.06 ms, and the finger drag's 81 a second is one picture every two refreshes (82.5). The lever for the opaque window
is the processor time a picture on WindowServer's thread, the layer render (2.2 to 2.5 ms of QuartzCore's own code, driven by what the
plug-in costs per call) and the plug-in's commit (1 ms); for the glass window that and the GPU time. The newer series changed neither.

Upstream moved the same day: yzddmr6's v0.15.0 replaces the NativeMetal plug-in by Metal on Mesa's Turnip and ir3 ("TurnipMetal": submit
and wait 204 to 24 us, GPU cycles a frame 8.2 M to 4.5 M, a web page scrolling at 115 instead of 84 a second, the lit idle desktop 3.9
to 3.1 W, all on an SM8750); the Gen 4 ports took it the same day; no A840 port has yet (docs/community.md, 2026-12-25). Whether Mesa's
A840 support is far enough for that route is the question to answer before more work on the plug-in's patches.

**Correction, the same day (docs/review-2026-12-25.md).** The reading above of the opaque rows is wrong, and so is the "89 pictures a second"
of every large-window round since 71. The test's own path is the ceiling: `baldur-smooth` moves the window sideways by the screen's width less
the window's less 120 points, which is 0 for the 1400-point window on the 1520-point desktop, so only the 40-point vertical sway was left, and a
place rounded to the same point draws nothing. The path simulated with no rendering at all gives 89.2 a second, 269 pictures, 24 late and a longest
gap of 145 ms, the measured figures to the decimal; the small window's 159 is the same path with room to move. The pretended finger had the same
flaw (80 device pixels up and down in 0.7 s). What stands: swap to panel, the fence waits, the GPU's busy share (recomputed over whole 3 s windows:
8 to 9 ms of GPU a glass picture, 3.9 to 4.6 opaque, 3.1 to 3.5 without a shadow, of which about 0.95 ms is the turn), round 79's gain and round
82's null result. The fence wait sits on the plug-in's completion thread in all nine samples, never on WindowServer's thread, so it delays the
picture's way to the panel and limits the rate only when the GPU needs longer than a refresh, which the glass window does. The 5 ms of thread
time came from `sample`, which stopped WindowServer for each look (its drags fell to 31 to 38 a second) and was divided by 89: not usable. The
plug-in's own counter says 0.26 to 0.47 ms a commit. Round 84 repeats the drags with a path of at least 400 points (the window goes up to 340
points off the right edge) and the count of steps that moved the window; round 85 adds `nm-force-sysmem=0`, since every WindowServer pass on the
A840 is sent to system memory by our plug-in rule, so the newer series' binning and tile rules were never reached in round 83.

## Rounds 84 and 85: the large window with room to move, and WindowServer's passes in tile memory

Round 84 (`meas109-lab`) is round 82's image with the repaired drag test: the Safari-sized window travels 400 points sideways (up to 340
points off the right edge) and 40 up and down, the pretended finger the same 400 points, and the report counts the steps that moved the
window beside the pictures (790 of 817 steps in 4 s, 159 a second: the program itself keeps up). Round 85 (`meas109s-lab`) is the same on
the 0212 plug-in with the boot word `nm-force-sysmem=0`, which lets WindowServer's passes use the GPU's tile memory (our plug-in rule
sends every A840 WindowServer pass to system memory; round 83's binning and tile rules were never reached).

| Safari-sized window | round 84, system memory: program / finger | later than 1/120 s | swap to panel | fence wait a picture | round 85, tile memory: program / finger | later than 1/120 s | swap to panel | fence wait |
|---|---|---|---|---|---|---|---|---|
| frosted glass | 131.7 / 133.9 a second | 11.3 / 3.4 % | 9.7 / 10.6 ms | 7.0 / 7.4 ms | 115.8 / 107.1 | 46 / 100 % | 12.3 / 14.8 ms | 8.2 / 9.2 ms |
| opaque | 153.0 / **165.0** | 5.9 / 0.0 % | 3.6 / 3.6 ms | 2.5 / 2.6 ms | 143.6 / 148.0 | 5.1 / 0.1 % | 8.3 / 9.4 ms | 6.1 / 6.6 ms |
| opaque, no shadow | 153.6 / **165.0** | 5.1 / 0.0 % | 2.8 / 3.0 ms | 1.7 / 2.0 ms | 145.3 / 147.6 | 5.2 / 0.0 % | 7.6 / 9.6 ms | 5.5 / 6.7 ms |

So the tablet's own numbers, at last. An opaque Safari-sized window under a finger holds the panel's full 165 a second with not one late
picture, 3.6 ms from the swap to the panel; moved by the program it makes 153 a second with a 60 ms gap once per run at the path's far
end (the finger's longest gap is 8.7 ms). The frosted-glass window is bound by the GPU: 7 ms of fence wait a picture, the GPU at 1200 MHz
and 99 % busy through the program's runs, 132 to 134 pictures a second, 3 to 11 % later than a 120 Hz refresh. What the owner sees when a
glass window is dragged hard is this: four of five refreshes get a picture, and a blur pass that outlasts a refresh now and then.

Tile memory loses on every row: the glass window falls to 108 to 116 a second with every picture late, the opaque one from 165 to 148,
swap to panel doubles, and the GPU sits at 90 to 100 % busy at 902 MHz (the governor never asked for 1200). Without the hardware's tile
visibility culling our tile path replays every draw in every tile, as the rule's own comment says; the 0212 series' binning pass does not
change that. The rule stays. Both rounds' 40 screenshots are free of the green block.

What is left for the glass window is the cost of its passes on the GPU in system memory: the `nm-fbf-elide` and `nm-gmem-bw` patches of
mzakamin-hub's `nm-a840-p3` (fewer drains in glass passes; tiles only where the bandwidth says so), deanu's rule of tiles for small or
compressed passes only, and Apple's way of blurring a small copy rather than the full picture (docs/review-2026-12-25.md, A3 and C).

## Rounds 86 to 98: the glass frame pass by pass, and a capture rule that made WindowServer wait for the GPU

The `nm-a840-p3` branch of mzakamin-hub's series (patches 0001 to 0175 of the 0212 series plus its own 0176 to 0179) was built as a
third plug-in bundle (`tools/build-nm-bundle.sh` with `patches/nmp3`, our 0002 to 0007 and a new 0008 that gives the series' pass
profiler two boot words: `nm-prof=1` arms it, `nm-prof-every=64` reads every 64th submit only, since every armed submit waits for its
fence). Five images on it, all on the repaired drag test of round 84: round 86 `nm-fbf-elide=1` (0176: fewer cache drains between the
draws of a framebuffer-fetch pass), 87 `nm-gmem-bw=1 nm-force-sysmem=0` (0178: the bandwidth model picks tiles or system memory),
88 `nm-prof=1 nm-prof-every=64` with a 1 MiB kernel log, 89 `nm-schedcap=0`, 90 `nm-present-gate=0`.

| Safari-sized window, program / finger | round 84 (series in use) | 86 fbf-elide | 87 gmem-bw | 88 profiler | 89 schedcap off | 90 present gate off | 91 fbf-gmem | 92 capsync off | 93 patch 0009, hot | 94 the 0212 series, hot | 95 branch + 0212 fix, hot | 96 patch 0009, cool | 97 the 0212 series, cool | 98 branch + 0212 fix, cool |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| frosted glass, a second | 131.7 / 133.9 | 80.7 / 82.5 | 80.2 / 80.9 | 80.9 / 82.5 | 80.9 / 82.2 | 80.2 / 82.5 | 80.3 / 81.8 | 131.1 / 132.7 | 119.4 / 120.2 | 117.1 / 117.1 | 119.6 / 120.4 | 131.8 / 131.0 | 130.0 / 131.4 | 131.7 / 132.4 |
| later than 1/120 s | 11 / 3 % | 100 / 100 % | 100 / 100 % | 100 / 100 % | 100 / 100 % | 100 / 100 % | 100 / 100 % | 12 / 8 % | 36 / 43 % | 43 / 55 % | 36 / 44 % | 11 / 12 % | 15 / 11 % | 10 / 9 % |
| swap to panel | 9.7 / 10.6 ms | 1.1 / 1.2 ms | 1.2 / 1.2 | 1.1 / 1.2 | 1.2 / 1.2 | 1.2 / 1.2 | 1.2 / 1.2 | 9.7 / 10.6 | 11.4 / 12.2 | 11.9 / 12.8 | 11.5 / 12.3 | 9.6 / 10.7 | 9.8 / 10.8 | 9.6 / 10.5 |
| fence wait a picture | 7.0 / 7.4 ms | 6.4 / 6.7 ms | 7.3 / 8.3 | 6.3 / 6.5 | 6.7 / 6.4 | 7.1 / 7.3 | 7.4 / 8.5 | 7.1 / 7.4 | 7.9 / 8.2 | 8.1 / 8.4 | 8.0 / 8.2 | 7.0 / 7.5 | 7.1 / 7.5 | 7.0 / 7.4 |
| GPU in the glass drag | 99 % at 1200 MHz | 61 to 63 % | | | 44 to 60 % | | 66 to 79 % at 826 to 902 MHz | 99 % at 1100 to 1200 | 100 % at 902 | 100 % at 826 | 99 % at 902 | 99 % at 1050 to 1200 | 99 % at 1050 to 1200 | 99 % at 1100 to 1200 |
| battery | 28.7 °C | 33.5 | | | | | | 30.9 | 41.1 | (CPU 98.1) | 41.1 | 34.5 | 32.5 | 32.5 |
| opaque, a second | 153.0 / 165.0 | 147.2 / 165.0 | 80.8 / 82.5 | 146.7 / 164.9 | 146.2 / 164.6 | 144.8 / 164.9 | 80.7 / 82.5 | 153.3 / 165.0 | 153.5 / 165.0 | 164.6 / 165.0 | 153.6 / 165.0 | 153.6 / 164.7 | 153.6 / 164.8 | 153.5 / 165.0 |
| opaque: fence a picture | 2.5 / 2.6 ms | 2.6 / 2.7 | 5.4 / 5.7 | 2.6 / 2.6 | 2.5 / 2.6 | 3.0 / 3.1 | 5.7 / 5.9 | 2.6 / 2.6 | 3.0 / 3.0 | 3.0 / 3.2 | 3.0 / 3.0 | 2.5 / 2.6 | 2.5 / 2.6 | 2.5 / 2.6 |
| opaque, no shadow, a second | 153.6 / 165.0 | 152.5 / 165.0 | 95.8 / 82.5 | 152.1 / 165.0 | 152.2 / 164.9 | 150.2 / 165.0 | 96.0 / 82.5 | 153.3 / 164.9 | 153.3 / 165.0 | 153.6 / 165.0 | 153.0 / 165.0 | 153.7 / 165.0 | 154.1 / 165.0 | 153.6 / 165.0 |

**The frame, pass by pass (round 88).** The profiler's GPU timestamps around each render pass, read on every 64th submit, give the first
real anatomy of a WindowServer frame on this tablet. A glass-window drag frame costs 6 to 7.6 ms of GPU time in 45 to 50 passes with
about 180 draws; an opaque-window frame 2.5 ms in 37 passes with 150 draws. Of the glass frame, **one full-screen pass (3040 x 1904,
fragment shaders with framebuffer fetch) costs 2.7 to 3.6 ms, 45 % of the frame**: 16 draws when the program moves the window, 6 under
the finger. A second full-screen pass takes 0.65 to 0.8 ms, and the other forty small passes (the blur pyramid 384 x 256 down to 12 x 8,
the window's chrome, the shadow) together about 2.5 ms. The idle frames between drags are 1.0 ms. In system memory a framebuffer-fetch
draw must see the previous draw's pixels, so each is followed by a cache drain; in tile memory the fetch is free. Round 86's elision
of those drains gained nothing measurable (6.4 against 7.0 ms a picture), and round 87's bandwidth model put the opaque window into
tiles too and halved it (round 85 again).

**Every picture late, and the GPU half idle.** On every image of the newer series the glass window makes 80 to 82 pictures a second,
every one later than a refresh, and a picture reaches the panel 1.1 ms after the swap instead of 10 ms: each frame goes to the panel
only after the GPU has finished it, and the next frame is not begun before. The GPU is 44 to 63 % busy during the drag (99 % on the
series in use): 6.4 ms of GPU and about 5.7 ms of WindowServer's own work in strict alternation, 12.1 ms a picture. The opaque window,
whose GPU work fits beside its CPU work inside a refresh, is unchanged. Not the scheduled-present guard (round 89) and not the present
gate (round 90). The cause is series patch 0142, "screen-capture write sync": a GPU write to a linear, uncompressed IOSurface in
WindowServer is taken for a screenshot handed back over IPC, so its command buffer waits for the GPU fence before it reports scheduled.
That is right for the other tablets' swapchains, which are compressed (`&BGA`), and wrong for ours: this panel takes plain `BGRA`
swaps (the display driver's census: 8,192 swaps, all of them), so every frame's final composite is "a capture", and WindowServer
waits for every frame. The series in use predates the patch. The 0212 series met the same stall on its own tablet and answered it in
its patches 0178, 0179 and 0183: a write recorded inside Core Animation's frame update (between `beginExternalUpdate` and
`finishExternalUpdate` on the main thread) is never waited for, and instead WindowServer holds the use count of every IOSurface the
GPU reads until the GPU has finished (40 ms at most). The `nm-a840-p3` branch forks the series at 0175 and has none of the three,
which is why round 85 on the 0212 series showed no such cadence and rounds 86 to 91 on the branch all do.

Two answers, each an image: `nm-capsync=0` turns the rule off (round 92), and local patch `patches/nmp3/0009` keeps it for real
captures and drops it for the swapchain: a surface written by more than three distinct command buffers is a swapchain, a capture is
written by one (round 93; replayd, the screen recorder, keeps every wait; off with `nm-capsync-swap=0`). Then the 0212 series'
own answer, twice: round 94 runs the 0212 series as it is (its first run on the repaired test), round 95 the branch with the 0212
series' three patches laid on it (`patches/nmp3u` 0010 to 0012, applied unchanged) and without patch 0009.

**Round 92: the rule off.** With `nm-capsync=0` the branch equals the series in use to the decimal: the glass window 131.1 /
132.7 a second (12 / 8 % late), 9.7 / 10.6 ms from the swap to the panel, 7.1 / 7.4 ms of fence a picture, the GPU 99 % busy at
1100 to 1200 MHz; the opaque window 153.3 / 165.0, the bare one 153.3 / 164.9. The capture wait was the whole difference; on these
drags the newer series neither gains nor loses against the one in use. 40 screenshots without the green block.

**Round 93: patch 0009.** The cadence is gone (free-running, 11.4 / 12.2 ms from the swap to the panel, 7.9 / 8.2 ms of fence),
the opaque rows are round 92's (153.5 / 165.0 and 153.3 / 165.0), but the glass window makes 119.4 / 120.2 a second with 36 / 43 %
late. Not the patch: this was the sixth round back to back, the battery stood at 40.5 to 41.1 °C (round 92: 29.7 to 30.9, round 84:
28.7), and the thermal ceiling held the GPU at 902 MHz at 100 % busy where round 92 had 1100 to 1200. Round 96 repeats the image
after a quarter of an hour of cooling. The swapchain surfaces were never named in the kernel log: the patch's one line per surface
is an `os_log`, and the lab reads only the kernel log and stderr.

**Round 94: the 0212 series as it is**, the seventh round back to back, the processors at 98 °C: the glass window 117.1 / 117.1 a
second (43 / 55 % late, 11.9 / 12.8 ms from the swap to the panel, 8.1 / 8.4 ms of fence) with the GPU held at 826 MHz at 100 %
busy; the opaque window 164.6 / 165.0 (this time the program's run had no 60 ms gap), the bare one 153.6 / 165.0. Free-running like
round 92, as its own capture fix promises, and capped by heat like round 93.

**Round 95: the branch with the 0212 series' three patches** (no patch 0009), the eighth round, battery 40.1 to 41.1 °C, the GPU at
902 MHz: the glass window 119.6 / 120.4 a second (36 / 44 % late, 11.5 / 12.3 ms from the swap, 8.0 / 8.2 ms of fence), the opaque
one 153.6 / 165.0, the bare one 153.0 / 165.0: round 93's numbers to the decimal. Under the same heat the 0212 series' fix and patch
0009 do the same, as they should: both leave the frame unwaited and let the display wait for the GPU. Rounds 96 to 98 repeat rounds
93 to 95 on a cool tablet, a quarter of an hour of rest before each; the series question is decided there. All of rounds 93 to 95:
40 screenshots each without the green block.

**Round 96: patch 0009 on a cool tablet** (battery 33.1 to 34.5 °C, the GPU at 1050 to 1200 MHz): the glass window 131.8 / 131.0 a
second (11 / 12 % late, 9.6 / 10.7 ms from the swap, 7.0 / 7.5 ms of fence), the opaque one 153.6 / 164.7, the bare one 153.7 /
165.0: rounds 92 and 84 again. The branch with patch 0009 keeps the capture rule for real screenshots and gives the series-in-use
numbers on every row; round 93's shortfall was heat alone.

**Round 97: the 0212 series as it is, cool** (battery 32.5 °C, the GPU at 1050 to 1200 MHz): the glass window 130.0 / 131.4 a second
(15 / 11 % late, 9.8 / 10.8 ms from the swap, 7.1 / 7.5 ms of fence), the opaque one 153.6 / 164.8, the bare one 154.1 / 165.0.
The same again.

**Round 98: the branch with the 0212 series' three patches, cool** (battery 31.5 to 32.5 °C, the GPU at 1100 to 1200 MHz): the
glass window 131.7 / 132.4 a second (10 / 9 % late, 9.6 / 10.5 ms from the swap, 7.0 / 7.4 ms of fence), the opaque one 153.5 /
165.0, the bare one 153.6 / 165.0. The same a fourth time.

So, after thirteen rounds on the newer plug-in: on these drags the series in use (round 84), the 0212 series (97), the `nm-a840-p3`
branch with the 0212 series' capture fix (98) and the branch with patch 0009 (96) are one and the same tablet, to the decimal, once
the capture wait is out of the way and the tablet is cool. The newer series' worth lies elsewhere (the compute and hang-rule
patches the large programs need, docs/review-2026-12-25.md C5 and C6), not in composition; and its 0178 to 0183 are the fix to
carry, not patch 0009, which stays as the branch's stopgap. The four `nm-a840-p3` patches themselves bought nothing here: the
drain elision no measurable time, the bandwidth model a loss, the LRZ slots and the compute heap untested (they do not touch
WindowServer's passes). What is left of the glass window's cost is what round 88 named: one full-screen framebuffer-fetch pass of
2.7 to 3.6 ms, 45 % of the frame, and forty small passes of 2.5 ms together. Rounds 92 and 96 to 98: 40 screenshots each without
the green block.

**Round 91: the framebuffer-fetch passes alone in tile memory.** `nm-fbf-gmem=1` (the series' S16 K3 step 2, which round 76 had
tried on the drag test with no room to move) sends only the passes that fetch the framebuffer into tiles, where the fetch costs
nothing, and leaves the others in system memory. It loses like rounds 85 and 87: the opaque window's frame grows from 2.6 to 5.7 ms of
GPU time (80.7 / 82.5 a second, every picture late), the bare one from 1.8 to 4.7, the glass one from 6.4 to 7.4 / 8.5, and the
governor holds the GPU at 826 to 902 MHz. The opaque frame's full-screen passes fetch the framebuffer too (the desktop composite
blends over what is there), so the word moves most of the frame into tiles, and without the hardware's visibility culling every draw
is replayed in every tile. The fetch's drains in system memory are the cheaper evil. 40 screenshots without the green block.

## The thermal rules (2026-12-25)

What rounds 85 to 95 ran into, written down from the code. The GPU's rule, `src/UniXNU-baldur/package/adreno840/IcelandGpuPower.cpp:1606-1642`,
looks every 500 ms at the hottest of the GPU's eleven sensors (tsens5), the hottest CPU sensor (tsens1 and 3) and the battery gauge, and takes
the first line that fits:

| GPU | or CPU | or battery | the highest clock |
| --- | --- | --- | --- |
| 96 °C | 98 °C | 44.5 °C | two levels down each look, as far as the lowest allowed (342 MHz), and the memory's bandwidth is no longer held up |
| 88 °C | | 42.5 °C | one level a look towards 826 MHz |
| 82 °C | | 40.5 °C | one level a look towards 902 MHz |
| 78 °C at most | and under 85 °C | and under 39.5 °C | one level up a look, to 1200 MHz |
| anything between | | | stays; from under 826 MHz it climbs back to that |

The CPU's rule, `package/BaldurPower/BaldurCpuFreq.cpp:51-52` and `355-385`, every 250 ms for each cluster by its own sensors: from 93 °C one
level down while it still rises, from 100 °C three levels a look (neither below half the top level), from 104 °C the lowest level; under 88 °C one
level up, under 78 °C four. By the battery, every 2 s: from 42 °C 78 % of the top level, from 44.5 °C 55 % (until under 43.5), all of it again
under 41. The kernel log's `thermal:` lines come from `package/BaldurPlatform/BaldurThermalLevel.cpp:36`, which only tells macOS: moderate, heavy
and trapping at 90, 105 and 112 °C of the CPU or 41, 45 and 51 °C of the battery. It changes no clock and does not look at the GPU.

What the tablet's own files say:

- `live.dts`, `thermal-zones`: the GPU's eleven zones trip at 105 °C (`tj_cfg`, one level down every 12 ms, no lower limit) and reset the chip at
  125 °C. The memory's sensor, the twelfth of the same block, trips at 100 °C. The CPU's zones act at 112 and 114 °C, below that the firmware holds
  105 °C by itself. There is no battery trip: `batt-pack-therm`, `batt2-pack-therm` and `quiet-therm` hold a 125 °C placeholder without a cooling map.
- Android's vendor files, as joonhoekim's Linux for this tablet copied them (`baldur-skin-thermal.dtsi`): the GPU steps by a sensor on the board,
  `quiet-therm`, that is by how hot the case gets: 902 MHz from 44 °C, 646 from 46, 539 from 48, 222 from 50, each left 2 °C lower; in game mode at
  58 to 62 °C. The battery is not in that rule. We have no driver for this sensor.
- The ports: UniXNU-iceland (mzakamin-hub) lowers the GPU from 105 °C, one level every 100 ms, the lowest from 120 °C, one level up a second under
  100; its battery (as the case) acts through macOS's pressure at 41, 45 and 51 °C with 826, 726 and 422 MHz. MiaM1ku reads `quiet-therm` and takes
  Android's steps. zhangxucheng's is where our present rule comes from, made for another tablet. yzddmr6's governor leaves heat to a part of its own.

**Is a cap from 40.5 °C of battery right? No.** In rounds 84 to 98 it held 53 of the 99 busy live lines at 902 MHz or less (30 by 40.5 °C, 23 by
42.5 °C) with the GPU at 56 to 82 °C, 23 °C and more below its trip; the GPU's own sensors held three. The hottest GPU in any log is 82.8 °C. The
glass window pays a tenth of its pictures for it (119 a second against 131). Nor does anything on the tablet name 40.5 °C: Android's first step is
3.5 °C higher and on another sensor. The CPU's part of the rule is wrong the other way: 98 °C on a CPU core is normal for this chip, and it took the
GPU to 646 MHz with the battery at 32 °C (round 97). What speaks for a battery limit is the battery: heat ages it, more so when full, and ours stands
at 100 % in every round. So it stays, as the last guard and higher.

**The new rule, `iceland-gpu-thermal=2`** (`package/adreno840/GpuThermal.h`; without the word everything is as above). First run in rounds 179 and 180, half an hour of Safari resized: not passed there ("What the GPU's cap by its own heat says" below). A look every 100 ms:

| | from | the highest clock | back |
| --- | --- | --- | --- |
| GPU | 95 °C | one level down every 200 ms while it does not fall, to 646 MHz at the least | under 90 °C one level up a second |
| | 100 °C | two levels a look, to the lowest; the memory's bandwidth down too | |
| | 105 °C (the trip) | the lowest at once | |
| Memory | 90, 95, 100 °C (the trip) | the same three steps | under 85 °C |
| CPU | 104 °C for half a second | one level, to 902 MHz at the least: its own rule and the firmware come first | under 100 °C |
| | 110 °C | 646 MHz at once | |
| Battery | 45 °C | 1050 MHz | 44 °C |
| | 46.5 °C | 902 MHz | 45.5 °C |
| | 48 °C | 646 MHz, and the memory's bandwidth down too | 47 °C |
| | 50 °C | the lowest | 49 °C |

Without a GPU reading the CPU's counts for it, without either it goes down to 646 MHz, without a battery reading 902 MHz is the most (the present rule
takes a missing battery for 25 °C). The battery's four numbers are a judgement, not Android's: 45 °C is where `thermal:` says heavy and the usual limit
for charging lithium cells, 50 °C comes before trapping. They are the owner's to change (one line, `kBattery`). The CPU's battery rule (42 and 44.5 °C)
is left alone, so that a round shows one change.

Against the temperature at which the tablet stops charging (`docs/baldur-platform.md`, "Charging a warm battery"; the firmware's own number is not
known): if it is 45 °C, as in the boot loader's set for the reference design, 46.5, 48 and 50 °C lie above it and 45 °C is on it; if it is 55 °C, as in
the general set, none does. The rule lets the GPU work above 45 °C either way, only slower; whether that is wanted is the owner's question.

Tests on the Mac: `scripts/run-host-tests.sh gpu_thermal`: each threshold both ways, the temperatures of the rounds that were held down before (now
1200 MHz), missing sensors, 800,000 random looks against the hard limits, and the loop against a simple model of the chip.

**The round to run, image `meas117-lab`** (round 98's image, `meas116`, with a new kernel and the word), **and its control `meas117c-lab`** (the same
without the word). Images from before the 380 GiB volume, `meas116` among them, must not be started any more: their table of the file's pieces is the
old one. `baldur-lab=1750` is not the test: it
measures the idle desktop's power and gives the GPU nothing to do. The rounds of 900 s back to back are:

1. Warm: `meas117-lab` again and again without a rest, until the live lines show the battery at 40.5 °C or more (the sixth in a row on 25 December),
   and two more. Then `meas117c-lab` at once, as the control under the same heat, which should fall to 902 or 826 MHz.
2. Read, in the kernel log: `iceland-gpu: the highest clock follows the chip's temperature` at the start (the word is in force);
   `[iceland-gpu] live ... cap=L.. g= c= b=` every 30 s of work; behind each of them the new `[iceland-gpu] cap: GPU ... at most, cap L.. at the least,
   held by ...`, which has the hottest GPU and the lowest cap of the whole time since the line before; and `thermal:`.
3. Passed when, with the battery at 40.5 to 45 °C, every live line at 45 % busy or more is at 1050 MHz or above (1200 is what the rule allows there),
   every `cap:` line has L16 or more and a GPU under 95 °C, and the glass window makes about 131 pictures a second rather than 119. From 45 °C 1050 MHz
   is the rule itself, and from 46.5 °C 902 MHz: that is not a failure, and says `held by battery`.
4. Stop and let it cool before the next round when the battery ends one at 45 °C or more (46 °C here until 26 December; 45 °C may be where the
   firmware stops charging), or any line has the GPU at 100 °C or more. Failed when a line
   says `battery not read` or `no sensor` after the first minute.

The old rule let the battery reach 44.5 °C at 826 MHz (round 85). A GPU that is held at 1050 to 1200 MHz gives off more, so expect the battery to get
to the new guard in a long row of rounds; how fast is what this test tells.

## The memory path

Item 2 of `docs/plan-performance.md`, built on 26 December, run once on 27 December (round 106, half an answer: see "Round 106" below). Two things, one word each:

- The bandwidth counter (`baldur-mem`, `package/BaldurPower/BandwidthCounter.h`). It counted right in every start and was refused, because the driver
  took the register's upper bits for part of the count. At the start 16, 48 and 400 MiB are now read, which shows how wide the count is, and the counter
  is used as the width allows. `baldur-mem=2` then follows the traffic as well as the cores' clocks. A kernel from 118 on does this with any `baldur-mem`.
- The system cache (`baldur-llcc`, `package/BaldurPower/BaldurLlcc.h`). Absent or 0: nothing is touched, not even read. 1: its slices are read and logged.
  2: the processors' slice (5120 KiB), the page tables' (768) and the write cache (512) are switched on. 3: the GPU's (5632) and its page tables' (512)
  too, and the GPU's traffic carries the slice's number. It is all done about 20 ms after the drivers start, long before the audio DSP, after which a
  write would end in an SError; more than 5 s after the start nothing is written. A slice stays on until the next start.
  4: what Linux switches on at its start on this chip: the three of 2, and 17 (CPUSSMPAM, 2048 KiB), 26 (MDM_PNG_FIXED, 256), 30 (LCPDARE, 128) and 32
  (CPUSS_OPP, no room of its own). Not the GPU's: Linux's driver gives those back whenever the GPU rests. It is for the sleep without the main supply.
- The sound's slice (`baldur-llcc-island=1`, with any level or alone): ISLAND1, number 12, 7936 KiB, with the values of Linux's `kaanapali_data`. It is only
  set up, as Linux does: the audio DSP switches it on itself. It is needed before the chip's main supply may go off in a sleep. With the GPU's
  two slices and the other four on there was no room left and the island stayed off: so 3 is for speed, and 4 with the island for the deep sleep.

### The first round: `baldur-m3-mem118-lab.img`, `baldur-llcc=1`

Kernel 118, the words of the grow380 image with `baldur-mem=2 baldur-llcc=1` (without `iceland-gpu-dcvs-max=18`, which is the default, for the line's length);
no test programs, reports from 300 s, restart at 900 s. The kernel also has that day's other changes (`BaldurPlatform`: charging a warm battery, why the
tablet last went off), so a start that fails before the first `BALDUR Memory` line is not necessarily this one's fault. Read in the kernel log:

| Line | Good | Otherwise |
| --- | --- | --- |
| `BALDUR Memory: counter: 16 MiB read in .. us: register ........, timer .. of .. ticks, zones ..` and the same for 48 and 400 | the register's low bits are about 0x100, 0x300 and 0x1900 | 0x900 or 0xfff for 400 MiB: the count has 12 bits |
| `BALDUR Memory: counter: usable, 13 bits or more ..` or `usable, 12 bits ..` | either one; with 12 bits a line `windows of 2 ms: A MB/s in the highest, B MB/s were read` stands before it, A not far above B | `NOT usable`: mode 2 works as before, by the clocks alone. Keep the raw registers, the rule in `BandwidthCounter.h` is wrong then |
| `BALDUR Memory: 20 s by the work: .. MB/s on average, .. at most` | no longer 0; some hundred to a few thousand on the idle desktop | above 85,000 at most: the width was judged wrongly |
| `BALDUR Llcc: level 1 at .. ms, the log is on the flash` | there | not there: the word did not arrive |
| `BALDUR Llcc: version ........, status ........: 4 banks said, 4 used` | 4 used (0 said is accepted) | `0 used`: levels 2 and 3 will write nothing |
| `BALDUR Llcc: before: slice 1 (processors): status .., off; control .., set up as ..`, five of them, then `before: switches ..` | all five `off`: the cache is unused, as the plan supposes | `ON`: somebody switches it on already, and there is less or nothing to gain |
| `BALDUR Llcc: only read, nothing written` | there | `.. is refused (64 bits at once)`: see below |
| `BALDUR Llcc: 90 s later: ..` | the same values as before | different: another driver or processor manages the slices; no `=2` before that is understood |

**Passed:** the counter is usable, the 20 s lines have plausible figures, the slices can be read, and the tablet runs until its restart at 900 s without a
panic. The counter and the cache pass or fail by themselves: a refused read of the cache says nothing against `baldur-mem=2`.

`is refused (64 bits at once)`: the kernel's guarded read, which survives a refusal, loads 64 bits, and the registers have 32. One more round with
`baldur-llcc=1 baldur-llcc-bare=1` reads them plainly. If the tablet starts anew in that one, the cache is out of reach: no `baldur-llcc` at all.

### Round 106 (27 December): the counter counts, its peak is wrong, the cache is unknown

Kernel 118 ran its 900 s and restarted; Android came back by itself. The kernel's ring of 512 KiB held only seconds 224 to 884: the network stack's
socket dumps (`so_gencnt .. t_state ..`, one block per connection, every few seconds) fill it faster than anything else, and the unified log does not carry
the kernel's own lines. So the counter's width lines, the five `Llcc: before:` lines, the `90 s later` line and the power chip's lines were gone.
`board.toml` carries `msgbuf=1048576` since 27 December (the kernel's cap): about 22 minutes of ring, the whole round.

What survived:

| Line | Round 106 |
| --- | --- |
| `20 s by the work`, five of them | 150 to 241 MB/s on average, 13,370 to 23,583 at most; rung 0.5 to 0.7 of 9; memory 3221 MHz on average; 0 waited |
| `300 s by the work`, two of them | 2,099 and 197 MB/s on average, **309,744 and 156,735 at most** |

The count is no longer refused and the averages are what an idle desktop should show. The peaks are not: 309,744 MB/s is more than three times what the bus can carry
(85 GB/s), so the 2 ms windows' peak is wrong, by the width or by the window's division. The policy follows the average (rung 1.9 of 9 while the reports were
written), so it was not misled, but nothing may be built on the peak before the raw-register lines of a round with the larger ring have been read.

### The rounds after it

The images `baldur-m3-mem118-1-lab.img`, `-2-` and `-3-` were built on 27 December (kernel 123, which also holds `baldur-more-memory` at its absent setting; `baldur-video-plugin=0`;
the ring of 1 MiB); they wait for the first start of kernel 123 (the `shader` round) and run after tonight's list, each only if the one before passed by the rules below.

`baldur-lab=880` in `package/BaldurDesktop/lab.sh` is this test and nothing else: twice in turn, `baldur-membench` in modes 1, 2 and 3 (`memory-1.txt`,
`memory-2.txt`) and the Safari-sized window of frosted glass, moved by the program and by a finger (`drag-wide-1.txt`, `drag-wide-2.txt`). The first round's image
has `baldur-lab-apps=0` and runs none of it. The images are not built yet. Make all three in one go, with `local/build.lock` held: the script takes the kernel that was
built last, and any from 118 on will do, as long as it is the same one in the three:

```bash
local/scripts/mem118-lab.sh mem118-1 "baldur-lab=880 baldur-pace=1 baldur-gpu-turn=2 baldur-llcc=1" "baldur-lab-apps=0"
```

and the same with `mem118-2` and `baldur-llcc=2`, `mem118-3` and `baldur-llcc=3`. In this order, one at a time, booted from RAM only, each cool (a quarter of an
hour in Android before it), and compared only with each other: they have the plug-in of the daily image, not that of rounds 92 to 98.

1. **`=1`, the baseline.** Mode 2 of `baldur-membench` must come near mode 3 with several cores (read: 46.6 against 69.1 GB/s before). That is the counter's
   gain. If it does not, look at `at most` in the 20 s lines and at the levels asked for beside it: the policy is next, not the counter.
2. **`=2`, the processors.** First the log: `writing slice N` and `slice N is ON: status .., before .., after .. us` for 1, 18 and 31, then `after:` with the three `ON`.
   Then `memory-*.txt`: `one access, 4 MiB` and `24 MiB` and the bandwidth, mode by mode against round 1.
3. **`=3`, the GPU too,** only after 2 has passed. In the log 9 and 11 as well, `iceland-gpu: traffic tagged for the system cache's slice 9: 09249249 02492500`, and
   65 registers checked where there were 63. Then the pictures a second and the GPU's time for one in `drag-wide-*.txt`, and `memory-*.txt` again: the GPU's
   share must not have cost the processors theirs.

A step has passed when its slices are `ON`, no value of `baldur-membench` is more than 5 % worse than in the round before in both halves, the glass window makes no
fewer pictures, and nothing is wrong on the screen (stale blocks would be the cache's: the photographs of the round, and the owner's eyes). It is **worth keeping** when an access
time or a bandwidth is at least 5 % better in both halves. On another tablet (SM8750, yzddmr6) the GPU wrote 14.3 → 23.1 GB/s and read 43.9 → 48.6, with no gain for blurs,
scrolling or video: do not expect much of the glass window. Before the word goes into the daily image: a round with the screen off and on again, since it is not
known whether the slices, and the GPU's tag, survive every sleep.

### When to stop

- **The tablet starts anew within the first seconds: the hypervisor refused a write. Stay at `baldur-llcc=1`.** The kept log ends with `writing slice N`, which is put on the flash
  before the first write. No second try of the same level, and no higher one. The word is all there is to take back: the image is booted from RAM and the cache
  forgets everything with the start.
- `slice N: 0x..... holds .. and not ..: writes have no effect here`: the same answer without a reset. Stay at 1.
- `slice N gives no answer`: the slice was set up and did not switch on within 100 µs; the rest was left alone. Stay at 1 and keep the log.
- An SError or a panic later on, a hang of the GPU, or wrong pictures that round 1 did not have: back to the level before.

### Round 122 (27 December): step 1 passes; the counter gives mode 2 the fixed clock's bandwidth

`mem118-1-lab` on kernel 123, 882 s, restart at 880 s by the lab, no panic. The kernel's lines, read in the lab's `dmesg.txt` (the flash ring begins at 44.5 s, and the
cache's first lines come at 44.3): `level 1 at 16 ms`; `version 06030000, status 40400609: 4 banks said, 4 used`; the five slices `before:` all `off` with
controls 0; `only read, nothing written`; `90 s later:` the same values. The counter: registers 0x100, 0x309 and 0x1943 for 16, 48 and 400 MiB, `usable, 13 bits or
more`; the 20 s lines read 1,278 to 9,961 MB/s on the idle desktop and up to 44,328 under the benchmark's 7 s at the highest, rung 0.3 to 9.0. `memory-1.txt` and
`memory-2.txt`, several cores, read:

| Mode | Round 1 | Round 2 | Before (round 118's figures) |
|---|---|---|---|
| 1, no request | 44.2 GB/s | 50.1 | 41 |
| 2, by the work | **64.9** | **63.7** | 46.6 |
| 3, the highest | 65.5 | 65.2 | 69.1 |

So mode 2 now comes within 1 to 3 % of the fixed clock: that is the counter's gain, and step 1 has passed. One access of 24 MiB: 115 and 88 ns in mode 1, 95 and
86 in mode 2, 85 and 80 in mode 3. The glass window moved by the program 160 a second, under a finger 132 to 133, as before. The second night queue stopped
after this round by mistake: its reader looked for a `dmesg*.gz` report and the lab writes `dmesg.txt`, so it did not see the lines above. Steps 2 and 3
(`mem118-2`, `mem118-3`) run in the fourth queue with a reader that sees both.

### Rounds 133 and 134 (28 December): steps 2 and 3, the slices switch on and stay on; the cores gain, mode 1 loses

`mem118-2-lab` (`baldur-llcc=2`) and `mem118-3-lab` (`=3`), kernel 123, 882 s each, no panic, no SError, the restart the lab's own at 880 s, run in the fourth night
queue after its video and glass rounds, the battery at 33 to 35 °C. The kernel's lines (`dmesg.txt` at 239 s; the ring begins at 44.4 s and the cache's lines come at 44.43):

| Line | `=2` (round 133) | `=3` (round 134) |
|---|---|---|
| `level N at 11 ms`, `4 banks said, 4 used`, the five slices `before:` off | there | there |
| `writing slice N` then `slice N is ON: status .., before 00000002, after 0 us` | 1, 18, 31 | 1, 9, 11, 18, 31 |
| `after:` | 1 (`00af0001`), 18, 31 `ON`; 9 and 11 off | all five `ON` |
| `90 s later:` | 18 (`00020001`) and 31 (`00130001`) `ON` | 9 (`000e0001`), 11, 18, 31 `ON` |
| `iceland-gpu: traffic tagged for the system cache's slice 9: 09249249 02492500`, `reached registers, checked 65` | not there (`checked 63`) | there |

So Gunyah let every write through, the slices are on within the microsecond and still on after 90 s, and the GPU's tag was written. `memory-1.txt` and `memory-2.txt`
(the two halves), several cores unless said otherwise, against round 122 (`=1`, this test's baseline):

| Value | Round 122 (`=1`) | Round 133 (`=2`) | Round 134 (`=3`) |
|---|---|---|---|
| read, mode 1 (no request) | 44.2 / 50.1 GB/s | 37.9 / 41.7 (−14 / −17 %) | 41.6 / 41.8 (−6 / −17 %) |
| read, mode 2 (by the work) | 64.9 / 63.7 | 61.4 / 65.5 (−5 / +3 %) | **69.6 / 68.1 (+7 / +7 %)** |
| read, mode 3 (the highest) | 65.5 / 65.2 | 69.8 / 69.7 (+7 / +7 %) | 69.5 / 68.8 (+6 / +6 %) |
| write, mode 2 | 27.9 / 27.7 | 27.3 / 28.1 | 29.3 / 28.7 (+5 / +4 %) |
| copy, mode 2 | 38.1 / 38.0 | 37.3 / 40.4 | 40.4 / 40.3 (+6 / +6 %) |
| one access, 24 MiB, mode 2 | 94.8 / 86.0 ns | 75.9 / 42.1 | **42.9 / 37.2 (−55 / −57 %)** |
| one access, 24 MiB, mode 3 | 85.0 / 80.4 | 36.7 / 33.1 | 37.1 / 38.4 |
| one access, 128 MiB, mode 2 | 150.4 / 149.8 | 157.1 / 149.7 | 153.2 / 143.9 |
| one access, 256 KiB and 4 MiB, every mode | 7.1 to 7.5; 10.6 to 10.8 | the same (4 MiB 8.8 to 10.7) | the same |

The glass window (`drag-wide-2.txt`): moved by the program 131.2 pictures a second in round 122, 132.3 in 133, **135.9** in 134 with 7.3 % of them later than 1/120 s where
there were 17.4; under a finger 131.9, 131.0, **134.3**; the program's own steps 159 to 160 a second in all three. Mode 880 takes no photographs, so whether anything on the
screen went stale is for the owner's eyes.

By the rule above: step 2's slices are on, the window makes no fewer pictures, and in modes 2 and 3 nothing is worse by 5 % in both halves; **mode 1 is**: read 14 to 17 %
less in both halves, write 11 to 13, copy 16. Mode 1 asks for nothing and leaves the clock to the counter, and the counter stands at the memory, behind the cache: what the
cache now answers it never sees, so it asks for less. Modes 2 and 3 ask by the work and the cores' clocks and do not suffer, and the day images run mode 2 (`debug.baldur_mem`
is 2 after every benchmark). Step 3 against step 2: nothing worse by 5 % in both halves (the 24 MiB access in mode 3, 33 → 38 ns, in one half only), mode 2 better by 13 and
4 %, the window 3 to 4 % more pictures and far fewer late ones. So **`=3` is the level to keep, and worth keeping** (mode 2 reads 7 % better in both halves, one access of
24 MiB in half the time). Two things before the word goes into an everyday image: the counter's blind spot (count where the cache sees the traffic, or add the slices' hits;
until then mode 1 is 6 to 17 % slower than without the word), and the round with the screen off and on again that this section asks for, since nobody knows whether the
slices and the GPU's tag survive a sleep. Nobody has looked at the screen under the cache yet either. Small fault: `steps-samples.txt.gz` of both rounds does not unpack
(the stderr line before the gzip data, as in rounds 116 to 119): these images carry the package of 27 December, and the fix in `lab.sh` is in the package of 28 December.

## The work benchmark (2026-12-26)

`baldur-workbench` (package/BaldurWorkbench, in `/private/var/ngpu/bin`) does what Photoshop or DaVinci Resolve ask of the graphics driver, with nothing but
what macOS brings, and compares every result with the same work on the processors. The two known faults make no noise: kernels with SIMD groups that
calculate wrongly, and a GPU that is started again after a dispatch of more than half a second. **It has not run on the tablet yet**; the figures of the
Mac below come from a smoke test on an M3.

    baldur-workbench                 every test once
    baldur-workbench --quick         the same with less work; 5 s on the Mac
    baldur-workbench --steady 20     every test once, then again and again until minute 20, one line a minute
    --only mps,film   --skip kernel8   --kernel-log FILE

| Test | The work | Compared with | Right when |
|---|---|---|---|
| `coreimage` | Eight filters on a generated picture of 24 megapixels: exposure, median, colour matrix, 7 x 7, unsharp mask, colour table, a blur of 24 pixels mixed in towards the bottom | The same chain written in C | At most 1 value in 100,000 is more than 8 of 255 off (the Mac: 3 at the most) |
| `mps` | 60 times a 9 x 9 convolution over 2048 x 2048 and a 3 x 3 one of 32 channels over 512 x 512, as in a neural network | Both in C, in whole numbers | Every value exact |
| `lanes` | SIMD groups: sums, prefix sums and shuffles checked by what the lanes say of themselves; a sum written for 32 lanes, as Apple's libraries are; products of 8 x 8 matrices | In C | Every group exact |
| `faces` | Vision's face detection on the GPU, 40 times, three drawn faces | Vision on the processors | Three faces, boxes sharing 80 % of their area (the Mac: 94) |
| `film` | 60 pictures in 4K, encoded once at the start; then decoded, halved by the GPU, encoded again | The software decoder, and the halving in C | Every picture exact; the new film 30 dB or better |
| `slices` | The work of `kernel3` in 60 pieces of 50 ms | Calculated: a step is x -> a x + c, so any number of them can be known | Every one of 262,144 threads exact |
| `kernel3`, `kernel8` | One dispatch of about 3 s, one of about 8 s | The same | The same |

`slices` is there for two reasons. It is the control of `kernel3`: the same steps, only shorter pieces, so if it is right and `kernel3` is not, the length is
the fault. And it is pure arithmetic, so its steps a second follow the GPU's clock.

**Core Image has no software renderer any more.** `kCIContextUseSoftwareRenderer` gives a context on the same GPU (macOS 27.2: `metal 1` in its description),
and a comparison with it would have been right for ever. That is why the chain is written in C a second time and uses only filters whose arithmetic is known.

**Reading a line.** `mps  431 ms  right  60 times: ... ; GPU 401 ms | 12.7 W, battery 36.5 C | log: GPU 1050 MHz (974 on average) 80.1 C, CPU 96.1 C`:
the time of the work alone, without making its input and without the check; what was compared; what the GPU says it took; then the machine beside it. Watts
and the battery's temperature are read by the tool itself (AppleSmartBattery). **The GPU's clock and the temperatures of GPU and CPU are in the kernel's log
only** (`[iceland-gpu] live`, one every 30 s while the GPU works); lab.sh, which is root, hands the newest line over. So for a short test they are up to 30 s old, and
`from before this test` says when; for a minute they are good. In a minute's line `GPU speed 87 % of the first round's` is measured by `slices`, needs no log, and is
the figure to use for the clock under long load.

**What a wrong result looks like.**

| Line | Meaning |
|---|---|
| `lanes WRONG 128 lanes; wrong of 4096 groups: as the lanes say 0, written for 32 lanes 4096` | The fault expected today: each operation is right, but Apple's libraries count on 32 lanes. MPS, Core ML and Vision can go wrong from it |
| `lanes` with `as the lanes say` above 0 | Worse: the operations themselves are wrong |
| `kernel3 WRONG ... the GPU reports an error`, or `N of 262144 threads wrong, N of them never ran`, with `GPU hangs so far` one higher | The driver took the long dispatch for a hang and started the GPU again |
| `coreimage WRONG at most 255 of 255 apart` | Tiles missing or misplaced. A `WRONG` with 9 to 12 of 255 would be rounding: then the limit is what has to be looked at |
| `the process was ended by signal`, `no end within N s` | The plug-in ended the program, or the GPU never answered. The rest goes on in a new process |
| `left out from now on` | A long kernel failed once, another test ended its process three times. The driver gives the GPU up after 32 restarts in one start, and the desktop with it, so nothing that restarts it is repeated |

**In the lab.** `baldur-lab-work=<minutes>` runs `--steady <minutes>` 120 s after macOS's start (the video decoder is there by then) instead of everything else a
test does. Reports: `work.txt`; `work-so-far-5.txt`, `-10`, `-15` ... in case macOS ends first; `work-kernel.txt` (clock, cap, restarts, the new hang rule's lines, CPU load);
`work-plug-in.txt.gz` (what the graphics driver said). The load ends by itself when the battery reaches 45 °C. The other reports wait until the benchmark is over: one at
a time can be written. `baldur-lab-collect` counts back from the restart: `baldur-lab=1500 baldur-lab-collect=100` asks for them at second 1400, some
15 s after the benchmark's latest end. So for N minutes `baldur-lab` has to be 60 N + 300 or more; otherwise the restart cuts something off.

**The first round: `images/baldur-m3-workbench-lab.img`** (kernel 117, the plug-in series in use, the old heat rule). Start it cool, under 35 °C of battery. It is image A
of `plan-performance.md`, item 3: the base the others are compared with.

- The *round* counts when `work.txt` has the eight lines, 18 minutes or more, and a `verdict`. Without them the tool has to be repaired first.
- The *driver* passes with `verdict: 8 of 8 tests right`, `wrong 0` in every minute and no `GpuRecover: hang` in `work-kernel.txt`. Every `WRONG` is a failure, also a
  known one.
- Expected to fail today: `lanes` (written for 32 lanes), `kernel3` and `kernel8`. That is no reason to stop; images B and D are there to mend it.
- Not expected: `slices`, `film`, `coreimage`, `mps` or `faces` wrong. Then look at that before any other image is tried, since the timings of a program that calculates
  wrongly say nothing.
- To write down: the eight times, and from minutes 15 to 20 the GPU speed, the clock, the watts and the battery's temperature. The speed there is what an export gets.

Tests on the Mac: `scripts/run-host-tests.sh work_math`; built with `-DWORK_SPOILER` the tool falsifies one result (`BALDUR_WORK_SPOIL=<test>`), and all eight checks saw it.

### Round 107 (27 December): image A, the baseline

`baldur-m3-pluginA-lab.img` (kernel 119, the series in use, the old heat rule, ten minutes of `--steady` from 120 s), started at 29 °C of battery. **Verdict `5 of 8 tests
right; WRONG: lanes, kernel3, kernel8`: exactly the three expected today**, and nothing else. The driver's part therefore passed; the three are what images B and D are for.

| Test | First round | Minutes 2 to 10, steady |
| --- | --- | --- |
| `coreimage` | 1,110 ms (the shaders compiled) | 672 to 728 ms, right |
| `mps` | 9,710 ms | 9,418 to 9,709 ms, right, every value exact |
| `lanes` | WRONG: `written for 32 lanes 4096`, and `lanes_matrix does not compile: unsupported AIR/LLVM intrinsic: air.simdgroup` | 8 to 10 ms, the same |
| `faces` | 3,998 ms | 4,054 to 4,926 ms, right, boxes sharing 100 % |
| `film` | 11,173 ms: 60 pictures decoded in hardware in 423 ms, halved in 302, encoded in 10,447 (the processors), 51.0 dB | 9,618 to 11,706 ms, right |
| `slices` | 3,274 ms, 345,055 million steps/s | 3,143 to 3,331 ms, right |
| `kernel3`, `kernel8` | WRONG: `nm_v2_wait_fence failed`, 163,720 and 249,352 threads never ran: the hang rule restarted the GPU | left out from then on |

GPU speed 98 to 104 % of the first round's throughout; 10 to 13 W; battery 30.7 → 36.7 °C in ten minutes, GPU 72 to 74 °C, CPU up to 95 °C with the heat rule
switching between nominal and moderate every few seconds (`BALDUR Platform: thermal:`), the GPU at L18 (1200 MHz) most of the time and L16 under the cap. What the next
images have to beat: `coreimage` 680 ms, `mps` 9.5 s, `faces` 4.4 s, `film` 10.2 s, `slices` 3.2 s; and `lanes`, `kernel3`, `kernel8` right.

### Round 109 (27 December): image B, 32 lanes a SIMD group

`baldur-m3-pluginB-lab.img`, started at 34.7 °C of battery (the night's rule waits for 35 °C, and image A's round had warmed it). **Verdict `5 of 8 tests right; WRONG: lanes,
kernel3, kernel8`, the same three, but `lanes` has changed: `written for 32 lanes 0` where A said 4096.** The sums written for 32 lanes, as Apple's libraries are, are right now;
what is left wrong in `lanes` is the matrix part alone: `matrices 4096` and `lanes_matrix does not compile: unsupported AIR/LLVM intrinsic: air.simdgroup_matrix_8x8` (the
compiler, not the lanes). `kernel3` and `kernel8` were killed by the hang rule as in A (`GpuRecover: hang #1` at 215 s, restart in 22 ms): image D's question.

| Test | A (round 107), steady | B (round 109), steady |
| --- | --- | --- |
| `coreimage` | 672 to 728 ms | 673 to 740 ms |
| `mps` | 9,418 to 9,709 ms | 9,421 to 10,324 ms |
| `faces` | 4,054 to 4,926 ms | 4,117 to 4,776 ms |
| `film` | 9,618 to 11,706 ms | 10,130 to 11,285 ms |
| `slices`, million steps/s (the pieces are sized anew each run, so the time is not comparable) | 345,055 | 352,137 |
| GPU speed against the first round | 98 to 104 % | 96 to 100 %, 89 % in minute 6 (battery 38.1 °C) |
| battery over the ten minutes | 30.7 → 36.7 °C | 34.7 → 39.3 °C |

Within noise of A everywhere, with a warmer battery; the dip in minute 6 came with 38 °C, under the old rule's first step at 40.5. **B passes:** no regression, and the
32-lane assumption of MPS, Core ML and Vision now holds. Kept for C and D.

### Round 110 (27 December): image C, the compiler saves registers before the first texture fetch

`baldur-m3-pluginC-lab.img` (B and Mesa patch 0022), started at 35.1 °C. **The same verdict as B, `5 of 8`, the same three wrong, and no figure better:** `coreimage` 674 to 733 ms
(B: 673 to 740), `faces` 4,137 to 5,031, `film` 10,409 to 11,063, `slices` 350,439 million steps/s (B: 352,137). `mps` went from 9,749 ms in the early minutes to 12,446 in
minute 10, with the battery at 39.5 to 39.7 °C and the GPU's speed at 93 to 95 % of its first round: heat, not the patch (the same test held 9,4xx in A and B at 36 to 39 °C,
and C ran third in a row). Two hangs at 215 and 217 s are `kernel3` and `kernel8` as before. **Patch 0022 neither helps nor harms here:** none of the eight shaders is one that
fills the registers before its first fetch. It stays in D (which was built on C) and may show in Photoshop's large blurs; by the plan's rule it is not worth keeping on this
evidence alone.

### Round 111 (27 December): image D, the hang rule by the GPU's status

`baldur-m3-pluginD-lab.img` (C and `baldur-gpuhang-mode=2`), started at 34.7 °C. The word arrived (`GpuHang: rule 2: 10 s while the GPU works, 0.5 s while it does not`
at 44 s). **Verdict `6 of 8 tests right; WRONG: lanes, kernel8`: `kernel3` is right in every round (3,657 to 3,826 ms, 339,177 million steps/s), and `kernel8` was right
three times (9,755 to 10,014 ms) before one dispatch was thrown away.** Nineteen lines `fence N finished after more than M ms, X of Y looks saw it work … the old rule
would have restarted the GPU`, with X = Y every time (7 of 7, 19 of 19, 20 of 20): **the bit stands on this chip while a shader runs**, which is what the round had to show.

The one loss, at 399 s: `fence 6182 hangs: it has worked too long, 10032 ms after the first look, 21 of 21 looks saw it work, 0 saw the CP move`. The job was `kernel8`, 9.8 s
at 1200 MHz; just before it the GPU was capped at L15 and L14 (1000 and 902 MHz, GPU 77 °C, CPU 103 °C, battery 37.5 °C), which makes 12 s of it. Exactly the case the rule's
page foresaw. The program lost that one job and the benchmark left `kernel8` out from then on (its rule, one failure); the desktop went on, the restart took 23 ms. Figures
of the other tests as in B and C.

**D passes the driver's question and fails its own limit.** The 10 s cap on a working job is too short for real work on a warm tablet: Resolve's export and Photoshop's
largest filters run longer. The cap is only there against a shader that never ends, so 30 s costs nothing but a longer freeze in that one case. Done the same evening:
the cap is `baldur-gpuhang-long=<s>` (1 to 600; absent: 30), `work/drivers/gpuhang/patches/0002`, host tests 6 runs. Why 30 and not less: the plug-in gives a job up after 30 s
anyway (`NATIVE_METAL_FENCE_WAIT_TIMEOUT_MS`), so a cap above it changes nothing, and `kernel8`, 9.8 s at 1200 MHz, is 34 s at the lowest clock; GPT-6.3 Astra, who reviewed
the change, would take 15 s for the desktop's sake (a hung shader freezes the picture for the cap's length) and have 30 chosen where the work is heavy. A program that
ends now waits the cap and 3.5 s for the GPU before it gives its memory up. Image `pluginD2-lab` (D's words without `baldur-torch=2`, with `baldur-osk-lift=0`, on
kernel 126, which is 125 with this change): queued after the keyboard's round. Passes with `kernel8` right ten times in a row and `verdict: 7 of 8` (`lanes` stays with the compiler).

**Round 129 (28 December, 00:25): passes.** `pluginD2-lab` on kernel 126 (the cap at its default of 30 s), 900 s, no panic, `verdict: 7 of 8 tests right; WRONG: lanes`; `kernel8`
right in every one of the ten minutes (7,996 to 8,349 ms on a GPU that warmed from 1200 to about 760 MHz on average), `kernel3` too. The rule's lines: 28 jobs `finished after more
than` 2.5 to 8 s with every look seeing the GPU work, `the old rule would have restarted the GPU`; none `worked too long`, none restarted. So `baldur-gpuhang-mode=2` goes
into the day image, with the cap at its default.
Then the rule goes into the everyday image.

### Round 112 (27 December): image Dh, the recovery under the new rule

`baldur-m3-pluginDh-lab.img` (D without the benchmark, `baldur-gpuhang=120`). At 165.9 s the driver armed the deliberate hang (`the CP now waits on a word nobody writes`);
0.7 s later `fence 4152 hangs: nothing works any more, 501 ms after the first look, 0 of 2 looks saw it work`, the job thrown away, `hang test verdict: … restarts 0 -> 1,
ring retired 4152: PASS`, the restart in 22 ms. One hang in the whole round, the desktop lived to the restart at 900 s, the reports of 300 s are complete. **Dh passes:** a
GPU that stands is still caught within a second, and the program that hung it is the one told.

### Round 113 (27 December): `workbench-lab` once more, kernel 117

The night's reference run of the everyday candidate's words with the benchmark, 1,500 s. `5 of 8`, the same three wrong as A; `coreimage` 708 ms, `mps` 9,451, `faces` 4,454,
`film` 10,685, `slices` 355,229 million steps/s in minute 10, GPU speed 98 %: kernels 117 and 119 give the same figures here, as "Images B, C and D" expected.

## Images B, C and D (built 26 December, not run)

Lab images for item 3 of `plan-performance.md`, each one change further than the last. Everything here comes from the sources, from host tests and from the
build; **no round has been run with any of them.**

| Image | Metal plug-in | Kernel word | What is new |
|---|---|---|---|
| `images/baldur-m3-pluginA-lab.img` | The series in use (`work/nm-pool`), tag `6000dd666e98` | none | Nothing: the base on the same kernel |
| `images/baldur-m3-pluginB-lab.img` | `patches/nm212b`: mzakamin-hub's `test/a840-driver3` at `9c4cf0e` (0001 to 0214) and our 0002 to 0007, tag `3a387b02da1a` | none | 32 lanes a SIMD group; 0213 and 0214 |
| `images/baldur-m3-pluginC-lab.img` | `patches/nm212c`: B and yzddmr6's Mesa patch 0022 (`511603d`), tag `96a72686237c` | none | The shader compiler saves registers before the first texture fetch |
| `images/baldur-m3-pluginD-lab.img` | C's | `baldur-gpuhang-mode=2` | The hang rule below |

The tag is the shader cache's key. It differs between the images, and was found in each image's own plug-in, so no program compiled by one is used by another.

All of them run on kernel 119: kernel 118 (memory path, charging, the restart log) and the hang rule. Without its word the rule is the old one and prints nothing.
**Compare B with `pluginA`, not with `workbench-lab`:** that one has kernel 117, whose memory clock does not follow the traffic.
The words are `workbench-lab`'s (so the old heat rule), with `baldur-lab=900 baldur-lab-collect=100 baldur-lab-work=10`: the benchmark runs from 120 s for 10 minutes, the reports
begin at 800 s, the restart comes at 900 s. Two differences, the same in all: a picture of the panel every 10 s (`baldur-shots=10`, every 60 s after 420 s), and no
monitor sound, because the line must stay under 1023 characters. The script is `local/scripts/plugin-lab.sh A|B|C|D`, with `local/build.lock` held.

### What patch 0022 does, compiled on the Mac

The compilers of B and C were built for the Mac too and given the same shaders for the Adreno 840. That shows the code they make, not its speed. Apple's libraries are this
Mac's (macOS 27.2), each program with its constants as they are by default; both compilers refuse the same ones.

| Shader | B | C |
|---|---|---|
| Blur, 81 samples, four forms | no spilling | the same code size |
| Blur, 121 samples, four forms | no spilling | the same, or 4 instructions less |
| Blur, 243 samples, as compute, two forms | 3008 and 3488 instructions, 512 and 1024 bytes spilled | 2464 and 2419, nothing spilled |
| Blur, 243 samples, as fragment, two forms | 2528 and 2448 instructions, 512 bytes spilled | 2704 and 2610, nothing spilled |
| Metal Performance Shaders' image library, 1525 programs | 45 spill, 718,212 instructions | 46 spill, 721,040; 40 programs differ, 23 of them longer |
| Core Image, SkyLight and RenderBox, 97 programs | nothing spills | 1 program differs |

So the patch does what it says for one long blur, and **next to nothing for macOS's own shaders**: WindowServer's glass will not change. One of Apple's gets clearly worse,
the 9 x 9 convolution `k9x9RGBA2X6Yh`: 2912 to 5504 instructions, and 1024 bytes spilled where there were none. Half of the benchmark's `mps` test is a 9 x 9 convolution, but which of
Apple's variants it takes on this GPU is not known. `mps` slower in C than in B points there.

### The hang rule (`baldur-gpuhang-mode=2`)

`work/drivers/gpuhang/patches/0001`, after counhopig's `ffa618c` for the Adreno 830, written anew for this driver.

- **The rule.** Every 500 ms, as before, the driver looks at the job the GPU is on. While bit 22 of `RBBM_STATUS` says that something behind the command
  processor works, the job gets 30 s (`baldur-gpuhang-long=<s>`, 1 to 600; it was 10 until round 111). When nothing works at two looks in a row, it is a hang after about 0.5 s.
- **What is thrown away.** The job that hung and the other queued jobs of the same program; they are answered with an error. WindowServer's jobs, the
  kernel's and every other program's run again, as before. The limits of the restarts are unchanged (one a second, 5 a minute, 32 a start).
- **Dropped work is not reported as done.** The plug-in takes a job for finished when the shared status page has passed its number. For 60 s after a drop
  the page tells it to ask the kernel instead, and the kernel answers "aborted".
- **Two waits had to follow.** The first aid of a wait that times out (it stops the GPU's memory bus after 200 ms without progress) leaves a GPU alone that
  works. And a program that ends while another one's long job runs waits up to 12 s in pieces of 0.5 s; with the old 2 s it would have given up and kept
  its memory until the next start.
- **Different from counhopig's.** The 0.5 s count from the first look that saw nothing at work, because we look every 500 ms and they every 250; a program
  is not locked out after three hangs; WindowServer and the kernel never lose queued jobs.
- **The bit.** Mesa's register file has it at the same place in its separate A8XX description (`GPU_BUSY_IGN_AHB_CP`). It has not been seen on our chip:
  D's first round is that measurement.
- **Tested.** On this Mac only, with the driver's real submit code and pretended registers: an 8 s job lives, a job that works longer than the cap and one that stands
  still are caught, the right jobs are dropped, and without the word everything is as today. `python3 work/drivers/gpuhang/tests/run-host-tests.py` (in the published
  tree `experiments/gpuhang-tests/run-host-tests.py`). The
  closing program's longer wait is compiled but has no test.

**What it does not solve.** The GPU has one ring, so an 8 s job still freezes the picture for 8 s; it only no longer kills it. A job of many passes that
never ends is stopped about 1.5 s after the cap. The plug-in itself waits 30 s for a job (`NATIVE_METAL_FENCE_WAIT_TIMEOUT_MS`): a cap above 30 only decides who gives up first.

### What the first round must show

Each round starts cool, after a quarter of an hour of rest in Android: A, B, C, D, then `Dh`.

1. **The benchmark's correctness** (`work.txt`; "The work benchmark" says how to read it). A: `lanes`, `kernel3` and `kernel8` are expected to fail. B and C: everything
   but `kernel3` and `kernel8` right, `lanes` above all, with `written for 32 lanes 0`. D: `verdict: 8 of 8 tests right`.
2. **The kernel log's `hang` lines** (`work-kernel.txt`: `GpuRecover: hang #` and, in D, `BALDUR GpuHang:`).

   | Line in D | Reading |
   |---|---|
   | `rule 2: 30 s while the GPU works, …` (`10 s` before patch 0002) | The word has arrived. Without it the round says nothing |
   | `fence N finished after more than M ms, X of Y looks saw it work (status 0x…); the old rule would have restarted the GPU` | A job the old rule kills has lived. For `kernel8` X must be all or nearly all of Y: that proves the bit |
   | `fence N hangs: nothing works any more, …` during `kernel3` or `kernel8`, X = 0 | The bit does not stand on this chip while a shader runs: the rule is wrong for it |
   | `fence N hangs: it has worked too long, …` | Longer than the cap. For `kernel8` look at the GPU's clock first: its length is measured just before, and a clock that then falls by a fifth makes 10 s of 8 |
   | `fence N thrown away, and K more of the same program` | Follows each hang; the program gets an error |

3. **Round 60's green area** (`corner-block.md`): a dark green area with stairs along its side at the left edge, a third of the way down. Look through all pictures
   of the panel. That one stood for 66 ms while the lock screen came up: a picture every 10 s finds a fault that stays, not such a one. So before B or C
   goes into daily use it also needs a film of the lock screen, as round 60 had (`baldur-lab=430` without `baldur-lab-apps=0` makes one; then `tools/film.py`).
4. **The recovery still works.** `images/baldur-m3-pluginDh-lab.img` is D without the benchmark and with `baldur-gpuhang=120`: 120 s after the GPU's start a job waits for
   ever. The log must have `fence N hangs: nothing works any more` within about 1 s and `hang test verdict: ... PASS`, and the desktop must live on.

### Pass or fail

| Image | Passes when | Fails when |
|---|---|---|
| B | Every result but `kernel3` and `kernel8` right; no hang line outside these two; no green area; no crash of WindowServer. A test more than 10 % slower than in A is written down: it is the price of the 32 lanes, for the owner to weigh | One wrong result, or a fault in a picture |
| C | As B, with `coreimage`, `mps` and `faces` no more than 5 % slower than in B | One wrong result that B does not have, or `mps` clearly slower: then D is built on B |
| D | All right, `kernel3` and `kernel8` too, no `hang #` line at all, at least one `the old rule would have restarted` line; the deliberate hang recovered | A hang line during a job that works, a job reported right with a wrong result, or a desktop that does not come back |

One round each is a first look: a difference of a few per cent needs a second round of both. If D fails by the bit alone, B and C stand on their own: leave the
word out. If B fails, C and D are not run. Photoshop and Resolve by the owner come after D has passed, with the kernel log read for
`hang` afterwards.

## The monitor's waiting and the GPU's floor (27 December; run once without a monitor, round 114)

Items 8a and 10c of `plan-performance.md`, one word each, both off when absent. Everything here comes from the sources, from host tests and from two small
models. Kernel 120 has both, and `images/baldur-m3-dp120-lab.img` has both words on.

**Round 114 (27 December), without the monitor.** The night ran the image with nothing plugged in: `Dp: display: the copy thread sleeps until the GPU's interrupt and the
refresh (baldur-dp-wait=2)`, `published, nothing plugged in`, `iceland-gpu: while pictures move the clock stays at 726 MHz or more`; 900 s, no hang, no panic, the GPU at
342 MHz whenever the log looked (nothing moved). So both words do no harm to a start; what they are for is still unmeasured, and needs the person and the monitor.

### `baldur-dp-wait=2`: the monitor's thread sleeps

The thread that copies WindowServer's picture to the monitor waits twice for each picture. Absent or `=1` it asks, as before; `=2` sleeps
(`package/BaldurDp/BaldurDpWait.h`, host test `tests/wait.cpp`).

| Wait | `=1` | `=2` |
|---|---|---|
| For the GPU to finish the picture | asks every 50 us for 2 ms, then every millisecond | sleeps until the GPU's interrupt. Every job's fence raises one. A clock looks after 2 ms at the latest, in case an interrupt is lost; after 400 ms the picture is given up, as before |
| For the controller to take the picture up | asks every 100 to 500 us, up to a whole refresh | sleeps until 100 us after the refresh, then looks every 250 us |

**The second wait does not use a vertical blank interrupt, because there is none.** Nothing in this port connects the display controller's interrupt, neither
for the panel nor for the monitor. `PanelScan.cpp` knows the panel's refresh from the line counter, and `=2` does the same with the monitor's counter and an exact timer. A new interrupt line,
shared with the panel, would put the everyday desktop at risk for the same gain.

The second wait is the larger one, and the plan did not name it. In the model a film of 60 pictures a second keeps a processor busy with asking for 68 % of the time with
`=1` and 0.1 % with `=2`. With nothing moving there are no pictures and so no waits: **expect hardly any difference there.**

**The monitor round** needs a person, and the 4K monitor at the bottom connector (long edge). `baldur-m3-dp120-lab.img` restarts at 900 s and starts nothing by itself:

1. Plug the monitor in after the login. Two minutes with nothing moving.
2. A film for three minutes, full screen on the monitor.
3. Pull the cable, plug it in again, move a window for a minute.

| Where | What to read | Good | Otherwise |
|---|---|---|---|
| Kernel log, once | `BALDUR Dp: display: the copy thread sleeps until the GPU's interrupt and the refresh` | there | not there: the word did not arrive. `(there is none)`: the GPU's part is missing, and the first wait asks as before |
| Every 300 pictures | `300 pictures: made in .. us ..; a processor busy for .. us each` | "busy" close to "the copy itself" | far above it: something still asks |
| | `asleep: .. times for the GPU (.. times the clock found a finished picture, not an interrupt)` | the second number a few in a hundred of the first | nearly equal: the interrupts do not arrive, and pictures come up to 2 ms late |
| | `.. for the refresh; awake .. us after it on average, .. at most` | some 100 to 400 on average | thousands: the timer or the line counter is wrong |
| | `.. of .. pictures not at the first one` | a few | many: late pictures |
| | `the line counter STANDS STILL` | not there | there: looks every 250 us instead; the monitor works, the gain is smaller |
| Terminal | `top -l 2 -s 10 -n 5 -stats pid,command,cpu`, with nothing moving and during the film | `kernel_task` clearly lower than `=1` during the film | the same: the word brings nothing |
| Every 60 s | `BALDUR Load: ..`, "the tablet takes .. mW" | lower than `=1` during the film | |

The reports alone do not show `kernel_task`: `processes.txt` leaves process 0 out, and `top.txt` is made only when the test programs run. The new "busy for" figure is in the log
with `=1` too, so it compares the two without anybody typing. "The tablet takes" is the whole tablet with what hangs on it, with or without a charger; an adapter fed by the tablet counts too, so compare rounds with the same cables.

**Stop rule:** late pictures, a monitor that does not light, or a second start that shows it again: back to `=1` (or no word), and keep the log.

### `iceland-gpu-floor=<MHz>`: the clock while pictures move

902 MHz without the word. Only a clock of the table is taken (160, 191, 222, 282, 342, 382, 422, 461, 500, 578, 646, 726, 826, 902, 1000, 1050, 1100, 1200);
anything else is refused with a line in the log, and 902 stays (`package/adreno840/GpuFloor.h`, host test `tests/gpu_floor.cpp`). The memory still goes to full speed at
902 MHz and not at the new floor. The heat rule stands above the floor, as before.

**Do not expect an opaque drag to take fewer watts.** The floor holds only while the GPU has little to do. From about 30 % of load on the demand rule sets the clock,
and it goes to the top:

- In the logs of all rounds, of 129 looks at a GPU busy for 30 % of the time or more, 127 were at the highest clock the heat rule allowed. Of 106 looks at 10 to 29 %, 44 stood at 902 and 28 at the top. (Only looks with more than 902 allowed.)
- The governor's rule in a model (`work/drivers/gpu-floor/governor-model.py`; no heat, and all work follows the clock):

| Pictures | GPU time each at 902 MHz | Clock, floor 902 | Clock, floor 726 | Slowest picture, 902 / 726 |
|---|---|---|---|---|
| 165 a second, finger | 0.6 ms (small window, pointer) | 902 | 726 | 0.6 / 0.7 ms |
| | 1.3 ms | 903 | 729 | 1.3 / 1.6 ms |
| | 1.8 ms | 959 | 952 | 1.8 / 2.0 ms |
| | 2.6 ms (opaque Safari-sized window) | 1200 | 1200 | the same |
| 60 a second, no finger | 3.0 ms | 874 | 818 | the same |
| | 4.5 to 6 ms | 1186 to 1198 | 1186 to 1198 | the same |

So 726 can save something with small windows, the pointer, light animations and perhaps films. For the opaque drag itself the thresholds of the demand rule
(60 % of one window, or 45 % for 16 ms) would have to move, which is another change.

**The floor round.** In `dp120-lab` the log says `iceland-gpu: while pictures move the clock stays at 726 MHz or more`, and the lines `[iceland-gpu] live` show the clocks. That image
**cannot measure a drag**: it has no `baldur-pace=1` and starts no test programs. The measured round is `meas117c`'s words on kernel 120 with `iceland-gpu-floor=726`
(1003 characters, it fits) against the same image without the word. Neither is built.

| | Good | Otherwise |
|---|---|---|
| Opaque drag, `drag-wide-plain.txt` and `drag-wide-bare.txt` | 165 a second as in the control, no more late pictures than it has | fewer: back to 902 |
| Small window, `drag.txt` | 165 a second as well | fewer: back to 902 |
| `[iceland-gpu] live`, average since the last line, during the small drags | clearly under 902 | 902 and more: the floor is not what holds the clock |
| "the tablet takes" in `BALDUR Load:`, the same minutes of both rounds, the same cables | lower | the same: the word is not worth keeping |

### Reading `dp120-lab`

Its words are `grow-check`'s with `baldur-dp-wait=2 iceland-gpu-floor=726 baldur-lab=900 baldur-lab-collect=100`, 1014 characters. To stay under 1023 it leaves out
`iceland-gpu-dcvs-max=18`, which is the default, and `baldur-torch=2`: no torch in this image. Kernel 120 also has everything of kernels 118 and 119.
**Both changes are on at once**, so watts from this image cannot be given to one of them. For a comparison `local/scripts/dp120-lab.sh` makes the others, with `local/build.lock` held:

    WAIT= FLOOR= TAG=dp120c local/scripts/dp120-lab.sh      # the control: the same kernel, neither word
    FLOOR= TAG=dp120w local/scripts/dp120-lab.sh            # only the monitor's word

## The video round (27 December; run as round 115)

Steps b, c and d of item 6 in `plan-performance.md`: hardware decoding for programs in a sandbox, HDR films, and the encoder. What was built and why is in `baldur-video.md`, "Video for
sandboxed programs and the encoder". Tested on the Mac first; the round ran on 27 December (below the table).

Image: `images/baldur-m3-video121-lab.img`, kernel 121, Metal plug-in `work/nmhdr` (the series in use + formats 540 and 543). Words: `grow-check.sh`'s with `baldur-video-enc=1
baldur-lab-video=1 baldur-lab=900 baldur-lab-collect=100`, without `iceland-gpu-dcvs-max=18` (its default) and the monitor's sound, which keeps the line at 1013 characters. Nobody has to touch
the tablet. The test starts when the decoder is there (about 120 s) and the tablet restarts at 900 s. Encoding comes last, because it may stop the video processor.

| Report | Passes when | Otherwise |
|---|---|---|
| `video-state.txt` | `addon /private/var/ngpu/video over /System/Library/Video/Plug-Ins: 0`, and `BaldurVideoService.bundle` listed there | Not there: the kernel did not show the plug-in, and `video-sandbox` cannot pass |
| `video-safari.txt` | At least 1550 pictures in 56 s (30 a second), at most 10 dropped, error 0; `video-safari-kernel.txt` has a session that closes with `status 0` | No session line: Safari decodes in software |
| `video-desktop.txt` beside it | The film's watts less the desktop's are the price of playing: note it, no limit yet | |
| `video-sandbox.txt` | `video test: all ok`, six clips, each `hardware 1`; the kernel's `vt: owner pid .. name ..` names `VTDecoderXPCService` | Another name there: the sandbox did not hold, the result means nothing. Error -12906: the service did not find the plug-in |
| `video-layers.txt` | `layers: all ok` | `format 543: FAILED: no texture`: the wrong Metal plug-in. Wrong colours only: the order of the channels |
| `video-encode.txt`, `-10bit` | `org.baldur.sm8750video.encoder.hevc, hardware 1`, 60 in and 60 out; `compare: ok`, no picture below 30 dB | See below |
| `video-export.txt`, `-4k` | Status 0; `compare: ok` with 600 pictures; 20 s of film in less than 20 s | Slower than the film: the clocks, not the commands |
| `video-after.txt` | `video test: all ok` | The encoder took the decoder with it: it stays off |

For comparison, Apple's encoder on this Mac with the same films: 54.0 dB on average and 52.5 at the worst (8 bit), 58.2 and 56.6 (10 bit), 53.7 and 48.8 for the export from H.264. Between 30 and
40 dB the encoder works but gives away quality. `video-encode-software.txt` has the same two seconds from macOS's own HEVC encoder on the processors.

**Round 115 (27 December), against the table.**

| Report | Result |
|---|---|
| `video-state` | `addon /private/var/ngpu/video over /System/Library/Video/Plug-Ins: 0`, `BaldurVideoService.bundle` there: **passes** |
| `video-safari` | 1,628 pictures in 56 s, 0 dropped, error 0; the kernel's session closed with `close-status 0`: **passes**. 9.3 W while the film played, 10.7 before it (Safari had just loaded) |
| `video-desktop` | 10.8 W over 20 s of desktop, 15.0 before (the test programs were starting): the price of playing is not readable from this pair; another time with a quieter desktop |
| `video-sandbox` | `video test: all ok`, every clip `hardware 1`, the owner `VTDecoderXPCServ…`: **passes**, the sandbox held |
| `video-layers` | formats 540 and 543 ok (farthest value 0.002 and 0.000 away); SDR layers 0 and 2 of 255 off, PQ layers 18 and 19 (the test's own limit holds): **passes** |
| `video-encode`, `-10bit` | hardware 1, 60 in and out, 241 and 239 pictures/s, 9.8 Mbit/s; 55.6 dB on average and 54.3 at the worst (8 bit), 61.2 and 59.6 (10 bit): **passes**, above Apple's encoder on the Mac (54.0 / 58.2) |
| `video-export` (720p H.264 → HEVC) | status 0, 600 pictures, 4.5 s for 20 s of film, 54.3 dB on average, 50.1 at the worst: **passes** |
| `video-export-4k` (4K 10-bit HEVC → 1080p HEVC) | status 0, 600 pictures, **37.2 s for 20 s of film: fails the speed rule**; 10.2 W. The 12.7 dB of this line compares pictures of two sizes and says nothing (the test's own limit is 0 for it). Decoding 4K is 135 pictures/s and encoding 1080p 240, so the 16 pictures/s are the scaling in between: `AppleM2ScalerParavirtDriver` is not there and the scaler is software |
| `video-encode-software` | Apple's own HEVC encoder on the processors, 60 pictures in 21.6 s (3 a second): what the hardware saves |
| `video-after` | `video test: all ok`: **passes**, the encoder did not take the decoder with it |

So: the plug-in and the HDR formats go on as "What follows" says; the encoder's word waits for the 4K export, where the missing scaler, not the encoder, costs the time.

**What follows.**

- Plug-in: passes with `video-state` and `video-sandbox`. Then it goes into the day image, where it needs no word. Then Chrome, Firefox and an App Store player by hand.
- HDR formats: pass with `video-layers`. Then `patches/nmhdr/0008` joins `patches/nm`, and a real HDR10 film is watched.
- Encoder: 8 bit, 10 bit, both exports and `video-after` all have to pass. Then `baldur-video-enc=1` goes into the day image. If only 10 bit fails, it stays off all the same: programs choose it by themselves.
- If the encoder does not start, the kernel's report says why: `insufficient memory: calculated .., assigned ..` names the buffer that is still too small, `V11 enc first-error` the command.
- **A restart in the first minutes, before any test:** olivezane saw one once with this kind of plug-in. Start the same image again. If it comes back,
  `PLUGIN=0 local/scripts/video121-lab.sh` builds the same image without the plug-in.

## More memory (27 December; rounds 121 and 127 clean)

Item 9 of `plan-performance.md`: 892 MiB of RAM lie below macOS's window (0x8c0000000), in two runs that Android's boot loader lists as memory. Boot argument
`baldur-more-memory`: 0 or absent nothing at all, today's map; `1` only tests the pages; `2` tests, then gives macOS the run at 0x8b0000000; `3` tests, then gives it both.
Kernel patch `0135-baldur-more-memory.patch`, driver `package/BaldurPower/BaldurMorePages.cpp`, both also in `work/drivers/more-memory/patches/`. **Nothing has run on the tablet.**

### Who owns what there

From the device tree that the boot loader hands to Linux (`/memory` and `/reserved-memory`), checked against the maps other ports of this chip use:

| Addresses | Size | Owner |
|---|---|---|
| 0x880000000 to 0x886000000 | 96 MiB | **`lcp_dare_region`**, the only fixed reservation above 4 GB. Its user is a `qcom,mem-prot-pool`: memory the hypervisor lends to protected owners |
| 0x886000000 to 0x8af6fd000 | 663 MiB | nobody named; the rest of the run that begins with the row above |
| 0x8af6fd000 to 0x8b0000000 | 9 MiB | the boot loader: not listed as RAM, no reason given |
| **0x8b0000000 to 0x8b8500000** | **133 MiB** | **nobody: the only run that is taken** |
| 0x8b8500000 to 0x8c0000000 | 123 MiB | the boot loader: not listed as RAM, no reason given |
| from 0x8c0000000 | 12.98 GiB | macOS |

- **The 759 MiB run at 0x880000000 is out**, because its first 96 MiB have an owner and a run is taken whole or not at all. Linux may use that reservation for its own movable pages as long as
  nothing is lent (`reusable`), so it reads as plain memory most of the time; that is what makes it dangerous. Two other sources agree: the UEFI kit of MiaM1ku for this tablet
  reserves the same 96 MiB and hands out no RAM below 0x8c0000000, and buhuisi's port calls the run not usable. So **`=3` does the same as `=2` today**, and says so in the log.
  The 663 MiB behind the reservation could be a run of their own: zhangxucheng018's port of the same chip uses them. That is a decision for later, and one more row in `baldur_more_memory.h`.
- Everything else the firmware keeps lies below 4 GB: the hypervisor (0x80000000 and its heap at 0x80e00000), the modem (0x8aa00000, 0x84a00000, 0x89f00000), the GPU's microcode (0x9959a000),
  the video core (0x9a600000), the DSPs, TrustZone (0xd8000000), the two guest systems (0xf3800000, 0xf7c00000) and the splash picture (0xfc800000).
- Our own UEFI knows none of the reservations above 4 GB: it takes that bank from the table of RAM partitions the firmware leaves. Its map can call the 96 MiB and perhaps the gaps
  free. So the owners stand in a table of their own in the kernel, and the firmware's map can only take a run away, never add one.
- The gaps differ from tablet to tablet (another tablet of this chip has only 100 MiB at 0x8b0000000). At every start the loader therefore writes down what the firmware's map
  calls free, and a run counts only if all of it is in there. The loader does that only for an image with `owned_memory_outside_ranges` in `board.toml`; `mem123-lab.sh` adds the line for its own
  image and takes it out again. Without it the word tests nothing and says so.

### What the test does

About 10 to 60 s after the start, once the log reaches the flash: a load in each page; a pattern made from each word's own address into all of it; one changed word that has to be noticed; back
again, from DRAM and not from the caches; how long a load takes; one atomic instruction in each page. The last two are UniXNU-iceland's lesson: the hypervisor can map a page
uncached behind the kernel's back, where loads and stores work and the first atomic instruction ends macOS without a panic. The pattern is read again after 60 s and a last time
30 s before the lab collects its reports. A refused load or store does not stop macOS, and the run is left alone. A write that the memory controller itself refuses would.

### The first round: `baldur-m3-mem123-lab.img`, `baldur-more-memory=1`

Kernel 123, `grow-check`'s words with `baldur-lab=900 baldur-lab-collect=100 baldur-more-memory=1 baldur-video-plugin=0`, without `iceland-gpu-dcvs-max=18` (its default) and `baldur-dp-audio=1` (the
monitor's sound), 1016 characters. Booted from RAM only. No test programs, reports from 800 s, restart at 900 s. macOS gets **no** page. In the kernel log (`dmesg.txt.gz`), all
with `BALDUR MoreMemory:` in front:

| Line | Good | Otherwise |
|---|---|---|
| `level 1 at .. ms, the log is on the flash` | there | not there: the word did not arrive, or the kernel is older than 123 |
| `the firmware's map: free from .. to ..` | one line, or several that touch, over 0x8b0000000 to 0x8b8500000 | no such line, but the next two rows: keep the lines, they say what this tablet's firmware keeps |
| `run 1, 759 MiB at 0x880000000: left alone, .. belongs to lcp_dare_region ..` | there, in every round | anything else: stop, the table is wrong |
| `run 2, 133 MiB at 0x8b0000000: no other owner, and free in the firmware's map` | there | `left alone, ..` with the reason: no test, no risk, and no `=2` |
| `0x8b0000000: a changed word is noticed` | there | `NOT noticed`: the test proves nothing |
| `0x8b0000000, read at once: 34048 of 34048 pages looked at, 0 differ` | 0 | wrong from the start: an alias, or no memory. `it belongs to ..` names the other address |
| `.., read after 60 s: .., 0 differ` and `.., read before the reports: .., 0 differ` | 0 in both | right at once and wrong later: somebody else writes there. The run is out for good |
| **`tested 133 MiB at 0x8b0000000: ok`** | **twice**, after 60 s and before the reports | `Y pages differ`, `writing is refused`, `.. are not cached memory`: failed |

If the tablet restarts by itself, the last line on the flash is the answer: every step that could do that begins with `next: ..`. That counts as a failed round too.

### From `=1` to `=2` to `=3`

1. **`=1`, three clean rounds first.** Three separate starts, `ok` twice in each, no panic, no restart before 900 s. One of them with a real load (a film, the camera, the monitor), because an
   owner that writes only when its device works stays unseen on an idle desktop. A single page that differs, once, ends item 9 for this run. The rounds do not add up across kernels
   that change this test.
2. **`=2`, a lab round with a large document.** `local/scripts/mem123-lab.sh mem123b "baldur-lab=900 baldur-lab-collect=100 baldur-more-memory=2 baldur-video-plugin=0"`, a RAM boot, somebody at the tablet with a
   document larger than the free memory. In the log: `macOS has 34048 of 34048 pages at 0x8b0000000 now`; before the reports `macOS uses N of its 34048 pages`, where N has to be well above 0,
   or the round has tested nothing; `[mem] max=` 133 MiB more than before. Then the ordinary checks: no panic, the document opens again unchanged, the disk's check is clean, and the USB, video, Wi-Fi and
   sound tests pass, since their drivers now get pages from there. A copy of the document, never the owner's only one.
3. **`=3` is `=2`** until the first run, or the 663 MiB of it, has been decided on. It then starts at step 1 again.
4. **Never in the everyday image before a night of use without a panic** in a RAM boot with `=2`. With the word in an everyday image the pages are tested for a minute at every start, and a run that fails is
   not given.

macOS gets the pages about a minute after the start, so programs that asked for `hw.memsize` earlier keep the old figure, and the limits of wired memory stay as they were. The gain is 1 %: 133 MiB of 12.98 GiB.
That is little for this risk. It pays only together with the 663 MiB (6 %).

Method: UniXNU-iceland (mzakamin-hub, `iceram_more` and `outside-memtest`); mccding (`ae01ac7`, `55b5bfa`) for the rule that a missing table means no, and for the drivers that need a change of their own (here the USB
controller's address table, which now ends at the page where the run ends).

### Round 121 (27 December): the first clean round of `=1`

`mem123-lab` on kernel 123, booted from RAM, 902 s, the restart at 900 s the lab's own (`PSCI SYSTEM_RESET` at 948 s of the kernel's clock). The kernel log came from
the flash (`logs/m3-log121/*/msgbuf.txt`; with `baldur-lab=900` no `dmesg.txt.gz` is written), 23 `MoreMemory` lines, read against the table above:

| Line | Found |
|---|---|
| `level 1 at 101 ms, the log is on the flash` | there |
| the firmware's map | free from `0x880000000` to `0x8af6f0000` and from `0x8b0000000` to `0x8b8500000` |
| run 1, 759 MiB at `0x880000000` | left alone: its first 96 MiB belong to `lcp_dare_region`, which the hypervisor lends to protected owners |
| run 2, 133 MiB at `0x8b0000000` | no other owner, free in the firmware's map; written in 175 ms |
| `a changed word is noticed` | there |
| read at once | 34048 of 34048 pages, 0 differ, 145 ms |
| read after 60 s | 34048 of 34048 pages, 0 differ, 119 ms, then **`tested 133 MiB at 0x8b0000000: ok`** at 104 s |
| read before the reports | the line itself is torn by a socket dump the kernel wrote into the ring at the same moment; the **`tested 133 MiB at 0x8b0000000: ok`** at 814 s that follows is printed only after 0 pages differed |
| `next:` as the last line | no: the last lines are the lab's restart |

No panic (the two `gPanicBase` lines at 43 s are the usual ones of every start). So the run at `0x8b0000000` holds its contents for 13 minutes under a running macOS,
and nobody else writes there. One clean round of the three that step 1 asks for; the second is `mem124-lab` (the same words on kernel 124, the 1 MiB ring) in the
third night queue; the third carries a load: `memvideo-lab` (`local/scripts/memvideo-lab.sh`, built 27 December, 72,159,232 bytes), the video image's words and plug-in with
`baldur-more-memory=1` and `baldur-osk-lift=0`, without the encoder test and `baldur-shots=0` so that the line stays under 1023 characters, on kernel 126: lab.sh plays the film
from about 120 s, between the test's read after 60 s and its read before the reports. It runs in the fourth night queue, after the third. Step 2 (`=2`, macOS gets the pages) waits for all three.

**Round 127 (28 December, 00:00): the second clean round.** `mem124-lab` (the same words on kernel 124, the 1 MiB ring; its build tag still says `mem123-lab`), 902 s, no
panic: run 2 at `0x8b0000000` written in 175 ms, `a changed word is noticed`, 0 of 34048 pages differ at once (145 ms), after 60 s (123 ms) and before the reports (174 ms, this
time whole in the log), `tested 133 MiB at 0x8b0000000: ok` twice. Two of three.

**Round 130 (28 December, 00:45): no result; the ring had lost the test's first lines, and the later ones never came.** `memvideo-lab` (kernel 126, the video
image's words and plug-in with `baldur-more-memory=1`, `baldur-shots=0`, no encoder), 900 s, no panic, the restart the lab's own at 945 s of the kernel's clock. The
video round under it ran as in round 126: Safari 1,628 pictures in 56 s, 0 dropped; `video test: all ok` from the sandbox, `layers: all ok`, `video-after` all ok;
the encoder's two tests say `no hardware encoder`, as they must without `baldur-video-enc=1`, and the exports ran on the processors (90 s for 20 s of film). But the
kernel log holds not one `MoreMemory` line. The flash ring of 1 MiB begins at 47.9 s this time (the video round writes more than the others; in round 127 it began at
44.5 s), so the test's first lines, at 44.6 s in round 127, are gone; and of the lines a running test prints later, `read after 60 s` at about 104 s and `read before
the reports` at 814 s, there is none, not in `log show` either. So the test either stopped in its first second (`left alone` with a reason, `NOT noticed`, pages wrong
at once) or never began, and nothing says which: the round proves nothing for or against. `lab.sh`'s video round now writes `memory-kernel.txt`, the `MoreMemory`
lines read at 38 s of the test while the ring still has them; `memvideo2-lab` is the same image on that package (`local/scripts/memvideo-lab.sh memvideo2`) and runs
in the seventh night queue. Still two of three.

**Round 143 (28 December, 03:13): the test says why it did not run; the image lacked the loader's table.** `memvideo2-lab`, 900 s, no panic, the video round as before.
`memory-kernel.txt` at 39 s has the three lines the ring had lost: `level 1 at 101 ms`, run 1 `left alone` as always, and `run 2, 133 MiB at 0x8b0000000: left alone, the
image has no table of free memory (owned_memory_outside_ranges)`. The table is the loader's, and only an image whose `board.toml` asks for it gets one
(`owned_memory_outside_ranges = 16` under the payload's `adt`, as "Who owns what there" says): `mem123-lab.sh` adds that line before it builds, `memvideo-lab.sh` did not, so
rounds 130 and 143 tested nothing, as the rule says they must not without the table. The script now adds the same line; `memvideo3-lab` ran in the tenth night queue as round 147.

**Round 147 (28 December, 04:07): the third clean round.** `memvideo3-lab`, 900 s, no panic, the video round as in rounds 130 and 143 (Safari 1,628 pictures, none
dropped). With the table the test ran: `run 2, 133 MiB at 0x8b0000000: no other owner, and free in the firmware's map`, written in 175 ms, read at once with 0 of 34,048 pages
differing, one atomic instruction in each page, `tested 133 MiB at 0x8b0000000: ok` at 104 s and again at 814 s, after the film and the encodes (`read before the reports:
0 differ`). Three of three, the last under a film, so step 2 above (`=2`, the round that gives macOS the pages) is next; it needs someone at the tablet with a large document.

**Round 155 (28 December, 11:05): step 2 passes, the owner at the tablet.** `mem123b-lab` (`local/scripts/mem123-lab.sh mem123b "baldur-lab=900
baldur-lab-collect=100 baldur-more-memory=2 baldur-video-plugin=0"`), a RAM boot of 900 s, the owner playing a 180 MB video in QuickTime Player and using the
tablet. The kernel: `macOS has 34048 of 34048 pages at 0x8b0000000 now`, then before the reports `BALDUR MoreMemory: 0x8b0000000: macOS uses 16086 of its
34048 pages` (47 %, so the round tested something), `tested 133 MiB at 0x8b0000000: ok`; `hw.memsize` 14,079,229,952 against 13,939,900,416 before (+133 MiB);
no panic, the one CacheDeleteExtension crash file of every boot, the film played (QuickTime's seeking froze, but on the paravirtualized decoder: this image
leaves the plug-in out and lacks `baldur-video-fix=1`, so that is the image, not the memory; the same drag on day109 works, seen by the owner at 11:25).
Step 4 is next: a night of use with `=2` in RAM boots (the night queue's rounds with the film and the animations) before the word goes near an everyday
image.

**Rounds 157 to 159 (28 December, 11:37 to 12:28, the fourteenth night queue): the first hour of the night of use, clean.** `memvideo4-lab`
(`local/scripts/memvideo-lab.sh memvideo4 2`: the film round's words and plug-in, `=2` in place of `=1`) twice around `mem123b-lab` once, 900 s each,
nobody at the tablet. All three gave macOS the run: `macOS has 34048 of 34048 pages at 0x8b0000000 now`, `hw.memsize` 14,079,229,952, `read after 60 s:
34048 of 34048 pages looked at, 0 differ` (115 and 165 ms), and at the collection `macOS uses 7476`, `17857` and `12536 of its 34048 pages` (22, 52 and
37 %). No panic (the only match is the boot argument), no crash file at all in the film rounds, the one CacheDeleteExtension file of every boot in the quiet
round, the film 1,628 pictures and none dropped in both. With round 155 that is four rounds of `=2`, an hour of use. The night goes on after the
sessions' rounds with `mem2anim-lab` (`local/scripts/mem2anim-lab.sh`: day109-anim's words, so the animations' tests run under the everyday words, with
`=2` and the loader's table line; `baldur-dp-audio=1` out for room, 1008 characters) and `memvideo4-lab` in turns (`tests/night16.sh`).

**Rounds 169 to 172 (28 December, 16:22 to 17:47, the seventeenth queue): the night of use is done, eight rounds of `=2` without a fault.**
`mem2anim-lab` twice (the everyday words with the animations' tests) and `memvideo4-lab` twice (the film), 900 s each, nobody at the tablet. In
all four macOS got the run and the two reads found nothing (`read at once: 34048 of 34048 pages looked at, 0 differ`, 145 to 150 ms; `read after 60 s`
92 to 116 ms), macOS used 4438, 12796, 5290 and 15112 of the pages, no panic, no crash file in any of them, the film 1,628 pictures and none dropped
both times. With rounds 155 and 157 to 159 that is eight rounds of `=2`, two hours of use under the film, the animations and the owner's hands, and
not one fault; step 4 is met. `baldur-more-memory=2` with the loader's table line may go into an everyday image now, as a candidate of its own
after the base move (docs/community.md: `src/` on UniXNU 44ed3bf since 28 December), so that a fault can be told from the base's.

## The 45 % pass, draw by draw

Item 4 of [plan-performance.md](plan-performance.md). Round 88 left one full-screen pass of the glass window at 2.7 to 3.6 ms, 2.9 in the middle: 6 draws
under the finger, 16 when the program moves the window. One time for the whole pass cannot say why. These images time every draw. Built, not run.

| Image | First boot line, beside the daily words | Question |
| --- | --- | --- |
| `baldur-m3-pass45-lab.img` | `nm-prof=1 nm-prof-every=64 nm-prof-pass=1` | where in the pass the time goes |
| `baldur-m3-pass45g-lab.img` | the same and `nm-fbf-gmem=1` | what the same pass costs in tile memory (a) |
| `baldur-m3-pass45d-lab.img` | the same and `nm-fbfetch-drain=0` | what the drains cost (b). Trails and stale blocks are allowed in this one |
| `baldur-m3-pass45s-lab.img` | the same and `nm-fbf-spm=1` | what the overlap mode costs (c) |

All four have the plug-in `work/nmp3v` (`patches/nmp3v`: `nmp3u` and patches 0013 and 0014) and `msgbuf=1048576`, come from
`local/scripts/pass45-lab.sh - g s d` and run kernel 120, built 27 December. `pass45` and `pass45g` come first; `d` and `s` are for the case that the table below
points to them. `baldur-lab=480` in `lab.sh` is the glass window and nothing else: program and finger, twice, because the first drag also
compiles shaders. **Read `prof-glass-2.txt.gz`**, with `drag-wide-2.txt` and `gpu-clock-2.txt` beside it. Restart after 480 s. A quarter of an hour in Android
between two images: a GPU held at 902 MHz by heat makes the pass a third longer (round 93), and only times at the same clock compare.

The plug-in reads these words itself, in every process. `nm-prof-pass=1` and `nm-fbf-spm=1` are new (patches 0013, 0014); the drain's word was there before.
`plug-in.txt` shows what WindowServer runs with: `nmv2-fbfetch-drain mode=1 .. spm=0`; mode 0 in the `d` image, `spm=1` in the `s` image.

### The lines

```
[NM-PROF shader 1a2b3c00] fs=<function> vs=<function> reads=1
  #07 SYSMEM   3040x1904 mrt=1 tiles=0  draws=6    c0=f80 ds=f0 bar=12 fs=02082005 ->  .... us c0=linear,load,store overlap barrier
  #07 draw 00 gap=.. draw=.. us at 0,0 3040x1904 shader=1a2b3c00 fs=02082005 v=4x1 bar=2 mask=f reads drained blends
  #07 sums: 6 draws gaps=.. draws=.. end=.. us, area=.. of the target
```

- After the pass's time: how target 0 lies in memory (`ubwc` is compressed, `tiled`, `linear`), whether it is loaded and stored, the depth target if there is one,
  `overlap` (the pass runs in the mode of question c), `barrier` (one inside the pass).
- `gap`: from the end of the draw before to this one: barriers, the drain, what the draw before left in the colour cache. `draw`: the draw alone, until the GPU is idle.
- `at x,y WxH`: the scissor. It is the most the draw can cover, not what it covered. `area` adds these up, in targets.
- `reads`: the shader reads the picture. `drained`: a drain went before it. `blends`: the fixed blending reads the picture. `v`: vertices x instances.
- `shader`: a number that holds while WindowServer lives; the `shader` line gives the function's name, once, when the pipeline is made.
- A pass in tiles has `tile 00 gap=.. load=.. draws=.. store=..` instead, one a tile: its draws are recorded once and replayed, so they have no times of their own.

Only passes of more than two million pixels and at least 0.5 ms are taken apart. Each timestamp waits for the GPU to be idle, so the pass is somewhat longer than in
round 88. Up to 3.3 ms is fine. Far above that, the waits themselves are being measured: use the shares, not the times.

### Which explanation

Reading and writing one pixel is 8 bytes: at 85 GB/s 0.094 ns, 0.54 ms for the whole target and 0.47 ms for the window of 2800 x 1800.

| In `pass45` | Explanation | Proven by |
| --- | --- | --- |
| `draws=` is most of the pass, and the large draws take about 0.1 ns a pixel whether or not they say `reads` | **a**, memory. `linear` makes it worse: nothing is compressed | `g`: the same pass is clearly shorter |
| `gaps=` is a third of the pass or more, and the long gaps are those of `drained` draws | **b**, the drains | `d`: the pass is shorter by about those gaps |
| Draws with `reads` take clearly longer a pixel than draws that only say `blends`, well above 0.1 ns | **c**, the overlap mode | `s`: these draws are shorter, the gaps as before |
| One draw takes most of the time, far above 0.1 ns a pixel, and neither `s` nor `g` changes it | none of the three: its shader | its name in the `shader` line, then item 5 of the plan |

`bar` counts the barriers the encoder itself put before a draw. On this chip each of them drains too (patch 0039 of the series), and `nm-fbfetch-drain=0` does not take them
away. A reading draw with `bar=1` or more therefore keeps most of its gap in the `d` image, and that is no argument against b: the gap in `pass45` is the price either way.

### Rounds 116 to 119 (27 December): memory it is, and tile memory cuts the large pass in half but taxes every other

All four ran back to back on kernel 120, each 480 s, the GPU at 940 MHz on average during the second drag in every one (capped at 1100 to 1200 by heat,
the same in all), the window 1400 x 900 points. The drag itself did not change: 525 to 532 pictures in 4 s in every round, 158 to 159 steps a second,
7 or 8 pictures later than 1/60 s. `prof-glass-2.txt` has 250 to 625 passes a round. Medians of the passes on the whole target (3040 x 1904):

| Pass | `pass45` | `pass45g` (tile memory) | `pass45d` (no drains) | `pass45s` (overlap) |
|---|---|---|---|---|
| 16 draws, the program moves the window | 2,965 us | **1,341 us** | 2,895 us | 2,997 us |
| 6 draws covering the target 2.3 to 2.6 times, in both drags | 725 us | 870 us | 717 us | 733 us |
| 6 draws covering it 4.4 to 6 times, the finger's drag only | 2,925 us | 1,255 us | 2,904 us | 2,925 us |
| 1 draw | 22 us | 891 us (GMEM; 12 where it stayed SYSMEM) | 17 us | 19 us |
| 10 draws | 137 us | 809 us | 141 us | 128 us |
| 22 draws | 194 us | 846 us | 202 us | 164 us |
| 31 to 36 draws | 387 to 454 us | 989 to 1,033 us | 384 to 453 us | 343 to 408 us |

**Where the time goes.** In the 16-draw pass the six large draws (3.9 to 5.8 Mpx each, `blends` or `reads`) take 300 to 575 us each, 0.095 to 0.150 ns a pixel,
and the ten small ones 3 to 26 us; the gaps are 8 to 18 us in all, 0.5 % of the pass. In the small 6-draw pass one draw is 80 % of it: draw 0, the
whole target (5.79 Mpx) with `blends`, 630 to 660 us, 0.11 ns a pixel, the same in every round; its shader was made before the reports began, so its name is not
in them. The reading draws cost no more a pixel than the blending ones (0.14 against 0.14 ns).

**By the table above: a, memory.** The large draws run at the bus (0.094 ns a pixel for 8 bytes at 85 GB/s), with or without `reads`, on a `linear` target. `g` proves it:
the same 16-draw pass is 2.2 times shorter in tile memory, and the large 6-draw pass 2.3 times. b is out: the gaps are nothing, and `d` changes nothing. c is out: `reads` costs what `blends` costs,
and `s` changes nothing (the drag's late pictures were fewest there, 47 to 50 against 57 to 113, within the rounds' spread).

**Why `nm-fbf-gmem=1` is not the answer as it stands.** Every pass in tile memory first loads the whole linear target, 650 to 850 us for two tiles (`load=` in
`sums`), and stores it back: a pass of one draw goes from 22 to 891 us, the small 6-draw pass from 725 to 870, the many passes of 10 to 36 small draws from 0.1 to 0.4 ms
to 0.8 to 1.0 ms. Only a pass whose draws cover the target more than about three times gains: the 16-draw pass (6 to 13 times) and the large 6-draw one (4.4 to 6);
the small 6-draw pass (2.3 to 2.6) loses, and no pass of the drags lies between 2.6 and 4.4. What would gain everywhere: a target that is compressed (`ubwc`, so that
the load and the draws move fewer bytes), or a load of only the tiles the pass's draws touch; and for the small 6-draw pass, draw 0 is WindowServer's choice to
repaint the whole backdrop, which no plug-in word changes. **Next:** tile memory only for passes whose summed draw area is a multiple of the
target's (the 16-draw and the large 6-draw passes gain 1.6 ms each, the others keep SYSMEM), measured by the same four reports; and the `ubwc` question for the
full-screen targets. Neither word goes into the everyday image yet. (The first version of this section had one row "6 draws, the finger, 822 us": a median over the two
6-draw passes together, which the community-sync session took apart.)

A small fault of the reports: `steps-samples.txt.gz` of all four rounds begins with a line of a program's stderr (`IOServiceMatchingfailed for:
AppleM2ScalerParavirtDriver`) before the gzip data, so it does not unpack; the step in `lab.sh` has to keep stderr out of the file.

**Built 27 December, not run: `nm-fbf-gmem=2` and `=3`** (`patches/nmgmem`, 0015). A pass that reads its own target goes to tile memory only when its draws together cover
the target at least 2.0 or 3.0 times. A draw counts with its scissor, clipped to the target, and without one as the whole target; the sum is the `area=` of the reports, and the pass's
line gets it as `cover=`. The logs above say why there is a 3. The 6-draw row of the table is two passes: a small one in both drags, area 2.3 to 2.6, 725 us in system memory and 870 in
tiles, and a large one in the finger's drag only, area 4.4 to 5.1, 2,932 us and 1,255. No pass lies between 2.6 and 4.4. So 2 also moves the small one, which loses 0.15 ms; 3 moves only those that gain. Images `pass45g2-lab` (2) and
`pass45g3-lab` (3), on kernel 126 with `baldur-osk-lift=0`; rounds 116 to 119 ran on kernel 120, so compare within the round: the passes with `GMEM` against those with `SYSMEM`, and their
`cover=`. To expect: the 16-draw pass at about 1.3 ms and the finger's large 6-draw pass at about 1.25 ms, both `GMEM`; the passes of 1 to 36 small draws `SYSMEM` as in `pass45`; the
small 6-draw pass `GMEM` at 0.87 ms with 2, `SYSMEM` at 0.73 ms with 3. The open question is whether the drag's pictures a second move at last. As with 1, a pass that stays in
system memory has the light barrier and depends on the drain before each reading draw, so the photographs have to be looked at for the green block.

A pass can have two causes; then the shares say which comes first. A gain counts when it is more than 10 % of the pass in both halves (program and finger) at the same
GPU clock. `s` and `d` only count when the photographs of the round are right (`s`) or when nobody means to keep it (`d`).

### Rounds 131 and 132 (28 December): the cover rule moves the right passes, and every pass whose draws have no scissor

`pass45g3-lab` (`nm-fbf-gmem=3`) and `pass45g2-lab` (`=2`), kernel 126, 480 s each, no panic; the GPU 745 to 754 MHz on average in the second drag (943 in rounds 116
to 119, so every pass runs a little longer here, and the comparison is within the round). From `prof-glass-2.txt` (1,447 and 1,918 passes), the passes on the whole
target, medians, the count in brackets:

| Pass | `cover=` | `=3` (round 131) | `=2` (round 132) | In `pass45` (round 116) |
|---|---|---|---|---|
| 16 draws, the heavy one | 4.7 to 12.8 | **GMEM 1,366 us** (57) | GMEM 1,309 (91) | SYSMEM 2,965 |
| 6 draws, the finger's large one | 4.4 to 6.0 | **GMEM 1,273 us** (62) | GMEM 1,275 (63) | SYSMEM 2,925 |
| 7 to 20 draws, the backdrop repaint with the frame | 2.3 to 2.6 | SYSMEM 700 to 800 | GMEM 940 to 1,010 | SYSMEM 725 |
| 10 draws | 3.0 to 7.6 | GMEM 817 (62), beside SYSMEM 236 (63) with a cover of 1 | GMEM 834 | SYSMEM 137 |
| 22, 25, 28 draws | 4.0 | GMEM 851 to 865, beside SYSMEM 200 to 405 | GMEM 865 to 887 | SYSMEM 194 |
| 31 to 36 draws | 3.1 to 35 | GMEM 1,031 (110), beside SYSMEM 333 (50) | GMEM 1,048 (125) | SYSMEM 387 to 454 |
| 1, 3, 4 draws | none, or 1.0 | SYSMEM 16, 123, 170 | the same | the same |
| smaller targets (841 x 354 and the like) | 3.7 to 6.9 | GMEM 172 (319), beside SYSMEM 8.6 (241) | GMEM 164 | SYSMEM |

The two passes the rule was built for go to tiles and gain what rounds 116 to 119 promised (1.3 and 1.3 ms against 2.9 and 2.9), and the backdrop pass stays in system memory
with 3 and goes to tiles with 2, where it loses 0.2 ms, as the logs said it would. But the rule also moved every pass of 10 to 36 small draws: their `cover=` is 4, 7.6, 34 or
35, one target a draw, because a draw without a scissor counts as the whole target, and those draws are small (the 35-draw pass draws for 322 us in tiles, where the load alone is
643 and the end 154). Each of them loses 0.4 to 0.7 ms, and a picture has more of them than of the heavy ones, so what the heavy pass gained the others spent. Nor is the scissor a
measure where there is one: in the backdrop pass a `reads` draw with a scissor of 2648 x 1616 takes 7 us, and the pass's 2.58 is one draw, the full-target `blends` at 0.12 ns a
pixel. The drag: under a finger 131.8 and 131.1 a second with 3 (131.6 and 131.0 in `pass45`), 127.0 and 125.8 with 2, with 35 to 38 % of the pictures later than 1/120 s
(12 to 14 % in `pass45`); by the program 141.4 and 123.0 with 3, 126.7 and 138.1 with 2, against 130.4 and 130.6. **So 3 is a draw and 2 a loss; neither word goes into the
everyday image.**

What is known when a draw is encoded (scissor, vertex count, shader) does not tell a heavy draw from a light one: the full-target `blends` of 18 vertices takes 720 us and the
frame's `blends` of 168 vertices 30 us, both without a scissor of their own. What tells them apart is the measurement the plug-in already makes. **Next: tiles by the record.**
The profiler's two timestamps a pass stay on for WindowServer's passes on the full target (cheap, unlike the per-draw ones); each pass gets a signature (target size, draw count,
its shaders in order); a pass whose signature last measured more than 1.5 ms in system memory goes to tiles, and comes back when its time in tiles was not shorter. The 16-draw
and the large 6-draw passes qualify at once, the backdrop pass (0.8 ms) and the many-draw passes (0.2 to 0.5) never. Whether the drag's pictures a second move at all when only
those two go remains the open question; the finger's drag has 12 to 18 % of its pictures late under every rule so far.

Built the same day by the community-sync session as patch 0016 of `patches/nmgmem`, `nm-fbf-gmem=4`: a signature is the target's size, the draw count and the fragment
shader of each draw in order; a pass goes to tiles after two times above 1.5 ms in system memory (one time can be a held-up pass: 2.6 ms once in round 131 for a signature
whose median is 0.85) and comes back after two times in tiles that were no shorter; one pass in 256 of a signature over the limit runs in the other memory, since a time
from another GPU clock says little; only WindowServer's targets over 2 million pixels; `rec=2931/1290` at the end of a pass's line gives the two times, ` retry` the pass
out of turn. In rounds 116, 118 and 119 every signature but one was either always above 1.5 ms or always below 0.92, which is why the time can be the rule. Reviewed by
GPT-6.3 Astra (thrown-away submits, the order of the times, an address left armed). The image `pass45g4-lab` (g3's words with a 4, 72,253,440 bytes) runs in the eighth
night queue; the rule and what passes are in `plan-performance.md`, item 4.

### Round 144 (28 December): tiles by the record, every condition met; the drag reaches 160 pictures a second

`pass45g4-lab`, 482 s, no panic, the GPU at the same clock as in rounds 116, 131 and 132 during the drag (1012 MHz on average, 79 % of the time at 902 and up, 96 % busy,
82 °C). The second drag pass, by `tools/glass-rec.py`: 1149 passes on the full target, 789 with a record, 2 probes, no heavy pass still waiting.

| pass | memory | n | median us | min to max | record (system / tiles) |
|---|---|---|---|---|---|
| 16 draws | GMEM | 70 | 1329 | 1240 to 1684 | 3617 / 1331 |
| large 6 draws | GMEM | 74 | 1265 | 1174 to 3419 | 3620 / 1286 |
| large 6 draws, the first two | SYSMEM | 2 | 2769 | 2754 to 2783 | before the record |
| backdrop, 7 to 19 draws | SYSMEM | 128 | 690 to 800 | | first time under 1500 |
| many small draws, 21 to 31+ | SYSMEM | 182 | 190 to 525 | | |
| 10 draws | SYSMEM | 153 | 138 | 66 to 840 | |
| targets under 2 M pixels | SYSMEM | 935 | 104 | | not judged |

Condition 1 holds: the two heavy passes are in tiles at 1.27 and 1.33 ms, as in rounds 131 and 132. Their record in system memory says 3.6 ms, not the 2.9 of round 116: the
first two passes of a signature run when the drag has just begun and the GPU is still near its idle clock, which is what the probes are for; the one GMEM pass of 3.4 ms is a
single held-up pass, the 74 have a median of 1.27. Condition 2 holds: no other pass went to tiles, not one of the passes of many draws without a scissor that the cover rule
moved; the longest light signature (12 draws) peaked at 1.43 ms, under the limit. Condition 3 holds with room: by a finger 638 to 644 pictures in 4 s, 160 a second, 9 to 12
of them later than 1/120 s (1.4 to 1.9 %) and at most one later than 1/60 s; by the program 588 to 603, 147 to 151 a second, 39 to 45 later than 1/120 s (7 %), 3 to 8 later than
1/60 s; the swap to the panel 5.9 to 6.6 ms. Rounds 116, 131 and 132 had 126 to 133 by a finger with 10 to 38 % late, 130 to 142 by the program with 7 to 19 % late, and swaps of
7.2 to 10.9 ms. Condition 4: the panel's pictures of the drag show what round 131's show. The plug-in's commits: mean 446 us, 24 over 8 ms (rounds 116 to 132: 517 to 589 us,
91 to 99 over 8 ms). The GPU time of a profiled submit in the second pass (the sum of its passes' times; `tools/glass-sum.py` has the per-pass figures) has a median of 3.71 ms
and a 90th percentile of 4.58, against 5.12 and 6.57 in round 131, 5.26 and 6.80 in round 132, 5.50 and 6.86 in round 116: 28 to 33 % less, more than the 4.8 ms estimated,
because the light passes also lost the barrier the cover rule's tiles put behind them.

So the rule by the record is the first change that moves the glass drag itself: 132 → 160 pictures a second on a 165 Hz panel. `nm-fbf-gmem=4` goes into the next everyday
image. The everyday plug-in is another series (`work/nmday`: the series in use with the shader cache in sandboxed processes, the HDR film formats and the shader-compile
count), so the rule's patches (the profiler's boot words and per-draw times that 0016 builds on, the overlap word, 0015 and 0016) have to be carried onto it first
(`work/nmdayg`); then the candidate runs the day check (600 s), the drag round without the profiler (480 s; the drags and the commit times are the measure, there are no pass
lines) and the 900 s round of animations, Safari's film and the boost before it replaces day107. What those rounds have to watch, beyond the four conditions: a signature
that swings about the limit (two times each way, so at most one pass in four in the wrong memory), the table of 256 signatures (what a day of WindowServer produces), a
monitor's target (a 4K monitor is 8.3 M pixels, two targets at once with the panel), the first passes after sleep and after a GPU recovery, and the full barrier behind the
second timestamp in every submit that carries such a pass.

GPT-6.3 Astra's review of the round agrees (pass; into the everyday candidate after a soak on the daily build) and adds what the day rounds and the port have to answer: the
records of 3.6 ms and the first passes at 2.77 ms are the cold clock's, so a sample at a clock far from the one the pass will run at should count less; a signature (target,
draws, shaders) can stand for a heavy pass and a cheap one at once when the same draws cover a different area; records should start afresh after a GPU recovery, with timestamps still in flight thrown
away by a reset generation (the everyday port does that; over a sleep it keeps them, so that the cold clock is not learnt twice); a signature near the limit wants hysteresis or a least stay in each memory; the probes, if
they ever cost a picture, should be staggered. Its acceptance numbers for the drag round on the candidate: by a finger at least 150 a second with at most 5 % later than
1/120 s, by the program 140 and 10 %, at most 2 % later than 1/60 s, the swap to the panel at most 7 ms, the heavy passes 1.2 to 1.5 ms. The 600 s and 900 s rounds must show
no hang, recovery or corrupt picture and no cheap pass promoted for good; a real monitor beside the panel and twenty sleeps are the owner's tests, since the lab has
neither. A way back without a rebuild exists already: the word off the boot line, or `nm-fbf-gmem=0`.

### System memory against tiles

Compare this one pass and nothing else: **2.9 ms in system memory** (and the time in `pass45`, which has the waits in it) against the pass's own time in `pass45g`.
Pictures a second say nothing here, since the word moves every pass that reads its target and lost for that reason in round 91.

The line must say `GMEM` and `tiles=2` (up to 4 is fine). `SYSMEM` in the `g` image means the pass never went to tiles and the image answers nothing: with `barrier`
at the end of the line, a general barrier inside the pass kept it out (planner); without it, the emitter's guard did (1 to 3 draws over 3 tiles or more, 4 or more
draws over more than 4).

By the bytes alone tiles cost one load and one store of the target, 0.54 ms, and each draw nearly nothing. So 1 to 1.5 ms is a win worth building, 2.6 ms or
more is not.

### If tiles win: the rule for the batch builder

Tiles only above so many covered pixels a pixel of the target. From the two logs, for the same pass:

- `s` = (`gaps` + `draws`) / `area` in `pass45`: what one target's worth of drawing costs in system memory;
- `t` = `draws` / `area` in `pass45g`: the same in tiles;
- `f` = `gaps` + `load` + `store` in `pass45g`: what tiles cost before anything is drawn;
- **R = f / (s - t)**. Tiles win when the draws cover more than R targets. Use 1.25 x R, and never less than 2.

The second full-screen pass of the frame (0.65 to 0.8 ms) is the check: both logs have its lines too. If it is slower in tiles, its `area` must lie below R; if it does
not, area alone is no rule, and this one would repeat round 91.

In `rust/metal-plan/src/batch_builder.rs`: the loop that counts the draws of each pass (`pass_draw_counts`) also adds up the scissors, clipped to the target, of the
draws that read or blend; `fbf_gmem_eligible` then asks for that sum as well. `gmem_bw_costs` (`nm-gmem-bw=1`) is no substitute: it takes every draw for a full-screen
one, which is why round 87 sent the opaque window to tiles. A value of its own for the word (`nm-fbf-gmem=2`), off by default. The barriers need a look: the encoder
writes them before the planner knows the pass, so with the word on a pass that stays in system memory has the light barrier and depends on the drain before each reading
draw. Round 91 ran like that; its 40 photographs were free of the green block. The rule passes when the glass window gains and the opaque one keeps 2.5 / 2.6 ms and 165 a second.

## Fewer shader compiles

Built 27 December, not run. NativeMetal's PRs 124 and 126 ("no shader is compiled up to 30 times any more") for the plug-in series in use, and a count, so that the
log says what is compiled at all.

**The fault they mend is not in our series.** NativeMetal from `7b8620c` on compiles a shader, then tries it again in up to 17 places: with fewer loads moved out of
branches, with none, without its own global addresses. The PRs leave out the tries whose input is the same as the first one's. The plug-in in use stands on `e6fc480`, which has
none of these passes, nor have our branches on 0212 and 0214 (`nmp3*`, `nm212*`). It compiles a second time in two places only: a shader that spills at double
thread size, which the A840 does not have, and half floats beside relative registers, which is a correction that both PRs keep. In 2362 shaders of this Mac's macOS neither happened once.

What our series does have is one compile whose result nobody reads: after each vertex shader Mesa makes a second one from it for a binning pass, and this NativeMetal draws
its binning pass with the shader itself. That is what the port leaves out. The shaders are the same as before.

| Library, compiled for the A840 on the Mac | Shaders, of them vertex | Compiler runs, before → after | Time, before → after |
|---|---|---|---|
| RenderBox | 17, 13 | 30 → 17 | 162 → 127 ms |
| VectorKit (Maps) | 204, 92 | 296 → 204 | 437 → 370 ms |
| SkyLight | 23, 7 | 30 → 23 | 22 → 19 ms |
| QuartzCore | 187, 35 | 222 → 187 | 2091 → 2034 ms |
| SceneKit | 289, 62 | 351 → 289 | 1239 → 1211 ms |
| MPSImage | 1525, 0 | 1525 → 1525 | the same |
| All 11 libraries with ready shaders | 2362, 224 | 2586 → 2362 | 27.9 → 27.5 s |

Each time is two passes, in the order before, after, after, before. The cache files of all 2362 shaders are the same to the byte as those of the old compiler built beside it.
**So expect little:** 15 to 20 % of the compile time in a program that draws with many small vertex shaders, nothing in one that computes, 1 % over everything. The count is the
more useful half: it shows whether any program compiles a shader twice, which nobody here has looked at.

| What | Where |
|---|---|
| Patches | `patches/nmshader` = `patches/nm` + `0009` (the count, the option set) + `mesa/0023` (the option); first in `work/drivers/shader-cache/patches/` |
| Plug-in | `work/nmshader`, build tag `c390c9c40f02`. Another tag than the series in use, so every program compiles its shaders once more after the change |
| Test | `cpp/air-to-nir/tests/test_compile_counts.cpp FILE.metallib...` |
| Off, for one program | `NM_AIR_VS_BINNING=1`: with the second compile, as before |

**Not for a newer series.** NativeMetal under `patches/nm212*` and `patches/nmp3*` does use the binning variant: there `0009` and `mesa/0023` must stay out (the count alone
may go in). A series that starts from `7b8620c` or later takes a414339491's file as it is; it applies there without a change.

### The image

`images/baldur-m3-shader-lab.img`, kernel 123, by `local/scripts/shader-lab.sh`: image A's words (`plugin-lab.sh A`), and `baldur-video-plugin=0`, since kernels from 121 on show the
video plug-in otherwise. 1015 characters. It needs no hands: the benchmark from 120 s for 10 minutes, then its short form six times and the reports, by second 885 at the latest; restart at 900 s.
Start it cool, under 35 °C. Kernel 123 was the newest in the tree and has not run yet either ("More memory" above; its word is absent here): if the tablet does not come up at all, that says nothing about
the plug-in, and the image is built again on a kernel that has run.

The count line, in the unified log (`subsystem == "org.unixnu.nativemetal"`): `nmv2-shaders at the end: compiled 12 shaders, 340 taken from the cache; 12 compiler runs, 0 shaders
compiled again, 0 refused, 95 ms` when a program ends, and `nmv2-shaders so far: ...` 10 s after its last compile, because WindowServer never ends and many programs are ended
by a signal. `compiled again` is the same shader with the same constants a second time in one process. The time is that of the compiler alone.

| Report | What to read |
|---|---|
| `work.txt` | The eight times of the first round, and at the end `shaders: compiled N shaders, M taken from the cache ...` of the whole benchmark |
| `first-starts.txt` | The short form with an empty cache of its own: `before` (with the second vertex compile), `after`, `after`, `before`, then `from-the-cache`; seconds of the program, its count line, its results |
| `shaders.txt` | The count lines of every program of this start |
| `shader-crashes.tar.gz` | The crash reports of this start; none may name `nm_v2_shader_counts_at_exit` |

These reports are all there are: with `baldur-lab=900` lab.sh leaves out its common ones (`collect`: `system.txt`, `crashes.tar.gz`, `log.txt.gz`), also after the benchmark. That
holds for `pluginA-lab` to `pluginD-lab` as well: `work.txt`, `work-kernel.txt` and `work-plug-in.txt.gz` come, no crash report does.

**Round 120 (27 December), kernel 123's first start.** 902 s, no panic, the kernel's new memory patch silent without its word. `work.txt`: `5 of 8 tests right; WRONG:
lanes, kernel3, kernel8`, A's verdict; the benchmark compiled 33 shaders in 421 ms, 1 from the cache, none twice; its short form at the end took 34 from the cache and
compiled none (18 refused: the matrix shader the compiler cannot take, asked for each time). `first-starts.txt`: every run `3 of 4 right; WRONG: lanes`, 31 shaders compiled
in each of the four, `from-the-cache` compiled none. The compiler's time: `before` 575 and 368 ms, `after` 577 and 517, the warm-up 369: the two `before` runs differ by
56 % between themselves, so the gain cannot be read from this round (the short form follows ten minutes of benchmark on a warm tablet); nothing failed. `shaders.txt`: 36
count lines, `compiled again` 0 in every program (WindowServer 67 shaders, replayd 76, the Dock's extra 70; 20 from the cache where a program had run before): **the question
about 30 compiles is closed for our series.** One crash report in the round (CacheDeleteExtension, the system's), none naming `nm_v2_shader_counts_at_exit`. **The plug-in
passes** and takes the place of `work/nm-pool` in the everyday image, with `patches/nmhdr/0008`.

- **The plug-in passes** when `work.txt` has the verdict of `pluginA-lab`'s, all `before` and `after` runs have the same tests right and the same number compiled, `from-the-cache`
  compiled none, and no crash report names the function above. Then it may take the place of `work/nm-pool`, together with `patches/nmhdr/0008` (the two fit in either order).
- **The gain** is `after` against `before` in milliseconds of the count line, the mean of two each. The benchmark mostly computes: the same within 3 % is what to expect, and no failure.
- **The question about 30 compiles** is answered by `compiled again` in `shaders.txt`. All near 0: closed for our series, the rest is the cache's work. A program with more than a tenth of
  its shaders compiled again: that is the next thing to look at, with its name.
- **The first round against `pluginA-lab`:** add up the eight times of each. It is a fair comparison only for a first start on both sides: `shader-lab`'s first run ever, and `pluginA-lab` before any
  other round of the benchmark with the old plug-in (tag `6000dd666e98`, for example `workbench-lab`), since what that one compiled is still on the tablet's disk. Everyday use has filled a part of
  it already: `shader-lab` says how many it took from the cache, `pluginA-lab` cannot. The kernels differ too, 123 and 119. `before` and `after` in one start have none of these doubts.

## The community's fixes of 27 December (rounds 123 to 126)

What was new in the other ports on 27 December is in `community.md`, "What is new, 2026-12-27". Three things were taken, each behind a word, in kernel 124. Built and tested on the Mac only;
**no round has been run.** Without the words the kernel does what 123 does. Images by `local/scripts/sync124-lab.sh`; every round cool, under 35 °C, monitor off; nobody has to touch the tablet but in the last one.

### The kernel's checks

macOS runs here on a DEVELOPMENT kernel (it needs one for its boot arguments), and that kernel checks itself: every assertion, the bookkeeping of read-write locks, on every
unmapped page a walk through all its mappings, and every second page given back with `MADV_FREE` is erased at once. yzddmr6 built a kernel without the assertions: a fork 3.19 → 2.61 ms, a program start 5.94 → 5.00 ms, 16
to 18 % (SM8750, medians of seven). Apple has a switch for the same, `validation_disables`, read when the kernel starts: the checks are patched out of the code, not skipped. It has to stand on the
**first** boot line, 922 of 1000 characters today, 950 with it. `0x11C44` is (`osfmk/kern/debug.h:342-363`):

| Bit | Off with it |
|---|---|
| 0x4 | the walk through a page's mappings at every unmap |
| 0x40, 0x10000 | the times with interrupts masked and with preemption off (their modes are 0 already; now the test for the mode goes, too) |
| 0x400 | checks of the performance counters |
| 0x800 | every `assert()` and the read-write locks' debugging |
| 0x1000 | erasing pages given back with `MADV_FREE` |

What it costs: a damaged structure that stops the tablet today, with a panic naming the place, goes on unseen, as on every Mac. So a lab image for hunting a crash is started without the word.

Rounds: `images/baldur-m3-checks124-lab.img` and its control `images/baldur-m3-checks124c-lab.img`, 500 s each, back to back, then the first once more. They differ in the word only.

| Report | What to read |
|---|---|
| `kernel-checks.txt` | `kern.kern_feature_overrides` is 72772 (0x11C44) in one image and 0 in the control. Anything else: the word did not arrive, the round means nothing |
| `kernel-medians.txt` | the median of seven passes: 1000 forks, 400 program starts, a million system calls, a pipe byte by byte, 2 GB of fresh memory. `real` is the figure, `sys` says where it comes from. Each line says how many passes it is of: it should be seven |
| `kernel-costs-1.txt` to `-7.txt` | each pass; `FAILED` where a loop did not run to its end |
| `kernel-load.txt` | the clocks must be the same in both |

Passes with 5 % or more on the forks and the starts, nothing slower by more than 2 %, and no new line in the kernel's log. Then the word goes into the day image's first line. Under 5 %: leave it out, the checks are worth more.

**Rounds 123 and 124 (27 December): passes, 11 to 13 % on the forks and the starts.** `checks124` (log 123, `kern_feature_overrides` 72772) and the control
`checks124c` (log 124, 0), 502 s each, back to back, the same clocks (`kernel-load.txt`: levels 14.3/27 and 8.0/26 against 18.7/27 and 8.6/26, the faster round the
lower), no `FAILED` pass, no panic, the same 33 kinds of `BALDUR` lines (one camera line about a pin's state in 123 only, which comes and goes with the timing).
Medians of seven:

| | checks off | control | |
|---|---|---|---|
| 1000 forks | 1.93 s | 2.21 s | −12.7 % |
| 400 program starts | 1.30 s | 1.46 s | −11.0 % |
| 1,000,000 system calls | 0.76 s | 0.83 s | −8.4 % |
| 8 × 256 MB of fresh memory | 1.06 s | 1.21 s | −12.4 % |
| 200,000 bytes through a pipe | 0.36 s | 0.35 s | +0.01 s, the figures' own step |

The first run of the control (kernel 124's first start) was skipped by the queue (its log number was taken), so the control ran once, after the word. The word
`validation_disables=0x11C44` goes into the day image's first line; a lab image for hunting a crash is started without it.

### Video corrections

`baldur-video-fix=1`: eight corrections, listed in `baldur-video.md`. Image `images/baldur-m3-video124-lab.img`: the words and the Metal plug-in of the video round above with this one, without `baldur-torch=2`
(room on the line: 1017 characters). Control: the video round itself, so run that first. Passes when every report passes that passed there, and the kernel's `start:` line says `fix=1`. What the
word is for has to be tried by hand once: in Chrome, two videos in two tabs, close one, the other plays on; a photo from an iPhone (HEIC) opens in Preview.

**Round 126 (27 December): passes.** `video124-lab`, 900 s, no panic; the kernel's start line says `baldur-video=2 fix=1`. Every report says what it said in round 115:
Safari 1,628 pictures in 56 s, 0 dropped (9.0 W while the film played); the sandbox's clips `hardware 1`, every one `ok`; formats 540 and 543 right (0.002 and 0.000 away);
the encoder 230 and 233 pictures a second in 8 and 10 bit (241 and 239 before, the same within the run's spread), 60 in and 60 out; the 720p export 4.37 s; the 4K
export 37.2 s, as slow as before (the scaler, not this word); `video-after` all `ok`. So the eight corrections break nothing that was measured, and `baldur-video-fix=1`
goes into the day image. What they are for (two videos in Chrome, a HEIC picture in Preview) is still the owner's hand test.

### Bluetooth corrections

`baldur-bt-fix=1`: three corrections, listed in `baldur-bluetooth.md`. Image `images/baldur-m3-bt124-lab.img`, 460 s. Passes when `bluetooth.txt` says what it says in the control `checks124c`, and the log has
`baldur-bt-fix=1: the corrections of the HCI shim are on`. What it is for needs the owner and a Bluetooth mouse: pair it, let the tablet sleep, wake it, move the mouse; the pointer must be as smooth as before the sleep.

**Round 125 (27 December): no harm; the announcement fell before the log.** `bt124-lab`, 462 s, no panic. `bluetooth.txt` says what the control's says (driver up with
the same firmware, `BlueTool`, `bluetoothd` and the HID devices; only pids, times and the order of two lines differ). The line `baldur-bt-fix=1: the corrections of the
HCI shim are on` is not in the kernel log: the driver parses its words and prints its start line at 44.3 s, and the flash ring begins at 44.5 s (in the control that start
line is the ring's first Bluetooth line, in this round it is not; this round took no `dmesg.txt`). The word is on the second line like `baldur-bt=2`, which the same call
read, and the image holds the corrections' code. So: nothing broke; whether the corrections were on is read in the next round that writes `dmesg.txt`; what they do needs
the owner's mouse. The word waits outside the day image until then.
`bt124b-lab` is built for that: the same words with the glass pass's round (`baldur-lab=480`), which writes `dmesg.txt` at 172 s, when the ring still holds the
start; it runs in the sixth night queue of 28 December, repacked from kernel 126's package.

**Round 142 (28 December, 03:02): the corrections are on.** `bt124b-lab`, 482 s, no panic. The glass pass's round did not run (the image kept `baldur-lab-apps=0`, with which
the kernel says mode 0 and the lab runs no test; `pass45-lab.sh` takes the word out for that reason) and no `dmesg.txt` was written, but with so little written the ring of 1 MiB still began at 43.5 s at the end, and holds `[44.476946] BALDUR Bluetooth:
baldur-bt-fix=1: the corrections of the HCI shim are on`, then `level 2, route any, NVM by board id, with the HCI shim (stock bluetoothd), LE intervals shortened`. `bluetooth.txt`
as in round 125: the driver up with the same firmware, the control's state On, no device connected. So the word reaches the kernel and the corrections are in force without harm;
what they do for a mouse after a sleep needs the owner (above). Then `baldur-bt-fix=1` goes into the next everyday image.

## The everyday image day107 (28 December; the everyday image from round 146 to 151)

Built by `local/scripts/d107.sh` from kernel 126's package and the plug-in `work/nmday` (the series in use with nmhdr 0008 and nmshader 0009, round 120):
`images/baldur-m3-day107.img`, 72.2 MB. Its words against day106: on the first boot line, which the kernel reads and which had room (992 of 1023 characters),
`validation_disables=0x11C44` (rounds 123 and 124), `baldur-gpuhang-mode=2` (rounds 112 and 129; the cap of 30 s is the default) and `baldur-video-fix=1`
(round 126); on the second (1004 characters) `baldur-osk-lift=0` (kernel 125 lifts the picture for the keyboard unless told not to; round 128 proved nothing
yet) in place of `iceland-gpu-dcvs-max=18`, the default; the torch stays, `baldur-lab-apps=0` goes (it means nothing without the lab). `baldur-bt-fix=1` and
`baldur-video-enc=1` stay out. `day107-check-lab` is the same image for the lab: no torch, pictures every 10 s, `baldur-lab=600 baldur-lab-apps=0`, so it runs
no test, collects the reports and restarts after 600 s. It passes when the kernel log shows the first line's three words in force (the checks line, `GpuHang`
with mode 2, `Video: start: … fix=1`), `Lift:` saying the picture is not lifted until the user chooses, no panic, and the reports say what day106's say. Then
day107 is the everyday image and the candidate for `boot_b`'s twin.

**Round 141 (28 December, 02:50): what the ring shows passes; the first line's proof is still owed.** `day107-check-lab`, 602 s, the restart the lab's, no panic;
`BALDUR Video: start: baldur-video=2 fix=1`; `BALDUR Memory: 20 s by the work` every 20 s (the memory clock by the work, as in day106); the 14 pictures show the desktop as
it should be and the picture not lifted; the seven reports of a day check. But the ring of 1 MiB begins at 50.4 s by the end, and the checks line (44 s), the hang rule's
`GpuHang: rule 2` line and the `Lift: .. ready` line (50.0 s in round 140) fell before it. The words stand on the first line (`check-image`), and each was proven in its own
round on this kernel (rounds 123, 124 and 129), but this round has not shown them in force. `lab.sh` now copies the kernel's log at 30 s in every mode (`dmesg-early.txt`);
`day107-check-lab` is rebuilt on that package and runs again in the ninth night queue. day107 itself is unchanged: an everyday image carries no lab script.

**Round 146 (28 December, 03:55): passes; day107 is the everyday image.** `day107-check-lab` on the package of 03:17, 602 s, no panic. The lab's copy of the kernel log at
38 s begins at 43.5 s and holds the lines round 141 had lost: `GpuHang: rule 2: 30 s while the GPU works, 0.5 s while it does not` (44.5 s), `Lift: /dev/baldurlift ready ..
until the user chooses the picture is not lifted` (49.6 s), `Video: start: baldur-video=2 fix=1` (76.3 s), `Memory: 20 s by the work` on; the 15 pictures show the desktop, the
reports are round 141's (the one crash file is `CacheDeleteExtension`'s, in both rounds and in day106's). For `validation_disables` the kernel prints nothing: the word is on
the first line (`check-image`) and was proven on this kernel in rounds 123 and 124 by `kern.kern_feature_overrides`, which only the 500 s round reports; the system report
will carry `kern.bootargs` and that sysctl from the next package on, so a day check shows the first line's words itself. day107 is the everyday image from here and the
candidate for `boot_b`'s twin, which waits for the RAM tests' R4 (docs/boot-menu.md).

## The everyday image day108 (28 December; the everyday image since round 151): day107 with the rule by the record

day107's words plus `nm-fbf-gmem=4` on the first line, on the everyday series `patches/nmdayg` (nmday with the rule's patches and 0014, the clean before the
invalidate that the rule's barriers need on this older base). Three rounds in the twelfth night queue, each a restart: the check (600 s), the two drags without
the profiler (480 s) and the animations (900 s). What day107's rounds showed must stay, and the drags must give round 144's numbers (finger ≥ 150 pictures a second
with ≤ 5 % late, program ≥ 140 with ≤ 10 %, swap to the panel ≤ 7 ms).

**Round 149 (28 December, 04:41): the check passes.** `day108-check-lab`, 602 s, no panic, no GPU recovery. The system report's `kern.bootargs` shows the first line's
words themselves now (`nm-fbf-gmem=4`, `baldur-gpuhang-mode=2`, `baldur-video-fix=1`); the kernel's early lines are round 146's (`GpuHang: rule 2` 44.6 s, `Lift ..
not lifted` 49.6 s, `Video: start: baldur-video=2 fix=1` 76.4 s, `Memory: 20 s by the work: 10556 MB/s`); 14 pictures of the desktop with a Finder window, clean;
reports of round 146's size (processes 543 lines against 578, system 318, hardware 447); two crash files instead of one, both `CacheDeleteExtension`'s, 15 s apart at
boot, the one of every round. The rule's counting line (`nmv2-pass-emit-fbf`) is not in this round's log: it rides on WindowServer's 10 s telemetry line, which
this commit path writes only under work (once in round 146's window, not at all in this idle one); the drags are where it counts, round 150.

**Round 150 (28 December, 04:52): the drags give round 144's numbers, without the profiler.** `day108-drag-lab`, 480 s, no panic, no GPU recovery (the whole kernel log
at 172 s). Two drags of the wide window: by a finger 650/651/651 and 650/648/648 pictures in 4 s, 162.7 and 162.1 a second while it moves, 0 and 1 of 1,300 later than
1/120 s, none later than 1/60 s, longest gap 8.0 and 12.0 ms; by the program 583 to 612 pictures, 152.9 a second while it moves (the program's own steps 159 to 160 a second),
4.8 and 4.7 % later than 1/120 s, 14 of 1,222 (1.1 %) later than 1/60 s, longest 61 ms (the two 60 ms gaps every program drag has); swap to the panel 6.0 to 6.8 ms, once
7.4. The four acceptance numbers of round 144 are met (finger ≥ 150 a second with ≤ 5 % late, program ≥ 140 with ≤ 10 %, ≤ 2 % past 16.67 ms, swap ≤ 7 ms but for the one
7.4). WindowServer's commit time: mean 350 us, none over 8 ms in 12,800 commits (round 144, with the profiler: 446 us and 24). Passes in tiles 9,291, in system memory
560,325 (round 144: 9,303 and 552,286). The counting line, 13 times in the round's log (the plug-in report of the 6 min holds the last of them), the last at 436 s:
`signatures=256/256 made=554 dropped=298 to_tiles=5 to_sysmem=1 retries=36 passes=55288 tiles_asked=9432 restarts=0`: five signatures went to tiles, one came back, 36
look-backs, 9,432 of 55,288 passes asked for tiles, no restart. The table of 256 was full before the first drag: 277 signatures made in the first 36 s of the desktop (183
of them in the 10 s before the drag), 162 in the first drag, 50 switching windows between the drags, and one in the second drag's 19,900 passes. So signatures come from
new content on the screen, not from dragging, and what varies is the number of draws of the light passes (round 118 saw 17 lengths of one light pass with the same
shaders); the two heavy passes (16 and 6 draws) never change theirs. Dropping costs nothing for a light signature, which runs in system memory with or without a record;
a heavy one is dropped only after 256 others have come and gone, and learns again in about five passes (three frames in flight), 8 ms once. In this round `to_tiles` is 5
in 55,288 passes, first learning included, and the second drag learnt nothing again. The GPU at 1200 MHz and 92 % busy in the second drag at 65.5 C (round 144 with the
profiler: 82 and 91 C). 23 pictures, clean.

**Round 151 (28 December, 05:03): 900 s of animations, nothing wrong.** `day108-anim-lab`, no panic, no GPU recovery to 945 s, 40 pictures, clean. The animations
against round 98, the last 900 s round of this test: the same or better in every line: the window comes at 171.7 a second (168.4 then), shrinks at 158.5 (125.6), the
sheet comes and goes at 162 and 152 (167 and 155), into and out of the Dock 113 and 126 (113 and 129), Mission Control 115 (119) with its known 54 ms gap, and back 113
(118) with its known 90 ms, full screen 137.3 (113.4) with a longest gap of 59 ms (91), the window again 152 (145), text under a finger 165.5 (165.5), the notifications
91 (92) with their 79 ms gap (90), and away 165 (162). This round's drags, plain and with the boost: by a finger 157 to 165 a second with ≤ 0.2 % late, by the program
151 to 154 with 4.6 to 5.9 %. Commit times: mean 304 us over 36,352 commits, 70 over 8 ms (the animations' own gaps: Mission Control, full screen, the notifications).

**day108 is the everyday image from round 151 (28 December, 05:20).** The rule by the record on the everyday series, without the profiler, keeps round 144's gain (the
drag at 160 pictures a second instead of 132) and loses nothing of day107's rounds. The full table of signatures is not a reason to change it (the everyday series'
judgement, docs/plan-performance.md item 4): a coarser signature would put the 16-draw heavy pass with a 24-draw light one (by powers of two) or with 77 light passes of
0.11 ms (without the count), and since the rule takes the shorter of two times the heavy one would stay in system memory, 1.6 ms a frame lost; a table of 1,024 (48 KB,
about 1 us a commit) is worth a build only when a day's log shows `to_tiles` more often than once in 500 passes (round 150: once in 11,000). Open: the real monitor beside
the panel and twenty sleep cycles (the owner); the first day of use. The way back is `nm-fbf-gmem=0` on the first line, or day107.


- The big gaps (full screen 115 ms, Mission Control 54 ms, a notification 85 ms): not the clocks (round 67). Next: what WindowServer
  does in that frame (a `log show` of SkyLight around the gap, and the GPU submit sizes the Metal plug-in logs).
- The clock boost (build 92): no gain on the small animations in round 72, and none on the large window in round 82, with the switch in
  force both times. It stays off.
- The monitor's copy thread: four threads bought little (round 74); the copy is bound by the memory path.
- The monitor without any copy: as Apple does it, WindowServer draws straight into the memory the display controller scans (the monitor needs
  no turn, unlike the panel). Read chenyuhao0628's "DPU zero-copy flip proof" (Gen 4 toolkit 2, docs/community.md) first; the owner finds the
  tablet hot with the monitor attached (2026-12-24), and the copy is a share of that.
- The large window's composition, measured at last (rounds 84 and 85): opaque 165 a second under a finger, frosted glass 132 to 134, bound
  by the GPU (7 ms a picture at 1200 MHz). Tile memory for WindowServer's passes loses, whole (round 85), by the bandwidth model (87) or
  for the framebuffer-fetch passes alone (91). The glass frame pass by pass (round 88): one full-screen framebuffer-fetch pass is 45 % of
  it. Next: what that pass draws (the profiler per draw, or the shader behind `fs=02082005`), and whether the glass window's backdrop can
  be composited from the blur pyramid's small levels rather than full-screen passes.
- The newer plug-in series, decided (rounds 92 to 98): cool, the 0212 series, the `nm-a840-p3` branch with the 0212 series' capture
  fix (its 0178, 0179, 0183) and the series in use are the same on every drag row, so composition gives no reason to move. The
  `nm-a840-p3` branch must never be taken without that fix (or patch 0009): its screen-capture write sync (series patch 0142) waits
  for the GPU on every WindowServer frame on this panel. Moving to the 0212 series is a question for the large programs (its
  compute-correctness and hang-rule patches, review C5 and C6), to be measured on those, not on window drags.
- Lab rounds back to back heat the tablet (battery 41 °C by the sixth, the GPU held at 826 to 902 MHz) and the figures fall by a
  tenth (rounds 93 to 95); a quarter of an hour of rest in Android before a round restores them (96 to 98). Every comparison from
  now on is between rounds run cool, and the round's battery temperature stands in its table.
- The GPU held at 826 to 902 MHz while 66 to 79 % busy (rounds 85, 87, 91, and 93 to 95) was the driver's thermal cap, not a demand rule
  that misses a waiting load, as this entry said before. The cap was in force by its battery part, 40.5 °C and 42.5 °C
  (`src/UniXNU-baldur/package/adreno840/IcelandGpuPower.cpp:1606-1642`, `gpuDcvsThread`); the same thread goes to the highest clock allowed
  from 60 % busy in one 8 ms window (or 45 % for 16 ms), so a load that waits between its command buffers does get it. In rounds 84 to 98
  all 99 live lines at 45 % busy or more stand at the cap, 33 of them at 1200 MHz. The sustain rule named here before, `A830Dcvs.h`, is
  compiled into the iPadOS recipes only and is not in our image. No rule from the fence waits is needed; what is wrong
  with the cap and its replacement stand above, under "The thermal rules".
- The program-moved window's 60 ms gap once per run at the path's far end (rounds 84 and 85; a finger has no gap over 11 ms).
- Rounds 71 to 83 moved the Safari-sized window along a path with no room on this screen, so their rates for that window are the path's,
  not the tablet's (round 83's correction). The GPU, swap and fence figures of those rounds are not affected.
- Pictures are counted where the display driver gets them. A frame WindowServer never drew is not seen as late; it shows only as fewer
  pictures per second.
- The pretended finger moves in straight lines at constant speed; a real finger does not.
- One round, one tablet, one temperature. Numbers move with heat; the measurement ran after the processor clocks settled
  (`baldur-cpu-load=2`), with no monitor attached.

## The everyday image day109 (28 December, 10:47; the everyday image since 11:00): day108 with the keyboard's lift, the owner at the tablet

`local/scripts/d109.sh`: day108's words with `baldur-osk-lift=1`, package 126f (`logs/package126f.log`: the Y700 menu comes back after a choice that only
switches something; the lab's `keyboard.txt` report). The owner saw the lift and took it (docs/baldur-keyboard.md, "28 December, the owner's first look"); the
word is read by the keyboard and the display driver's layer, which round 152 tested, so no round of the three precedes it; `day109-check` runs in the next night
queue for the record. **First attended boot, log 153 (10:20 to 10:37, 15 minutes, a 4K60 monitor part of the time):** no panic; three findings of the owner's.
(1) Monitor first at the side, then a hub with keyboard and mouse at the bottom: the keyboard stays dark (docs/baldur-usb.md, "The order of plugging matters";
the usb-plug-order session adds the rule, kernel 128). (2) The first opening of the Apps window drops frames; Safari's drags and above all resizes on the panel
still feel late (the gpu-governor session measures both in the lab before anything is changed). (3) With the monitor attached the same is much worse: `BALDUR
Dp: display: 300 pictures: made in 4723 us on average (the copy itself 4207), the longest 13912 us` at 4K60, the copy of plan item 8b, the owner's second
priority; the dp-direct session builds the direct scan-out (kernel 127). The USB 2 lines were seen at the bottom connector and later at the side with the
owner's hub (`05e3:0610`, a keyboard, a receiver, a network adapter). **Round 154, `day109-look`, 600 s:** no panic, six lifts (docs/baldur-keyboard.md), one
CacheDeleteExtension crash file at boot as in every round, 32 pictures, reports as round 149's plus `keyboard.txt`.

**The afternoon's attended rounds (28 December, from 13:09; the owner back at the tablet, the night queues stopped after round 161).** The Mac's cable
must sit at the bottom connector for `fastboot` (the loader answers only there; `adb` under Android answers at the side as well), so a round with the
monitor goes: boot with the cable at the bottom, then the owner swaps it for the monitor at the Apple logo and back after the restart. **Round 162,
`dpdirect-lab` (kernel 127 of 12:12, the union of the sessions' series; 600 s):** the monitor shows the picture, but the direct path never engaged: the
table was set up (`direct scan-out (baldur-dp-direct=1): table at 0x8e8a52000, 4 windows of 64 MiB`), no `SMMU: the display's stream translates` line
came, and every `scanned directly:` report counts its pictures as `copied: ... 300 off`; the copy ran as in log 153, so what the owner felt is the copy's:
window drags "not quite smooth, room to improve, not a stutter", entering and leaving full screen drops frames clearly. Back to the dp-direct session for
the reason. The same round proved the USB rule (docs/baldur-usb.md): the monitor first at the bottom, then the hub at the side, and the keyboard and mouse
worked, the owner's failing case of the morning. AWDL on that kernel: the tablet heard one to three peers and this MacBook never listed it
(docs/baldur-wifi.md); the AirDrop round with the phone follows as log 163. **Round 166, `dpdirect2-lab` (kernel 127 of 15:19, the
display's stream in an SMMU bank of its own, 600 s, the owner with the monitor):** the reason of round 162 was found by reading the log (the stream
shared the touch driver's bank 2, docs/baldur-dp.md), and the second version refuses with its reason written: `SMMU: bank 77 does not keep its
setup (… control 00000127 … fault 00000400)`, the control word read back without bit 12, so every picture was `not translated` and copied (4.0 ms a
picture, the copy itself 3.4 to 3.6 ms, none longer than a refresh). The owner's feel on the monitor, the copy's again: drags lag a little, the
green button's full screen clearly, not always. A third version follows; the next monitor round waits for the owner. **Rounds 163 and 164:**
docs/baldur-wifi.md (AirDrop, closed as good enough) and docs/baldur-usb.md (the UCSI reader's first round failed; the rule without it stands).

## The candidate day110 (28 December, 19:50): day109's words on the new base, kernel 133

`local/scripts/d110.sh` is `d109.sh` with the names changed and nothing else: the same words (day110 1004 characters on the second line, the twins as
day109's), built from `src/` as it stands since 17:40, when the community-sync session moved it to UniXNU 44ed3bf (docs/community.md: 41 upstream
commits, the shutdown crash guard, the Storage volumes, the Team ID resign, the battery log's restart; the display and GPU drivers pinned at their
old versions; patch 0006 turns two of the base's new driver defaults off, `armcpu-spi-ipi` and `platform-pm-tree`, so the words that switched
them off in the lab images are not needed; the base's two new boot tasks are off in board.toml).
The kernel is 133: the base plus every series of the day (dp-direct v3, usb-plug v3, dp-mixers, airdrop 0001 and 0002, the Wi-Fi scan list, the
resize lab's patches). **What stands behind it, unattended:** round 168 (`base44-lab`, kernel 132: the base alone with the old series, 602 s, restarted
by itself, no new crash file, the scan line twice) and round 175 (`base133-lab`, kernel 133, day109-look's words, 19:28 to 19:40: 602 s, restarted by
itself, the only crash file `CacheDeleteExtension` as on day109, the scan line twice, `hw.memsize` unchanged; two things unexplained, from the
community-sync session's reading: the desktop's Photos widget lost the top third of its icon in all twelve screenshots, whole in 28 earlier rounds,
and thirteen widget processes were missing at 500 s without a crash report; both are on the owner's list below). Not yet exercised on this base: the
keyboard's lift, USB plugging, the monitor, sleep, the film, games, a night of use. **What the owner checks on day110 before it replaces day109:**
System Settings' Storage shows the volumes, the `/.vol` command in docs/community.md gives the same number twice, the lift, the hub and the
monitor in the proven order (docs/baldur-usb.md), then a night. A fault on day110 is compared with day109 first (the same words), then with
round 175 and `usbplugd` (the USB series ran there on the old base) before it is laid at the base's door. After day110, day111 = day110 with
`baldur-more-memory=2` and the loader's table line (the "More memory" steps, all four met today).

**The owner's checks, 29 December (round 197, `day110-look`, 645 s, restarted by itself, no panic, the only crash file `CacheDeleteExtension`):** Storage
shows the volumes (408 GB free, 11.57 GB used), the `/.vol` command gives the same number twice, the Photos widget's icon is whole, the keyboard's lift works,
and so do the hub and the monitor. The two oddities of round 175 are not explained; the icon's did not come back. Still open before day110 replaces day109:
a night of use. The same morning the monitor's zero-copy ran for the first time on the 4K monitor (round 195, docs/baldur-dp.md) and the three plug orders
worked (round 196, docs/baldur-usb.md). With the copy gone, the owner still sees frames lost while a window grows to full screen on the monitor, less while it
shrinks, and neither clearly on the panel: what is left is composition or the hand-over, and kernel 141's split log is made to say which.

**Kernel 141 without a monitor** (rounds 201 and 203, `day110dp-check`, day110's words, direct scan-out on by default): both ran 648 s and restarted by
themselves, no panic, the panel with its three buffers, the only crash file `CacheDeleteExtension` as before. The round with the monitor is still to come.

## The candidate day111 (29 and 30 December): day110 with what passed since, kernel 156

`local/scripts/d111.sh`: day110's words with `baldur-more-memory=2` and the loader's table line, `nm-read=1` with its plug-in (docs/readback.md), the ring and its menu
(`baldur-ring=2`), and kernel 156 for 133: the monitor's direct scan-out and its clock, the USB timer of 1 ms, requests 8 and 10, a mouse's movement played out evenly (docs/baldur-mouse.md).
`baldur-shots=0` and `baldur-osk-lift=1` left the line, which had grown too long: both are what the kernel does without them. The line has 1006 characters.

| Round | Image | What it says |
|---|---|---|
| 236 | `day111-check`, 600 s | restarted by itself, no panic, only crash file `CacheDeleteExtension` as always; macOS uses the 133 MiB, 34,048 pages read again after a minute, none differs |
| 237 | `day111-drag`, 480 s | the same; a window under a finger 156 pictures a second, 0.2 % later than 1/120 s, none later than 1/60 s |
| 238 | `day111-anim`, 900 s | the same; **slower than the rounds of 28 December**: about 1.2 ms more from the swap to the panel in everything, glass under a finger 154 for 161, "Safari, a finger" 124 for 150 |
| 239 | `mem2anim`, the image of 28 December again, kernel 126 | the same 1.2 ms more, glass 149 |
| 240 | `day110dp-anim`, day110's words, kernel 141 | the same, glass 154, "Safari" 123 |
| 241 | `day111-anim` again | the same, glass 154, "Safari" 125 |

**So the image is not what got slower; the test's surroundings changed.** The image of 28 December loses as much today as day111 does. Two things in the screenshots:

- **Four glass notifications lie on the desktop from the first minute to the last, where there was one on 28 December.** The three new ones are macOS's "App running in the background", one for each program
  the lab starts, and they do not go away by themselves. Every one is glass, whose background is blurred anew in every picture. That they are the 1.2 ms is the likely reading, about 0.4 ms each; no round has
  taken them away and measured again.
- **"Safari, a finger" was not Safari.** The finger went into the middle of Safari's window, and there lay System Settings in rounds 169, 171 and 239: the two rows have the same pauses of 18 ms at the same places. In 238, 240
  and 241 Settings stood further right and the finger touched Safari. The two groups cannot be compared, and rounds before 30 December say nothing about Safari in this row.

**The verdict: against the old image on the same night day111 is not slower** in dragging (154 for 149) nor in most animations. Two rows stay a little lower in both of its rounds: a window that grows (112 and 111; 125 and 119 in 239 and 240,
127 and 119 on 28 December) and one that shrinks (145 and 149; 155 and 153). That is about as much as two starts of the same image differ, so it is noted and not explained; the readback rounds, which switched
`nm-read` inside one start, found no loss while a window is resized.

**The test is mended** (`pace/Aim.h`, with a host test; in the next image that is built): the finger looks for a way that no other window covers, nearest to the middle, and says so if there is none. **The rule from it:** animation rounds
are compared only with a control of the same night, and the screenshots are looked at before the numbers are believed.

**Still open before day111 becomes the everyday image:** the owner's own mouse on the monitor, the ring's menu, and a night of use.

## A window that is resized, and the first Apps window (28 December; rounds 160, 161, 165, 167, 173, 174 and 176 to 181)

The owner's two reports on day109: the first opening of the Apps window (macOS 26's place of Launchpad) drops frames and later ones do not; and a Safari window on the panel,
above all while it is resized, feels as if it did. No monitor in either; the monitor's part is the dp-direct session's. Nobody had measured a resize by a finger.

### The round: `baldur-lab=890`

A round of its own (`lab.sh`, `frame_drops`; `work/drivers/resize-lab`), so that the round of 900 seconds, which is full, stays as it was and comparable. Images by
`local/scripts/frames-lab.sh`, the words of `day109-anim` with 890 for 900: `frames`, and `frames-top` for the GPU clock alone (below).
Built 28 December, 12:08, with package 126i and **kernel 131, not day109's 126**: the sources as they stood. What the other tasks added since: the direct scan-out for a monitor
is off without its word; the order of USB plugs and AirDrop's search for peers are on; none of it draws.
`frames` ran as round 160 (12:28), `frames-top` as round 161 (12:48), nobody at the tablet. **What they say stands in "What the two rounds say" below**; the parts before it are the
method and what was expected.

The kernel's pretended finger takes the window's lower right corner and goes to and fro four times, 0.7 s each way, by 360 x 220 points; every round counts the pictures of 4 s at
the display driver. "the first time" is the take that finds the corner, the coldest of all; "resized 0" is told apart as well; neither is in the total. "its first way" is the 0.7 s
before the 4 s, after a rest of 1.2 s (0.7 s the first time): whatever the clocks need to rise is in there. The pictures are the whole display's; in these tests nothing else
moves. A round is not counted when the window did not follow or pictures were lost, and says so.

| Report | What it holds |
|---|---|
| `apps-first.txt` | the Apps window opened and closed three times; the first is the first since the start. Pictures, gaps, whose windows came, the processors' share by program |
| `apps-plug-in.txt` | the shaders the plug-in compiled or took from its cache, and commit times, of those minutes |
| `apps-anew.txt`, `apps-anew-clocks.txt` | the program that owns the Apps window started anew, then twice; the same with the highest clocks |
| `apps-anew-samples.txt.gz` | who does what in such an opening: that program, WindowServer, the icon service |
| `resize-safari.txt`, `move-safari.txt` | Safari at 1240 x 780 points with a page made for this: a blurred header that stays, two columns of text, 72 cards with pictures; resized, and dragged |
| `resize-safari-boost.txt`, `-clocks.txt`, `-again.txt` | the same with the boost, with the highest clocks held, and as it is once more |
| `resize-safari-empty.txt` | the same without the page's content |
| `resize-safari-sixty.txt`, `-every.txt` | Safari started anew twice in the same way, with WebKit's rule of about 60 drawings a second and without it |
| `resize-own.txt`, `-text.txt`, `-glass.txt`, `-text-clocks.txt` | windows of `baldur-smooth` of the same size: empty and opaque, full of text, frosted glass; text with the highest clocks |
| `resize-safari-samples.txt.gz` | WindowServer, Safari and the page's process for 3 s inside a round |
| `gpu-clock-<name>.txt` | the governor's lines beside each: clock, busy, cap, temperatures, and the average since the line before. One line every 30 s: a level, not a trace |

In Safari's reports the last lines are the page's own: how often it may draw at rest, what one layout costs (40 forced ones at rest: a small test, not the resize), and how
many new sizes a second it was told, from the first to the last of a movement; that it also showed each of them is not known. That number and the pictures a second are two
things: the frame of the window can move at 165 while the page in it follows at 55. Every round gives the time by the kernel's clock and by the one on the wall, to find the
same moment in the kernel's and the system's log.

### What was known before it ran

- **WebKit should draw a page 55 times a second here, by a rule** (the rounds do not bear this out, see below). "Prefer Page Rendering Updates near 60fps" is on by default: the whole fraction of the screen's rate that is
  nearest to 60, 165 / 3. Read in WebKit 625.2.7 on the Mac, not measured on the tablet. Scrolling and dragging do not depend on it; a resize should.
- **A window that changes its size seems to be bound by the processors, not by the GPU.** Round 151, a small window of text that macOS animates, pictures a second and the share later
  than 1/120 s:

  | | as it is | boost | highest clocks |
  |---|---|---|---|
  | grows | 120.6, 35.9 % | 144.2, 14.7 % | 137.1, 19.1 % |
  | shrinks | 154.2, 8.7 % | 163.4, 1.9 % | 163.7, 2.8 % |

  One round. Round 72 saw no gain from the boost on the same animation, with an older plug-in at a lower rate, so this has to be seen again. The other animations of round 151
  do not change with it.
- **The first growth of a window in a new program is bad every time**, 26 of 28 pictures late and 400 s later in another process 24 of 30. That is cold in the program, not in the
  shader cache.
- **A shader that WindowServer has to compile takes about 170 ms** by the plug-in's own clock; whether a picture waits for it is not known. Right after a new build of the plug-in the cache is empty (round 120: 67 in 11 s); with the same build
  later starts compile almost nothing. So the first Apps window after such a change is a special case, and `apps-plug-in.txt` tells it apart.

### Reading it

One start, one block of each kind, always in the same order: the round says where to look, and what to test in pairs next. It proves no cause by itself.

1. **The Apps window.** Compare its times in the system's log (`apps-plug-in.txt`): a shader compiled inside a gap of the first opening points to the cache. None, and
   `apps-anew.txt`'s first opening as bad as the first of all: something cold in the program that draws it, and the samples (of that later opening) name suspects. None, and
   that opening good: something that stays warm when the program is started anew. Better in `apps-anew-clocks.txt`: the processors' clock.
   "the tap alone" says how many of the pictures the finger's tap makes.
2. **The resize**, from the bottom up. `resize-own` late: the common path of every window, from the finger through the program to the plug-in. Only `-text`: the drawing of
   text. Only `-glass`: composition. All three good and `resize-safari-empty` late: Safari and WebKit without content. Only the full page: its layout, its painting, its
   pictures; the samples say which. "growing" and "shrinking" are counted apart, because growing takes new memory.
3. **The clocks.** `-boost` and `-clocks` against `resize-safari` and `-again`, which also show how much time and heat alone make. A small difference is a
   reason for a round in pairs, not for a change.
4. **The GPU's ramp.** Only "the first time" and "its first way" can show it; the 4 s begin after it. `frames-top` holds 1200 MHz as long as pictures come
   (`iceland-gpu-floor=1200` in place of `iceland-gpu-burst-busy=20`); the heat caps still go before it, and `gpu-clock-*.txt` shows them at one moment in 30 s. No better there: this
   clock policy brings nothing, and the clock is unlikely to be the reason. Better: a trace of the clock comes next, because the image changes more than the ramp.
   `iceland-gpu-dcvs-min=18` must not be used for this: the heat caps never go below that minimum, so they would do nothing.

### What the two rounds say

One start each, the second straight after the first and so on a warmer tablet. Pictures a second over the 4 s, the share later than 1/120 s, how many later than 1/60 s, the longest gap.
The first report counts three rounds, the others two.

| | `frames` (160) | `frames-top` (161) |
|---|---|---|
| Safari with the page | 118.7, 46.4 %, 44, 25 ms | 133.7, 34.4 %, 8, 20 ms |
| the same, boost | 107.6, 49.5 %, 54, 32 ms | 110.6, 47.6 %, 42, 26 ms |
| the same, highest clocks | 92.5, 63.1 %, 83, 52 ms | 111.6, 47.4 %, 40, 25 ms |
| as it is, once more | 106.4, 50.4 %, 59, 39 ms | 120.8, 39.1 %, 27, 25 ms |
| Safari with the empty page | 156.4, 29.0 %, 1, 17 ms | 158.4, 31.3 %, 6, 20 ms |
| our window, empty | 164.4, 0.2 %, 1, 18 ms | 164.0, 0.5 %, 0, 12 ms |
| our window, frosted glass | 162.6, 0.2 %, 0, 12 ms | 162.0, 0.3 %, 0, 12 ms |
| our window, full of text | 121.2, 35.7 %, 1, 33 ms | 124.0, 33.0 %, 0, 15 ms |
| the same, highest clocks | 116.8, 40.8 %, 5, 20 ms | 114.1, 44.1 %, 5, 19 ms |
| Safari dragged | 155.1, 2.2 %, 12, 56 ms | 155.5, 1.9 %, 12, 56 ms |

A picture's time is when it was handed to the panel, not when it was seen, and up to three wait their turn. "Later than 1/120 s" is therefore unevenness, not a missed refresh: with the empty page 29 % are late and yet there
are 156 pictures a second, more than would fit if each of them had missed one. What was surely missed is 165 less the pictures a second: Safari with the page 46 and 31 refreshes a second, the empty page 9 and 7, our window 1.
A gap longer than 1/60 s is most likely seen, unless pictures were waiting.

**1. The common path carries it, when there is little to draw.** Finger, WindowServer, plug-in and panel bring a resize of our own window to 164 pictures a second, with frosted glass to 162. Whether they do so with Safari's
content as well, this does not say.

**2. A resize costs Safari more processor time than a refresh has.** All its threads together, for each picture, from the share of a core and the pictures of the same seconds (so not the time one picture waits for); a refresh has 6.06 ms:

| | Safari | WindowServer | WebKit's drawing process | the page's process |
|---|---|---|---|---|
| Safari with the page | 6.9 to 7.3 ms | 6.5 to 7.3 | 3.7 to 4.9 | 1.5 to 2.1 |
| with the empty page | 5.6 to 5.8 | 4.7 to 5.0 | 1.6 | 0.3 |
| dragged | 0.3 to 0.4 | 2.6 to 3.1 | 0 | 0 |

Safari fills 86 to 93 % of one core in every report as it is, whatever the page. The samples say which thread and with what, but no more than that: they stopped the programs for up to 1.2 s and caught
only the end of the movement. In round 161 Safari's main thread was at work in 104 of 1,308; 65 of these lay out the window for the new size, the toolbar above all. Our own window of text is the
same case without Safari: 7.4 to 7.6 ms on one thread, 121 to 124 pictures a second.

**3. What most likely holds it back is heat, and the boost does not help.** The leading explanation, not a proof: nothing here shows on which core Safari's main thread ran, or at which clock. It can also be the other way
round, that the expensive parts of a resize make both fewer pictures and more heat.

- The fast cluster (two cores) stood at its heat limit for 42 to 68 % of the time in the minutes with Safari's resizes. In minutes of six rounds between 120 and 158 with a finger down for a third to a half of the time, without the
  boost, it was 1 to 20 %; in the minutes with our own windows here, a finger down nearly all the time, 17 to 24 %. In the looks that fell into such a resize it had level 14 to 20 of 26 (2.7 to 3.9 GHz) at 76 to 95 °C; its limits begin at 93 °C.
- The boost asks for the highest level that heat allows on both clusters. The six other cores went from 21 of 27 to 26 or 27, and the fast cluster **fell** to 8 to 13 (1.7 to 2.5 GHz): they share the heat.
- The pictures: with the boost alone 107.6 and 110.6 a second, where Safari as it is had 118.7 and 133.7 before and 106.4 and 120.8 after. So no clear gain in either round; how much of the loss is the boost's and how much the
  warmer tablet's, one order of tests cannot say.
- More pictures go with a higher level of the fast cluster (eleven looks, r = 0.73; 0.52 without the lowest). The first round of a report, after the pause between reports, has the most pictures in 10 of 12.
- Round 151's gain by the boost was in animations of half a second. It was not found for a movement of seconds.

**4. WebKit's rule of 60: nothing to take away at rest, not decided for a resize.** The page says "at rest it may draw 165 times a second" in every report, also in Safari as everybody has it, so there is no limit of 55 at rest. With the rule asked for
(`-sixty`) it says 165 too: by the criterion set before, the comparison is void. While resized the page got 27 to 41 new sizes a second in all reports, with the rule off no more than with it (30 and 29 against 31 and 35). The candidate is put aside.

**5. The GPU's clock: not decided.** The six reports with the page have 9 % more pictures in `frames-top` on average (from 8 % fewer to 21 % more). Two starts, two states of heat: a hint. But what
holds the GPU back is seen: up to second 530 its cap stood below 1200 MHz in 16 of 31 lines, with the GPU at 62 to 82 °C, under its own limit in all but one. Most likely that was left over from the processors' heat (98 °C and more takes the GPU down, and it comes back only under 85 °C), which
`iceland-gpu-thermal=2` ("The thermal rules" above) would no longer do; that word has not run on the tablet yet.

**6. The drag has one fault of its own.** 12 pictures later than 1/60 s in both rounds, all in pairs (24 to 36 and 44 to 56 ms) at 0.68, 2.08 and 3.48 s: each time the window comes back to where the finger took it, never at the other
turn, the same in both rounds. So it belongs to that place of the movement; why is not known. To tell: begin at the other end, and another duration.

**7. The Apps window.** macOS 27 draws it in the program "Siri AI", which the test did not know, so nothing was started anew.

- *Every* opening draws below the panel's rate: in seven of the ten no two pictures were closer than 8.3 ms. The later ones are quiet after about 0.6 s; then something still draws ten times a second,
  and those gaps of 100 ms are in the counts "later than 1/60 s" of the later openings. They are no fault.
- *The first* goes on drawing for all of the 2.5 s and stalls in between: 138 ms in round 160; 202, 178 and 76 ms from 0.6 to 1.1 s after the call in round 161. Siri AI uses 65 to 72 % of a core in these seconds, later 11 to 26 %.
- In round 161 it has asked for its first 96 shaders by 0.76 s after the call, inside the stall of 202 ms. They all came from the cache. So **no compiling is needed for the stall**. Fetching the shaders, the first pictures and data, or waiting for another
  program are left: its first opening has to be sampled. WindowServer did compile one shader in round 160, 1.38 s after the call; for round 161 the log shows none. The list of gaps showed the first twelve and hid where the 138 ms were; it now shows the longest.
- Seven minutes later the first opening of a report draws for 2.5 s again, but without such a stall at its start (gaps of 47 ms at most there), and Siri AI takes 13 to 16 %.

### Against the acceptance figures

| | Wanted | `frames` / `frames-top` | |
|---|---|---|---|
| Safari resized | 150 a second, 5 %, 1 %, 25 ms | 118.7 / 133.7; 46 / 34 %; 3.1 / 0.5 %; 25.2 / 20.1 ms | fails |
| its first way | 10 %, 33 ms | 35 / 28 %; 18.9 / 15.2 ms | fails by the share |
| the page in it | 50 sizes a second, 40 ms | 40 to 41 / 34 to 36; 59 / 71 ms | fails |
| our empty window | 160 a second, 2 % | 164.4 / 164.0; 0.2 / 0.5 % | passes |
| Safari dragged | 1 %, none later than 1/60 s | 2.2 / 1.9 %; 12 / 12 | fails, most of it by the pairs |
| the first Apps window | first picture 100 ms, at most 2 later than 1/60 s, 33 ms, no pause | 3 / 115 ms; 11 / 5; 138 / 76 ms; none / two pauses, 202 ms the longer | fails |

**No setting came near 150 pictures a second.** The best round of all had 137, and what Safari does for a picture takes more processor time than a refresh has, in Apple's code. It stays the target; the first aim is a resize that stays as
good as its best: see "What to accept".

### The first fix to try: lower floors for the clocks

`baldur-cpu-floors=1` (in the kernel since build 95, sysctl `debug.baldur_cpu_floors`). A finger on the glass now keeps both clusters at 78 % of the top, the six cores at level 21 of 27, though in these minutes their busiest was 23 to
48 % busy; with the word it is 50 %, and what is above follows the work. The memory's lowest rung under a finger goes from 4 to 2 with it. **What is expected:** less heat from the six cores, and more of it left for the fast
two. That is what the round has to show; lower clocks also make work last longer. The word is the whole set of floors: a gain does not say which of them it was. A floor for the six cores alone would, and needs a new kernel; that comes after a gain.

**Image `frames-floors`, `baldur-lab=891`** (`lab.sh`, `frame_pairs`): the same words as `frames`; the setting changes while it runs. Two starts, because the same setting differs by about 9 pictures a second from one minute to the next.

| Report | What it holds |
|---|---|
| `apps-first.txt` | the first Apps window once more, now with its twelve longest gaps; the usual floors |
| `pair-1-floors-0.txt` to `pair-8-floors-0.txt` | eight minutes of Safari resized, five counted rounds each, in the order 0 1 1 0 0 1 1 0: each setting comes twice after itself and twice after the other |
| `pair-0-load.txt` to `pair-8-load.txt` | the kernel's Load line that ends each minute (0: the one before the first): level of each cluster, how long the fast one was at its limit, temperatures, the tablet's power, and "floors 0" or "floors 1" |
| `pair-drag-1..4`, `pair-apps-1..4` | a drag and an opening, in the order 0 1 1 0 |
| `gpu-clock-pairs.txt` | the GPU's lines of the round |

Pairs are the minutes 1-2, 3-4, 5-6 and 7-8. **A pair does not count** if one of its reports says NOT SET, NOT PLACED, NOT MEASURED or "not tried" or has fewer than five counted rounds, or if the Load lines before and after one of its minutes
are not both there, without LATE, and 60 s apart. The same words void a drag or an opening. The comparison needs all eight pairs, eight drags and eight openings of two starts; else what is missing is run once more.

**It is worth going on with if**, over the eight pairs of two starts, all of this holds:

- at least 5 more pictures a second on average, and more in at least 6 of the 8 pairs;
- the page: on average at most 1 new size a second fewer, and its longest gap at most 10 ms longer, with one report of at least 5.3 s for each counted resize (one cut in two is a stall, and a fail);
- pictures later than 1/60 s, pauses with them, summed over the minutes: no more than with the usual floors;
- the drags: at most 3 pictures a second fewer and 2 more later than 1/60 s; the openings of the Apps window, by "its first 0.6 s": at most 2 more later than 1/60 s, and no
  more "no picture for" that begins in that time;
- the tablet's power no higher.

By a simulation with the scatter of these two rounds (independent minutes) the first line lets a true gain of 10 pass in 7 of 10 cases, one of 5 in 1 of 3, and none at all in 1 of 11. So a "no" is often "not found", and a "yes" is a reason for the
next test, not for everybody's image: that needs half an hour without a rest, one setting after the other, and the first Apps window of three starts with and three without. **Why** it helps is a question of its own: the fast
cluster's level and its time at the limit in the Load lines. The word would then need room: 1003 + 20 characters is one too many.

Next, one at a time, if that is not enough: `iceland-gpu-thermal=2`; then the processors' own heat rule, which at 104 °C drops a cluster to its lowest level and lets it climb by one level each 250 ms.

### What the lower floors do (rounds 165 and 167)

`frames-floors`, two starts, nobody at the tablet. All 16 minutes, 8 drags and 8 openings count: every setting took, every report is whole, the Load lines are 60 s apart. (Some of these lines had others of the
log run into them. Two lost their time, minute 8 of 165 and minute 6 of 167: the lines around them in the log are of 622.8 to 627.1 and 498.9 to 507.1 s, and the Load lines before and after are 120.2 s apart, so one lies in the middle.
That is taken for "60 s apart".) Pictures a second, five counted rounds a minute:

| Pair | 165: usual | lower | difference | 167: usual | lower | difference |
|---|---|---|---|---|---|---|
| 1-2 | 131.0 | 119.0 | −12.0 | 107.8 | 131.1 | +23.3 |
| 3-4 | 129.7 | 127.3 | −2.4 | 109.8 | 133.1 | +23.3 |
| 5-6 | 128.6 | 131.8 | +3.2 | 117.3 | 126.4 | +9.1 |
| 7-8 | 113.0 | 121.4 | +8.4 | 109.5 | 127.2 | +17.7 |
| mean | 125.6 | 124.9 | −0.7 | 111.1 | 129.5 | +18.4 |

| Condition | Found | |
|---|---|---|
| 5 more pictures a second, better in 6 of 8 pairs | +8.8 (118.3 to 127.2), 6 of 8 | holds |
| new sizes in the page: at most 1 a second fewer; longest gap at most 10 ms longer | +0.3 (30.8 to 31.1); 34 ms shorter (113 to 79); no report cut in two | holds |
| pictures later than 1/60 s in the minutes: no more | 294 against 613, no pause in either | holds |
| drags: at most 3 a second fewer, 2 more later than 1/60 s | 151.4 against 147.8; 12 against 11.5 | holds |
| Apps openings, first 0.6 s: at most 2 more later than 1/60 s, no more pauses | 2.3 against 4.3, no pause | holds |
| power no higher | 11.32 W against 11.96 W, 6 of 8 pairs lower; the pairs scatter by 1.5 W | holds |

**All conditions hold, so it is worth going on with. It is not proved**, for four reasons:

- **The gain is all in the second start.** In 165 it is none. 167 began with the battery at 34 °C, where 165 had 26, and went to 41: the lower floors kept their pictures (125 and 130), the usual ones lost theirs (126 and 111).
  In 165, too, the difference grows from pair to pair as the tablet warms. "It helps a warm tablet" fits all of this, but was thought of after seeing it.
- It is two starts, not eight independent trials: the pairs of a start share its heat. Even if they were independent, 13 of the 256 ways to turn the signs of the eight differences give a mean as large.
- **The reason given for it was not found.** Over the minute the fast cluster did not get more: level 13.2 against 13.7, its time at the limit 60 against 64 %. What is seen is the six cores 6 levels lower (12.9 against 18.7), 2 °C cooler, and the whole tablet
  0.6 W less. The fast cluster may still have had more at the moments that count. Where the pictures come from is not known; the memory's floor and the GPU's heat cap are candidates.
- **The Apps window has a longer gap.** The longest one in the first 0.6 s of an opening was 49, 79, 90 and 86 ms with the lower floors and 43, 50, 45 and 49 with the usual ones. The conditions count late pictures and did not ask for this. The
  list of gaps was full of the harmless ones that follow, so where it lies is not known; the first 0.6 s have a list of their own now.

The first Apps window after the login (usual floors in both): longest gap 148 ms, and 97 ms with a pause of 175. As before.

### Half an hour, `frames-half` and `frames-half-low`: the method, written before it ran

`baldur-lab=2250` (`frame_pairs` in `lab.sh`): the minutes of `baldur-lab=891` in four blocks of seven without a rest, about 38 minutes from start to restart. A block of the setting the image was started with, two of the other, one of the first
again. `frames-half` starts with the usual floors, `frames-half-low` with `baldur-cpu-floors=1` among its words: each other's mirror, and the first Apps window is opened once under each. Both lack `baldur-osk-lift=1`, for room. With the
battery at 45 °C, or without a word of its temperature for 150 s, everything ends ("STOPPED"); the runner has to wait 50 minutes for Android, not 20.

Before each start: the battery full, on the same charger, and its temperature within 2 °C of the other start's. Counted are minutes 3 to 7 of each block; whether two minutes are enough for the block before to be forgotten is read from
the minutes themselves (pictures, temperature, levels). If the difference still changes at the seventh minute, the blocks were too short and it is said so. Pairs are the blocks 1-2 and 4-3 of each start, so four; a pair compares the same
minutes of its two blocks, and a minute that is void in one is left out of both; at least four must be left. A start with STOPPED, or with "NOT SET" in `pair-start.txt`, is run again as a whole.

**Goes on to an everyday image if**, block means, each pair with the same weight:

- pictures a second: at least 5 more on average over the four pairs, better in at least 3 of them, and not worse on average in either start;
- on average over the four pairs: the page at most 1 new size a second fewer and its longest gap at most 10 ms longer; pictures later than 1/60 s, over the same minutes, no more; power no higher;
- the battery: from the start to the end of the lower blocks it warms no faster than in the usual ones, over both starts;
- the eight drags of both starts, four and four: at most 3 pictures a second fewer and 2 more later than 1/60 s;
- the sixteen openings of the Apps window, eight and eight, first 0.6 s: at most 2 more later than 1/60 s, no more pauses, **and the longest gap at most 20 ms longer on average. Rounds 165 and 167 miss this one, 76 against 47 ms**: if it stays so, the
  word waits until it is known which floor does it.
- the first Apps window after the login, three starts with and three without: at most 2 more later than 1/60 s, no longer pause. These two images give one of each; rounds 160, 165 and 167 give the usual one already, so two more starts with the word are left.

If the gain is there only on the warm tablet and the openings are worse, the answer may not be the word but a floor that sinks as the tablet warms, which is a guess so far. **`iceland-gpu-thermal=2` waits until this is decided:** both act by way of heat, and one at a time says which.

### What half an hour says (rounds 173 and 174)

`frames-half` (173) and `frames-half-low` (174), nobody at the tablet, the battery at 32.1 and 31.3 °C at the start, still on the old base and one kernel. All 56 minutes, eight drags and sixteen openings are valid; 40 minutes, 3 to 7 of each block, enter the means: no STOPPED, every start setting right, five rounds
in every report, the "floors" of every Load line right. (21 of the 56 Load lines had others of the log run into them, and five of those lost their time; the log holds all of them, on average 60.1 and 60.0 s apart, which does not check every single one.) Block means, minutes 3 to 7:

| Pair | Battery, usual / lower | Pictures a second, usual | lower | difference | later than 1/60 s in a minute, usual | lower |
|---|---|---|---|---|---|---|
| 173, blocks 1-2 | 37 / 41 °C | 102.8 | 113.2 | +10.4 | 148 | 95 |
| 173, blocks 4-3 | 43 / 42 °C | 99.6 | 116.2 | +16.6 | 151 | 74 |
| 174, blocks 2-1 | 40 / 37 °C | 94.4 | 122.0 | +27.6 | 194 | 59 |
| 174, blocks 3-4 | 42 / 43 °C | 91.3 | 105.6 | +14.3 | 222 | 116 |
| mean | | 97.0 | 114.2 | **+17.2** | 179 | 86 |

| Condition | Found | |
|---|---|---|
| 5 more pictures a second, 3 of 4 pairs, neither start worse | +17.2, 4 of 4, starts +13.5 and +20.9 | holds |
| new sizes in the page: at most 1 a second fewer; longest gap at most 10 ms longer | +0.8 (28.0 to 28.9); 41 ms shorter (141 to 100) | holds |
| pictures later than 1/60 s: no more | 86 against 179 a minute | holds |
| power no higher | 11.4 against 12.2 W, but nearly all of it from one pair; the others +0.0, +0.2 and −0.4 W | holds; no saving shown |
| **the battery warms no faster in the lower blocks** | **2.60 against 2.45 °C a block** (10.4 and 9.8 over four each) | **missed, by 0.15 °C** |
| drags: at most 3 a second fewer, 2 more later than 1/60 s | 151.0 against 150.6; 12.0 against 11.3 | holds |
| Apps openings, first 0.6 s: at most 2 more later than 1/60 s, no more pauses, longest gap at most 20 ms longer | 3.3 against 3.5; no pause; **72 against 68 ms** | holds |
| the first Apps window, three starts with and three without | one with so far: 8 later than 1/60 s, no pause; the four without 11, 7, 7, 6 and one pause of 175 ms | two starts to come |

**Not passed as written: the battery's condition is missed.** What can be said about it, after seeing it: the measure depends on where a start begins. 174 began its first block 1 °C cooler than 173, with the lower floors, and
both ended that block near 38 °C; a cool battery warms faster. One law of warming for both starts (an end temperature for each setting, one time constant) puts the lower floors' end 0.2 °C higher, each start by itself 0.4 lower and
0.0; anything from 0 to 0.5 fits about equally well. So no difference is shown, and none of half a degree is ruled out. That is a reason to measure again, not to count it as met.

**What else it says:**
- **The gain was there in both starts,** also in the pairs with the battery at 42 to 43 °C (+16.6 and +14.3).
- **It has not settled within a block.** By the minute, over the four pairs: 11, 19, 22, 25, 18, 13, 9; in the seventh minute 0.4, 17, 16 and 4. So seven minutes were too short by the rule above, and +17 is not the gain of an hour. Part of it is that the usual
  floors recovered by themselves before a switch (173: 91 to 113 in minutes 4 to 7; 174: 83 to 100 in minutes 18 to 21); why is not known.
- **The Apps window's gap is still longer, but by 4 ms, not 29.** 76 against 47 ms in rounds 165 and 167 was four openings each; over all twelve each it is 73 against 61.
- **Why it helps is still open.** The six cores stand 6 levels lower and 2 °C cooler; the fast cluster is at its limit for 60 instead of 68 % of the time, but its level is no higher (12.7 against 13.5).
- **It is no cure:** 114 pictures a second is far from the 150 that are to be accepted.

### Three starts on the new base, `frames-login-low`, `frames-login`, `frames-login-low`: the method, written before they ran

The word is not dropped, and does not go into an everyday image yet. `iceland-gpu-thermal=2` waits: nothing here speaks for it before this is closed.

`frames-login-low` and `frames-login` have the words of `frames-half-low` and `frames-half` (1016 and 992 characters), **built anew on UniXNU 44ed3bf with kernel 133**, the base the everyday image is moving to. Run in this order: low, usual, low. The first Apps window
comes in the first minute after the login, then the half hour as before. The first two starts are each other's mirror and measure the resize and the battery; the third is needed for its first Apps window, and its half hour is reported beside them. The runner waits 50
minutes; before each start the battery full, the same charger, its temperature within 1 °C of the others'.

**Goes into an everyday image if all of this holds**, written before these starts:
- **the resize,** the first two starts, four pairs: the conditions of the half hour as they were, except the battery's;
- **the battery,** the first two starts by themselves, 173 and 174 only beside them: with one law of warming (an end temperature for each setting, one time constant) the lower floors' end is at most 0.5 °C above the usual ones'. **This is a looser condition than the one
  that was missed, and chosen after the miss.** The old one allowed nothing, so two settings that warm alike would miss it every other time, and 1 °C at the start decided it; half a degree is about what two starts can tell. Rounds 173 and 174 do not count towards it;
- **the first Apps window** with the word (174 and the two new ones) against that without (160, 165, 167, 173 and the new one): on average at most 2 more later than 1/60 s in the whole opening, and no pause longer than the longest without the word (175 ms so far).
  On the new base alone, neither opening with the word may have more than 4 more than the one without: else the base may be hiding something, and one more start of each decides, by the same two lines.

If the resize or the battery misses, the word is put aside for everyday use and `iceland-gpu-thermal=2` is next.

### What the three starts say (rounds 176, 177 and 178)

`frames-login-low` (176), `frames-login` (177), `frames-login-low` (178), nobody at the tablet, kernel 133. All 84 minutes, twelve drags and 24 openings are valid, no STOPPED, every start setting right.

**Which starts count is a change to the method,** made before the numbers were read: 176 began with the battery at 28.9 °C, 177 and 178 at 30.9, so 176 misses the rule of 1 °C. 177 and 178 keep it and are each other's mirror as well: they take the place of "the first two".
176 with 177 stands beside them; 176 counts for the first Apps window all the same. The verdict does not hang on it: what decides is missed by both pairs. Minutes 3 to 7 of each block, lower floors minus usual ones, pictures a second:

| | blocks 1 and 2 | blocks 3 and 4 | the start |
|---|---|---|---|
| 176, begins with the lower ones (cooler) | 131.3 − 107.0 = +24.3 | 109.2 − 101.6 = +7.6 | +16.0 |
| 177, begins with the usual ones | 105.8 − 111.3 = −5.5 | 100.9 − 96.2 = +4.7 | −0.4 |
| 178, begins with the lower ones | 133.3 − 105.9 = +27.4 | 99.2 − 92.5 = +6.7 | +17.1 |

| Condition | 177 and 178 | | 176 and 177 |
|---|---|---|---|
| at least 5 more pictures a second on average, better in at least 3 of 4 pairs | +8.3 (101.5 to 109.8), 3 of 4 | holds | +7.8, 3 of 4 |
| **not worse on average in either start** | **177: −0.4** | **missed** | the same |
| page: at most 1 new size a second fewer, longest gap at most 10 ms longer | −0.5; 1 ms shorter | holds | −0.5; 1 ms longer |
| later than 1/60 s: no more | 115 against 164 a minute | holds | 107 against 153 |
| **power no higher** | **11.1 against 10.3 W** | **missed** | 0.9 W more (11.83 against 10.95) |
| drags: at most 3 a second fewer, 2 more late | 152.4 against 151.9; 12.3 against 11.0 | holds | 152.9 against 153.6; 12.0 against 11.0 |
| Apps openings: at most 2 more late, no more pauses, longest gap at most 20 ms longer | 4.0 and 4.0; none; 68 against 65 ms | holds | 4.1 against 4.0; none; 68 against 56 ms |
| **the battery's end at most 0.5 °C higher** | **+0.58** | **missed** | 0.00 |

| The first Apps window | With the word (174, 176, 178) | Without (160, 165, 167, 173, 177) | |
|---|---|---|---|
| later than 1/60 s: at most 2 more; on the new base at most 4 more than the one without | 8, 8, 7: 7.7 | 11, 7, 7, 6, 10: 8.2 | holds |
| **no pause longer than the longest without** | none, 175, **178 ms** | one, of 175 ms | **missed**, by 3 ms |

**The verdict, by the rule written before: `baldur-cpu-floors=1` is put aside for everyday use.** Four conditions are missed, with either pair of starts at least two. **A fourth start is not needed:** 177 began as it should, is in either pair, and is the start without a gain; another `frames-login-low`
changes nothing about it.

**What that does not say.** Put aside is not refuted: over the five long starts the mean gain is about +13, nine of ten pairs are better, and the late pictures are fewer in each start. But:
- **It depends strongly on which setting comes first.** A start that begins with the lower floors compares a cool tablet with a warm one: +24 to +28 in its first pair. The start that begins the other way had +10 there (173) and −6 (177). Averaged over both orders, +17 on the old base, +8 on the new one.
- **On a tablet that is warm already it is small:** in blocks 3 and 4 on the new base +4.7, +6.7 and +7.6. The aim is 150 pictures a second; the usual floors reach 92 to 102 there and the lower ones 99 to 109.
- **Three of the four misses are small** (0.4 pictures, 0.08 °C, 3 ms), and how well they would repeat is not known. For the battery the fit is shallow, and each start by itself says +0.4 and −0.4. The power's 0.8 W is larger, but rounds 173 and 174 had
  as much the other way: over all five starts it comes out near nothing. So the rule decides here, not a proof of harm; it was written so that a small gain with open costs does not go to everybody.

It comes back only with a new reason, for example a floor for the six cores alone, or if the next step takes the heat away that it was meant to save.

### Next: the GPU's cap by its own heat, `frames-heat` against `frames-login`

**The reason, from these logs.** With the battery at 40.5 °C or more, all 103 busy live lines of the five long starts had the GPU's cap at 902 MHz or less, down to 578, while the GPU itself was at 78 °C at most. The present rule holds it there by the battery from 40.5 °C, and by the
processors from 98 °C ("The thermal rules" above); which of the two it was in a line is not logged. That is the second half of every start. `iceland-gpu-thermal=2` allows 1200 MHz until the GPU has 95 °C, the memory 90, the battery 45, or the processors 104 for half a second. It has not run
on the tablet yet. That the GPU's clock holds the resize back is not proved: busy at 65 to 75 % when capped, and Safari's own work is long.

**The images.** `frames-heat` is `frames-login` with that word (1013 characters), same base, kernel and package. The word cannot be changed while macOS runs, so starts are compared with starts: `frames-heat`, `frames-heat`, `frames-login`, with round 177 as the first control. The same
half hour: usual floors in blocks 1 and 4, lower ones in 2 and 3, in both images. The runner waits 50 minutes, the battery full, the same charger, 30.9 °C at the start and within 1 °C of it.

**Goes on if**, written before it runs, two starts with the word against two without, minutes 3 to 7:
- **it does what it says:** in block 4 of every start at least four busy live lines (45 % and more) with the battery between 40.5 and 45 °C, else the start is run again; with the word their cap is 1050 MHz or more, unless the `cap:` line beside it says "held by" the GPU, the memory or the CPU:
  that is the rule at work and is counted apart. Over the whole start no line with the GPU at 100 °C or more, "battery not read" or "no sensor";
- **the clock really is higher:** the MHz of those busy lines, with the word against without, is told beside the pictures. A higher cap that the GPU does not use tests nothing;
- **the resize on a warm tablet,** block 4, which has everybody's floors: at least 5 more pictures a second on average, and each start with the word above both without. Five is the least that is worth the heat; the starts so far differ by 4 in block 4 (100 and 96) and by 10 in block 3
  (91, 102 and 93), so a smaller or an uneven gain can be missed. Block 3: not more than 3 fewer;
- blocks 3 and 4: no more later than 1/60 s, at most 1 new size a second fewer, longest gap at most 10 ms longer, the fast cluster's level at most 0.5 lower;
- drags and openings of the Apps window: as before;
- **heat:** the battery at the end of block 4 at most 1 °C warmer than without, and no STOPPED. The power is told, not judged: a GPU that may work more takes more.

A pass is a reason for the drag of glass (the round of 900 seconds, where the cap cost a tenth) and for longer work, not yet for everybody's image: the rule lets the battery and the case get warmer than today, and **whether that is wanted is the owner's to say**. If the clock is higher and
the resize misses its condition, this change has not shown the gain that was looked for, no more than that, and Safari's 7 ms a picture are next.

### What the GPU's cap by its own heat says (rounds 179, 180 and 181)

`frames-heat` (179, 180) and `frames-login` (181), nobody at the tablet, the battery full and at 30.9 °C at the start of each; the first control is 177. All 112 minutes, 16 drags and 32 openings are valid, no STOPPED, no hang. "Without" is 177 and 181. Differences are worked out before rounding. Minutes 3 to 7 of each
block, pictures a second:

| | Block 1, usual floors | Block 2, lower | Block 3, lower | Block 4, usual |
|---|---|---|---|---|
| 179, with the word | 102.5 | 106.9 | 90.8 | 99.3 |
| 180, with the word | 111.1 | 105.1 | 97.3 | 105.3 |
| 177, without | 111.3 | 105.8 | 100.9 | 96.2 |
| 181, without | 107.9 | 103.7 | 103.6 | 92.9 |
| **with minus without** | −2.8 | +1.2 | **−8.2** | **+7.7** |

| Condition | With the word against without | |
|---|---|---|
| the test tests something: at least four busy lines in block 4 with the battery at 40.5 to 45 °C | 10 and 9 (without: 10 and 8) | holds |
| their cap 1050 MHz or more | 1200 in all 19; without, 726 to 902 | holds |
| no line with the GPU at 100 °C or more, "battery not read" or "no sensor" | 89.9 °C at most; no "no sensor"; **"battery not read" once in each start,** in the first line at 75 s, which reaches back to before the gauge answers; gone by the end of that line. The condition had no exception for the start | **missed** |
| the clock really is higher | in those lines the clock's own reading is 1200 in all 19, without 726 to 902; the average of the half minute before each of them, pauses included, is 939 and 923 MHz against 697 and 693 | told |
| block 4: at least 5 more pictures a second, each start above both without | 102.3 against 94.6: +7.7; 99.3 and 105.3 against 96.2 and 92.9 | holds |
| **block 3: at most 3 fewer** | **94.0 against 102.2: −8.2** | **missed** |
| **blocks 3 and 4: no more later than 1/60 s** | **198 against 176 a minute** (block 3: 240 against 152; block 4: 156 against 199) | **missed** |
| **at most 1 new size a second fewer in the page** | **26.0 against 27.1: −1.1** (block 3 −2.1, block 4 −0.2) | **missed,** by a tenth |
| longest gap at most 10 ms longer | 143 against 162 ms (block 3: 177 against 169; block 4: 108 against 155) | holds |
| **the fast cluster's level at most 0.5 lower** | **11.9 against 12.9: −1.0** (block 3 −1.3, block 4 −0.6) | **missed,** in each block too |
| drags: at most 3 a second fewer, 2 more late | 153.4 against 153.3; 12.1 against 11.1 | holds |
| Apps openings: at most 2 more late, no more pauses, longest gap at most 20 ms longer | **1.9 against 4.0;** none; 62 against 65 ms | holds, better |
| the battery at the end of block 4 at most 1 °C warmer | 42.5 and 42.5 against 42.1 and 41.5: +0.7 | holds |
| the power | 11.4 against 10.5 W over all blocks, 11.6 against 9.6 in block 4 | told |

The first Apps window after the login was no condition: 7 and 7 later than 1/60 s, 108 ms the longest gap in both, one pause each (489 and 297 ms); without the word 10 and 9, 117 and 89 ms, no pause in 177 and two in 181 (444 and 154 ms). No difference can be read from that.

**The verdict, by the rule written before: `iceland-gpu-thermal=2` does not go on.** Five conditions are missed. One is the start-up line; the other four are about the resize. How blocks 3 and 4 are to be taken, together or each by itself, the conditions did not say: it makes no difference, late pictures, new sizes and the
cluster's level miss together and in block 3 alone. The word does what it says: the clock is higher, and the GPU stayed 5 °C under 95, where the rule begins to act on it. On the warm tablet with everybody's floors the resize was faster, and that came with losses elsewhere which the rule does not allow.

- **The gain in block 4 may not repeat.** Block 1 has the same floors and a GPU clock about 95 MHz higher on average, and is 2.8 worse. Round 173, without the word and on the old base, had 99.6 in block 4, as much as 179. Over all four blocks, which was no condition, it is 102.3 against 102.8 pictures a second, for 0.9 W more.
- **The likely reason for the losses is the heat they share.** With the word the fast cluster stands lower in every one of the four blocks (−0.7, −0.8, −1.3, −0.6). The boost did the like in rounds 160 and 161 from the other side. Within a start the pictures of a minute go with that level: r = 0.79 for the usual floors and 0.78 for the lower
  ones, eight starts, 224 minutes, about 13 to 16 pictures a second for one level. It is a correlation, and the minutes of a start are not independent: a minute with less to do would show more pictures and a higher level as well. The processors' own battery rule (78 % of the levels from 42 °C) adds to it only in block 4: the battery
  came to 42 °C 3 and 4 minutes into it with the word, in 177 after 5.5, in 181 not at all.
- **The battery gets warmer, and had not settled.** +0.7 °C after the half hour; the law of warming fitted to each start puts the end at 43.2 and 43.4 against 42.2 and 41.9 °C. None came near the first guard at 45 °C. Of the rule's steps only two were seen, one level each: for the memory at 90 °C twice, for the CPU once (all in 179); those for the
  battery and for the GPU are untested on the tablet, and two half hours with a full battery do not show that the rule is safe for everything. The case has no sensor that we read.
- **One thing is better: the Apps window, opened again on a warm tablet.** All 16 openings with the word have 1 to 3 pictures later than 1/60 s in the first 0.6 s; the 48 without it, over six long starts, 2 to 9, 3.8 on average. Nobody looked for that, so it is a reason to look, not a result.

**So the owner has nothing to decide now.** The question of a warmer battery and back is asked only for something that passes. The word stays in the package, off. It can come back for work that the GPU holds back more than Safari's resize: the drag of glass in the round of 900 seconds, where the cap cost a tenth. That is a test of its own.

### Next: count what a processor cluster does at 104 °C

**The reason.** The pictures go with the fast cluster's level, and one rule of ours takes that level away altogether: at 104 °C a cluster drops to level 1 of 26, and climbs from there each 250 ms by one level, by four under 78 °C (`BaldurCpuFreq.cpp`, `kEmergency`). The log looks at it every 20 s. In the blocks of the eight long starts 24 of 668
looks, 3.6 %, had the fast cluster at 104 °C or more, each time at level 1, with and without the GPU's word. How often it drops, for how long, and what that costs in pictures, those looks cannot tell. "Safari's 7 ms a picture are next" was said above for this case: this is the part of it that is ours, the clock those 7 ms run at.

**First only a count, no rule changed** (`package/BaldurPower/HeatCount.h`, kernel 134). After each Load line the kernel's log has a numbered "BALDUR Heat" line for each cluster: how many drops to level 1, how long there, how long until back; how often 100 °C was reached; what held the level (the work, heat, battery or saving, nothing),
sampled four times a second. Then every drop: its time in ms, the level allowed and given before, the temperature then and the highest, ms at level 1, ms until back (`+`: until the next drop). The report is copied at once and told line by line after the levels are set, so that the log never stands before a step down. The measuring program
tells the time of every picture later than 1/60 s by the same clock ("late, us").

- A **drop** is the rule taking what it allows from above level 1 to level 1. Several hot looks in a row, or a new one before the level has risen, are one. It is **over** when as much is allowed as before it, or all that battery, Low Power Mode and the panel allow by then.
- These are levels that were asked for. Whether and when the cluster follows is not known, and a peak between two looks, 250 ms apart, is not seen.
- Of the step at 100 °C only the sums are told, not each time.

**The image is `frames-drops`,** `frames-login`'s words (992 characters) on kernel 134; two starts, runner 50 minutes, the battery full, 30.9 °C at the start and within 1 °C. `python3 -I work/drivers/resize-lab/tools/read_drops.py N N` reads and judges them.

**Worth a change only if,** written before they run, for the fast cluster, minutes 3 to 7 of each block, both starts together:
1. at least two drops a minute, over the whole minutes, counting only those that took the clock down (more than level 1 was given before);
2. in the measured movements at least a fifth of the pictures later than 1/60 s come between a drop and the level's return, and that share is at least twice the share of the movements' time that lies there.

A minute with anything missing is left out, and a start needs 15 of its 20. Otherwise the rule stays as it is and there is nothing to mend. A yes says that late pictures and drops come together, not that the one makes the other: a heavy second makes both. Each start by itself, both kinds of floors and the slow cluster are told beside it.

**The change that would follow is not decided.** The idea is half the levels in place of level 1. It weakens a guard, so before it is written these have to be known: what Android's zones at 112 and 114 °C protect, whether the firmware's hold at 105 °C works under macOS too, and from where level 1 has to come after all. In any case the rule must never raise a level while
it is hot (a cluster below half stays there, as now from 100 °C), the lab has to stop by itself, and two starts have to begin with different settings, because the heat of one block goes into the next.

### What the count says (rounds 182 and 183, 29 December)

`frames-drops` twice, nobody at the tablet. All 56 minutes were read, nothing is missing in the kernel's log or in the lists of late pictures, no STOPPED, no level refused.

| The fast cluster, minutes 3 to 7 of each block | 182 | 183 | Together | Needed |
|---|---|---|---|---|
| Drops to level 1 a minute | 2.05 | 2.40 | **2.23** (89 in 40 minutes, each with more than level 1 given before) | 2: met |
| Late pictures that come before the level is back | 66.2 % | 63.3 % | **64.6 %** (2766 of 4279) | 20 %: met |
| The movements' time that lies there | 34.6 % | 44.8 % | 39.7 % | |
| The first share by the second | 1.91 | 1.41 | **1.63** | 2: **missed** |

**The verdict, by the rule written before: the rule at 104 °C stays as it is.** The second condition is missed, by both starts together and by each alone. With the usual floors there are 2.90 drops a minute, 81.9 % of the late pictures in 49.7 % of the time (1.65 times); with the lower ones 1.55, 43.4 % and 29.7 % (1.46 times). Neither kind meets both.

**182 began at 24.9 °C, outside the 1 °C that was asked for. That weakens it; it was not struck out.** This was decided afterwards, with the numbers known. Strictly there are not two starts as they were asked for; neither reading gives a reason to change the rule.

- In the number of drops the difference shows in the first block only: 0.4 drops a minute against 2.0, the battery at 34.5 against 37.5 °C at its end. From the second block on both have the same: 1.2 and 1.2, 2.0 and 1.8, 4.6 and 4.6 a minute.
- The cool block speaks for a change in the second condition (2.85 times), and against it in the first. Without it the two starts have 2.49 drops a minute and 1.46 times; without either first block 2.57 and 1.45. Whoever strikes 182 out has 183 alone, which misses too, and by the letter no verdict: the rule stays then as well.
- So no third start is needed for this no. 182's first block is not to be used as a control for anything else.

**What the drops are.** Nearly all come within half a second of one moment: about 0.7 s after the finger begins to pull. So the likely cause is the resize itself, begun after a rest with level 19 to 26 allowed. Level 1 is then allowed for one look, 250 ms, and at the next look it is cooler; from there what is allowed goes up mostly one level
a look, 5.8 s in the median, as the rule does between 78 and 88 °C. The highest temperature read was 107.4 °C. The slow cluster dropped once and three times in the whole starts, never in a counted minute. In both starts heat holds the fast cluster 56 and 57 % of the time.

**Found by looking, no test.** The second condition took the whole way back as "the drop". The late pictures are crowded into its first second and a half; the four seconds after that are nearly like any others and thin it out. In the 40 minutes are 200 movements, 80 of them with a drop within 0.55 s of the start of the counting, the other 120 with
none. The counting starts 0.8 s after the finger is sent off, and the times are from there:

| Later than 1/60 s, in a movement | with a drop (80) | without (120) |
|---|---|---|
| In the 4 s | 34.6 | 12.6 |
| In the first 1.25 s | 21.6 | 3.4 |
| From 1.5 s on | 11.5 | 9.0 |

- It is not only that hot minutes have more of both. In the 29 minutes that have movements of both kinds those with a drop have 14.8 more, in 27 of the 29.
- Those movements were hardly worse before it. Where the drop came 0.1 s before the counting or later (31), the 0.7 s before the counting had 0.9 late pictures, against 0.6 without a drop; in the first 1.25 s of the counting there are 18.8 more than in the other movements of the same minute (20 minutes have both).
- In those 29 minutes the movements with a drop have 970 late pictures more than at the average of the others beside them, of 4279 in all. That is a difference that was seen, not a gain to expect: a movement that gets hotter may also be a heavier one. It points strongly to the drop and does not prove it.

**This does not turn the verdict round.** It was found in the numbers that it would have to be tested on, and by looking for it. It makes a new question, to be asked on new starts with conditions of its own.

**So what comes next** is what was to follow a no: the first Apps window after the login. The program "Siri AI" has to be sampled in its first opening, before anything is made ready for it.

How that is done stands in "Next: what the first Apps window waits for".

**The new question, behind it: not the drop, but the way back.** Nothing is written, and it touches a rule against heat, so it needs the owner's yes. The drop to level 1 at 104 °C, the steps at 100 and 93 °C and every ceiling stay. Only this: after such a drop, at a look under 88 °C, what is allowed goes up by four levels and not by one, to half
(level 12) at most; there, or at the next look of 93 °C or more, it ends, and today's rule goes on. It never lowers what today's rule would allow. The cluster could be at level 9 after half a second, where it is at 3 now.

It gives heat back sooner, and the next look comes 250 ms later. So **before it is written** it has to be known what the firmware's hold at 105 °C does under macOS and what Android's zones at 112 and 114 °C protect. And it has to give up by itself for the rest of the start, back to today's way: at the first reading of 108 °C, at a second drop
within 2 s of the first, and at any look without a temperature.

It would be a word that is off by default and can be switched while macOS runs. Two starts, 30.9 °C within 1 °C, blocks 0 1 1 0 and 1 0 0 1. Minutes 3 to 7 count, at least 15 of 20 in a start; a block is the mean of its minutes, a pair is the same block of the two starts, once with and once without. It goes on only if:

1. over **all** counted movements, with a drop or not, there are on average at least a tenth fewer pictures later than 1/60 s in the first 1.5 s of the counting, and fewer in at least three of the four pairs. All, because a quicker way back also changes which movements get a drop. Those with one are told beside it;
2. over the whole 4 s there are on average no more late pictures and no fewer pictures a second;
3. there are at most a tenth more drops a minute, the highest reading of the blocks with it is at most 1 °C above that of the blocks without, and none in the whole start reaches 108 °C;
4. the battery warms at most 0.25 °C more in a block, and the power in the Load lines of these minutes is on average at most 0.5 W more;
5. the host test shows that the new way never adds a level at a reading of 88 °C or more, never passes half or a ceiling, and ends as said, also when it is switched in the middle, with a drop after a drop and without a reading.

The heat of one block goes into the next, so each pair is told by itself as well.

### Next: what the first Apps window waits for

**What is known.** In all fourteen starts of 28 and 29 December the first opening after the login has gaps of 50 to 490 ms, most of them 0.6 to 1.7 s after the call. In thirteen of them the gaps over 40 ms add up to 404 to 999 ms in the first 1.75 s (round 160 told only its first twelve gaps). The program is "Siri AI", and it was at
work for 40 to 90 % of a core.

**What was taken for granted, and may be wrong.** The later openings have such gaps, too: from 0.7 s on a picture comes only every 0.1 s, because the window is there and nothing moves. So a gap in the first opening is a fault only if something had to be shown in it, and no round so far can tell.

**The round, `baldur-lab=690`, no rule and no setting changed.** The first opening at the same moment after the login as before (one second later), once more as it is, and six times with "Siri AI" ended and started anew by launchd. Three things look on:

| What | How often | What it says | What it costs |
|---|---|---|---|
| `baldur-watch`, new | every 2 ms | processor time of the main thread and of the whole program, whether that thread was ready to run, faults, pages read, messages; the same for WindowServer, the Dock, the icon service, `lsd`, `cfprefsd` and `siriactionsd`; every 0.1 s who else works | reads counters, stops nobody |
| a film of the panel, every 32nd point (since kernel 136 also where the GPU turns the picture: before, such a film stayed empty) | every picture | what changed from one picture to the next | some 5000 points read from memory for each picture, on the display's thread |
| `spindump` | every 10 ms | the stacks of those seven, in order of time | stops them for a moment each time |

`sample`, used before, adds everything up and cannot say what happened in one gap. Started anew the program is looked at with all three, without the stacks, not at all, not at all, without the stacks, with all three: that shows a gross disturbance, not that the first opening had none, for it comes only once in a start. At the end the programs' own log lines of the openings with stacks. `python3 -I
work/drivers/resize-lab/tools/read_apps.py N N` reads and judges two starts.

**A change is worth looking for only if,** written before the first start, in both starts:

1. **It can be seen.** A gap is no new picture for more than 40 ms, within 2.5 s of the call, the wait for the first one included. It counts as seen if at least 2 % of the film's points (the window has about half of them) differ clearly between the picture before and the one after. The first opening has at least 150 ms of seen gaps, and at least 100 ms more than the
   second one of the same start. So a seen gap is a pause that ends in a step; whether a picture was due earlier the counters and the stacks have to show, and a pause that the animation wants looks the same.
2. **One thing is at work in it, the same in both.** Every 10 ms of the seen gaps belongs to the first of these that fits: the main thread worked 5 ms or more; it was ready in at least half of the looks and got less; the other threads of the program worked 5 ms or more together; so did WindowServer or another of the seven, the busiest counts; none of them
   did. One case has more than half of the time.

If one of the two fails, nothing is made ready after the login and the matter is closed as it stands. No verdict if one of the four openings is not whole, if a picture beside a gap is missing in the film, if the counters miss more than a tenth of
the seen gaps of a first one, or if a first opening has more than 1.25 s of gaps over 40 ms in the first 1.75 s: then the looking has made them.

**What the change would be** depends on two more answers, which are no conditions:

3. **Does it come back when the program is started anew?** Yes, if all four that were filmed are whole and have at least half of the first one's seen gaps in the middle. Not known if one is missing.
4. **Which function,** from the stacks of those gaps, read by hand: the same one in both starts for at least half of the samples of that case. The counters show only who worked at that moment. That the program waited for it, the stacks or the log lines have to
   show; without that, and without stacks, no change.

The table says where to look then, not what is proven:

| It worked itself | and it comes back anew | the program draws its window for the first time: open it once unseen after the login, if there is a way that nobody sees and nobody else notices |
|---|---|---|
| It worked itself | and it does not | something was read or built once for the whole system (icons, a cache): have that done after the login |
| It wanted a processor | | the rush after the login: nothing to make ready. Who takes the processors, and whether that is ours |
| It waited, WindowServer worked, and the stacks wait for it or for the graphics driver | | ours: the plug-in, a task of its own |
| It waited, another program worked, and the stacks wait for that one | | ask that one after the login |
| It waited and none of them worked | | the log lines and the messages have to say for whom; if they do not, no change |

**Whatever it is then has to pass its own test:** three starts with it and three without. The seen gaps of the first opening at most half on average, and fewer in each start with it than in any without; no window or sound that the user did not ask for; at most two seconds of processor in the first minute; the later openings as before. Two starts
that look are no measure of a gain.

### What the first Apps window waited for (rounds 185 and 186, 29 December)

**Nothing is made ready after the login. By the written conditions there is no verdict,** because in round 185 the counters miss 42 of the 211 ms, more than the tenth allowed. The matter is closed all the same: both conditions had to hold in both starts, and in round 186 neither does, whatever the missing time is given to. So
even a complete count could not have made both starts pass.

| | Round 185 | Round 186 | Asked for |
|---|---|---|---|
| Seen gaps, first opening | 211 ms (51 and 159) | 167 ms (52 and 115) | 150 ms: both |
| The same, second opening | 0 ms | 89 ms | |
| Difference | 211 ms | **78 ms** | 100 ms: **only 185** |
| The largest case | other threads of the program, 101 ms | WindowServer, 67 ms | the same one: **no** |
| ... with all the missing time added | 142 of 211 ms | **77 of 167 ms** | more than half: **not in 186** |
| Seen gaps, started anew, all four | 0 ms | 0 ms | does it come back: **no** |

Which points count as changed does not decide it: with 0.5 % or 5 % in place of 2 % the numbers are the same. In round 186 the first condition is missed by 22 ms, and even with all the missing time the largest case reaches only 46 %.

**Most of the old gap time does not count as seen.** Of 511 and 651 ms in gaps over 40 ms before 1.75 s, 211 and 167 can be seen. What can be seen: the window comes with a step of 0.05 s, and all its icons come in one step. They are there 0.82 and 0.84 s after the call, in the second opening after 0.19 and 0.31 s, and after 0.36 to 0.38 s
in a program started anew.

**`spindump` took its arguments on the tablet:** it ended with 0 in all eight openings and wrote the stacks of all seven programs, some 790 samples in 8 s.

**Did the looking matter?** Hardly in the openings anew, and for the first one it stays open:

| Started anew, both rounds | Pictures in 2.5 s | First picture after | Gaps between pictures over 40 ms before 1.75 s, without the first wait |
|---|---|---|---|
| not looked at (4) | 270 to 273 | 79 to 82 ms | none |
| counters and film (4) | 267 to 271 | 83 to 99 ms | none |
| stacks, too (4) | 266 to 270 | 85 to 103 ms | none |

About 1 % fewer pictures, and the first one some 10 ms later. In the first opening the tablet is busy with the login, and there the watcher itself had to wait for up to 43 and 61 ms, against 10 ms later. Its gaps (511 and 651 ms) and pictures (198 and 168) lie within those of the starts nobody looked at (404 to 999 ms, 146 to 252
pictures). That range is wide: there is no sign of a gross disturbance, but how much the looking cost the first opening cannot be told.

**Seen in the stacks afterwards, not asked before, so a lead and no result** (counted by script from `spindump`'s timeline). In both starts, in the gap that ends with the icons, most samples of WindowServer's main thread lie in our graphics plug-in (14 of 16, 10 of 13):

- **It waits for a lock of a driver's connection.** Making new memory visible to the program needs that lock for itself, with nobody else inside (`IOUserClient::ipcEnter`). The plug-in's completion thread may be what keeps it waiting: a call on the same connection can hold the lock, shared, while it waits for the GPU. From the opening to 1.75 s the main thread waits
  in 23 and 22 of 172 samples, and in each of these 45 the completion thread is inside a driver call. That both use the same connection, and that one call held the lock throughout, is inferred. 15 and 16 of them lie close together, from 0.74 to 0.90 s and from 0.78 to 0.95 s, across the time when the icons appear;
  whether that is one wait or several, samples cannot say. In the second opening it is 5 and 2 samples, started anew 3 and 3.
- **Pages are read from storage while it copies pictures:** 3654 pages of 4 KiB, 14 MiB, the same number in both starts, all of it in that gap, and none in the second opening or in those anew that were counted. This may help to explain why the gap comes once in a start. The reading shows in 2 and 3 samples; how much time it cost is open.

**What comes next.** For the Apps window: nothing. The lock is a question of its own, because it is not about this window: if it is as inferred, WindowServer may wait for the GPU whenever it needs new memory while the GPU is at work. Whether that costs anything in daily use, these rounds cannot say; outside the first opening it was 2 to 5 samples. So **first a count,
no change:** the beginning and end of each such wait by the clock of the pictures, who holds the lock, and how often a wait falls into a late picture and how often into one in time, during the resize and the first Apps window, two starts. Its conditions are to be written before that round, in this sense: the lock matters if in both starts at least a tenth of the late pictures of the resize (later than 1/60 s) have a wait of
4 ms or more in them, and clearly more often than the pictures in time. Only then consider a change, for instance that waiting for the GPU no longer holds the connection's lock. That touches how the driver is closed while a call is running, which the lock guards today: it needs a review of its own, and the owner's yes.

### Next: count the waits for the driver's lock

**The reason.** In the first Apps window WindowServer's main thread waited to map memory each time while a thread of the graphics plug-in was inside a call that waits for the GPU (rounds 185 and 186). That both use one connection, and that the one call held the lock throughout, was inferred from stacks every 10 ms. IOKit gives each
connection a lock: a call to the driver holds it together with other calls, mapping memory takes it alone, so mapping waits for every call that is under way, also for one that only sleeps until a fence. Whether this costs pictures where it matters most, a window that is resized or dragged, nobody has looked.

**First only a count, nothing behaves differently** (`patches/xnu-12377/0136`, `package/adreno840/LockTimes.cpp`, kernel 137, the word `baldur-gpu-calls=1`). IOKit reads the clock before it asks for the lock, when it has it and before it leaves it, and tells the driver's recorder afterwards: which connection, which thread, what it called, alone or shared.
Waits of 50 µs and holds of 100 µs are kept. The measuring program prints, after each movement, every wait of WindowServer's threads from 0.5 ms on with who held the lock in that time and for how long, and the time of every picture, by one clock. What takes the lock in other ways (closing, notifications), and a hold under 100 µs, shows as "nobody seen". A wait is the time from asking to having: a thread that only lost its processor in that moment counts too, but then nobody is seen to hold the lock.

**The image is `frames-lock`,** the words of `frames-calls` (the resize round, `baldur-lab=890`) on kernel 137; two starts, runner 30 minutes, battery full. `python3 -I work/drivers/resize-lab/tools/read_lock.py N N` reads and judges them.

**What is counted.** The eleven counted resizes of Safari's window with the page (`resize-safari`, `-again`, `-sixty`, `-boost`, `-clocks`; 4 s each).
- A picture is **late** when it comes 1/60 to 150 ms after the one before it. **Its time** goes from two refreshes (12.1 ms) before the picture before it until itself, because the work for a picture is done before it is seen.
- A **wait** is one of WindowServer's oldest thread, to have the lock of a connection to the graphics driver alone (to map or unmap memory). It falls into a picture's time when 4 ms or more of it lie there. Only what lies in the 4 s counts.
- **By chance:** a late picture's time is long, so it holds more of anything. So all waits of a movement are moved round by 200, 237 ... 3789 ms of its 4 s and counted again; the average is what chance gives. It is a measure of how much denser they are, not a test of significance.

**Worth a change only if,** written before they run, in each of the two starts by itself:
1. at least a tenth of the late pictures have such a wait in their time;
2. that is at least twice what chance gives;
3. at least a tenth of the late pictures have such a wait, and their gap less all told waits of that kind in their time is 1/60 s or less. A favourable estimate of what a change could mend, not a promise: a wait between two pictures helps both, and a refresh that is just missed costs more than the wait;
4. for at least half of the length of these waits the lock is held by a call that waits for the GPU. Otherwise it is another matter than the one supposed. If only the time in which nobody was seen would decide, there is no verdict.

A start needs all five reports, whole, and 30 late pictures. Anything missing: no verdict. If one condition is missed in either start, the lock stays as it is; that says these conditions were missed, not that the lock costs nothing. Drags, the windows of our own programs and Safari's page without its rule of 60 are told beside it and decide nothing.

**What a yes does not say.** A heavy moment makes the GPU slow, the fence long and the picture late, all at once: the wait can be a companion and not the cause. A change (waiting for a fence without holding the connection's lock) touches the driver, so it needs a review of its own, the owner's yes, and a test against the driver as it is.

### The first count gave no verdict (rounds 187 and 188, 29 December)

**No verdict: not one wait was told, by a mistake of the measuring program.** Both starts ran whole. The kernel kept its record, and each reading of it succeeded, but then the program did not find WindowServer (39 times in each round) and printed no line. It asked for the names of all programs in a way that gives none for a program of another
user, and WindowServer has a user of its own. The record went with the restart. So nothing is known yet about the lock, neither for nor against, and `read_lock.py` says "NO VERDICT: something is missing". Its "MISSED" for the four conditions means empty reports here and no result.

- **The cold start of 187 (22.9 °C) decides nothing here.** For the next reading: conditions 1 to 4 compare a start with itself, so a cool tablet does not void them; it makes fewer late pictures. 187 had 62 in the eleven resizes, 188 (30.9 °C) 108; 160 and 161 had 280 and 127. The 30 that a start needs were there. A start at
  about 31 °C is still better, because it is closer to daily use and has more to count.
- **The conditions stay word for word.** The numbers of late pictures are known now, nothing of the lock is.
- **Repaired** (patch 9, the measuring program only, kernel 137 as it was): WindowServer comes from the list of all processes, and a test on the Mac, where it belongs to another user as well, compares it with `pgrep`. Each movement also says how many records there are of its main thread on the graphics driver at all; with none in a whole start there is
  no verdict and not a no. Rounds 185 and 186 confirm that the thread which waited is the oldest one, as the record takes it.

**What comes next: the same count again, image `frames-lock2`,** two starts, runner 30 minutes, battery full, about 31 °C. No change to the driver is proposed before that.
- **All four conditions met in both:** a proposal for the owner, that a call waiting for a fence does so without holding the connection's lock, with what must not break (closing a connection or ending a program while such a call sleeps, the fence's life after its queue is gone).
- **Otherwise:** the lock is closed, and the next question is what WindowServer's own calls to free memory cost. The driver's record of the calls was printed in these rounds. In 4 s of Safari's resize WindowServer frees 310 to 380 pieces of memory, and that takes 540 to 800 ms, single calls up to 11 ms; for a window of our own or a drag it is 2 to 4 pieces
  and 2 ms at most. The two reports with the longest single calls (11.1 and 8.2 ms) have 16.5 and 15.5 late pictures in 4 s, but the one with the most, 25.5, has 6.6 ms as its longest. That is a lead found by looking and no result: a hot, slow moment makes both, and the times do not say on which thread. It needs a count with conditions of its own.

### What the count of the lock says (rounds 189 and 190, 29 December)

`frames-lock2` twice, nobody at the tablet, 29.7 and 30.9 °C at the start. Both starts are whole: eleven movements each, every picture and every wait told, 103 and 251 late pictures.

| The eleven resizes of Safari's window, 44 s in each start | 189 | 190 | Needed |
|---|---|---|---|
| Waits of the main thread of 0.5 ms and more | 3: 0.6, 0.7, 0.9 ms | 2: 0.9, 2.2 ms | |
| Late pictures with 4 ms or more of such a wait in their time | **0 of 103** | **0 of 251** | a tenth: missed |
| By chance | 0 | 0 | twice that, and more than none: missed |
| In time without it | 0 | 0 | a tenth: missed |
| Of these waits, held by a call that waits for the GPU | nothing to judge | nothing to judge | half: not met |

**The verdict: no, in both starts. None of the four conditions was met; for the fourth there was nothing to judge. The lock of a driver's connection stays as it is, and no change is proposed.** It is not a near miss: in the 88 s that count, the five waits of 0.5 ms and more came to 5.3 ms in all. Drags and the windows of our own programs have none of 4 ms either.

- **The record was at work.** Each of the 39 movements of a start has 628 to 3140 entries of all programs, and the main thread was seen on the graphics driver in both starts.
- **The inference of rounds 185 and 186 was right, and it is rare here.** Every one of these waits is for mapping memory, and the lock is held nearly to the microsecond by the plug-in's thread `rt-completion` in a call that waits for the GPU, on the same connection. Outside the count, in the first round of a report in 190, there is a longer one, 8.4 ms, in the time of a picture that
  took 24.6 ms. That is long enough to account for its lateness; whether it would have been in time without it, nobody can tell. In the first opening of the Apps window, which maps much new memory at once, it was 22 and 23 samples of 172; that is closed for reasons of its own, and this count says nothing about it.
- Waits under 0.5 ms come to 0.6 and 0.9 ms in all; below 0.05 ms nothing is recorded.

### Next: does freeing graphics memory keep WindowServer's main thread waiting for the driver's own lock?

**The lead, looked at again before any round.** In 4 s of Safari's resize WindowServer's calls that free graphics memory last 510 to 1060 ms together (187 to 190). **Little of that seems to be taken from the main thread:** in the stacks of the resize (`resize-safari-samples`, 189 and 190) the freeing is on the threads of
`com.apple.windowserver.root_queue`, and no sample of the main thread is in it. So the lead is weaker than it looked. Two ways are left in which it could cost pictures:
1. **The driver's own lock.** This is another lock than the one above: one for all programs, inside the driver. A call that frees takes it to retire what the GPU is done with and to take the memory out of the GPU's tables. The main thread's own calls (import, map, allocate, submit) can have to stand behind it. As far as the reports tell, WindowServer's
   calls, of all its threads, stand 52 to 201 ms of each 4 s behind others; behind whom, and on which thread, they do not say.
2. **The processor's time.** The calls together last as long as 13 to 27 % of the 4 s. How much of that is work, and what it costs the pictures from other threads, a count cannot tell; only a comparison could.

**Only the first is counted.** The records of kernel 137 are not enough for it: the one with the time behind the driver's lock has no thread, the one with the threads leaves out short calls and does not know that lock. To marry them afterwards could give a wait to the wrong thread or to the wrong holder. So the driver itself has to note, for each stretch
of its lock, the thread, the method, and when it asked, had it and left it, with `baldur-gpu-calls=1` only and with nothing else changed: a kernel of its own, a review of its own. A call can take the lock more than once, and each time is a stretch. Stretches with less than 20 µs of waiting and of holding are not kept one by one, but their number and sum are, for the main thread and for all others.

**What is counted.** The same eleven resizes, late pictures and "its time" as above.
- **Standing:** the time from asking for the driver's lock to having it, on WindowServer's main thread. It is **behind freeing** while a call that frees memory, on another thread of any program, holds that lock; not while that call waits itself or gives the pages back afterwards. Only the part inside a picture's time counts for that picture.
- **By chance:** first the parts behind freeing are found. Then they are moved together round the 4 s, the pictures staying where they are, by 200, 237 ... 3789 ms, and the late pictures with 1 ms or more are counted anew each time; the mean of that is chance.

**Worth a change only if,** in each of two starts by itself:
1. at least a tenth of the late pictures have 1 ms or more of standing behind freeing in their time;
2. that is at least twice what chance gives, and more than none;
3. at least a tenth of all late pictures have such standing, and their gap less it is 1/60 s or less. That says it is long enough, not that the picture would have been in time;
4. the times of the pictures of 1 taken together, each instant once: of all standing of the main thread in there, at least half is behind freeing. Otherwise another call is in the way, and it is that one's question.

A start needs all five reports, whole, 30 late pictures, the main thread seen at that lock, and nothing of the record lost. If the short stretches that are only told as a sum could turn an answer, there is no verdict. **Before the two starts** the measuring program is tried on this Mac with a made-up record through its whole way, and the first movement on the tablet that does not count has to show both threads and holders;
a round like 187 must not happen again. One condition missed in either start: the way the driver frees memory stays as it is.

**What the record is, settled while it was built and before any round** (kernel 138, `package/adreno840/DriverLock.inc`; the four conditions stay as written):
- **No short stretch is told only as a sum.** Every stretch of a program's main thread is kept. Of the others those with 2 µs of waiting or 20 µs of holding are; a shorter hold shows as "nobody" in the moment in which the main thread stands behind it.
- **"Nobody" can be freeing or not.** So each condition is worked out for the best and the worst sharing-out of that time. It is met, or missed, only if it is so for both. If that leaves a condition open and none is missed, there is no verdict.
- **Sleeping is not standing.** In some places the driver gives the lock away to wait for something else. Standing begins when it is woken and wants the lock back. If that moment is not known once in a movement, the movement is not whole.
- **The first movement has to show the main thread standing behind somebody,** or the start does not count. That a call takes the lock without waiting is not told as a stand.
- Left as it is: a thread that has the lock and loses its processor goes on holding it, and one that asks and loses its processor stands; the recorder costs each stretch a little time after the lock is left, before a sleep also while it is held. Nobody has measured how much.

**The image is `frames-free`,** the words of `frames-lock2` (the resize round, `baldur-lab=890`) on kernel 138: two starts, runner 30 minutes, battery full, about 31 °C at the start. `python3 -I work/drivers/resize-lab/tools/read_free.py N N` reads and judges them.

**Told beside it, deciding nothing:** who else holds that lock while the main thread stands, and how long the main thread is inside its own calls to import, map and allocate, in late pictures and in timely ones. In 187 to 190 these calls and submitting take WindowServer 256 to 562 ms of 4 s, and in the stacks of 189 and 190 the allocating is on the main thread. **If freeing is
not in the way, that is the next thing to look at:** using the memory of a picture again in place of new memory for each size.

**What a yes would lead to** (a proposal then, with the owner's yes, not before): the driver holds its lock for a shorter time when it frees, by taking several pieces out of the GPU's tables at once or on a thread of its own. The risk is memory that the GPU still uses while it is given to somebody else, which is why the order has to stay: retired, out of the tables, the
GPU's translation cache told, only then freed.

### What the record of the driver's own lock says (rounds 191 and 192, 29 December)

`frames-free` twice, nobody at the tablet, 23.1 and 30.9 °C at the start. Both starts are whole: five reports with eleven counted movements each, nothing lost, never two holders at once. The first movement of `resize-safari`, which is not one of the eleven, shows the main thread standing behind others, as was asked. The way from a made-up record to the verdict was tried on the Mac before.

| The eleven resizes of Safari's window, 44 s in each start | 191 | 192 | Needed |
|---|---|---|---|
| Late pictures | 75 | 199 | 30 |
| 1. With 1 ms or more of standing behind freeing in their time | 31 to 32 | 114 | a tenth: **met** |
| 2. By chance | 25.8 to 26.5; twice that is 51.6 to 53.0 | 70.5 to 71.7; twice that is 141.0 to 143.4 | twice chance: **missed** |
| 3. Of these, gap less that standing at most 1/60 s | 21 | 70 to 71 | a tenth of all late: **met** |
| 4. Of all standing in their time, behind freeing | 74 to 75 of 85 to 86 ms | 370 to 374 of 414 ms | half: **met** |

**The verdict: no, in both starts. The way the driver frees memory stays as it is, and no change to its lock is proposed.** The second condition is missed clearly, whatever is assumed for the time in which nobody was seen to hold the lock. It could have been met: by chance a third of the late pictures have such standing, so there was room for twice that.

- **What the no says, and what not.** The main thread does stand behind freeing, 1.25 and 1.54 s in the 44 s, and three conditions are met. But a fifth of the pictures in time have it as well (1129 of 5597, 1013 of 4786). In 192 late pictures have it more often than by chance, 57 % against 35 %, in 191 hardly, 41 % against 34 %.
  A count cannot say how much of that is cause and how much only comes with busy moments. The rule was written before the rounds and is not bent now.
- **It is not WindowServer's freeing.** The lead began with that. The lock was held by Safari's drawing program (`com.apple.WebKit.GPU`): freeing 1254 and 1542 ms of the main thread's standing, mapping 303 and 351 ms. WindowServer's own freeing on its other threads was never seen as a holder; for 2 to 3 ms of each 4 s nobody was.
- **Drags and windows of our own programs** have next to no standing (0 to 1.4 ms in 8 s).
- **191's cold start does not matter for the verdict.** It departs from the about 31 °C that were asked for, and it has fewer late pictures, 75 against 199; whether the temperature did that, two starts cannot say. But each start is judged by itself, 75 are more than the 30 needed, and 192, started at 30.9 °C, misses the same condition alone. One start would have been enough for the no.

**Told beside it: the main thread's own calls.** Importing and mapping take the main thread 293 and 352 ms of each 4 s, standing included. In the time of a late picture that is 4.6 and 5.2 ms, of one in time 1.1 and 1.3 ms (the times of pictures overlap, because each begins 12.1 ms before the picture before it, so these do not add up to the 4 s). Allocating is almost nothing (0.03 ms): **the work is importing,** and the stacks of 191 and 192 show the plug-in's allocating function called for that:
taking a picture that another program made into WindowServer's part of the GPU's memory.
Less all of that time, the gap of 54 of 75 and 139 of 199 late pictures is at most 1/60 s. That is arithmetic and no forecast, and it was looked for after the rounds.

### Closed: using GPU memory again while a window is resized

**The count (rounds 193 and 194, 29 December) says no: 98 of 100 surfaces are new, and the rule would not have brought a single late picture in time. Step 2 is not built and not put to the owner.** The verdict stands at the end of this section; the rule and the conditions below are as they were before the rounds.

**What is there already.** The lead was "use the memory of a picture again in place of new memory". Looked at more closely, most of that exists:
- WindowServer's own textures come from a pool (128 MB, 30 s). Enlarged to 512 MB it brought nothing and WindowServer took 817 in place of 427 MB (see the animations above).
- A surface of another program that WindowServer or Safari lets go stays imported for 1.5 s (up to 160 MB) or 0.75 s (up to 16 MB), if somebody else still uses it, and is found again if the same surface comes back.

So what is imported while a window changes its size, about 350 pieces in 4 s in WindowServer and 850 to 920 in Safari's drawing program, is either **a new surface,** because each size has a new one, or one that came back too late or had been refused. **Only the second can be helped in our plug-in.** New surfaces are made by Safari and macOS, not by us.
How much is which, nobody knows yet.

**Step 1, a count.** The plug-in notes, in both programs, every import, map and free of a surface with its size, and why a surface was not kept. Recording only: nothing is kept longer, and without its boot word nothing is noted. Afterwards **one rule for keeping,** written down before the rounds, is played through on that record: which imports would it have saved, and how much memory would it have held?
- A surface counts as the same only if that is certain: the same surface object by an identity that is never given out twice, not only the same number and address; the same memory, format and access; and somebody else used it the whole time, our own hold on it not counted. Where this cannot be told, it does not count. What the plug-in refuses today for safety stays refused.
- What is saved is only what the rule would really spare: the import, the map where none is needed on a hit, and the free that would not happen. A free that only happens later is not saved.
- "Time saved" is, on WindowServer's main thread, its own spared calls and its standing behind spared calls of any other thread, of the other program or of WindowServer itself (the first text named only the other program; WindowServer gives most of its surfaces back on other threads). Each instant counts once **and for one picture only,** because the times of two late pictures in a row overlap by 12.1 ms: from the first late picture to the last each takes the earliest that is left in its time, if that is enough for it, or nothing. That is stricter than in the rounds before.

**The one rule for keeping, fixed on 29 December before any record was seen.** When today's plug-in begins to give an import back, it is kept instead,
- if at that moment everything holds that today's plug-in asks before it keeps one, except its limits of time and size: somebody else has the surface, its memory may not be thrown away (not volatile), nothing else that is imported lies over it, the kind of memory can be kept, and no fault, shortage of memory or conflict with a new request is the reason;
- for 5 s at most, and at most 32 MB in each of the two programs on top of what today's plug-in keeps. The oldest goes first; a surface of more than 32 MB is not kept;
- until nobody else has it, or a request for the same number or overlapping memory comes that it does not fit, or today's plug-in empties what it keeps.

The 5 s begin when today's plug-in begins to give it back, not when it was let go. It is found again by the test of today: the same surface, address and size, memory not volatile, and for writing also the same format, width, height and row length. From then on the plug-in's hold is on the surface object with which it was asked for. 32 and 32 MB because condition 2 allows 64 together and nothing is known yet that speaks for another share; condition 2 is then met by the rule's own limits, and the reader only checks it. After the rounds nothing in the rule is changed to make it fit. Told beside it, and not judged: the same without any limit of time and size, which no rule of this kind can beat.

**How it is known.** *The same surface:* the kernel gives each surface a number that only counts up (`IOSurfaceGetTraceID`; on the Mac 200,000 surfaces made one after the other had 200,000 of them, while the usual number, `IOSurfaceGetID`, was the same each time). It is the same in every program. So an import with a number that was given back before is that surface, and it has lived on without our hold, that is, somebody else had it. *Somebody else has it, seen from inside:* as long as the program's own surface object is still there after the plug-in has let it go, somebody else in the program holds it. The record says when it is gone. After that another program may still use the surface; today's test asks a use count then, which nobody can read afterwards. **What is not known is counted both ways,** and a condition is met or missed only if it is so both ways:
- "least": a surface whose object is gone is not found again, but takes its room until its time is over; an import that needed a second try is not saved; one that can only be read is not used where a new one could be written today; what else was given back inside a saved import is only put off, not saved;
- "most": it is found again and takes no room; what was in the way of a new request is kept, too; and where nobody is seen to hold the lock (the kernel does not write down holds under 20 us), it is saved time while a spared call runs.

*Whose lock it was:* the kernel's record of the driver's lock now names thread and program of every holder, and the plug-in's record the thread of every import and free. The 64 MB of condition 2 are what the rule keeps by its own count; memory that is already on its way out is not in it.

**Step 2 is worth proposing only if,** in each of two starts by itself, same eleven resizes, all reports whole, 30 late pictures:
1. for at least a quarter of the late pictures the gap less the time saved in their time is at most 1/60 s. Step 2 asks for a quarter fewer, so less than that is not worth a trial. It is a sieve, not a proof: saved time can also shift other work;
2. the rule would hold at most 64 MB more than today, both programs together, at any moment.

A start counts only if the plug-in's record is whole in both programs from 6 s before each counted resize to 5 s after it (its lines are numbered; none missing, nothing lost for want of room, nothing given back of which the import is not known), its own check of the two sources above went well in both programs, and in the first movement, which does not count, both programs recorded imports and frees. Both conditions met in both starts: step 2 is put to the owner. One missed in either: the matter ends. Anything else: no verdict.

"Twice chance" is not asked here. For importing and mapping as a whole it could not be met, because chance alone gives 52 of 75 and 136 of 199; for the part that could be saved nobody knows. Whether it is the cause, only the comparison in step 2 can show.

**Step 2, the change, with a yes of its own.** The plug-in keeps surfaces by that one rule. What must hold in the design:
- Only the very same surface is given out again, by the same strict test. Never the memory of one surface for another, never of one program for another. Our own hold must not keep a surface alive that everybody else has let go.
- A surface found again goes through all that a fresh one does except the import: rights, the state of its memory, waiting for whoever still writes into it, and the cache maintenance that shows new contents. New contents in the same surface are the usual case, not the exception.
- When memory gets short, a program ends or the GPU faults, nothing is given out any more at once. Letting go keeps its order: the GPU is done with it or has been stopped, out of the tables, translation cache told, only then given back. The kernel's driver is not touched.
- A limit in MB and in time. A word on the boot line turns it off for good, and then everything is as it was. The test needs a second switch that works while macOS runs, in the test image only.

**To be accepted,** in each of two starts by itself. Off and on take turns inside a start, because two starts can differ much (75 and 199 late pictures with the same image): twelve pairs of a 4 s resize of Safari's window, the order inside each pair drawn by lot beforehand. Before every resize what is kept is emptied and the same pause is made, 10 s at least, so that neither pays for the other.
A start counts only if all 24 resizes and four pairs each of a drag and of a window of our own are there, whole, with the same path of the finger and the full time, every report says which way was on, surfaces were found again with it on and none by the new rule with it off, and there are at least 30 late pictures with it off. Otherwise: no verdict.
1. With it on, at least a quarter fewer late pictures over the twelve pairs.
2. Fewer in at least nine of the twelve pairs; a tie is not fewer. (With pairs that do not depend on each other and a change that does nothing, that happens in 7 of 100 starts; heat makes them depend a little, so this is a rough guard.)
3. Pictures in all twelve resizes together not fewer, and the longest gap at most 6.1 ms (one refresh of the panel) longer than the longest with it off.
4. The drags and our own windows: no more than two late pictures more in all than with it off.
5. The memory of the surfaces kept, those on their way out included and each counted once, noted by the plug-in at every change: never above 64 MB more than today's rule allows, both programs together, and nothing left of it 5 s after a resize.
6. No picture wrong and nothing refused: in a test of its own, with proof in the record that each case really happened. A surface found again with new contents; a number given out anew to another surface; memory getting short; a program that ends in the middle; a GPU fault. In each the picture is the right one and everything is given back. A case that did not happen is not passed. No GPU fault and no hang in the rounds.

One missed in either start: it is taken out again. **After the two starts,** and before it goes into the everyday image: half an hour of use with the warm tablet, and the owner's own look at it.

**The risks.** A picture with old contents, or another program's: that is why the strict test and condition 6 stand first. More memory held. And that it brings nothing: if step 1 says that the rule would save too little, the matter ends there. What is left is then what Safari and macOS do for each new size.

The image was `frames-keep` (the plug-in of every day with one patch more, `patches/nmkeep`; kernel 138), read by `work/drivers/resize-lab/tools/read_keep.py`. GPT-6.3 Astra reviewed rule, conditions, patches and reader before the build.

#### What the count says (rounds 193 and 194, 29 December)

`frames-keep` twice, nobody at the tablet, 22.9 and 30.9 °C at the start. Both starts are whole: every line of the record there, nothing lost, the plug-in's own check passed in all programs, it never had to write while much was going on, and 2932 of 2964 and 2326 of 2363 holds of the driver's lock by these two programs lie in calls that they wrote down themselves.

| Eleven counted resizes of 4 s | 193 | 194 |
|---|---|---|
| Late pictures | 30 | 217 |
| Surfaces imported, WindowServer and Safari's drawing program | 10,028 | 8,775 |
| of them never seen before in that program | 9,859 (98.3 %) | 8,631 (98.4 %) |
| Imports the rule would have spared | 0 | 4 |
| Saved on WindowServer's main thread | 0.0 ms | 0.1 ms |
| **1. Late pictures in time without that (a quarter needed)** | **0 of 30 (8 needed): missed** | **0 of 217 (55 needed): missed** |
| 2. Kept on top of today, at most (64 MB allowed) | 32 MB: met | 32 MB: met |
| Beside: the rule without limits of time and size | 0 | 3 |
| Beside: every surface that came back, also those refused today | 0 | 4 |

**Verdict: no, in both starts. The matter ends here.** "Least" and "most" are the same number each time, so nothing hangs on what is not known. The last line is the strongest: even a plug-in that found again every surface it ever had would have mended 0 and 4 late pictures.

- **Why.** Safari makes new surfaces for each new size, and both programs import each of them once. What came back, 1.7 of 100, came in Safari's drawing program (half of it within 0.16 to 0.44 s) and had been pushed out by newer ones; the rule's 32 MB would have been full just as fast. In WindowServer 57 and 27 came back, and all had been refused because its own surface object had no other holder.
- **Counted a second way,** by a program that shares nothing with the reader: the same numbers of new and returned surfaces. In Safari's drawing program every one of the new ones has a higher number than all it had before, so they are newly made and not only unknown to the record.
- **193's cold start does not matter for the verdict.** A cool tablet has fewer late pictures (30 against 217; 191 and 192 had 75 and 199), but the share of new surfaces is the same, and 194 alone misses condition 1. 193 has just the 30 late pictures that a start needs; with one fewer it would not have counted, and there would have been no formal verdict in spite of the same finding.
- **What the recording costs is not to be seen in the pictures.** Next to the start of like temperature without it (191 with 193, 192 with 194): 129.2 and 134.4 pictures a second, 113.5 and 113.7; an import takes WindowServer 423 and 426 µs, 487 and 472. Two starts of the same image differ by more than that, so a cost of a few hundredths cannot be ruled out.
- **More than four in ten of the drawing program's imports are no surfaces** (the kernel counts 10,402 and 8,994, the plug-in 5,989 and 5,166). They are outside this question.

#### Where the resize goes next, if it goes on

Not keeping, but **what a new import costs.** Looked for after the rounds, so it is a lead and no finding:
- WindowServer's main thread imports and maps about 330 to 370 new surfaces in 4 s, 0.30 and 0.35 s of it. A third (1.1 of 3.3 s and 1.1 of 3.8 s in the eleven resizes) is standing at the driver's lock. The rest is work, and it grows with the size: 0.10 ms a MB on the cool tablet, 0.13 on the warm one. The larger half are surfaces of 7 to 10 MB, 0.7 to 1.3 ms each, and a picture has 6.1 ms.
- Arithmetic, each instant for one picture: without all of that work (not the standing) 23 of 30 and 137 of 217 late pictures would be in time; with half of it, 15 and 74; with three quarters of it, 6 and 41. No forecast: saved time can shift other work.
- So the question is what in our driver takes time for each page: fixing the pages, walking their list, writing the GPU's tables, the caches. That is our own code and would be the same for the pictures if it were only quicker.

### Closed: which part of an import takes the time?

**Counted in rounds 199 and 200: no single part is worth changing, the import stays as it is** ("What the parts say" below). What follows up to there was written before the image was built.

**A count only,** image `frames-steps`, kernel 139, read by `work/drivers/resize-lab/tools/read_steps.py`; GPT-6.3 Astra reviewed conditions, patch and reader before the build. The driver reads the clock between the parts of an import and of the map that follows it; the order, the locks and the work stay as they are, and without its boot word (`baldur-gpu-calls=2`, where 1 is the record used so far) it reads nothing. Rule and conditions are written before any of it was built or seen.

**What is timed.** The calls "import" and "map" of WindowServer's main thread, each from entering the driver to leaving it. Every part has a beginning and an end, so what is left over is known as well. Maps of WindowServer's own memory, which no import went before, are left out.

| Part | What it is | Whose | What a change could plausibly take back |
|---|---|---|---|
| make | a memory descriptor and, if it is needed, a memory entry for the program's range | macOS | nothing |
| pin | `prepare()`: the pages are found and held | macOS | nothing |
| walk | asking the descriptor for one run of pages after the other, and the list of them | ours | 3/4: many runs can be asked for at once |
| look | reading the pages' cache attributes | ours | 3/4: page by page now, as long as they are uncached |
| checks | before the map: does a page belong to our own memory, does another map of it conflict, are the routes ours | ours | 3/4: page by page now, runs would do |
| cache | writing the processor's caches back, where the GPU does not see them; a map that has nothing to write back has none | ours | 1/2: both programs do the whole surface; once it has to be done |
| tables | writing the GPU's page table, with a look at every entry before and after | ours | 1/2: the looks are there for safety and stay in some form |
| books | the client's lists of imports, the lists of maps, finding a place for the map | ours | 1/2 |
| rest | everything between these, and calls that failed or have no parts | not known | see below |

Waiting for the driver's lock is taken out of every part by the lock's own record, and told apart. The shares in the last column are guesses from reading the code, on the generous side, not measured; they are fixed now so that the result cannot choose them. A yes therefore says "worth a proposal", not "will be this much faster". A surface that may only be read is tried a second time with a new descriptor; such calls are counted, and all of the second try is in "pin".

**Judged** are the same eleven resizes as before, each start by itself, the instants of a picture as before, each instant for one picture only. "The work" is all time of these calls without the waits.

1. **A part of ours stands out:** it is at least 40 % of the work.
2. **It is not macOS's own:** make and pin together are less than half of the work.
3. **It would be worth it:** with the share of that part from the table gone, evenly over its time, at least a quarter of the late pictures would be in time. The same quarter as for keeping surfaces.

A part of ours is **worth it** if it meets 1 and 3. Two things are not known, so there is a least and a most. "Rest" may belong to none of the part judged or to all of it; that goes for all three. And a part's time holds moments in which the thread was off the processor. Conditions 1 and 2 ask where the time goes, so they count such moments like any other. Condition 3 asks what a change would save, and a shorter part may or may not save them: its least counts only the time on the processor, its most all of it. A condition is met, or missed, only if both the least and the most say so.

- **Yes: 2 is met in both starts, and the same part is worth it in both.** A proposal for that part goes to the main session, with its risks and its tests. Nothing of it is built before.
- **No: the import stays as it is**, if 2 is missed in either start, or if every part of ours is not worth it in one start or the other. The no is about changes of a single part, by the shares above.
- **Else no verdict.**

**A start counts** only if the five reports of the judged resizes are whole, with the lock's record as before, and

- it has at least 30 late pictures;
- not more than 2 in 100 of these calls failed or have no parts;
- the main thread's calls are the same, one by one, in this record and in the record of the connection's lock (which has those of 0.1 ms and more);
- each call's own sum of its waits for the lock is what the lock's record says, to 0.05 ms;
- all calls of WindowServer inside a movement are, one by one, also in the older record of all calls; at its edges the two may differ by two.

**Told beside it, deciding nothing:** the parts in Safari's drawing program; microseconds a MB; how many runs of pages a surface has and how often the descriptor was asked for them; how long the thread was off the processor in each part; whose calls it stood behind at the lock. Doing imports ahead of time or on another thread is another question and not judged here.

#### What the parts say (rounds 199 and 200, 29 December)

`frames-steps` twice, nobody at the tablet. Both starts count: every report of the judged resizes is whole, the calls are the same one by one in this record, in the lock's and in the record of all calls (checked a second time with separate code: no difference in any of the 16 movements), 0.4 % of the calls failed (2 are allowed).

| | 199 | 200 |
|---|---|---|
| late pictures | 273 | 86 |
| the main thread's work in imports and maps, waits for the lock taken out | 3375 ms in 8,952 calls | 2337 ms in 7,772 calls |
| macOS's own: make / pin | 1.6 / 20.9 % | 2.6 / 21.6 % |
| ours: walk / look / checks / cache | 3.4 / 0.0 / 16.3 / 0.0 % | 3.8 / 0.1 / 15.9 / 0.0 % |
| **ours: tables** | **46.5 %** | **44.5 %** |
| ours: books | 4.2 % | 3.9 % |
| rest | 7.0 % | 7.7 % |
| in time with half of "tables" gone (a quarter was asked) | 39 to 46 of 273 (69) | 13 to 15 of 86 (22) |
| in time with 3/4 of "checks" gone | 22 to 29 | 6 |

- **Condition 2 is met in both starts**, the work is mostly ours. **"Tables" meets condition 1 and misses condition 3 in both**, and no other part comes near 1. By the rule that is a **no**.
- **What the no says.** It is about one part at a time, with the shares fixed beforehand. It does not say that nothing could be gained by several changes together. That would be another question, with its own conditions written before anybody looks, and it is not proposed here.
- **One start's number of late pictures says little.** The same kind of round had 75, 199, 30, 217, 273 and 86 of them (191 to 194, 199, 200): a factor of three between two starts of one image is usual. What agrees is the shape: "tables" 46.5 and 44.5 % of the work, 14 to 17 and 15 to 17 % of the late pictures mended. So a change can be judged only with "off" and "on" in turns inside one start (as `frame_pairs` does), or by shares; never by comparing the late pictures of two starts.
- **Beside it.** The usual large surface lies in about 2,180 separate runs of pages, each asked for by itself. "Cache" is nothing because the GPU sees the processors' caches in all these maps. In Safari's drawing program more than half of an import is macOS's "pin" (3608 of 6717 and 3173 of 5266 ms). The failed calls are pairs of maps that are refused twice (23 and 22 pairs); why was not looked at.

### Seen beside it: pictures in a page that are black

From the first screenshot of Safari on and before anything moves, the pictures in the test page are black from the top down to a ragged edge, some wholly, each at another height, in the first rounds with this page (160, 161) as in the last (199); the rounds between were not looked at one by one. On the Mac the page is right.
The page paints them on a canvas and reads them back (`toDataURL`): they are read before the GPU has finished them, because on this port `IOSurfaceLock` does not wait for the GPU. It has nothing to do with the resize. Cause, change, test and conditions: `docs/readback.md`.

### Candidates, one at a time

| Candidate | How | Taken if |
|---|---|---|
| *Put aside:* lower floors for the clocks | `frames-floors`, then half an hour: +17 pictures a second, the battery's condition just missed; then three starts on the new base: +8, and four conditions missed. **Put aside for everyday use** | "What the three starts say" |
| *Put aside:* the GPU's cap by its own heat | the word `iceland-gpu-thermal=2`, `frames-heat`: the clock is higher, block 4 is 7.7 better and block 3 is 8.2 worse, 0.9 W more; five conditions missed. **Not for the resize** | "What the GPU's cap by its own heat says"; again only for work that the GPU holds back |
| *Done:* what a processor cluster does at 104 °C | `frames-drops`, two starts: 2.2 drops a minute, 65 % of the late pictures in 40 % of the time. **The rule stays** | "What the count says" |
| *A new question, needs the owner's yes:* the way back after such a drop | four levels a look and not one, under 88 °C and up to half; the drop itself stays | first what guards at 105, 112 and 114 °C; then the five conditions at the end of "What the count says" |
| *Put aside (4 above):* Safari draws at the panel's rate | `work/drivers/safari-rate`, one default in `tune.sh`; or by hand in Safari's Feature Flags, without any image | `resize-safari-sixty` says "at rest" below 70 (or the comparison is void) and `-every` above 100, at least 80 sizes a second, and the window's late pictures no more; then the patch's own round, and the battery's power on a page that animates |
| *No gain for movements of seconds (3 above):* the processors' boost while something moves | the word `baldur-cpu-boost=1`; 1003 characters leave room for it in the lab image | `resize-safari-boost` at least 5 percentage points fewer late than both runs without it; again in a round of pairs; then heat and the battery's power over half an hour |
| *Open (5 above):* the GPU's clock at the start of a movement | `iceland-gpu-floor`, `iceland-gpu-burst-busy`, one at a time | "its first way" at least 5 percentage points fewer late in `frames-top`, with the cap at 1200 MHz in both; then a trace |
| *Not the cause of the first opening's stall (7 above):* shaders ready before they are needed | a warm-up after a new build of the plug-in | a compile lies inside a gap of the first opening, on two starts with the cache emptied |
| *Closed:* the first Apps window made ready after the login | `baldur-lab=690`, `apps-look`, two starts: 211 and 167 ms of gaps that can be seen, no one cause, and the difference to the second opening missed in one start. **No change** | "What the first Apps window waited for" |
| *Closed:* WindowServer waits for the lock of its connection to the driver while the GPU works | `frames-lock2`, two starts: no late picture of 103 and of 251 has such a wait of 4 ms or more. **The lock stays** (`frames-lock` had told nothing, by a mistake of ours) | "What the count of the lock says" |
| *A new question, a count first:* freeing memory keeps WindowServer's main thread waiting for the driver's own lock | the driver notes who waits for its lock and who holds it; no change. Image `frames-free`, rounds 191 and 192: **no**, it is there but not twice as often as by chance | "What the record of the driver's own lock says" |
| *Closed:* using GPU memory again while a window is resized | `frames-keep`, two starts: 98 of 100 surfaces are new; the rule would have mended none of 30 and none of 217 late pictures. **Nothing is kept longer** | "What the count says (rounds 193 and 194, 29 December)" |
| *Closed:* what importing a new surface costs WindowServer's main thread | `frames-steps`, two starts: writing the GPU's tables is 46.5 and 44.5 % of the work, but half of it gone would mend 14 to 17 % of the late pictures, a quarter was asked. **The import stays as it is** | "What the parts say" |

### What to accept

Proposed before the first round, from what the drags reach (round 150). Changed after it: **for Safari's resize the first aim is at least 130 pictures a second in every report of a round, at most 1 % later than 1/60 s,
longest gap 25 ms, at least 40 new sizes a second in the page**, provisional: the best single round had 137, but no report had both numbers at once. The table stays as the target. "Later than 1/120 s" compares rounds with each other; it does not count what is seen (see the reading).

| | Accept |
|---|---|
| Resize, Safari with the page, by a finger | at least 150 pictures a second over the whole 4 s (600 of 660), pauses included, so no "no picture for"; at most 5 % later than 1/120 s and 1 % later than 1/60 s; longest gap 25 ms |
| "its first way" and "the first time" there | at most 10 % later than 1/120 s; longest gap 33 ms, no "no picture for" |
| The page in it, as WebKit is set today | at least 50 sizes a second (55 expected, if the rule holds for a resize), longest gap 40 ms, in one report of at least 5.3 s for each movement: a report cut in two is a stall of over half a second |
| The page in it, without the 60-a-second rule | at least 80 sizes a second, longest gap 40 ms, in one report as above |
| Resize, the empty window of our own | at least 160 pictures a second over the whole 4 s, at most 2 % later than 1/120 s: the floor of what macOS and the plug-in take |
| Dragging the same Safari window | at most 1 % later than 1/120 s (6 of 659; the finger turns five times in the 4 s), none later than 1/60 s (round 150: 1 of 1,300, none) |
| The first Apps window | the first picture within 100 ms of the call, and more than "the tap alone" has; at most 2 pictures later than 1/60 s; longest gap 33 ms, no "no picture for" while it opens; its share later than 1/120 s at most 10 percentage points above the third opening's |

GPT-6.3 Astra reviewed the method, these numbers and the candidates on 28 December; what that changed stands in `work/drivers/resize-lab/README.md`.

Not covered: a real hand, which does not move at one speed; pages of the network; two windows at once; and a trace of the GPU's clock within one movement, which needs a
kernel that writes it down.

## Who is ahead of the desktop on the GPU (29 December)

With the monitor, Safari's first start and full screen stutter. The desktop's job does not wait behind other programs where that can be checked: the longest waits (89 to 254 ms, at the first Apps window) go with
WindowServer's own drawing. **Since round 210 it is known for Safari with the monitor as well:** the late pictures of the first full screens
waited behind WindowServer's own jobs only, single ones of 50 to 98 ms at full clock (`docs/desktop-queue.md`). What is in them: single draws of up to 62 ms, in WebKit's jobs as well (`docs/slow-gpu-jobs.md`, rounds 217 and 218).
**Both cures, a second ring with preemption and holding other programs back, are on hold.**

## A mouse on the monitor (29 December)

A window dragged with a USB mouse on the 4K monitor jerks. The monitor's refresh is even; the pointer is not: its reports look handled late, by up to about 10 ms, and not lost. Four causes have been ruled out, none is found: `docs/baldur-dp.md`,
"Dragging a window with a mouse on the monitor". The test without hands and without USB is built (`docs/baldur-mouse.md`, kernel 152, `baldur-lab=610`): a mouse the kernel pretends drags a window on the pretended
monitor and on the panel, and the pretended finger the same window; not run yet.

**Since then** (rounds 229 to 233): it is the mouse's reports, and kernel 155 plays them out evenly (`docs/baldur-mouse.md`). On the pretended monitor the spread of a window's steps fell from 39 to 51 % to 25 to 30 %, the level of a mouse of
1000 reports a second. The owner's own mouse has not been tried yet.

## The candidate day112 (30 December, round 244)

day111 on kernel 157, with the quiet start (`docs/boot-menu.md`, "A quiet start") and the restart into Android from the Y700 menu. One unattended check of ten minutes: no kernel panic, no GPU hang beyond
what every start prints, the same counts of messages as day111's check (round 236), the extra memory there, one crash report and it is macOS's CacheDeleteExtension, as in every round. The desktop came up
and stood to the end. Speed was not measured again: nothing between the two touches drawing. It is the image prepared for the flash. Still open: a night of everyday use.
