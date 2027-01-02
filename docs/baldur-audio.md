# baldur-audio: the built-in speakers under macOS on the Y700 Gen 5

Status 2026-12-23: the speakers play on the tablet (level 2, tests 28 and 29). The logic is tested on the Mac against models of the amplifiers, the
DSP, the secure world and the audio server. Both microphones record (last section); nobody has judged a recording yet. No headphones.

    macOS audio server -> ShengAudio.driver (plug-in) -> ring in shared memory -> kernel thread -> audio DSP -> I2S -> two AW88461 -> speakers

## What it does (`package/BaldurAudio`)

1. Looks at shared memory. The audio DSP is off when macOS starts (Android starts it itself; UEFI only starts SOCCP and SPSS). Should it already
   run, the driver leaves it alone and there is no sound.
2. Holds both amplifiers in reset, releases them, checks their identification (0x2308).
3. Reads `adsp_dtb` and `adsp` from the modem partition of the active slot (read only), votes for bus and rails, lets TrustZone check Lenovo's
   signature and start the DSP.
4. Opens the link (GLINK, `adsp_apps`), builds one playback graph: 48 kHz, 16-bit stereo, out as 32-bit I2S slots on data line 1.
5. Loads the tablet's own amplifier profile, plays the test tone if asked, then publishes the service `ShengAudio`. The plug-in waits for it, so
   macOS gets its "Speaker" only when it can be heard. After the last sound the stream runs on for 5 s, then everything powers down.

If a step fails, it is logged, undone and macOS simply has no speaker. A DSP that runs is never stopped: that takes the whole SoC down.

## Speaker correction

Android sends its sound through Dolby's processing, which belongs to Android and is not here. One part of its settings is the vendor's own
measurement: how much each of 20 bands has to be raised or lowered for these speakers in this case (`/vendor/etc/dolby/dax-default.xml`,
`speaker_landscape`). These speakers are 9 dB too loud around 4.7 kHz and 7 dB around 470 Hz. `scripts/fit-speaker-tuning.py` turns the table into seven
filters, which follow it within 1.2 dB and raise nothing by more than 1 dB; the driver runs them after the high-pass.

The build takes the file from `BALDUR_AUDIO_TUNING_DIR` (default `local/audio-tuning`); copy it off your own tablet. Without it the sound goes out as
it is. It makes the sound a few dB quieter; `baldur-audio-db=16` gives that back.

## Sound effect

Our own replacement for the rest of that processing, written from textbook parts: `hal/SpeakerEffect.h`, inside the audio server's plug-in, in floating
point. It is not Dolby, contains nothing of it and does not decode Dolby formats. The vendor's settings served as the target: which stages are on for the
speakers and how strong they are.

| Android's stage (setting) | here |
|---|---|
| virtual bass (35 to 160 Hz returns between 94 and 469 Hz) | second to fourth harmonic of the note, sized by its envelope |
| virtualizer (film; speakers 10 degrees apart) | canceller for the sound that reaches the far ear, on the side signal only; the middle stays put |
| dialogue enhancer (film, amount 4) | up to 3 dB more around 2 kHz while the middle is louder than the sides |
| volume maximiser (+5 dB) | +5 dB |
| audio optimizer | the correction above, moved in front of the limiter |
| regulator (20 bands) | three bands, each held back alone |
| peak limiter | 2 ms look-ahead, nothing above -1.2 dBFS |
| volume leveler | on in Android with amount 0; not done |

Chosen in the Y700 menu or with `baldur-audio-effect`: 0 as it is, 1 correction only, 2 music (default), 3 film. With 0 and 1 the plug-in passes the
samples on bit for bit. When the tablet is held the other way round, left and right change places.

`tests/effect_host.c` measures it on the Mac: 3 to 4 dB louder than the plain sound for music, never above the ceiling for the worst inputs, 3 ms of
processor time per second of sound.

## What protects the speakers

- **The amplifiers get what Android gives them**, apart from attenuation, mute and power: the "Music" profile of this tablet's `aw882xx_acf.bin`,
  74 registers each, in the file's order and read back. One difference, or a profile without the battery brown-out protection, and the amplifier
  never powers up. Android's live registers equal the profile, so the format is understood. Test, trim and fuse registers are never written.
- **20 dB below Android** by default (attenuation 224, Android 11, 0.094 dB a step). No boot argument and no file gets closer than 12 dB. A high-pass
  at 130 Hz, the speaker correction and a limiter come before it, nothing amplifies by more than 1 dB.
