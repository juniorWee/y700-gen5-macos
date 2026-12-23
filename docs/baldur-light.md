# baldur-light: the room's light for the screen's brightness (Y700 Gen 5)

Status 2026-12-23: **works on the tablet** (level 2): macOS has a light sensor and can set the brightness by itself. It is part of `package/BaldurSensors`.

    stk3acx -> sensor domain of the audio DSP -> BaldurSensors (a second client of the hub) -> BaldurLight -> CoreBrightness -> BaldurBacklight

## What it does

The sensor is a Sensortek stk3acx behind the glass; Android lists it as "stk_stk3acx Ambient Light Sensor", on-change, whole lux and the raw count.
Its configuration (`kaanapali_stk3acx_0.json`) and this tablet's calibration are already among the files that `BaldurSensors` serves. The driver asks
the hub for "ambient_light" from a port of its own (0x4e02; the DSP counts its packets for each port, so each has its own confirmations), streams it
while the screen is lit and stops it when it is dark.

`baldur-light=2`: with the first value an object of Apple's class IOHIDEventService appears (usage page 0xff00, usage 4, built-in, with the display's
UUID as `kUSBContainerID`). CoreBrightness then offers "Automatically adjust brightness" and does the rest as on a MacBook: it fades, and it takes a
move of the slider as a wish and bends its curve. We never set the brightness ourselves. No colour is claimed (`crgb` 0), so no True Tone. macOS
hears a changed value at most ten times a second and the same one again every two seconds.

`baldur-light=3` is for the case that macOS does not take the sensor: a loop in the driver with Android's curve (8 to 552 nits). It waits 2 s before it
gets brighter, 3 s before it gets darker, ignores less than a fifth, changes 2 % per step. A brightness it did not set itself is the user's: it stays,
and the curve is multiplied to go through it. Switch: `IORegistryEntrySetCFProperties` on service `BaldurLight`, `BaldurAutoBrightness` = 0/1. The
slider in macOS does not move with it.

## Boot arguments (all need `baldur-sensors=2` and `baldur-audio=2` or `3`)

| argument | meaning |
|---|---|
| `baldur-light=0` | nothing, the hub is not asked |
| `baldur-light=1` | look: the log tells the light, macOS hears nothing |
| `baldur-light=2` | a light sensor for macOS |
| `baldur-light=3` | our own loop instead |
| `baldur-light-calm=<percent>` | macOS hears of a new light only when it differs by that much for a while; 40 unless set, 0: every value |

Why calm: macOS answers each new value with a slow fade of the brightness, and during a fade it draws the whole screen anew about 158 times a second.
Without this rule our tests spent 66 to 117 s of every five minutes fading, also because a hand that reaches for the glass shades the sensor.

No new files, no kext from the prelink list (IOHIDFamily is loaded anyway), nothing in user space.

## The log

| line | when it is missing or wrong |
|---|---|
| `Sensors: hub, light: light sensor found, sensors of that kind (1)` | `no light sensor yet, searches`: the DSP did not start it: its configuration or registry entry |
| `Light: first value: 123.400 lux` | `hub, light: no samples, switched off and on again`: next it is asked for by a rate (513), then on change again |
| `Light: 900 lux after 40 values` | only for changes by a factor of two, 60 lines at most; always 0: covered, or a scale that is missing |
| `Light: macOS has a light sensor now, belonging to the built-in display` | `off: … this macOS is not the one the driver was built for`: nothing was touched; `but the display told no UUID`: may still work (it waited 20 s for it) |
| `Light: our own loop sets the brightness; …` (level 3) | `no backlight service yet, or the switch is off`: `baldur-backlight=2` is missing |
| `Light: macOS was told 123 lux` | after it: `ioreg -rn BaldurLight -l` shows `CurrentLux` and, below, WindowServer's IOHIDEventServiceUserClient |

No switch in the settings although all lines are there: `log show --predicate 'subsystem BEGINSWITH "com.apple.CoreBrightness"' --last 5m`, look for
`sensor: containerID=`, `new ALS service added` or `mismatch`.

State: `ioreg -p IODeviceTree -n chosen`, "baldur-sensors", ends with `light 123 lux, 62 values`.

## Not verified

- Everything on the tablet. That this sensor sends its first value at once when asked on change is from other tablets.
- That CoreBrightness 27.3 is content without colour: read in the code of 27.2 (this Mac), where it is a case of its own. If not, `crgb` has to be 1 with
  a white made up from the lux, and True Tone would appear without a meaning.
- macOS probably switches the automatic on by itself when a sensor appears for the first time.
- Level 3: if the screen goes dark in the very moment in which the loop sets a step, it lights up once more.

Proximity: the same chip has it (on-change, "proximity"). Nothing in macOS on a tablet would use it, so it is not asked for.

Tests: `package/BaldurSensors/tests/run.sh` (the hub's second client, both uses of the value, taking over a class's table, level 0 to 3).
