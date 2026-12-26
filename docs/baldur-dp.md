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