- Muted until zeros demonstrably came back from the DSP; unmuted into silence; on the way down silence, mute, power off, only then the clock.
- While an amplifier is on, its status is read every 50 ms. Over-current, booster or supply fault, an unreadable status: both into reset, silent
  until the next boot. A stream that stands still for 200 ms: muted, three tries, then without amplifiers. Both play or none.
- Restart and power-off mute first. The amplifiers never drive the feedback line; our data line drives with 2 mA.

## Board differences

| what | iceland (SM8850P, macOS) | TB323FU | live.dts (line) |
|---|---|---|---|
| amplifiers | six TFA9866, 0x34/0x36/0x37 on I2C 0x00a80000 and 0x01a8c000 | two AW88461: 0x34 left, 0x37 right, on 0x00a90000 (SE4) | `i2c@a90000/aw882xx_smartpa@34`, `@37` (24229) |
| reset lines | GPIO 2/114/115, 160/116/117 | GPIO 114 (left), 71 (right), low = reset | `reset-gpio = <… 0x72>`, `<… 0x47>` |
| bus pins, clock votes | GPIO 80/83, 121/84; 0x52008 bits 18-22, 0x52018 | GPIO 36/37; 0x52008 bits 18-21 and 26 | `qupv3_se4_i2c_*_active` (2220); bits: Linux gcc-kaanapali.c |
| I2S | TDM, 8 slots of 32 bit, 12.288 MHz | primary MI2S, 2 slots of 32 bit, 3.072 MHz, sound on data line 1 | `canoe_snd` (38722), `qcom,pri-mi2s-gpios`, mode from the profile |
| I2S pins | GPIO 122-125, all on function 1 | 122 clock, 125 word, 124 data on function 1; 123 (feedback) stays an input | `i2s0_*_active` (5130) |
| ADSP memory | 0xa1400000 + 0x5000000 | 0xa1400000 + 0x4600000 | `adspslpi_region` (634) |
| ADSP device tree | 0xa1380000 + 0x80000, PAS 36; main image PAS 1 | the same | `q6_adsp_dtb_region` (628), `remoteproc-adsp` (11753) |
| firmware | a file, or modem_a, then modem_b | modem partition of the active slot, then the other | partition table of LUN 4 |
| RPMh command slot | 0 | 1 | `rsc@18900000`, `qcom,tcs-config` (7700) |
| sample buffer | 0xac000000 + 64 KiB, SIDs 0x1001/0x80, 0x1041/0x20 | the same; free in our memory map | `qcom,msm-audio-ion` (36320) |
| SMEM, mutex, IPCC, AOSS | 0x81d00000, 0x01f43000, 0x01106000, 0x0c300000; SMP2P 443/429, GLINK 478-480 | the same | 436, 912, 892, 931, 987 |

## Boot arguments

| argument | meaning |
|---|---|
| `baldur-audio=0/1/2/3` | off / look: read and log, start nothing / sound / like 2 with the amplifiers held in reset |
| `baldur-adsp=1..4` | with `baldur-audio=2` or `3`, stop: 1 after the votes, 2 after the DSP's device tree (both undone), 3 DSP running, 4 its audio framework ready |
| `baldur-audio-tone=1` | once, before macOS gets the speaker: 0.5 s of 1 kHz left, 0.5 s right, -12 dBFS on top of the 20 dB |
| `baldur-audio-db=12..60` | decibels below Android, default 20 |
| `baldur-audio-rest=1` | while macOS sleeps the DSP gets its graphs closed and its clocks back; else it keeps the chip's main supply on. Live: `debug.baldur_audio_rest`. Default 0 |
| `baldur-audio-fw=0/1/2` | firmware from the active slot / modem_a / modem_b |

First boots: `baldur-audio=1`; then `baldur-audio=3`; then `baldur-audio=2 baldur-audio-tone=1`. `BaldurDrivers` starts this driver last, with
`baldur-drivers-late` not before that time; from there to sound it should take less than 10 s, so `baldur-lab` has to leave room.

## Files

