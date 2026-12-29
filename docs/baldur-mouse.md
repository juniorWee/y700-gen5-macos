# The pretended mouse: a drag nobody makes (`baldur-mouse=1`, kernel 152)

29 December 2026. Work folder: `work/drivers/mouse-drag/` (patch 0001, README). For the complaint and what has been ruled out so far see `docs/baldur-dp.md`,
"Dragging a window with a mouse on the monitor": a window dragged with a USB mouse on the 4K60 monitor jerks, by a finger it does not; the monitor's refresh
is even, the pointer's updates are not (middle 8.2 ms, 90 % at 11 to 13, 99 % at 17 to 20 for a mouse of 125 reports a second; a long gap followed by a short
one). The USB timer was never late, but its record mixes the mouse with the network adapter, so that the reports arrive evenly is likely, not proven.
This is the test without hands and without USB.

## What it is

| Piece | Where | What |
|---|---|---|
| The mouse | `package/BaldurTouch/BaldurMouse.cpp`, `MousePlay.h` | a HID pointing device macOS takes for a USB mouse: an `IOHIDDevice` made by the same factory as the touch screen's (`BaldurHidDevice.cpp`, IOHIDFamily's own class with its vtable adopted), served by `IOHIDEventDriver` through an IOCatalogue personality of its own (vendor `0x082c`, product `0x7d`), three buttons and 16-bit relative X and Y, transport "USB", product "Pretended Mouse". From the device up the reports take the path a USB mouse's take; USB itself is the only thing not in it. Only with `baldur-mouse=1` (the drivers table, `BaldurDrivers.cpp`); without the word nothing of it exists |
| Its clock | the same | a kernel thread of its own that sleeps until each report is due (`assert_wait_deadline_with_leeway`, leeway 0, as the display driver's waits) and hands it over then; the due times are counted from the first report of a play, so nothing drifts; the record keeps for every report when it was handed over and how late |
| Its commands | `/dev/baldurmouse`, root only | `rate R` (50 to 1000 a second), `move DX DY N` (spread evenly over N reports), `drag STEP16 AMPLITUDE MS` (one report pressing, a sway of STEP16 sixteenths of a count a report turning AMPLITUDE counts away, for MS ms, one report releasing), `stop`. Reading gives `SEQ NS LATE DX DY BUTTONS KIND` a report and `lost N`. `debug.baldur_mouse`: 1 while it is there, writing 0 stops a play |
| The button | the same | always ends up: a drag's last report releases, a stop releases first, a close of the device during a play (the program gone) stops it the same way, and a release that is not taken is tried three times |
| The program | `package/BaldurDesktop/mouse/baldur-mousedrag.m`, `MouseStats.h` | `/private/var/ngpu/bin/baldur-mousedrag`: a window of its own on the screen asked for, the pointer brought near its top middle by moves whose effect is measured (acceleration makes a count more than a point), the window put under the pointer with the pointer 14 points below its top edge, then `drag`; or the same window dragged by the pretended finger (`/dev/baldurpace`, the touch driver's `baldur_touch_test`) on the panel. Meanwhile it records the events (NSEvent monitors, `CGEventGetTimestamp` as the event's own time), the pointer's place every quarter millisecond, the window's frame at every `NSWindowDidMove`, and both at every `CVDisplayLink` tick of that screen. Prints numbers only; `--raw FILE` keeps every record |
| The round | `package/BaldurDesktop/lab.sh`, `baldur-lab=610` | ten minutes, nobody there: three apps behind, the pretended monitor (`baldur-dp-pretend=60`), then twice (the first pass warms up): the monitor at 125 reports a second (2 counts a report, turning 175 counts away: 0.7 s each way, as the finger goes), the monitor at 1000 with the same movement (a quarter count a report, three reports in four empty), the monitor at 1000 twice as fast (half a count), the panel at 125, the panel by the finger. Each account with its raw records gzipped, then the kernel's lines and `dmesg` |
| The image | `local/scripts/mouse-lab.sh` | `images/baldur-m3-mousedrag-lab.img`, build tag `md`: pace-day's words without the owner's extras (`baldur-ring=2`, `baldur-osk-lift=1`, `baldur-awdl-xfer=2`, `baldur-usb-port=2`, `baldur-lab=999`), `baldur-shots=0` kept (no pictures during the drags), with `baldur-mouse=1 baldur-dp-pretend=60 baldur-pace=1 baldur-lab=610 baldur-lab-apps=0 baldur-lab-collect=100`; second line 1018 characters |

The panel stands upright in the everyday words (`baldur-portrait=1`): 800 points wide at 2x, so the window is 740 points wide there and 900 on the monitor;
the sway of 175 counts goes partly off the panel's edge, which a dragged window may.

## What the account says, line by line

`kernel: handed over, ms apart` is the mouse's own evenness (8.000 ms expected, the worst the thread's lateness). `events: their own times, ms apart` is
the same measured by the time IOHIDFamily stamped on each event: with a USB mouse this is what was uneven. `events: seen after the hand-over` is the way
through the HID event system to a program. `pointer: there after the hand-over` is the way to the pointer's place as WindowServer keeps it (the program
looks every quarter millisecond, so it is known to that). `window: moved after the hand-over` is the way to the window's new place as the program learns it
from WindowServer. `refreshes:` is what the eye gets: at each refresh of the screen, how far the pointer and the window stepped, how many refreshes had no
step at all, and each step against the one before (1 means even; at 125 reports a second on 60 Hz two refreshes in twelve carry three reports and the others
two, so 1.5 and 0.67 are the pattern of an even mouse, not a fault; at 1000 the pattern is 16 or 17 reports a refresh, 1.06 at most). `gain` is the
acceleration: points a count at this speed.

