# The coloured block at the bottom left

**The block is our own OpenGL test window, not a display fault.** Everyday images open it every five minutes for the first half hour to 50 minutes after a
start. It flashes orange (#FF8040) and dark green (#008040), is 2.0 x 1.5 cm, later 3.0 x 2.2 cm, and stands half a centimetre in from the left and bottom edges.

This follows from the code, from the contents of the images and from the tablet's own reports. Two things are still open: nobody has yet watched the window and said "that is it", and
the note of 24 December says "orange and **blue**", while the second colour is a dark green with some blue in it. The first check below settles both.

Written 2026-12-25 from code and logs only; nothing was run on the tablet.

## What draws it

| Step | Where |
|---|---|
| Without `baldur-lab=` the kernel asks for a collection at 150 s and every 300 s after that | `package/BaldurLab/BaldurLab.cpp`, `timeThread()`: `for (uint32_t at = 150;; at += 300)` |
| `lab.sh` answers with `collect()`; only the modes 340, 430, 620, 760, 900, 1750 and 1800 skip it, mode 0 (everyday) does not | `package/BaldurDesktop/lab.sh:408-411` |
| `collect()` runs `baldur-gl-window --colours` without asking for the mode; the block after it, `baldur-steps`, does ask (`[ "$lab" -gt 0 ]`) | `lab.sh:196-198`, compare line 201 |
| A borderless window at (40, 40), 160 x 120 points, then 240 x 180, on the main screen, behind all others | `package/BaldurDesktop/gl/baldur-gl-window.m:44-59` |
| `glClearColor(k & 1, 0.5, 0.25, 1)`: odd frames FF8040, even ones 008040, one every 50 ms, ten frames, done twice | `baldur-gl-window.m:20, 55, 59` |

The desktop has two pixels a point, so the window covers x 80-399 and y 1584-1823 of the 3040 x 1904 picture, then x 80-559 and y 1464-1823. At 407 pixels an inch that is the size above.

It is seen only now and then because it goes behind every other window: something that covers the bottom left corner hides it.

It stops by itself: the lab keeps at most 160 reports (`kReports`), a collection makes 15 or 16, so there are at most ten windows, the last about 49 minutes after the
start. When the 143 MiB for reports are full earlier (lab50: after about half an hour), it stops then. This is worked out from the code, not watched.

## Evidence

- **The images hold it.** day76, 77, 80, 90, 103 and 104 were unpacked: each contains `baldur-gl-window` and a `lab.sh` that calls it, and none has `baldur-lab=` among its boot arguments.
- **The tablet drew these colours.** `logs/lab55/0845s-opengl-window.txt` and `logs/lab57/0410s-opengl-window.txt` read every frame back: `corner 008040`, `corner ff8040`, in turn.
- **The times fit.** The tool was written on 24 December at 06:09 and is in day76 (06:25). The first sighting was with build 80 (09:38), the next with day90, then day104. The monitor session of
  23 December, before the tool, did not report a block.
- **The monitor was a coincidence.** A real monitor means a person with an everyday image. The pretended one was used in lab modes that skip `collect()`.
- **Why 40 screenshots never showed it.** Of all rounds only 55 and 57 opened the window, and neither took a picture while it was there. All rounds from 58 to 98 ran in modes that skip it.
- **The colour is not a pattern of memory.** Cleared memory is black, and an empty video picture is a flat green. FF8040 is exactly (1, 0.5, 0.25). In our tree, the shared drivers and the tools only this window
  draws it; two host tests of `GopFramebuffer` use the number too, but no image contains them.

## Causes, ranked

1. **The test window.** Explains the place, size, colour, flicker, the pauses, the first date, and why no lab round showed it. Patch 0001.
2. **Something in WindowServer's own picture** (texture pool, swapchain images, compressed and linear layouts mixed). One real case exists, round 60, but it looks different (below).
3. **The GPU's turn.** Not the cause of the old sightings: day80 and day90 turned with the processors; `baldur-gpu-turn=2` came with day104. For day104 see the next section.
4. **The panel's hardware path** (a cursor or DMA pipe left on, underruns). Refuted by the logs, see below.

## The GPU's turn, looked at closely

- **Where the corner is.** Turned by 90, picture (x, y) is panel (y, 3039 - x). The bottom left of the desktop is the panel's last column and last row: the last pixel of the buffer. For the processors it is the
  first tile of band 118 of 0-118; the test window is in bands 99-113. The GPU has no bands: one CP_BLIT turns the whole picture.
- **A picture not drawn yet.** The turn is submitted in the same ring behind WindowServer's work, begins with the caches invalidated and ends with them cleaned (`GpuTurnPreamble.h`, `GpuTurnPackets.h:84-85`). It
  is submitted before the display reads the fences, so the wait covers it as well.
- **A late picture.** `gpuWasLate()` takes the buffer out of the rotation until the GPU is done, so the processors draw into another one. One hole is left: when all buffers are taken for 30 ms, `Rotation`
  can hand out the held one. That needs a late picture first, and there was none.
- **Counted.** Rounds 79 and 81-98: about 768,000 pictures turned by the GPU, 0 late, 0 lost, 0 wrong. Every 64th was compared with its source at 24 places, always including the four corner pixels.
- **Not proven.** Nothing checks that the plug-in's last write to the surface was submitted before the swap. If it came later, the turn would show an old or half-drawn picture, not a flat orange block.
  `nm-usecount` lets go of a window's buffer after 40 ms; that could show old content of one window, again not a flat colour.

## Other leads, and what became of them

| Lead | Result |
|---|---|
| A cursor or DMA pipe still staged on the panel's mixers (`baldur-dp.md`, `community.md`) | Refuted: in round 90's register words the panel uses the pipes VIG 0 and 1, and every other layer word is 0 |
| Underruns with a monitor attached | Not supported: "too slow for a frame" 0 times in rounds 20-98; round 74 with the real 4K monitor: 44,069 frames, none |
| The monitor's frames overlapping the panel's buffers | No: 0xBE000000 and 0xC0000000 against 0xFC800000, 0xBA000000 and 0xBC000000 |
| Texture pool (`patches/nm/0003`), triple buffering (`0006`) | Neither draws anything of its own |

### Round 60 is another fault

One picture of its film (number 61, at 2.07 s, 66 ms long) has a dark green area (32, 80, 24) with a brighter upper edge and stairs along its side. It touches the left edge at y 384-992, about a third of the
way down, and covers 13 % of the picture, while the lock screen came up. It was in WindowServer's picture, so the turn did not make it. That round ran the newer plug-in series (look84n); round 59 with the old series
(look84o) does not have it. It is a fault of its own: worth looking for when the newer series is tried again, not the orange block.

The films of rounds 59, 60, 63, 64, 66 and 68 hold no other change at the bottom left. A film made with `baldur-gpu-turn=2` was empty until now, because the recorder was only called when the processors turned; patch 0002 changes that.

## How to confirm it

In this order; the first two need no build.

1. **Read the day104 session's reports, before macOS starts again** (the next start overwrites them) and before anything moves the file the log lives in. In Android: `python3 tools/pull-lab.py <new number>`. Every
   `NNNNs-opengl-window.txt` in `index.txt` is one flash of the window, at that second after the start. The owner's sightings should fall on them: from about 3 min 40 s on, every 5 minutes.
2. **Show it to the owner.** On the tablet, with nothing over the bottom left corner of the desktop, in Terminal: `/private/var/ngpu/bin/baldur-gl-window --colours`. Is that the block?
   If so, `sudo launchctl bootout system/org.unixnu.baldur-lab` ends it until the next start.
3. **Build with patch 0001.** The block should be gone for good.
4. **Add patches 0002 and 0003, and `baldur-corner=2` to `baldur-boot-args` in `board.toml`,** if it is not the block, or if one is seen again.

## Catching any other block in the act

Patch 0002, `baldur-corner=1` (a line) or `2` (a line and a picture); without the argument nothing happens. After every picture it reads eight places of the panel's buffer: in each corner of the desktop the 64 x 64
pixels at the very edge, and those that begin 128 pixels in. The second set is needed: the test window begins 80 pixels in, so a look at the edge alone would miss it.

A place that turns into one flat colour begins a block. It is told in one line when it has gone, when it has stayed for two seconds, or after ten. If more than two corners change at once, the whole picture has
changed (a fade, a full screen), which is not a block. At most six lines a minute; what was left out is counted in the next line.

```
BALDUR Corner: bottom left, 128 px in, picture 5120 at 264.310 s: 008040 ff8040 008040 ... after mixed, 10 colours; x 80-399, y 1584-1823, bands 99-113;
  in macOS's picture too; by the GPU, 1100 us, done after 1300, 4000 us after the swap; 80 pictures, 480 ms, then gone
```

(One line in the log; the numbers are an example.) How to read it:

| In the line | Meaning |
|---|---|
| 008040 and ff8040 in turn, x 80-399, y 1584-1823 | The test window. The numbers can be slightly different after WindowServer's colour matching |
| `in macOS's picture too` | WindowServer or an app drew it: look at the plug-in |
| `NOT IN MACOS'S PICTURE` | The turn or the panel's memory: `by the GPU` or `by the processors` says which way |
| Seen by the owner, but no line | Behind the buffer: the display controller or the panel. Or it is not flat, or it is somewhere else |

With `2`, the desktop at an eighth of its size (380 x 238) is kept for each block that came and went, twelve at most in one session; `pull-lab.py` (patch 0003) saves it as `NNNNs-corner.png`. Text cannot be read at that size,
but it is a picture of the owner's desktop: it stays in `logs/`. The lab's other reports leave room for these twelve.

Cost: at most 128 reads of the panel's memory a picture, by estimate 20 to 40 us; not measured. The picture takes about 1 to 2 ms, once per block, also an estimate. It is meant for finding a fault, not for every day.

## The patches

In `work/drivers/corner/`: `patches/`, the originals (`a/`, `tools-a/`) and the edited copies (`b/`, `tools-b/`).

| Patch | Applied in | What |
|---|---|---|
| `0001-no-test-window-on-everyday-images.patch` | `src/UniXNU-baldur`, `patch -p1` | `lab.sh`: the window only when `baldur-lab=` is set |
| `0002-tell-a-block-in-a-corner.patch` | the same | `PanelCorner.h` (new), `PanelTurn.cpp`, `BaldurLab.cpp` and tests: the detector; the film works when the GPU turns, too |
| `0003-pull-lab-corner-pictures.patch` | the lab folder, `patch -p1` | `tools/pull-lab.py`: saves the kept pictures. An unpatched one stops with an error at such a report, or saves rubbish |

Checked on the Mac: the patches apply to today's source; `tests/panel_corner.cpp` passes, with the test window at its real place and both ways up; `tests/panel_turn_ways.cpp` passes with its 22 scenarios and five new ones,
among them a block that only the GPU's turn leaves; both kernel files compile with the kernel's own flags, and `check-undef.py` says 0 missing. Not checked: anything on the tablet, and the thread that writes the kept picture, which has no
test on the Mac.

## Left to do elsewhere

- `docs/baldur-dp.md` (lines 3-10) and `docs/community.md` (the row of chenyuhao0628's Gen 4 port) still name the cursor pipe as the first lead for this block.
- An everyday image runs the whole collection every five minutes: samples of WindowServer, `ioreg`, `log show`, and a video test of 20 to 50 s. That costs power and smoothness while somebody uses the tablet. One collection after the start,
  or none, would do. Patch 0001 only takes the window out.