- `local/audio-fw/aw882xx_acf.bin` (private, 1792 bytes, from the tablet's `/vendor/firmware`): linked into the kernel by the build.
  `BALDUR_AUDIO_FW_DIR` names another directory. Without it the build stops.
- ADSP firmware (about 25 MB): **not copied**, read from the tablet's own modem partition. `local/audio-fw/adsp` is only for the tests.
- `ShengAudio.driver` goes to `/Library/Audio/Plug-Ins/HAL/` on the Data volume, as root, folders and program 755, the rest 644, CDHash in the
  trust bundle. `scripts/build-baldur-audio.py OUTDIR arm64e-apple-macos27.0` makes it. No launchd job, no other plist, no kernel patch.
- Mixer paths and ACDB are not used: the graph is built from the numbers in `BaldurAudioReach.c`.

## Shared with other drivers

RPMh slots: USB 0, this 1, Wi-Fi 2. Free entries of the apps SMMU: touch, USB, Wi-Fi and this driver, which reads back what it wrote. GCC vote
0x52008: Wi-Fi's PCIe uses bits 0-6. TCSR mutex 3: the battery driver takes it with the same owner number. TrustZone: the GPU driver; "busy" is waited out.
None has a common lock; `BaldurDrivers` starts them seconds apart. Own state is on the ADSP edge only (SMEM host 2, IPCC client 3).

## The log (`BALDUR Audio:`)

| line | meaning |
|---|---|
| `amp 0x34: id=0x2308` | bus and amplifier work. `amplifier bus not usable: -19`: serial engine 4 has no I2C firmware. `no amplifier answers`: 1.8 V supply or reset |
| `firmware partition modem_b: rc=0`, `firmware adsp: rc=0 … 55 segments` | files found and whole |
| `vote lcx.lvl … ok`, `load state on: taken` | `FAILED` or `NOT TAKEN`: the rails or the always-on processor refuse |
| `adsp: signature check and start: 0/0` | anything else: TrustZone refuses (-12 is "busy") |
| `DSP running after … ms` | `DSP step 5 failed`: started but never ready; the line before may hold its crash text |
| `DSP audio framework ready` | step 7 or 8: the link stands, the framework does not |
| `profile loaded and verified … different=0` | otherwise the profile was not taken: no sound, by design |
| `smmu: match N = 0x80801001` | `NOT TAKEN`: the hypervisor refuses, step 4 |
| `DSP graph open (step 0)` | `REFUSED (step …)`: 1 speaker graph, 2 its settings, 4 stream, 8, 16 settings, 32 memory |
| `on, muted: status=0x0211` | clock locked, booster up. Without clock bits (0x0011): the I2S does not arrive |
| `test tone played: 0.5 s left, 0.5 s right`, `ready for sound (both amplifiers)` | done; `system_profiler SPAudioDataType` lists the speaker |
| `run N ended: … late 0, holes 0` | large numbers: macOS writes too late, crackling |
| `run N ABORTED: <reason>`, `speakers off until the next boot` | muted by the driver; the reason says who complained |
| `no sound in this boot (DSP step …, audio step …)` | the last line; negative: the step that failed (`[adsp]`, `[audio]` of the boot log, `BaldurAudio.cpp`) |

## Not verified

Everything on the hardware. Least certain: TrustZone's answer to a start from macOS (iceland and the sister tablet get a yes), new SMMU entries under
the hypervisor (touch does the same), and that macOS loads an ad-hoc signed plug-in from the owner's trust bundle. The numbers of the graph are proven
on the sister tablet only. Fairly safe: serial engine 4 has its firmware (it comes from the boot chain's `qupfw` partition) and the amplifiers have
their 1.8 V (`pmh0101_l12`, whose only user is the panel). Sources, licence (BSD-2-Clause-Patent), changes: `UPSTREAM`.

## Tests on the Mac

`package/BaldurAudio/tests/run.sh` (about 2 minutes): parameter file and filter; amplifier logic with thousands of broken transfers; the whole sound path in
virtual time, macOS's plug-in included, 27 situations and 600 random ones, every sample compared; packets against the original; firmware reader and
DSP start with copies of the modem partitions, if they are in `local/audio-fw` (`modem_a.img`, `modem_b.img`, `gpt-lun4.bin`; deleted again).

## Microphones

Off unless `baldur-mic` says otherwise. Nothing of this has run on the tablet.

Two analogue microphones (AMIC1 with bias 1, AMIC4 with bias 4) on the WCD9395 codec; its transmitting half is on SoundWire master 2. From there the
LPASS TX macro (decimators 0 and 1) and `TX_CODEC_DMA_TX_3` lead into the DSP: 48 kHz, 16 bit, stereo. That is Android's "speaker-mic"; Android's noise
suppression and tuning files are Lenovo's and Qualcomm's and are not used. `BaldurAudioMicHw.c` switches the hardware, `BaldurAudioMic.cpp` runs the stream
in a thread of its own, `hal/Microphone.h` is the device "Microphone" in the same plug-in (its own device, so recording does not start the speakers).

- The converters run only while a program records, plus 0.3 s in which nothing is kept. Then the codec goes into reset; the ring and the DSP's buffers are cleared.
  At the start of macOS the codec is looked for once (a few ms on the bus, no bias, no converter); only then does the device appear.
- The log and the statistics get levels, never samples. The direct part is removed (30 Hz). The input level goes from -12 to +36 dB, in the middle +12 dB
  (guessed); above -3 dBFS it is bent, not cut.
- 1.8 V (`L15B_E0`), 1.2 V (`L1G_E0`) and the bias supply (`B1B_E0`) get a vote that is never withdrawn: other drivers use the same ones.
- A failure of the microphones never stops the speakers: three tries a second apart, then no recording until the next boot (programs hear silence). When the DSP
  crashes, no LPASS register is touched any more. Restart: off within 0.3 s, the codec's reset line goes low in any case.

| argument | meaning |
|---|---|
| `baldur-mic=0/1/2` | nothing (default) / look: reset pin and names of the supplies, change nothing / on; 2 needs `baldur-audio=2` or `3` |
| `baldur-mic-stop=1..5` | with 2: at the start go up to 1 supplies and reset, 2 bus and codec found, 3 codec set, 4 data port, 5 decimators; hold 2 s, take it back, no input device |
| `baldur-mic-test=1..30` | with 2: at the start listen that many seconds and log each one's levels; nothing is kept |
| `baldur-mic-bus=1` | the sister board's port, interval, lane and converter mode instead of this tablet's |

First boots, each only when the one before was good: `baldur-audio=2 baldur-mic=1`; then `baldur-mic=2 baldur-mic-stop=1`, 2, 3, 4, 5; then
`baldur-mic=2 baldur-mic-test=5` (quiet, then speak); then `baldur-mic=2` alone and a recording in QuickTime Player, then one while music plays.

| line (`BALDUR Audio: mic: ...`) | meaning |
|---|---|
| `looked: codec reset pin 161=.../..., supplies L15B_E0 0, L1G_E0 0, B1B_E0 0` | -2: that name is not in the command database; the first two are needed |
| `the DSP does not hold the clocks of its codec block` | the speakers' votes for the LPASS were refused; nothing was touched |
| `the codec's reset line stays low` | pin 161 is not ours, or is held |
| `the SoundWire link does not come up`, `SoundWire master version ...` | clock or pins of the bus; or the block has no power |
| `the codec does not appear on the bus: devices 0` | supply, reset or data lines; `first id` shows another device, if one is there |
| `codec on SoundWire as device N after N ms, id ..., variant ...` | codec found |
| `codec register ... does not take ...`, `step 4 failed`, `a decimator does not take its setting` | steps 3, 4, 5 |
| `step N of 5 reached; holding it for 2 s`, `after 2 s: still in order` | `baldur-mic-stop` |
| `the DSP refuses 0x...`, `does not answer` | the capture graph; the number is the command |
| `ready; off until a program records` | the device is announced |
| `test: left -N dB (peak, dc, dead), right ..., alike N%` | quiet room: about -60 dB or lower, louder when somebody speaks. `dead` = buffers in which no bit moved: that channel has no data. |
| | Both at -99 dB and all dead: port or lane, try `baldur-mic-bus=1`. `alike 100%`: both decimators take the same converter. About -47 dB in silence: the tuning block is missing |
| `run N: listening after N ms` | a program records |
| `run N ended: ... early, bad, late, strays, slipped, resynced` | `slipped` is the clock correction in frames. `resynced`, `bad`, `late` should be near 0 |
| `run N ABORTED: <reason>`, `third failure: off until the next boot` | the reason says which part |

Known: when a program starts to play in the 0.1 s in which the previous playback is being shut down (5 s after the last sound), up to about 0.1 s of its beginning is
silent. The speakers' driver does that by itself; while the microphones or the accelerometer make its thread look every few ms, the next run begins at once instead of
up to 0.25 s later, so the gap lies inside the run (test scenario `again`).

Tests: `tests/run.sh` also runs a model of codec, SoundWire and macros with the capture graph, next to playback, with 27 situations and in every second random
run. It checks every recorded frame's place in time, that no converter runs and no sample stays when nobody records, and that no LPASS register is touched
without its clock.

Sound to a monitor on the USB-C connector is a third device of the same driver: `baldur-dp-audio.md`.