## What each outcome would mean (written before the round)

| The round shows | It means | Then |
|---|---|---|
| The kernel's hand-overs even (99 % within 0.3 ms of 8 ms) and the events' own times just as even, and the pointer there within about 1 ms, and the window moved within a refresh, with steps of 1.5 / 0.67 only | everything above the device is even without USB: **USB or the hub is the cause** (reports arriving late from the hub, or the mouse itself) | the USB side: the hub's polling, the mouse on the bottom connector without a hub, a second mouse |
| The hand-overs even but the events' own times as uneven as the USB mouse's (90 % at 11 to 13 ms, 99 % at 17 to 20) | **USB is cleared**: the delay is in IOHIDFamily's handling of the report (the interrupt report's way to IOHIDEventDriver, or the HID event system's thread) | the HID event system's thread (its priority, which cluster runs it), the processors' clocks during a drag (the clocks as with a finger did not help, but the test was by feel) |
| The events' own times even but `seen after the hand-over` and `pointer: there after` uneven | the HID event system in user space (WindowServer's `HIDEventSystem` thread) handles them late, not the kernel | the same thread, and what else WindowServer does on it |
| The pointer even but the window's steps uneven | the pointer is fine and the **window move** is what jerks: WindowServer's server-side drag moves the window once a frame it draws, and its frames are the uneven part | the display's pictures (the direct scan-out's lines, `docs/baldur-dp.md`), not the input |
| Uneven on the monitor, even on the panel with the same mouse | the display is the difference, not the mouse: the monitor's picture path | as above |
| Uneven on the panel too, but the finger's drag even | the pointer path differs from the touch path: a touch drag is a digitizer event, a mouse drag goes through the pointer and the cursor; the cursor on these displays is drawn by WindowServer (no hardware cursor plane), once a frame | how WindowServer paces the cursor and the window on a software-cursor display |
| 125 uneven, 1000 even | something takes about a report's interval too long now and then at 125 (a sleep of a few ms somewhere) and is hidden by 1000 reports a second | find the sleeper: a trace of the HID event system's thread |
| The 1000-a-second variant shows one event for every four reports (750 of 1000 "have none") | IOHIDEventDriver drops reports that move nothing, as expected; the comparison at 1000 stands on the "half" variant | nothing |
| `NOT PLACED` | the pointer could not be brought onto the screen or the window under it (the displays' arrangement, or the window clamped): the pass measured nothing | the raw records say where the pointer went; the arrangement from `mouse-screens.txt` |
| `events: none seen by the monitors` | WindowServer kept the drag's events from programs; the HID system's own time of the last event stands in (no places) and the pointer and window lines still hold | nothing to fix: the account's latencies come from the pointer and the window |

The finger's pass has no kernel record: its press and release are taken from the command's times (it rests 0.1 s, then goes 0.7 s each way).

## Tested on the Mac

`tests/mouse_play.cpp` (the player: commands, the even spread, a drag's press, sway, turns and release at 125 and 1000, a stop, late wake-ups, the ring),
`tests/mouse_stats.c` (the account from a made-up drag: apart, gain, the latencies to the pointer and the window, the lost event, the steps at the
refreshes), and the program compiled with the tools' own compiler line. Nothing here moves the Mac's pointer or sends it input: the program only runs on
the tablet.
