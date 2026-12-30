# A restart of macOS that ends in Android's charging mode

TB323FU, night of 25 to 26 December 2026. Three unattended runs of `grow380-lab` (logs m3-log102, 103, 104) came back to Android; the one after them (fastboot boot at 01:18:42,
called *the failed run* here) ended in off-mode charging: USB 05c6:f000 only, no adb, no fastboot. Worked out from code, logs and the Mac's own USB log; nobody looked at
the tablet, and nothing here was tried on it.

## In short

- macOS did its part. In the failed run it ran its full time and restarted to within 0.1 s of when the other runs did. It did not hang, and it did not power off.
- After that restart the tablet did not come up. It lost the USB port twice more, 36 s and 55 s after the reset, and only the third start got through. That start was
  taken for "a cable was plugged into a tablet that is off", so the boot loader chose the charging mode.
- Not the cause: the battery processor's notice 0x47 (not sent), `power_key` in lab.sh (does not run in this image), a late restart, the start counter of the boot menu,
  the restart reason in the PMIC.
- Most likely cause: PSCI `SYSTEM_RESET`. It makes the power chip switch every supply off and on, and with a full battery on a charger the tablet sometimes does not come
  through that at the first try. Known from test 55; for the failed run itself this is an inference until the power chip's log is read.
- It is rare: 3 of 83 restarts of macOS (tests 52, 55 and this one; 82 logs that reach PSCI SYSTEM_RESET, and the failed run).
- Writing "normal boot" into the reason cell does not help: the loader does not look at it when it decides about charging.
- Proposed: two kernel patches in `work/drivers/restart/` (one only reads and logs, one adds a warm reset behind a boot argument), and for unattended nights a switch
  of the boot loader, which is the owner's decision.

## Do this first, before macOS is started again

Hold the power key for about three seconds: Android starts (as after test 55). Then, at once, because the power chip's log holds only 58 entries and every start adds
about ten:

```bash
adb shell "su -c 'mount -t debugfs none /sys/kernel/debug 2>/dev/null; timeout 3 cat /sys/kernel/debug/ipc_logging/pmic_pon/log'" > logs/pon105.txt
```

```bash
bash tools/pull-log.sh 105
```

```bash
python3 tools/pull-lab.py 105
```

The macOS log of the failed run is still in the pinned file until the next macOS start overwrites it. `pon105.txt` decides between the explanations below.

## What the logs show

**The four kernel logs agree.** Seconds in each log:

| log | "300 seconds are over" | PSCI SYSTEM_RESET | between |
|---|---|---|---|
| 101 | 344.714 | 345.388 | 0.67 |
| 102 | 356.028 | 356.708 | 0.68 |
| 103 | 355.987 | 356.734 | 0.75 |
| 104 | 356.790 | 357.458 | 0.67 |

(101 had no boot menu in front, hence the smaller numbers.) In all four: `kIOMessageSystemWillRestart`, not power off; file systems written in 657 to 736 ms; devices stopped in
11 to 12 ms; flash cache written; the channel to the battery processor closed by both ends after 11 to 12 ms; no line "the SOCCP was told that the system goes". Nothing
drifts from round to round. The last report was finished at second 159 or 160 of 300.

**The Mac's USB log covers the failed run too.** Time from the end of fastboot to the tablet's reset:

| run | s |
|---|---|
| 102 | 323.69 |
| 103 | 323.76 |
| 104 | 323.70 |
| failed run | 323.75 |

So the third start of the counter test did start macOS, and macOS restarted on time.

**After the reset the failed run differs.** Seconds after the reset (the port goes away for about 0.75 s at each):

| | port lost again | SuperSpeed off | next device |
|---|---|---|---|
| 18 good restarts of macOS, 25 and 26 December | never | 4.7 | Android at 10 to 12 |
| failed run | 36.0 and 55.3 | 61.1 (5.8 after the last loss) | 05c6:f000 at 64.7 |

