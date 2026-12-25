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

**The new rule, `iceland-gpu-thermal=2`** (`package/adreno840/GpuThermal.h`; without the word everything is as above). A look every 100 ms:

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
