# baldur-dp: a monitor on the Y700 Gen 5 under macOS

**24 December, build 80, used by hand: the whole desktop is on the monitor (Xiaomi Mi 27 NU, 3840 x 2160, 60 Hz).** Two things are open: another resolution
cannot be chosen in System Settings, and while the monitor was attached a coloured block of about 2 x 2 cm flickered now and then in the bottom left corner of the
tablet's own screen. That session's kernel log was lost. Seen again on 2026-12-24 (day90, 4K monitor): orange and blue, about 2 x 2 cm, bottom left.
**Explained 2026-12-26 (docs/corner-block.md):** the block is our own OpenGL test window, `baldur-gl-window --colours`, which the periodic collection
of the day images opened every five minutes, orange and dark green in turn; nothing in the display path. Day images from day105 on open it only in
tests nobody watches. The cursor lead (a DMA pipe staged on the panel's mixers by the boot firmware) was ruled out by round 90's register dump.

Status 2026-12-23: with a 4K monitor (Xiaomi Mi 27 NU) on a USB-C cable the link trains at once (four lanes) and macOS's desktop appears at
3840 x 2160, 60 Hz, as 1920 x 1080 with two pixels a point. Two faults were seen on it and are changed, the changes not tried on the monitor yet:

- **Only the left half was there.** Over 2560 wide the picture is drawn by two pipes on a pair of mixers. The mixers of a pair share one picture
  (source split): the right pipe has to stand at x = half the width, and both mixers have to name both pipes. Ours stood at x = 0.
- **Black after choosing another resolution**, also after plugging in again. The change was told to macOS as an unplug and a plug. macOS then sets its own
  first choice, applies the user's choice, sees the next plug, and so on: 3840 x 2160 and 2560 x 1440 in turn, every 0.7 s. The mode is now changed in
  place: macOS keeps the display, the link is trained again, and pictures wait (up to 4.5 s) until the monitor shows the new mode.

Read through once more against Linux on the evening of the same day (paths, mixers, both pipes' addresses, blend stages, flush and timing are as there), with
these faults found in rarer paths and changed, on the hardware model only:

- When the same mode was started again (the monitor lost step, no frames for a second), both pictures in memory were blackened. macOS draws a still picture only
  once, so the screen stayed black until something moved. The picture stays now, and it is the one shown last.
- A second choice of a mode while the first was still carried out let macOS draw too early, for the wrong size.
- A monitor that drops its line whenever its link is trained again would have gone round for ever. After two such drops the next mode keeps the link.

- 24 December: a monitor on which the equalizer fails with training pattern 4 gets the same link once more with pattern 3, then 2, and only then a slower
  one. Lenovo's driver does the same; the idea comes from MiaM1ku's v0.2.5, whose other four fixes for unplugging were here already.

The monitor goes away once about three seconds after it is plugged in and comes back; it does the same on a Mac.

**Sizes between the monitor's own** (new, not tried yet): macOS may draw up to 5120 x 2880 for the monitor, half to twice the mode's size, so that a 4K
monitor can also "look like" 2560 x 1440 with two pixels a point. `BaldurDpFit.h` mixes every pixel from its four neighbours, on the processor with
vector registers: 8.6 ms for 5120 x 2880 to 3840 x 2160 on an M3, the tablet's own time is logged with the first picture of each size (`picture from macOS, ... made in N us`; more
than 16700 means every second refresh) and after 100 pictures (`is fitted to`). The plain
2560 x 1440 with one pixel a point is still there; the monitor scales it up itself and it looks soft.

Package `package/BaldurDp`, archive `libBaldurDp.a`, build `scripts/build-baldur-dp.py`. Firmware: none. User space: nothing to install.
`baldur-dp` is 0 unless a boot argument says otherwise.

## What to plug in where

- **The monitor goes to the bottom connector**, the one at the long edge (Android's `port0`; a cable there shows up as `/sys/class/typec/port0-partner`).
  The side connector, at the short edge, has no DisplayPort lines.
- **The USB hub stays at the side connector** (`baldur-usb=2`). Both work at once: USB 2 does not use the lanes DisplayPort takes.
- `baldur-usb=3` uses the bottom connector's fast lanes itself. DisplayPort then only listens.
- Best first try: a USB-C to HDMI or DisplayPort adapter or dock that has its own USB-C power input. It then does not need the tablet's 5 V.
- The adb/fastboot cable must leave the bottom connector first.
- A hub that has only USB sockets shows as "no DisplayPort" in the log.

## Boot arguments

| argument | effect |
|---|---|
| `baldur-dp=0` or absent | nothing: no thread, no log |
| `baldur-dp=1` | listens to the connector and logs; reads clocks and free display paths; writes no register |
| `baldur-dp=2` | works |
| `baldur-dp-display=0` | no display for macOS: the monitor shows colour bars with a white frame and a grey ramp |
| `baldur-dp-mode=1080` | 1920x1080 at 60 Hz before the monitor's own wish |
| `baldur-dp-wide=0` | nothing over 2560 wide or 300 MHz (no two-pixel, two-mixer path, so no 4K60) |
| `baldur-dp-rate=1..4` | at most RBR, HBR, HBR2, HBR3 |
| `baldur-dp-test=<s>` | the DisplayPort block's own test picture for so many seconds (at most 60) before ours; not with wide modes |
| `baldur-dp-pretend=<s>` | after so many seconds a pretended 4K monitor without a cable (macOS's side only: modes, hot plug, `baldur-screens --list/--try`) |
| `baldur-dp-pretend-cycle=<s>` | the pretended monitor pulled and plugged again every so many seconds (unplug/replug on macOS's side; build 87) |
| `baldur-dp-wait=2` | the thread that copies the pictures sleeps while it waits for the GPU and for the refresh; absent or 1: it asks (kernel 120, not run yet; `performance.md`, "The monitor's waiting and the GPU's floor") |
| `baldur-dp-direct=0` | the way back to copying every picture. Since kernel 141 the display controller reads WindowServer's surface itself where a picture is the whole screen, no copy, unless this word says 0 ("Direct scan-out" below; proven on the 4K monitor in log 195). `=2`: and the processor's cache is cleaned of the surface first, should stale pixels show. `debug.baldur_dp_direct` changes it while running; 0 copies again from the next picture |

`baldur-battery=2` is needed: the battery driver owns the channel on which the connector reports.

## Test rounds

1. `baldur-dp=2 baldur-dp-display=0 baldur-dp-mode=1080`: the hardware alone. Colour bars, or a last log line that names the stage.
2. `baldur-dp=2 baldur-dp-mode=1080`: macOS on the monitor. Then unplug, plug in again, choose another resolution.
3. `baldur-dp=2`: the monitor's own mode, up to 4K60.

## What the log shows

Lines begin with `BALDUR Dp:`. Before each risky step a `next: ...` line is written to flash at once: **if the machine stops, the last one names the
step.** In order: `connector:` (alternate mode, pins, orientation, monitor there), `combo PHY`, `AUX: works. DPCD ...`, `adapter:`, `monitor:` and
`mode N:` (no serial number is logged), `training ...` per round with the state of every lane, `training: done`, `pixel clock`, `picture on the link`,
`display path`, `first frames: N in M ms (K expected)` and underruns, `display: hot plug 1 told to macOS`, `display: first picture from macOS`,
then `showing for N s` with frame and underrun counts.

Three failures with the same monitor end the attempts until it is pulled. Everything that was changed is then put back.

## What it does

1. Asks the power firmware (PMIC-GLINK, owner 32780) for connector reports and acknowledges each one.
2. When a monitor is there: AUX clock, PHY for AUX, side-band switch, DisplayPort controller. Reads capabilities and EDID.
3. Trains the link: the fastest rate first, slower ones next, then half the lanes.
4. Sets pixel clock and timing, and a second path in the display controller out of blocks nobody uses. The panel's blocks are only read.
5. Shows macOS a second display of the panel's kind. It exists, unplugged, from boot on. macOS learns of the monitor through a hot plug.
6. A thread copies each picture into one of two buffers (0xbe000000, 0xc0000000) and changes them at a refresh.

## Which modes fit

| pins | lanes | most (HBR3) | 4K60 (594 MHz) |
|---|---|---|---|
| C, E (plain adapters) | 4 | 25.9 Gbit/s | yes, HBR2 is enough |
| D, F (docks with USB 3) | 2 | 12.96 Gbit/s | no (14.3 needed); 4K60 with short blanking (533 MHz, 12.8) fits |

**2560x1440 at 120 Hz and more, a fault found by reading (28 December):** two mixers are taken by width only, and one mixer cannot give more than about 479 million pixels a second.
MiaM1ku's port shows a red screen there on the same tablet (`73aedc2`). The change with its test is `work/drivers/dp-mixers/`, taken by dp-direct, in kernel 127 (as rebuilt on 28 December at 12:12).
Two mixers end at 1,064 MHz: 3840x2160 at 120 Hz with short blanking (about 1,076) would fit four lanes of HBR3 and is refused by `0002`, because it would be the same red screen.

At most 5120 wide. No DSC, no 10 bits, no MST: a dock with two outputs shows one. Sound: `baldur-dp-audio.md`, not tried yet.

## Board differences

Lines: `hwinfo/live.dts`.

| what | iceland | ours | where |
|---|---|---|---|
| connector | the only one | **bottom** (USB port 0) | `sde_dp`, 36138 |
| side-band switch | WCD939x | **FSA4480**, I2C 0x43 on GPIO 52/53 | `qcom,dp-aux-switch` |
| DisplayPort controller, PHY, clocks | 0x9ad2000, 0x88e8000, 0x9ba2000 | the same | 36138, 25673 |
| orientation | GPIO 60 | the same; the firmware's report decides | 25600 |
| lanes, rate | 2, HBR2 | 4, HBR3 | Linux on this tablet |
| highest pixel clock | | 675 MHz | `qcom,max-pclk-frequency-khz` |

MiaM1ku's `DpPort.h` for this tablet also names the WCD939x. The device tree and Linux say FSA4480; that is what the driver uses.

## Not known until it has run

- HBR3 needs the display rail high. The panel driver raises it; that this is enough is an assumption.
- There is no vote for memory bandwidth. The underrun counter tells whether one is needed.
- At 4K60 the copy moves 2 GB/s with the CPU.
- The external display borrows a function of Apple's at a fixed address (`hotPlug_notify`, 26C5035r only). Its first instruction is checked first.
- Whether the tablet gives 5 V to an adapter without its own power under macOS.

## The copy, measured (rounds 72 and 74)

Every picture for the monitor is copied by the CPU from WindowServer's buffer into the fixed frames the controller scans (33 MB at 4K).
Build 98 times the copy apart from the wait for the GPU; build 99 splits it across four threads (`debug.baldur_dp_copy_threads`, boot
`baldur-dp-copy-threads`, default 4). Round 74, the real monitor on the long edge: the copy itself 2.9 to 3.7 ms a picture at rest and
3.6 to 4.6 ms during animations, against 3 to 4 and 6 to 10 ms on one thread in round 72. The threads buy little: the copy is bound by
the memory path. At 60 pictures a second that is 2 GB/s of traffic and about 3 ms of a core each picture, a share of the heat the owner
feels with the monitor attached. The way out is no copy: the controller scanning a buffer WindowServer draws into (the monitor needs no
turn, unlike the panel), as Apple's own displays work and as chenyuhao0628's "DPU zero-copy flip proof" does on the Gen 4
(docs/community.md). That is the next piece of work on this path.

The panel path's register dump (`choose(tell)`, build 97) is written at the engine's start, and the kernel's message buffer holds 1 MiB
(the kernel's cap), about 13 minutes of macOS: by the end of a lab round it is gone. From round 76 the lab saves the buffer at 150 s
(`dmesg.txt.gz`), with the monitor's attach and the dump still in it, when the monitor is attached before the test starts.

## Direct scan-out (`baldur-dp-direct`, kernel 127; on by default since kernel 141)

Written 28 December 2026 as `work/drivers/dp-direct/` (three patches, README with the tests); item 8b of `plan-performance.md`.

**Run once, log 162 (kernel 127 of 12:12, `images/baldur-m3-dpdirect-lab.img`, the Xiaomi 4K60 monitor plugged after the Apple logo):** the picture was
there, but every picture was copied (`scanned directly: 0 pictures, … 300 off`): `SMMU: entry 0 shares the display's bank 2` and `the display's stream does
not translate: every picture is copied`. The touch driver routes its two DMA streams (0x536, 0x523; entries 0 and 1) to the display's bank 2, as the bank
that passes addresses unchanged, and the Wi-Fi and audio drivers copy that route; their memory lies above 4 GiB, which our 32-bit table does not reach, so
turning translation on in bank 2 would have faulted their DMA. The first version refused, rightly, and the round measured the copy path (`made in 4138 us
on average (the copy itself 3611)`, as log 153). The second version moved the stream to a bank of its own.

**Run again, log 166 (kernel 127 of 15:19, `images/baldur-m3-dpdirect2-lab.img`):** refused once more, now with the reason: `SMMU: entry 0 shares the
display's bank 2: the stream gets bank 77 of its own`, then `SMMU: bank 77 does not keep its setup (attributes 0001f000, 64-bit 00000001, control 00000127,
table 004e0008 e8c59000, TCR 00038062 00803520, MAIR 00000044, fault 00000400)`. Every word read back as written but the control word: 0x127 for the 0x1127
written. Bit 12 (ASIDPNE) is not kept by this SMMU; the USB driver's bank reads 0x27 for the 0x1027 it writes and verifies only the M bit. The 0x400 in the
fault word is the read-only FORMAT bit (bank 2 shows it too in the panel's line). So the second version's own verification, added after the review, was
the refusal; the rollback left bank 77 off and the route unmoved, the panel and the touch went on, and the round measured the copy path again. Third
version: the control word is still written as Linux writes it, but only M, TRE, AFE and CFRE are required back (the log prints what it reads: `control
00000127`), and the model keeps bit 12 out and the FORMAT bit in, as the tablet does.

**Run, log 195 (29 December, 10:17 to 10:24, the owner and the 4K monitor, `images/baldur-m3-dpdirect3-lab.img`): engaged, and the picture is
zero-copy.** The table was ready at 70 s (`table at 0x8ea0cb000, 4 windows of 64 MiB from 0x40000000`), the panel started at 75 s on bank 2 as before.
The monitor came at 199 s: `next: translation for the display's stream`, `SMMU: entry 0 shares the display's bank 2: the stream gets bank 77 of its
own`, `SMMU: the display's stream translates: entry 2 80020800 -> bank 77 (its own; bank 2 is shared with others and stays as found), control
00000127, table 0x8ea0cb000, ASID 78`, the first frames 31 in 508 ms with no underrun, then `first picture from macOS, 2560x1440 of 2560x1440, scanned
directly, pointed to in 2599 us`. The owner's unplug at 202 s and the 4-lane replug at 204 s went through with the translation on: `first picture from
macOS, 3840x2160 of 3840x2160, scanned directly, pointed to in 706 us`. Every look at 4K until the unplug at 403 s (5688 pictures in 199 s): `300
pictures: made in 142 to 3268 us on average (the copy itself 0)`, `a processor busy for 279 to 491 us each` (log 153's copy path: 4723 us made, 3611 of
them the copy), `scanned directly: 300 pictures, taken up 9115 to 12919 us after the flush on average, 15967 to 17213 at most, 0 later than one and a
half refreshes; copied: 0 not whole, 0 half float, 0 stride, 0 too large, 0 no window, 0 pages, 0 not translated, 0 gone, 0 late; 6 surfaces mapped, 0
SMMU faults`, the last `showing for 133 s: … 0 looks with underruns (+0), 0 AUX retries`. The panel and the touch went on. The owner's feel: dragging
fine; enlarging a window to full screen with the green button still drops frames clearly, leaving full screen less so (below). The monitor was unplugged
at 403.1 s (`connector: empty`, `the monitor has left`, `everything is given back`), a cable came back reversed at 406.9 s without DisplayPort (`no
DisplayPort, mux 1, pins -, reversed`), and at about 412 s macOS began an orderly restart (`restart or power off begins` at 414.6 s, PSCI reset at
420.1 s), before the 500 s collection; nothing from the display path after 403.2 s, no fault, no give-up, no panic. The cause of the restart is not in
the display's lines.

*The take-up delay.* `taken up N us after the flush` runs from the flush to the first refresh at which the pipe names the new address; the copy thread
sleeps until just after the next refresh (`forRefresh`), so the figure is the wait for that refresh plus the wake-up margin. The controller takes a new
address only at a frame start, so the most is a refresh (16667 us) and the margin, as seen (17213 at most), and an average of 9 to 13 ms rather than the
8.3 ms of evenly spread flushes says WindowServer hands its pictures over 4 to 7 ms after a refresh on average, each then waiting out the rest of the
period. That is the one frame of latency of refresh-aligned flipping, the hardware's and WindowServer's, not the driver's, whose own part is the 0.3 ms of
processor; nothing to tighten. The line could count refreshes (0, 1, 2 or more) instead of microseconds, since below a refresh the figure is only phase.
The first look at 2560x1440 averaged 16157 us: those 144 flushes all came right after a refresh.

*What the line lumps together now.* With the copy at 0, `made in` is the wait for the GPU to finish the picture (macOS hands it over before it is) plus
the mapping of a surface the windows do not hold yet (its pages walked, the window's table filled, cleaned and invalidated; a known surface costs two
register writes). The three long pictures, 79977, 51630 and 44273 us in the looks at 210, 226 and 232 s, fell where the three 4K surfaces were first
mapped and also where the owner enlarged windows; the line cannot tell the two apart. The first thing to add to the log is that split (the GPU's wait and
the mapping each with their average, most and the count over a refresh) and a count of hand-over gaps of two refreshes or more, which is WindowServer
skipping a picture itself.

**For the everyday image.** (1) The word, done in kernel 141: the everyday words are at the first line's limit of 1000 bytes (`local/scripts/d108.sh`),
with no room for `baldur-dp-direct=1`, so the default in `BaldurDp.cpp` is 1 since kernel 141, with `=0` the way back and `=2` the cache-cleaning
variant as before. (2) The panel's check at its start, done in kernel 141: `BaldurGopDisplay/PanelScan.cpp`'s `untranslated()` refused a stream routed
to a bank that translates and fell back to one buffer for the whole session. Log 162 shows the monitor can come up before the panel's start (123.7 s
against 126.1 s), and a tablet booted with the monitor attached would have the stream translating at about 71 s, before the panel's 75 s. Now
`oneToOneBelow4G()` accepts a translating bank when it is the display driver's: CBAR type stage 1 with stage 2 bypassed, 64-bit registers, T0SZ 32, a
4 KiB granule, TTBR0 in use and aligned, and the two level-1 words for 0x80000000 and 0xc0000000 one-gigabyte blocks mapping themselves with the access
flag and reads for all; the words are read as the SMMU reads them, from memory, which the display driver cleans for the SMMU's sake and writes once,
before the route ever moves. `tests/panel_scan.cpp` has the SMMU as the boot loader leaves it (three buffers), the monitor's stream translating at the
start with the real table built by `BaldurDpDirect.h` (three buffers) and a translating bank with another table or a wrong configuration (one buffer,
twelve wrong forms). (3) Sleep: the everyday words leave `baldur-sleep` out, so macOS does not sleep and whether the SMMU keeps bank
77 across a sleep does not arise yet; when sleep comes, the bank's control, table and route must be re-read at every mode and the setup done again if
lost (today `on` is believed for good). (4) Then the everyday acceptance: the day check (600 s), the drag round (480 s) and the 900 s round of
animations with the monitor attached, watching `no window` (a full-screen app brings surfaces of its own; four windows of 64 MiB hold four 4K surfaces)
and `surfaces mapped`, then the owner's order: the lift, the hub, the monitor, and a night of use with the monitor.

*The frame drops when enlarging to full screen.* The display path's part is gone: a picture costs 0.3 ms of processor and is on the monitor at the next
refresh. What drops is composition: the zoom animation redraws a 3840x2160 layer with filtering every refresh, more pixels than the panel's and on top of
the panel's own composition, at the GPU's level of the moment (`iceland-gpu-perf=14` in the words). To measure, in the resize lab's round with the
monitor: the GPU's wait per picture split from the mapping as above, with its count over one and over two refreshes during the animation; the hand-over
gaps (WindowServer's own skipped pictures); the GPU's clock and busy time through the animation (the `gpu-clock-*.txt` the drag round collects); and the
same animation on the panel alone for the ratio. If the GPU's wait carries the drops, it is the boost rule's territory; if the gaps do, WindowServer's.

**Why there was a copy.** The DMA pipes' address registers hold 32 bits, and the memory macOS owns begins at physical 0x8c0000000. So every picture went
through one of two 32 MiB frames in low DDR (0xbe000000, 0xc0000000), 4 ms of a processor each at 4K60 (log 153: `made in 4723 us on average (the copy
itself 4207)`).

**What the pipes read now.** The display controller's memory accesses carry stream 0x800 in the apps SMMU (the panel's pipes too). The boot loader routes
that stream to context bank 2, stage 1, with translation off (control word 0xe0; the panel driver prints it at its start), and on this tablet that bank is
everybody's one-to-one bank (above). So `BaldurDpSmmu.h` gives the stream **a bank of its own**, always: the idle one from the top (no entry routes to it,
translation off, stage 1 or never typed, no fault, not a stage-2 bank; never bank 0 nor the last two, which firmware uses, as the USB driver chooses; on
the tablet bank 78 is the USB's, so 77), with bank 2's attribute word copied (stage 1, stage 2 bypassed, VMID 0), 64-bit descriptors, the controls (TCR2,
TCR) before the table registers, our table, an ASID no other bank uses, translation on, and every word read back and compared; then, last of all, the
stream's route (S2CR of entry 2) is pointed at it and everything the SMMU cached for the non-secure world is dropped (`TLBIALLNSNH`, `TLBGSYNC`,
`TLBGSTATUS`; the other banks' translations fill again). Bank 2 and the others' routes are not written. Once the route is written the bank is never
switched off again: if the route does not read back or the SMMU does not finish the drop, the bank stays on with our table (the panel reads one to one
through it either way) and direct scan-out is refused. Refused, with the reason in the log, unless exactly one match covers the stream, its mask covers at
most the controller's second stream (0x802), it is routed to a stage-1 bank with translation off and no fault pending, a bank is idle and every write reads
back (the method of UniXNU-iceland's P123-88B on the same chip, the bank choice and checks of our USB driver). The second stream (0x80020800: 0x800
and 0x802) then translates through the same table; it is the controller's own, nothing of macOS uses it. Translation stays on until the next boot; a
second plug does not set it up again.

**The table** (`BaldurDpDirect.h`; VMSAv8-64, 4 KiB granule, 32-bit input, so a level-1 walk with four entries; 131 pages in one allocation, cleaned to
memory after every change because the SMMU walks memory, not our cache):

| input | what |
|---|---|
| 0 to 1 GiB, and 1.25 to 2 GiB | nothing: a fault, reported and ended (the bank does not stall), later accesses go on |
| 0x40000000, four windows of 64 MiB | one surface each, its pages in level-3 entries; every empty entry points at one black page, so a wrong row shows black, never a fault |
| 2 to 4 GiB | one to one, two 1 GiB blocks: the panel's buffer (0xfc800000), its spare frames and our two frames read as before |

Attribute 0 is Normal, not cached (what the controller's reads are today). Entries are not global and tagged with an ASID no other bank uses; after a
window changes, that ASID's entries are invalidated and the SMMU asked to finish (`TLBIASID`, `TLBSYNC`, `TLBSTATUS`).

**A picture.** The copy thread takes a swap as before, waits for the GPU's fences as before (the surface may still be drawn into when macOS hands it over),
and then, with the word on: if the picture is the whole screen (source and target the mode's size, 8 bits a channel, stride at most 65535 bytes and a
multiple of 64, rows within the surface and within 64 MiB), the surface's memory descriptor is retained and prepared, its physical pages (16 KiB each under
macOS, four entries each) written into a window, and both pipes' address and stride registers point into that window (the right half of a two-mixer
picture at half the width, as before); then the flush. Four windows, the surface's descriptor pointer the key: WindowServer's three or four surfaces of a
display stay mapped, a picture of a known surface costs two register writes and a flush. The thread then waits (asleep with `baldur-dp-wait=2`) until the
controller has **taken the picture up**: the frame counter moved, the flush bits are clear, and the pipe's own status word (+0x64) names the new address
(a pipe that has never named one is believed after two frames, unless it names the picture before); only then is the swap completed, so WindowServer never draws into a surface the pipes
still read; and only then is the window of the picture before free again. A copied picture in between (not whole, half float, scaled) frees the window the
same way, once its own flush is taken up. A surface's stride that is not the frame's is written back by the copy path. After a mode restarts in place
(`inPlace`), the last direct picture is shown again where it still fits, so the monitor does not keep the frame of an old copy.

**What the log shows.** At start `direct scan-out (baldur-dp-direct=1): table at …, 4 windows of 64 MiB from 0x40000000`; at the first mode `SMMU: entry 0
shares the display's bank 2: the stream gets bank 77 of its own` and `SMMU: the display's stream translates: entry 2 80020800 -> bank 77 (its own; bank 2 is
shared with others and stays as found), control 00000127, table …, ASID …`; the first picture `first picture from macOS, 3840x2160 of 3840x2160, scanned
directly, pointed to in N us`; every 300 pictures the known `N pictures: made in … (the copy itself 0)` line, the copy figure 0 being the proof, followed by
`scanned directly: N pictures, taken up within a refresh and a quarter N, within two and a quarter N, later N (… us after the flush on average, … at most);
copied: … not whole, … half float, … stride, … too large, … no window, … pages, … not translated, … gone, … late; N surfaces mapped, N SMMU faults` (until
kernel 141 the take-up was `… us after the flush on average, … at most, N later than one and a half refreshes`), then, since kernel 141, `scanned directly:
waited for the GPU … us a picture on average, … at most, N pictures over a refresh; mapped and flushed in … us on average, … at most, N over a refresh (the
pictures scanned directly only)` and, after every `made in` line, `handed over: N gaps of two refreshes or more within a second, N pauses of a second or more`
(how far apart macOS's pictures come, stamped when the work loop takes them: in an animation a gap is a picture macOS did not hand over in time). When the SMMU refused, the mode's line
reads `the display's stream does not translate (REASON): every picture is copied`, preceded by the SMMU line with the numbers, and every `scanned directly`
line ends with `; the stream does not translate: REASON`. The reasons: `no table within 40 bits`, the layout ones (`the stream is not routed to a bank`,
`more than one entry covers the stream`, `the stream's entry covers other streams too`, `the stream's bank is not stage 1 with translation off and no
fault`), `no bank is idle`, `no ASID is free`, `the bank does not finish a TLB invalidation`, `the bank does not keep its setup` (log 166's), `the stream's
entry changed meanwhile` (all of these leave nothing routed to our bank), and after the route write `the stream's route write was ignored`, `the stream's
route changed unexpectedly` and `the SMMU did not finish dropping the old route` (the bank stays on, and `the stream's route is in doubt from an earlier
try` is the answer to any later try). The `showing for … s` line's `looks with underruns` must stay at 0 as in log 153. A refused access
prints `the SMMU refused the display's access to … (fault …, syndrome …)`. Giving up prints `direct scan-out is given up for this plug: …` with the pipe's
error words.

**What can go wrong, and the way back.**
- *Underruns.* The pipes now fetch from pages anywhere in DDR through the SMMU's TLB (one entry a 4 KiB page) instead of a contiguous frame: more
  misses, each a table walk. Three underruns after the first direct picture give direct up for the plug; `baldur-dp-direct=0` (or the word absent) keeps the
  copy entirely. The frame's stride and the surface's are the same at 3840 wide (15360), so the fetch pattern differs only in the pages.
- *A picture shown before it is finished.* Two guards: the GPU's fences are waited for before the flush (as the copy did), and the swap is completed only
  after the latch. What is not guarded: a surface WindowServer draws into with the processor after the swap (software drawing) would show stale pixels
  from memory, since the pipes read memory and the processor's cache may hold newer lines; `baldur-dp-direct=2` cleans the cache of the surface for every
  picture (by physical segments, about the copy's cost in bus traffic but no processor time per pixel). Try 2 only if 1 shows torn or old pixels.
- *A latch that never comes.* After a refresh and a half without the pipe naming the new address, the picture is copied and shown the old way, and direct is
  given up for the plug (windows stay mapped and their surfaces retained until the unplug, at most four).
- *An SMMU fault.* The engine thread reads the bank's fault word every second; any fault ends direct for the plug. The panel's accesses go through the same
  table (one to one), so a fault there would show as a hole on the panel too: it has not been seen in the model, and `tests/direct.cpp` walks the identity
  part, but the first run decides.
- *The panel.* Translation is switched on while the panel scans: its bank is complete before the route moves, and its addresses translate to themselves
  through the new bank. If the panel went black at the first plug of a monitor, the bank's table or attributes are wrong: boot without the word. Known and
  left alone: the panel driver's own start (`BaldurGopDisplay/PanelScan.cpp`, `untranslated()`) accepts the display's stream only untranslated or bypassed;
  it runs once at boot (log 162: 95 s, long before any plug), so a translating bank does not reach it today; should the panel ever restart its flips after a
  plug, that check would refuse them, and it would then have to accept a bank whose table is ours. A follow-up for that driver, not for this series.
- *The other drivers.* The touch, Wi-Fi and audio drivers pick "any entry whose bank passes addresses unchanged" when they start; after the move, entry 2's
  bank translates, so a driver starting later would not copy it (bank 2 through the touch's entries stays the one they find). The USB driver takes the idle
  bank from the top the same way we do; both check the bank right before taking it, and the two run minutes apart at boot.
- *Memory.* A direct picture pins the surface (prepare) while it is in a window: up to four surfaces, 33 MiB each at 4K. A window is emptied (black, the TLB
  rid of it, the SMMU asked to confirm) before its surface is let go of, so the controller cannot reach freed pages; a window on the screen is never written to.
- *Reviewed.* GPT-6.3 Astra read patches 0001 and 0003 (public text only) and named nine points; seven changed the code (a busy window could be remapped, pages
  were unpinned before the TLB invalidation, the latch believed a pipe that named the old picture, the lock order at a restart, segment lengths, a stale
  re-show after a copied picture, a cache clean that failed went on); the masked match (above) and the unplug order were judged and kept. The second
  version (the bank of its own) was reviewed again: twelve points; seven changed the code (every written word verified before the route moves, both halves
  of the table register included; controls before table registers; the table address within 40 bits; stage-2 banks never taken; a match mask wider than
  the controller's two streams refused; a bank is never switched off once the route was written to it; the in-place path removed, one path only). Kept,
  as judged: the route of a scanning stream is changed live (the panel's memory translates to itself in both banks, and the bank is complete before the
  route moves; there is no quiescing the panel), the global invalidation after the route change (the SMMU may cache the stream's mapping; the others'
  translations fill again), the idle-bank choice by inspection (no common owner of the SMMU exists among the drivers; the USB driver inspects the same
  way, minutes earlier at boot), the ASID choice by inspection, and the windows' rewrite order (a window is never rewritten while a pipe reads it, and it
  is emptied and invalidated before it is filled). The third version (after log 166) was reviewed once more: the TLB sync and global invalidate words are
  written all ones (a Qualcomm hypervisor drops a store of the zero register, Linux's dummy value), a doubtful route move is never tried again, the
  entry's words are re-read right before the write, and the control, MAIR and TCR2 words are compared field by field; ASIDPNE and HUPCF are still
  written, bank and ASID are still found by inspection.
- *The GPU still drawing* is the fence wait, unchanged; the new danger is only the one above, drawing after the swap, which the retire-after-latch rule
  removes for the next swap's surface.

**To compare with log 153** (4K60, the copy): `made in 4723 us on average (the copy itself 4207), the longest 13912 us`, `a processor busy for 3634 us each`,
`0 looks with underruns`. With direct the same line should read `made in` well under 100 us with `the copy itself 0`, `a processor busy for` a few hundred
us (the fence and the latch waits), and `scanned directly: 300 pictures` with copied counts at or near 0 while nothing but the desktop is drawn.

## Dragging a window with a mouse on the monitor (29 December, rounds 208 to 213): not solved

**The complaint.** With a USB mouse a window on the 4K60 monitor moves in small jerks. By a finger, across both screens, the owner finds the same drag much smoother, though still behind a Mac on the same monitor. (The Mac was used with
its trackpad, so a mouse on it has not been compared.)

**Measured over SSH** with a small program that notes when the pointer, the window and the display's refresh move, and nothing else:

| | Tablet, mouse of 125 reports a second | Mac, trackpad |
|---|---|---|
| The monitor's refresh | even, 16.7 ms | even, 16.7 ms |
| Time between two moves of the pointer, middle / 90 % / 99 % | 8.2 / 11 to 13 / 17 to 20 ms; 8 ms expected | not comparable, macOS moves it once a refresh there |
| A step of the pointer against the steps beside it, middle 90 % (1 = even) | 0 to 2.4 | 0.5 to 1.4 |

A long gap is followed by a short one (neighbours correlate at -0.25 to -0.43). So reports look **handled late, not lost**. WindowServer's own log has the same spread while the measuring program is not running.

**Tried, one at a time, and not the cause:**

| Change | Result |
|---|---|
| macOS is told of a refresh by the display's own line counter (`BaldurDpClock.h`, `debug.baldur_dp_clock` 0/1) | the owner sees no difference |
| The USB timer looks every 1 ms and no longer every 4.5 (`debug.baldur_usb_look_ms`) | "a little better, not clearly" |
| The tablet's panel at 165, 120 and 60 Hz | all three the same |
| The processors' clocks as with a finger on the glass (`debug.baldur_cpu_as_touched`, every 15 s on and off) | gaps over 12 ms: 5.0 % with, 5.4 % without (the first stretch, when the drag had just begun, left out). The owner feels nothing |

**Where it stands.** The USB timer was never late (under 0.25 ms), but its record mixes the mouse with the network adapter on the same hub, so that the reports arrive evenly is likely and not proven. Next is a test without
hands: a mouse the kernel pretends, 125 even reports a second, on the pretended monitor. If that drag is as uneven, USB is cleared; if it is even, the hub or USB is the cause. **Built on 29 December as kernel 152** (`docs/baldur-mouse.md`: the mouse, the program that measures, the round `baldur-lab=610`, the image
`baldur-m3-mousedrag-lab.img`, and what each outcome would mean, written before the round).