The same log has 21 resets out of Android by `tools/to-fastboot.sh`. All arrived in fastboot, 20 of them with SuperSpeed off after 4.6 s and one (01:11:53) after 10.8 s, as if
it had needed one start more without losing the port. One restart of macOS, 25 December 23:20, is not counted above: the port stayed away for 253 s. Not looked into.

## The power chip's own log of the failed run (read 27 December)

When the owner held the power key two days later, Android came up (`bootreason` "reboot") and `owner-back.sh` read the ring (`logs/pon105.txt`, 58 entries, oldest
first). It holds, in this order: at least seven starts by **SMPL** (sudden momentary power loss), each with the same faults, `UVLO` on both power chips (bus 0 SID 1 and
bus 1 SID 7) and `PMIC_RB`, each ending in `OFF` and the next SMPL; then one start that got through (`Waiting on PS_HOLD`, `Warm Reset Count: 0`, `PON Successful`); then
`Reset Trigger: PS_HOLD`, `Reset Type: HARD_RESET`, `PON Trigger: KPDPWR_N`, `HARD_RESET`, and the start that wrote the file.

What it settles and what it does not:

- **Suspect 2 is the one.** macOS's own hard reset is not in the ring any more: seven SMPL blocks of eight entries pushed it out, so the boot loader found no "reset type 7"
  entry, set no hard-reset mark, saw the cable, and chose charger mode. No warm reset was needed for that, and none is in the ring.
- **The supply fell at least seven times**, not twice: the USB port is too slow to count the power chip's cycles. Both chips report under-voltage at once, so it is one
  supply that fails, the one in front of both. A full battery should have carried the system across a lost USB input; that it did not points at the battery's own path
  (its switch, protection or connector) or at the charger's power path being reconfigured by the hard reset, with the cable's renegotiation as the trigger. The
  ring cannot say which: that needs the input, battery and system voltages on a scope across a reset, which this lab cannot do.
- **What the ring does not prove.** It has no clock, so the blocks are tied to the failed run by their place after the last good start only. The final `PS_HOLD` hard
  reset and the `KPDPWR_N` start fit the owner's long press, but the trigger names the start, not who asked for the reset before it. `Warm Reset Count: 28672` is
  `0x7000`: a structured value, so the field's decoding is to be checked before it is called noise. `PON Successful` says the power chip sequenced; which branch the
  boot loader took is read from what came up (the charger device), not from this log.
- **Next time the tablet comes back from this state**, read with the ring also `/sys/class/power_supply/*/uevent` (battery and input voltages, health, input limits,
  charging state), `/sys/class/typec/*` and the charger's own debugfs entries, and `dmesg` for `pon`, `uvlo`, `smpl`, `vbus`: `owner-back.sh` takes only the ring and
  pstore today.
