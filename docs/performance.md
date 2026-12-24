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

## Open and next

- The big gaps (full screen 115 ms, Mission Control 54 ms, a notification 85 ms): not the clocks (round 67). Next: what WindowServer
  does in that frame (a `log show` of SkyLight around the gap, and the GPU submit sizes the Metal plug-in logs).
- The clock boost (build 92): no gain in round 72 either, with the switch in force; it stays off.
- The monitor's copy thread: split the 4K copy across threads if build 98 shows the copy is most of the 6 to 10 ms (round 74).
- The large window's composition (1 ms a million pixels): the frosted-glass test window blurs the desktop behind it anew for every picture,
  which a Safari window does not; round 74 drags an opaque window as well (`baldur-smooth --plain`). What the clocks held gain over the ordinary policy is small (window grows, shrinks, full screen) and the lists' late
  frames did not follow in round 70.
- The periodic 18 to 30 ms gaps of the program-moved window, at the same moments in every run.

## Known shortcomings

- Pictures are counted where the display driver gets them. A frame WindowServer never drew is not seen as late; it shows only as fewer
  pictures per second.
- The pretended finger moves in straight lines at constant speed; a real finger does not.
- One round, one tablet, one temperature. Numbers move with heat; the measurement ran after the processor clocks settled
  (`baldur-cpu-load=2`), with no monitor attached.
