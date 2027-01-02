# baldur-sensors: the picture turns over with the tablet (Y700 Gen 5)

Status 2026-12-23: test 28 (`baldur-audio=2 baldur-sensors=2`) delivered samples for the whole test, every confirmation was sent, and the picture
followed the tablet with the right side up: left edge up is 90, no `baldur-sensors-flip` needed. Now and then the stream was switched off and on for
nothing, because a clock value older than the last sample was compared with it. Fixed after that test.

    accelerometer -> sensor domain of the audio DSP -> GLINK (BaldurAudio's link) -> BaldurSensors -> baldur_panel_turn_request(90 or 270)

## What it does (`package/BaldurSensors`)

1. Reads the DSP's state in shared memory and the SMMU, checks the sensor files that were built in. Then waits for the DSP's link.
2. `BaldurAudio` starts the DSP and is alone on its link. Its thread makes three calls (`BaldurSensors.h`): register the channels, send what is
   due after each poll, sleep less while the sensors are busy. A second owner of the DSP is what broke this at first on iceland, so there is none.
3. Gives the DSP one window of memory (8 MiB) through an SMMU context of its own, then attaches to the sensor domain with FastRPC and serves it
   files, read only. The domain knows no sensor before it has read its configuration and this tablet's calibration.
4. Greets the DSP's IPC router, waits for the sensor hub (service 400), looks for "accel", streams it at 10 Hz. Off while the screen is dark.
5. Left edge of the panel up for half a second: turn 90. Right edge up: 270. Flat, upright or shaken: nothing changes.

Any failure is logged and ends the sensors for this boot; sound and everything else go on. Level 1 sends only the router's greeting.

**The one real danger for others:** once attached, the sensor domain has to be served. Left alone its watchdog takes the whole DSP down after about
a minute (seen on the Pad 8 Pro), and with it the sound. So the attach only happens with checked files, everything up to "listening" has 15 s,
and a failure in between hands the session back. The battery (SOCCP), Type-C and Wi-Fi do not use this DSP.

## Files from the tablet

They are in `local/sensors-fw` since test 27 (471 entries, 1.1 MiB). Without them the driver builds and only looks. From Android with root, reading only,
into that folder (private: it holds this tablet's calibration; never commit it):

    mkdir -p local/sensors-fw && cd local/sensors-fw && chmod 700 .
    adb exec-out "su -c 'cd / && tar -chf - vendor/etc/sensors mnt/vendor/persist/sensors 2>/dev/null'" | tar -xf -
    adb exec-out "su -c 'cd / && tar -chf - odm/etc/sensor 2>/dev/null'" | tar -xf -        # may not exist

| partition | path | what | needed |
|---|---|---|---|
| vendor (in super) | `/vendor/etc/sensors/config/*.json`, `/vendor/etc/sensors/sns_reg_config` | the hub's configuration | yes |
| persist | `/mnt/vendor/persist/sensors/registry/registry/*` and the files beside it | written by Android out of it, with the calibration | yes |
| odm (in super) | `/odm/etc/sensor/` | Lenovo's configuration | when there |
| none | `/sys/devices/soc0/*` | what the chip and board are; filled in by the build script (661, 2.0, QRD, 131072, 0, Default, Kaanapali) | no |

Sizes on this tablet are unknown; the pack of another SM8750 tablet is 294 files, 330 KiB. More than 4 MiB is refused. The DSP's own firmware
needs nothing new. `BALDUR_SENSORS_FW_DIR` names another directory.

## Boot arguments

| argument | meaning |
|---|---|
| `baldur-sensors=0/1/2` | off / look: DSP state, SMMU, files, services / stream and turn the picture |
| `baldur-sensors-flip=1` | 90 and 270 swapped; the sources disagree, see below |
| `baldur-sensors-hz=5..50` | samples a second, default 10 |
| `baldur-cover=1` | also asks the hall sensor where the magnet of a cover is, lit or dark; needs `baldur-sensors=2`. Live: `debug.baldur_cover`. Default 0 |
| `baldur-sensors-session=3..5` | FastRPC session; 3 is what MiaM1ku's port and iceland use, 5 is marked "pd-type 3" in the device tree |

Needs `baldur-audio=2` or `3` (3 never powers the amplifiers). First boots: `baldur-audio=3`; `baldur-audio=3 baldur-sensors=1`;
`baldur-audio=3 baldur-sensors=2`. State: `ioreg -p IODeviceTree -n chosen | grep baldur-sensors`, renewed every 3 s at most.

## Upright

With `baldur-portrait=1` the Y700 menu has "Allow Portrait", off until chosen. Then all four directions follow the tablet. Between the two landscape
directions, and between the two upright ones, our driver turns the picture over as before. From landscape to upright `baldur-rotated` asks WindowServer
to turn the desktop: 952 x 1520 points at the same scale, on the same surface, so refresh rate, colours and touch stay as they are.
`baldur-rotated --state` tells how things stand, `--hold 0|90|180|270|sensor` pretends a direction, `--tour 5` goes through all of them.
Test 47: every step right after 0.2 to 0.5 s, the keyboard as wide as the upright screen. Not judged by hand yet: pen, corners, a restart while upright,
a monitor beside it. The camera's picture stays a quarter turn off when upright.

## The log, in order (all `BALDUR Sensors: …`)

| line | when it is the last one or missing |
|---|---|
| `level 2: 10 samples a second, session 3` | `baldur-sensors` not set, or not in the driver table |
| `files: N entries, M bytes, registry there` | "built without": local/sensors-fw was empty; "MISSING": no registry in it. It then only looks |
| `next: shared memory`, `DSP: off, it has never started in this boot` | machine stops: reading shared memory. Normal: audio starts the DSP later |
| `next: SMMU, reads only`, `SMMU: the DSP's streams 0x1003 and 0x1043: 0` | -16: somebody has these streams; try `baldur-sensors-session` |
| `waiting for the DSP's link` | audio is off or failed: see `BALDUR Audio` |
| `on the DSP's link: router and files registered` | the hooks in BaldurAudio.cpp are missing |
| `router open: greeting the DSP`, `the DSP offers service …` | after a minute "has not opened its router": the DSP runs without its router |
| `rpc channel up` | the DSP did not open `fastrpcglink-apps-dsp` |
| `next: SMMU, one context …`, `SMMU: streams … in entry … to context bank …` (twice) | stops: the hypervisor minds the write; "not given to us": it refuses, the next one is tried |
| `next: the sensor domain of the DSP`, `rpc attached to the sensors PD` | "unanswered": wrong address format or session (look for `SMMU: it refused`) |
| `rpc listening` | "init2 … value=": the DSP dislikes the message; three other forms are tried by themselves |
| `rpc first call of the DSP`, `rpc open /…` | nothing is read: the domain reads nothing without a reason to; look at the missing ones |
| `the DSP offers service 400.1 …, the sensor hub` | the hub comes up only when it likes its files |
| `hub: accelerometer found` | "no accelerometer yet": configuration or registry incomplete, see `rpc missing` |
| `first sample: x …, y …, z … mm/s2` | "no samples, switched off and on again" up to a few times is known |
| `router: the DSP asks for confirmation 1: sent` (2, 3) | with the fifth packet to us; missing although samples come: the flow control works differently |
| `streaming: hub: 20 samples …`, `streaming: router: …` (also at 200, 2000, 20000) | **the stream runs on.** `asked` and `sent` have to be equal |
| `held at x …, y …, z …, taken as the panel's left edge up: turn 90`, then `BALDUR GopDisplay: turned by …` | flat or upright; or the turn is off in BaldurGopDisplay |

After a failure two `trouble:` lines (eight times at most) tell where a message got stuck:

| reading | meaning |
|---|---|
| `confirmations: N asked`, fewer `sent` or `one due` | ours did not go out: link or queue |
| all confirmed, `answers` below `requests`, `data` stands still | the DSP is silent for another reason |
| `data` grows, `answers` and `events` do not | messages we do not understand; `last` has the ids |
| `the DSP's buffers N, free 0` | it does not give its GLINK buffers back: our requests cannot leave |
| `lost` or `dropped` not 0 | a message was too big or a queue full |
| `link: round` stands still between two lines | BaldurAudio's thread no longer serves the link |

`DSP crashed` in `BALDUR Audio` with `sns_watchdog` in its text: the sensor domain was not served in time. Boot with `baldur-sensors=0`.

## The stop after three samples (test 27)

The IPC router has flow control per port: the DSP asks for a confirmation with its fifth packet to a port and stops at the tenth, answers included,
until a `RESUME_TX` names that port. `BaldurQcom/QcomQrtr.c` (sheng's) puts the sender's address there instead of ours, which resumes nothing.
UniXNU-piano saw the same stop at ten packets with the same code; MiaM1ku, lenzhang, J3n5en and K1ym have it corrected. `BaldurSensorsFlow.h` now
answers instead of that router. In the host test the source of test 27 stops at the same place with the same lines (three samples, no answer to
request 3, then 2). The log of test 27 has no packet counters, so there the ten is inferred: three answers, three samples, about four other events.

## Which way is which

- The hub reports in the panel's frame, x to its right edge, y to its top, and the edge that is up reads +9.8. Measured on a TB323FU under Linux by
  turning it by hand (`81-tb323fu-sensors.rules`): upright +Y, then a quarter clockwise each -X, -Y, +X. Clockwise puts the left edge up: x = -9.8.
- `PanelTurn.h`: 90 puts the picture's top on the panel's left edge. So the driver takes **x < 0 as 90, x > 0 as 270**.
- **MiaM1ku's port does the opposite on the same tablet.** Its 90 is the same turn as ours (`TouchRotation.h`: left edge up, the desktop starts in
  the panel's lower left), but its mount matrix `[[1,0,0],[0,-1,0],[0,0,1]]` sends x > 0 there; run on the Mac, its code gives 270 for x = -9.8.
  Its README says all four ways work. One of the two is wrong about left and right; they agree about upright.
- Why Linux's: it is written down as a measurement, and MiaM1ku's own comment (+X right, +Y up) also makes the left edge up x < 0. That is an
  argument, not a proof. Expect it to be right, be ready for `baldur-sensors-flip=1`.
- Settling it takes one look: hold the tablet as the picture stands at turn 90 and read x in the property or the last `held at` line. Negative: right. Positive: flip.

## Board facts

| what | value | from |
|---|---|---|
| channels | `IPCRTR`, `fastrpcglink-apps-dsp`, both opened by the DSP | live.dts, `glink-edge` of the ADSP |
| streams | session n: 0x1000+n mask 0x80, 0x1040+n mask 0x20 | `qcom,fastrpc`, compute-cb |
| DSP address | session in bits 56-63 (not 32 as for audio), 32-bit address below | `qcom,dsp-iova-format = <1>`; MiaM1ku, iceland |
| SMMU context | taken from the middle; USB and Wi-Fi take from the top, audio and touch from the bottom | settings as BaldurUsb's, which works on this tablet |
| sensor domain | process 1, domain 2, handles 1/0/3 | SensorsRpc.h |

## Build and test

    source tools/driver-env.sh && cp $UNIXNU_DEVICE/scripts/build-baldur-sensors.py scripts/ && python3 -B scripts/build-baldur-sensors.py
    package/BaldurSensors/tests/run.sh          # half a minute; SHOW=1 prints the driver's log; BALDUR_SENSORS_FW_DIR=… also serves the real files

The tests run the unchanged driver on the real GLINK and router code against a DSP that reaches memory only through stream entry, context bank and
page tables, and reads every registry file the way the real one does. They prove the logic, not that the DSP accepts it.

## Open

- macOS going to real sleep with the DSP running: the file service would not answer. Today only the screen goes dark.
- The DSP's service locator is not answered (iceland does without; MiaM1ku answers it). If the hub never appears, that is the next thing to try.
- What the DSP writes (new registry entries) is refused; calibration changes are lost, which is harmless elsewhere.