- **`off-mode-charge` is off since 27 December** (`fastboot oem off-mode-charge 0`, the owner's decision): that removes the trap, not the cause. A warm reset in place of the
  hard one (patch 0002, `baldur-reset=1`) may keep the rails up across the restart and so avoid the cascade, but it is an experiment, not a proven fix: whether the
  firmware offers it, and what of the hypervisor's, the storage controller's and the display's state survives, is to be seen in an attended round.

A review of this reading by GPT 6.3 Astra (27 December) added the qualifications in the third and fourth points.

## How the boot loader decides

Read out of this tablet's own files: `abl_a` (`LinuxLoader.efi`) and `uefi_a` (`ChargerExDxe.efi`, `PmicDxe.efi`). Addresses are file offsets. What LTBox put into `efisp`
was not examined; it is assumed to leave this part alone.

- LinuxLoader 0x6d40 asks the charger protocol (its revision here is 0x10004, the loader needs 0x10003) `IsOffModeCharging`.
- ChargerExDxe 0x19a8 to 0x1c60 says yes when a battery is there, the start is **not a warm reset**, the **hard-reset mark is not set**, and a charger is attached or was
  what started the tablet. Bit 6 of PMIC register 0x7270 vetoes it; who writes that bit was not found.
- PmicDxe 0xef88, 0xf0d8, 0xe518: the hard-reset mark is set if the newest entry "reset type" in the power chip's log is 7 (hard). The log is a ring of 58 entries in the
  PMK8850's SDAM (0x7400, 0x7500). If no such entry is left, the mark is not set.
- LinuxLoader 0x82e0 to 0x8300: yes, not recovery, and the stored setting `off-mode-charge` is on: `androidboot.mode=charger`.

After a good restart the mark is there, so the cable does no harm. The mark can be lost in two ways:

1. **Another reset of a different type came in between.** A warm reset by the firmware makes "warm" the newest type; if the supply is lost after that, the next start is
   cold, has no mark, and has a cable. The USB port does not show warm resets. `logs/pon55.txt` has one (trigger SID 1, block 0x1C). This fits the failed run best, because
   the port shows only two losses.
2. **The entry was pushed out.** A start after a lost supply writes 8 entries if it fails and 11 if it gets up (counted in `logs/pon55.txt`), so the entry is gone after five to
   seven of them. For the failed run that needs starts too short for the port to show.

The restart reason (SDAM 0x7100, byte 0x48) is read in another place (LinuxLoader 0x6420) and picks recovery, fastboot and the like. 0 is already "normal".

## The suspects

| suspect | verdict | why |
|---|---|---|
| Hard reset, then supply lost (UVLO, started again by SMPL) | most likely | the power chip's log of test 55 shows it three times in a row; the port losses match; open until `pon105.txt` |
| Notice 0x47 to the battery processor | no | needs `baldur-battery-ending=1`; not in the logs; test 55 failed without it |
| `power_key` in lab.sh | no | see below |
| Restart late, macOS hung | no | reset on time to 0.1 s |
| Boot menu's start counter | no | macOS ran its full time; the counter only picks the system |
| Restart reason lost | no | not part of the decision |

**`power_key`.** The image has `baldur-lab-apps=0`. With that BaldurLab.cpp:337 hands lab.sh "mode 0", and lab.sh then skips `power_key` (`elif [ "$lab" -gt 0 ]`). None
of the four rounds has a `powerkey.txt` or the kernel's line "the power key as if held". In images where it does run, the window cannot shut the tablet down by itself:
loginwindow logs "Powerbutton, set countdown to -1 to avoid default 1 minute countdown" in every round that has the report. `power_key` also computes the
time that is left after the reports, so a long `log show` makes it later, not the restart.

**Battery and charger:** tests 52 and 55 had 100 % on a charger, and so had log 104, minutes before the failed run. But the same is true of every one of the 74 restarts whose log
has a battery reading, so it is a condition at most.

## What the restart should do

**Skip the notice:** already so. Leave `baldur-battery-ending` out.

**A warm reset instead of the hard one** (`0002-warm-reset.patch`, `baldur-reset=1`). PSCI `SYSTEM_RESET2`, type 0, keeps the supplies on, so there should be nothing to
collapse, and a warm start is never taken for charging. If the firmware does not offer the call, or it comes back, the ordinary reset follows; if it does neither, the
watchdog resets the tablet within 30 s. Without the argument the restart stays as it is. Before anyone relies on it:

- It is not known whether this firmware offers it. The patch logs that at every start, with or without the argument. Linux on this same tablet (joonhoekim/tb323fu-linux,
  kexec configuration) runs with `reboot=warm` and calls it harmless, but falls back silently too, so that proves nothing. On a Xiaomi 13T the call is advertised and refused.
- The chips around the processor keep their state. Android hanging at its logo because the battery processor is silent (docs/baldur-platform.md) could become more or
  less frequent.
- Afterwards the newest reset type is "warm". If the supply is lost all the same, the loader has no hard-reset mark and goes to charging mode sooner than today.
- So the first restarts need somebody at the tablet, and then some thirty in a row: at 3 failures in 83, ten good ones prove little.

**Read the power chip's log in macOS** (`0001-tell-how-the-last-resets-went.patch`). At each start macOS logs how the restart before it went: what started the tablet, the newest
reset type, how often the supply was lost since, and the entries in short. It only reads, through a channel that cannot write. That turns a rare event into a number,
also for the restarts that recover by themselves. It has no boot argument of its own, but it is part of the power-off function: `baldur-poweroff` (or `baldur-platform`) must be 1 or 2.
The standard arguments in `board.toml` have `baldur-poweroff=2`. An image without either logs nothing.

**For unattended nights: switch charging mode off in the boot loader.** This helps whatever the cause is, because a cold start with a cable then starts the system in boot_a.
In fastboot, look first:

```bash
fastboot getvar off-mode-charge
```

Then, and only if the owner agrees:

```bash
fastboot oem off-mode-charge 0
```

It is stored on the tablet (LinuxLoader 0x23e00) until `fastboot oem off-mode-charge 1`. Price: a tablet that is off starts by itself when a charger is plugged in. Never
used on this tablet. It does not stop the power losses, only their bad end.

**The reason cell** needs no write. The kernel could not do it today either: `BootResetCore.h` accepts arbiter version 7 only, this tablet has version 8.

## The patches

Both are in `src/` since 26 December, 12:15, for the next kernel build (118). `baldur-reset` stays out of every image until somebody is beside the tablet.

`work/drivers/restart/`: `a/` as in `src/` before that, `b/` changed, `patches/`. They were applied in `src/UniXNU-baldur`, 0001 before 0002 (0002 alone does not apply):

```bash
patch -p1 < ../../work/drivers/restart/patches/0001-tell-how-the-last-resets-went.patch
```

```bash
patch -p1 < ../../work/drivers/restart/patches/0002-warm-reset.patch
```

They change `package/BaldurPlatform` only (BaldurPowerOff.cpp, new PonLog.h, a test, UPSTREAM) and do not touch the files of `work/drivers/deploy/kernel/0001-next-start-android.patch`.
The test `pon_log` is also in the list of `scripts/run-host-tests.sh`. Checked: the file compiles with the kernel's settings after each. Host tests with both applied: 45 passed, 1 failed,
2 left out. The failure is `BaldurDesktop/pace_rehearsal` ("the window has to move by the program only"); it failed in the same way in the run before the patches (44 passed, 1 failed).
Not checked: no kernel was linked with them, and neither ran on the tablet.

## Open

- ~~`pon105.txt`: did the supply fail, how often, and was there a warm reset in between?~~ Read on 27 December: at least seven times, no warm reset (the section above).
- Why a full battery does not carry the system across the lost input after a hard reset: the battery's path or the charger's power path. Needs the voltages, not logs.
- Does the firmware offer `SYSTEM_RESET2`? It says so: `poweroff: warm reset offered (0)`, every start since kernel 118. Tried on 30 December
  (round 248, `baldur-reset=1`): the tablet restarted as usual, and the power chip noted a hard reset like all others (`logs/pon248.txt`). It brings nothing here; no argument uses it.
- What keeps the tablet busy for 35 s and 18 s between the port losses. In test 55 the owner saw it vibrate and light up every few seconds.
- Whether it also happens with the battery below 100 % or without a charger. No restart with a battery reading in its log was made that way.
- **30 December, again:** a restart out of macOS during which the owner felt the tablet vibrate many times. The power chip's log (`pon249`): at least five starts by `SMPL`, each after
  `UVLO`, four of them with `USB_CHARGER` as a second trigger. Battery 100 %, 4.53 V, charger and computer attached; Android came up at the end. That afternoon two tries to reach fastboot out
  of Android also ended in macOS. Not known: whether it happens with nothing attached.
