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
same way: 159.3 pictures a second at 165 Hz, 164.9 when a finger drags it. The two panels run at different rates, so the figures are
not the same test at the same rate; a run at 120 Hz on this tablet is pending (the 120 Hz mode is offered with `baldur-modes=1`, but
WindowServer kept 165 Hz when asked for it in this round, so there is no 120 Hz figure yet).

## Open and next

- The periodic 18 to 30 ms gaps of the program-moved window and the 100 ms gap of full screen: next round runs the set with the
  processor clock policy held at its highest and the memory clock fixed, to tell a clock change from a drawing cost.
- The lists' 12 ms frames: compare with the clocks held high; if they reach 165, a touch boost is the answer.
- A run at 120 Hz once the mode change works.

## Known shortcomings

- Pictures are counted where the display driver gets them. A frame WindowServer never drew is not seen as late; it shows only as fewer
  pictures per second.
- The pretended finger moves in straight lines at constant speed; a real finger does not.
- One round, one tablet, one temperature. Numbers move with heat; the measurement ran after the processor clocks settled
  (`baldur-cpu-load=2`), with no monitor attached.
