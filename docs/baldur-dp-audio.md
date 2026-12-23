# baldur-dp-audio: the monitor's sound on the Y700 Gen 5 under macOS

Status 2026-12-23: written and tested on the Mac against models of the DisplayPort controller, the DSP and the audio server. **Nothing of it has run
on the tablet.** Off unless `baldur-dp-audio` says otherwise; without the argument every existing test gives the same log as before, line for line.

    macOS audio server -> ShengAudio.driver (hal/Monitor.h) -> its own ring -> kernel thread (BaldurAudioDp.cpp) -> audio DSP -> DisplayPort controller -> monitor

## What it does

1. **`BaldurDp`** (`BaldurDpSound.h`) reads from the monitor's EDID whether it takes sound: basic audio, or a descriptor for stereo PCM at 48 kHz.
   Once a picture is shown it sets the controller's packet headers, clock and levels and switches its audio engine on. It goes off, and every register
   gets its old value back, before the link or the mode changes and when the monitor leaves; after a change of mode it comes on again.
2. **The plug-in** gives macOS a second output named after the monitor (transport DisplayPort) while such a monitor is plugged in. It looks once a
   second. Name for macOS (UID) from the maker's letters and the product number; the serial number is used nowhere. Volume and mute are its own.
3. **`BaldurAudio`** opens two graphs in the DSP when a program plays to it: the device (0x4010, controller 0) and the stream (0x400b), 16 commands.
   It feeds them with pieces of 1024 frames, eight queued. 3 s after the last sound, and before the engine goes off, they are closed again.

48 kHz, 16 bits, 2 channels. The speakers' correction, their effect and the change of sides are not applied. The speakers, the microphones and the
monitor can run at once; each has its own graphs, ring and thread. No vote, clock or DSP setting is shared, and the DSP is never stopped.

The monitor's clock is not the tablet's. Once a second the two are compared, and pieces become up to 4 frames longer or shorter (0.4 %).

## Boot arguments

