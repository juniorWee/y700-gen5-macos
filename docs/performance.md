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

## Open and next

- The big gaps (full screen 115 ms, Mission Control 54 ms, a notification 85 ms): not the clocks (round 67). Next: what WindowServer
  does in that frame (a `log show` of SkyLight around the gap, and the GPU submit sizes the Metal plug-in logs).
- The clock boost (build 92): no gain on the small animations in round 72, and none on the large window in round 82, with the switch in
  force both times. It stays off.
- The monitor's copy thread: four threads bought little (round 74); the copy is bound by the memory path.
- The monitor without any copy: as Apple does it, WindowServer draws straight into the memory the display controller scans (the monitor needs
  no turn, unlike the panel). Read chenyuhao0628's "DPU zero-copy flip proof" (Gen 4 toolkit 2, docs/community.md) first; the owner finds the
  tablet hot with the monitor attached (2026-12-24), and the copy is a share of that.
- The large window's composition, measured at last (rounds 84 and 85): opaque 165 a second under a finger, frosted glass 132 to 134, bound
  by the GPU (7 ms a picture at 1200 MHz). Tile memory for WindowServer's passes loses (round 85). Next: the glass passes one by one (GPU
  timestamps around each pass), `nm-fbf-elide` and `nm-gmem-bw` of `nm-a840-p3`, tiles for small or compressed passes only (deanu 5f85b3c).
- The program-moved window's 60 ms gap once per run at the path's far end (rounds 84 and 85; a finger has no gap over 11 ms).
- Rounds 71 to 83 moved the Safari-sized window along a path with no room on this screen, so their rates for that window are the path's,
  not the tablet's (round 83's correction). The GPU, swap and fence figures of those rounds are not affected.
- Pictures are counted where the display driver gets them. A frame WindowServer never drew is not seen as late; it shows only as fewer
  pictures per second.
- The pretended finger moves in straight lines at constant speed; a real finger does not.
- One round, one tablet, one temperature. Numbers move with heat; the measurement ran after the processor clocks settled
  (`baldur-cpu-load=2`), with no monitor attached.