| argument | effect |
|---|---|
| `baldur-dp-audio=0` or absent | nothing: no register, no thread, no memory, no device, no log line |
| `baldur-dp-audio=1` | with `baldur-dp=2`: reads the capability, logs every word it would write next to what is there; writes nothing |
| `baldur-dp-audio=2` | sound. Needs `baldur-dp=2 baldur-battery=2` and `baldur-audio=2` (or 3: speakers' amplifiers off) |

## The order of trying it

First without it: picture good, speakers good (`baldur-dp=2 baldur-audio=2`).

1. Add `baldur-dp-audio=1`. Wanted: `capability: ... basic audio yes` and 12 to 14 lines `would write`. The picture is as before.
2. `baldur-dp-audio=2`, play nothing. Wanted: `engine on: ... 0 read otherwise`, `monitor "...": macOS gets a sound output`, the monitor in Sound
   settings, picture as before, no new underruns in `BALDUR Dp: showing for`.
3. Choose the monitor, play something for ten seconds. Wanted: 16 steps `ok`, `playing after N ms`, `came back` growing by 47 a second, and sound.
4. Volume keys, mute. Then ten minutes of music: `without fresh samples`, `lost` and `resynced` stay 0, `clock corrected by` grows slowly.
5. Another resolution while music plays: silence while the link is trained, then on.
6. Pull the cable while music plays: macOS goes to the speakers. Plug in again: back to the monitor.
7. Speakers and a recording once more, before and after.

**Turn the monitor's own volume down for step 3**: macOS starts at full level there, as with any monitor.

## The log (`BALDUR DpAudio:`)

| line | meaning |
|---|---|
| `capability: 1 CTA blocks, basic audio yes, 1 descriptors, stereo PCM at 48 kHz described` | from the EDID. `this monitor has no sound for us`: nothing more happens, no device |
| `engine found:`, `engine on: HBR2, 4 lanes, 14 words set, 0 read otherwise, config …, status …` | the controller. Words that read otherwise are named before it |
| `no sound driver takes the monitor` | `baldur-audio` is not 2 or 3, or has not started yet; the engine goes off again |
| `waits for the DSP and a monitor`, `the DSP serves: …`, `monitor "…": macOS gets a sound output` | the three things that are needed, in any order |
| `run 1: macOS plays to the monitor, the graphs are opened` | missing though a program plays: macOS does not use the device; see below |
| `step N of 16, …: ok, N ms` / `REFUSED, 0x…` / `NO ANSWER` | the DSP's answer to each step (all steps of the first two runs, later only failures) |
| `no answer to 0x1001000 (552 bytes, NOT sent: …)` | the DSP grants no buffer for the longest packet. `sent`: it has it and says nothing |
| `run 1: playing after N ms, 8 pieces queued` | the stream runs |
| `the DSP took no piece: the DisplayPort controller does not ask for samples` | graphs right, controller or its clock not |
| `run 1 plays: N ms, … sent, … came back, … lost, … with an error, … without fresh samples, peak …` | after 1 s, then every 10 s, every minute, every 10 minutes. `peak 0`: macOS sends silence |
| `the monitor leaves: the stream is closed after N ms`, `the mode or the link changes: …` | the stream went before the engine |
| `the stream is not closed after N ms: the engine goes off all the same` | the DSP did not answer within a second |
| `third failure: no sound for this monitor until it is plugged in again` | |

## Not known until it has run

| question | settled by |
|---|---|
| Does the controller ask the DSP for samples with these registers at HBR3 and four lanes? The source ran HBR2 on two | `came back` after `run 1 plays`; or `the DSP took no piece` |
| Do the words stick, and is the second packet register (0x22c) as on the source's tablet? | `read otherwise` in `engine on` |
| Does this tablet's DSP firmware take the graph? Under Linux it plays through the same module, with a slightly different graph | the 16 `step` lines |
| Does macOS list and use a device of a plug-in with transport DisplayPort? The speakers' device had to say Thunderbolt for the audio server's routing | the monitor in Sound settings, then `run 1: macOS plays`. If not: one value in `hal/Monitor.h` (`kAudioDevicePropertyTransportType`) |
| Is it heard, on the right side? | only by ear; `peak` tells that samples were not silent |
| Does the sound cost the picture anything? | underruns in `BALDUR Dp: showing for`, with and without a program playing |

The monitor of the logs, a Xiaomi Mi 27 NU, offers sound by its EDID: basic audio, stereo PCM at 32 to 96 kHz including 48, 16 to 24 bits. Whether
anything is heard also depends on what is plugged into it, if it has no speakers of its own; the capability does not tell.

## What was tested where

On the Mac, `package/BaldurDp/tests/run.sh` and `package/BaldurAudio/tests/run.sh`:

- EDID: basic audio, descriptors, broken sums and lengths, monitors without sound. Registers: words and order for every rate and lane count, level 1
  writes nothing, old values back; replug, change of mode, step lost, a DSP that does not answer, pulled out at 198 moments.
- Packets: all 22 kinds byte for byte as the source's own functions make them.
- Stream: the real plug-in, the real driver threads, a model of the DSP and of the DisplayPort driver. Every sample that leaves is compared with what
  the audio server mixed. Monitor, speakers and microphones at once; three changes of mode; unplugged at 120 moments; another monitor within a second;
  refusals, silence, standstill, lost answers, crash; restart and sleep; a clock 0.02 % and 0.3 % off; volume and mute; 1200 random runs.
- Without the argument: the 56 older scenarios and 60 random runs give the same output as the version before, byte for byte.

Compiled with the build scripts' flags for the kernel and the plug-in. Not linked into a kernel, no image built.

Not possible there: whether the controller and the DSP firmware behave as the models do.

## Risks

- **Picture**: an unplug or a change of mode waits for the stream to close: at most 30 ms in the tests while the DSP answers, up to 652 ms where it
  left commands unanswered, never more than a second. The audio registers lie in the link's block; they are touched only while its
  clock runs.
- **Speakers**: their samples keep the lower half of the 64 KiB buffer, the monitor has the upper half. Packets go through the speakers' thread, which
  looks at the link every 4 ms while the monitor plays and every 1 ms while a command waits. No amplifier setting is touched.

## Sources

`UPSTREAM` in both packages. Registers, packets and order: mzakamin-hub/UniXNU-iceland a059578 (BSD-2-Clause-Patent; same SoC, sound on a television),
graph numbers from Linaro's audioreach-topology. Facts only: Linux drm/msm; joonhoekim/tb323fu-linux 26d6c91, where DisplayPort sound works on this
tablet.

When this is taken in: `docs/baldur-dp.md` says "no sound" under "Which modes fit", and `docs/reuse.md` and `docs/baldur-audio.md` know only two sound
devices.
