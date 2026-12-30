# baldur-platform: battery, buttons, restart, SysCfg, thermal levels, software ACM for macOS on the Y700 Gen 5

Status 2026-12-22: **battery, restart, SysCfg and the thermal service work on the tablet at level 2**; the buttons' HID device is published, the keys are not
confirmed one by one. The software ACM has not been tried. The rest of this page was written before that test. Package `package/BaldurPlatform`, archive `libBaldurPlatform.a`. Sources, licences and changes:
`UPSTREAM` in the package (BSD-2-Clause-Patent, mostly from UniXNU-iceland). Firmware: none. User space: nothing to install.

## Boot arguments

`baldur-platform=<level>` sets every function but the ACM; a function's own argument wins. 0 or absent: no thread, no log, nothing.

| argument | 1 | 2 |
|---|---|---|
| `baldur-poweroff` | logs the stages of a restart and how long each took | own handler, flash cache and log written, limits per stage |
| `baldur-battery` | maps the shared memory, logs what is there, writes nothing | attaches to the SOCCP, publishes `AppleSmartBattery` |
| `baldur-buttons` | logs the key presses | HID device with power, volume up, volume down |
| `baldur-syscfg` | logs only | publishes `AppleDiagnosticDataAccessReadOnly` |
| `baldur-thermal` | logs only | `mTPL` for thermalmonitord, `Thermal_Level_Warning` for powerd |

Extra: `baldur-poweroff-wait=<s>` (limit of the file system stage, default 120; 0: no limit is enforced in any stage). Upstream's `icesyscfg=0`,
`icethermal=0` and `icethermal_iopm=0` still switch those parts off. `acm=1..3`: see below, **not to be set today**.

## Restart and shut-down

`BootReset.c` already installs a platform handler that makes the right PSCI calls (`[power] platform handler installed off=1 reset=1` in every
log). None of the logs up to m3-log17 contains an attempt to restart or shut down, so what fails today is not known. Found by reading: that
handler writes neither the flash cache nor our log before the PSCI call; no stage of the way there has a limit that ends in a restart; XNU's
own limit (30 s for the devices) ends in a panic, which `panic-hold=1` then holds for a minute.

What this driver does: it stands in front of that handler. Restart: `SYSTEM_RESET`. Shut-down: `SYSTEM_OFF`; if the firmware returns from it,
`SYSTEM_RESET`; if that returns too, the hypervisor's watchdog is no longer served and resets the tablet. Before the call, the flash cache and the
log are written (at most 8 s). Limits: processes 60 s after launchd began (then `reboot_kernel()`), file systems 120 s, devices 10 s. A panic goes
to the old handler unchanged.

- A shut-down whose processes or file systems hang ends as a **restart**: XNU says only at the device stage which of the two it is.
  `experiments/kernel/baldur-shutdown.patch` (optional, not used) tells the driver earlier and cuts XNU's wait for busy drivers from 30 to 5 s.
- With a charger attached, Android's boot loader may show its charging screen after a shut-down. That is firmware behaviour.
- `panic-hold=1` keeps a panic on the screen for a minute, then the tablet restarts; the core that holds it serves the watchdog meanwhile. With `baldur-lab=<s>` (nobody
  there) a panic restarts right after the log is written, without XNU's debugger in between. The hold begins at XNU's first call into the platform, before `panic(cpu …)` and
  the backtrace are printed.

## Battery

The SOCCP (always-on processor) charges the tablet by itself. The driver attaches to the running SOCCP as Android does (SMP2P item, ping, GLINK,
channel `PMIC_RTR_SOCCP_APPS`) and only asks: battery properties (0x30), USB properties (0x32), "tell me about changes" (0x04), all to owner 32778.
There is no code that sets a property or talks to the USB-PD owners. Charging, its limits (Android keeps 70/80 % thresholds) and the USB-PD contract
stay as the firmware has them. Readings every 20 s and within about a second of a change; macOS sees percent, mAh, mV, mA, temperature, cycles, health
and the adapter. If the SOCCP falls silent, macOS keeps the last readings.

**Charging a warm battery (2026-12-26).** Two rules exist under Android, and they live in different places.

- *Stopping at a hot battery* is the SOCCP's own. Android's `qti_battery_charger.ko` holds no battery temperature threshold and sends the SOCCP none;
  its only temperature rule cuts the port when a USB connector is 65 °C or more and 20 to 30 °C over the battery. macOS attaches to the same
  running firmware and never restarts it, so this rule is the same one under both systems. Its numbers are **not known**: they are in
  `soccp_dtb.mbn`, which is not in the lab. The boot loader's own charger settings (`xbl_config`) hold three sets: 45 °C less and 55 °C stop (the
  general one and Qualcomm's test phone), 40 °C less and 45 °C stop (Qualcomm's reference design, `plt-qrd`, and this tablet's device tree calls
  itself a QRD board). They are for charging before Android starts. Until the firmware's file is read, 45 °C is the figure to be careful with.
- *Less current when warm* is Android's thermal-engine through the module's cooling device (`qcom,thermal-mitigation`, 12.4 A down to 0.5 A,
  property 10, message 0x31). **macOS does not do this.** 38 Android starts in `logs/*.kmsg` show it (`python3 -I work/drivers/charge-heat/evidence.py`):
  8 A from a battery of 29.5 °C, 6 A from 30.9, 4 A from 33.7, 3 A from 34.7 to 38.3; a second, higher set of steps still gave 6 A at 40.7 °C, the
  warmest seen. The temperatures it goes by (the board's sensor `quiet-therm`) are in `/vendor/etc/thermal-engine*.conf`, not in the lab either.

On the lab's 5 V 3 A supply the difference cannot show, about 3 A is all it can give the battery; on a strong USB-PD charger it can.
`work/drivers/charge-heat/0001-charge-current-of-a-warm-battery.patch` closes the gap: `baldur-charge-heat=2` lowers the current by the battery's
temperature to the lower of Android's two sets, and to Android's smallest step (0.5 A) from 41 °C on, where nothing is known; `=1` only reads and logs
what the SOCCP allows (properties 10 and 11). It never stops charging and never sends more than Android's first step. Host tests pass; it is
in `src/` since 2026-12-26, but **in no kernel yet and not run on the tablet**. Not known until then: whether this firmware takes up charging again by itself after a time at 0.5 A
(under Linux it does not *start* at 0.1 A).

Not covered: no shut-down of our own at an empty battery (the driver sets `AtCriticalLevel` at 2 %, what macOS makes of it is not known); charging
follows macOS's own Battery > Charge Limit setting through the SMC key CHLS (`baldur-charge=2`), and `baldur-charge-limit=<percent>` (55..100, or the
sysctl `debug.baldur_charge_limit`) holds a limit of its own while macOS asks for none; the firmware keeps the thresholds itself (build 87, not yet seen
on the tablet: nobody has switched the macOS setting on there yet).

Before a restart or shut-down the channel to the SOCCP is closed. Android's `battery_chg_reboot_notify` also tells it that the system goes (owner 32778,
notice 0x47, 16 bytes); here only with `baldur-battery-ending=1`, because that notice does harm. The power chips keep a log of their own
(`/sys/kernel/debug/ipc_logging/pmic_pon/log` in Android, debugfs has to be mounted). After an ordinary restart of Android, which sends the notice, it
shows: hard reset, start, then up to three times `FAULT ... UVLO` and a start by `SMPL` (the supply was gone for a moment). After a reset without the
notice (`echo b > /proc/sysrq-trigger`): hard reset, start, nothing else. Seen on 2026-12-23 after all three ordinary restarts looked at, and not after the one without. Two things follow:

- `adb reboot bootloader` often ends in Android: the restart reason is lost together with the supply. `tools/to-fastboot.sh` writes the reason where
  Android's driver does and resets without the notice; it was in fastboot after 15 s, at the first try.
- The one restart of macOS that sent the notice (test 52) ended in Android's charging screen, where only the power key helps. We
  had not seen that after a restart of macOS before. That the notice was the cause is likely, not proved.
- **2026-12-24, test 55: the same without the notice.** macOS had ended cleanly after 948 s and restarted without telling the SOCCP. The power chips' log still shows
  `FAULT ... UVLO` three times with a start by `SMPL` after each, and the tablet was in the charging screen again; for the owner it vibrated, lit up and went dark every few
  seconds. The battery was at 100 % on a charger. So the notice is not the only cause. Not proved: with a full battery the charger alone feeds the system, and the hard reset
  interrupts it. To try: PSCI `SYSTEM_RESET2` (a warm reset, the supplies stay on). Until then holding the power key for some three seconds starts Android.

**Android hanging at its logo afterwards** (tests 26, 27, 49, 50): the SOCCP answers Android for about three seconds after the start, then no more; the
battery, thermal and health services, UCSI and the QRTR name service wait for it, and SurfaceFlinger waits for them. In all four a USB hub was
connected at the short edge; without it (more than 20 starts) it never happened; once (test 33) the hub was there and Android started. After test 50 the
second start hung too, so a restart alone is no cure. Not known: whether Android does the same with the hub when no macOS ran before.
`tools/android-stuck.sh` saves who waits for whom.

**One owner:** a second driver that attaches to the SOCCP's GLINK edge (UCSI, USB-PD) would break both. It has to go through this one.

**The connectors through UCSI (`baldur-typec=1`, kernel 128, `work/drivers/usb-plug`).** The first and only thing that goes to UCSI (owner 32779), and only
with the word spelled exactly `baldur-typec=1`: from the link thread, 3 s after the channel is up, the UCSI block is read (1.x: 48 bytes, 2.x: 528; log 164:
UCSI 2.1, 528), a busy boot loader command is waited for and what it left unacknowledged is acknowledged (before any status: what it left is no evidence of
anything), `SET_NOTIFICATION_ENABLE` goes first (command complete, error, connect and partner changes: a policy manager may ignore everything else before
it), then a round of `GET_CONNECTOR_STATUS` over both connectors, and a round again after a connector change the CCI shows, after a notice that shows none
as long as such rounds find a change (two in a row that find none, or a change the firmware leaves shown after its ACK, and rounds come with the poll
only, until one finds a change), and about every 10 s from the last block read in any case; every command gets its `ACK_CC_CI`, a change together with the
status that answered it. No reset, no role, no contract. What each connector holds (a plug, a partner in an alternate mode, a charger) goes to the USB
driver's rule for its data lines (`docs/baldur-usb.md` "The rule for the lines") and to the log: `BALDUR Platform: typec: connector 2 (side): a plug, a
device, powered by the tablet`; each round logs what started it, the CCI before it, both connectors' raw status words (`no answer` for a status that
failed), the notices so far (and how many came while idle), the connect changes and the status errors per connector, and which connectors are trusted
(`round 3 by the poll: CCI …; connector 1: …, connector 2: …; 4 notices (0 idle), changes 1/0, errors 0/0; trusted: bottom`). A connector's "nothing"
is weak until the firmware has shown that it reports that connector's changes: a connector change in the CCI answered by that connector's status, or
its connect status (bit 19) differing from the last one read on this channel session; the USB driver takes a weak "nothing" as unknown. Log 164 showed
no notice and no connector change while the owner plugged and unplugged for ten minutes; whether the status changes at all is what the rounds will show.
A lost answer, a refused write, a command that errs or does not complete in 3 s (one still busy is waited for, not written over, a failure each 3 s):
three in a row and it gives up for the boot (`given up for this boot`), also when the channel comes back; a read that fails is read again, never the
command (it may have gone through). One connector whose status fails three times in a row is withdrawn on its own (`unknown to the USB driver until
its status answers again`) and asked again by the poll, with one retry at once before that. When the channel goes or the reader gives up, the USB
driver hears that the connectors are unknown again, and what the firmware showed before (the trust, the last status words) is forgotten. Off without
the word: then nothing goes to UCSI, as before.
`package/BaldurPlatform/BaldurTypec.h`; the host test `tests/typec_look.cpp` runs a model of the firmware's block, written with the specification's own bit
values, through the start, plugs, two changes at once and two on one connector, a firmware that changes its status but never indicates a change (log 164),
one whose bottom connector works and whose side is dead, one that notifies every ACK late, one that leaves a change shown, one connector whose status
always errs, a read that fails after the command was taken, a command busy past its time, a firmware restarted while the channel was down, the boot
loader's leftovers and a connector number this tablet has not, errors, lost answers, a busy or silent or refusing firmware, a 2.x block, and the
mapping of every kind of report to what the USB driver is told.

## Buttons

Power and volume down come from the PMIC's power-on block (read through the arbiter's observer channel, never written), volume up from TLMM gpio101.
Polled 20 to 50 times a second. A short power press is stretched to 420 ms, because loginwindow ignores shorter ones (upstream's finding). It should at
most turn the display off or lock. **A press longer than about 1.25 s opens macOS's own window with Restart, Sleep and Shut Down** (seen in macOS's log
in test 45). For that `tune.sh` once sets loginwindow's preference `PowerButtonSleepsSystem` to no; with yes, as on a laptop, the window comes after 2.4 s
and an earlier release asks for sleep. `baldur-power-report=<ms>` (420 to 3000) sets how long macOS sees a press at least. Sleep stays impossible (`sleep-disabled = 1`, no
wake source). The PMIC's own long-press reset is not touched.

**Power and volume down together** (kernel 159, 30 December 2026; `KeyCombo.h`, from yzddmr6/onepluspad-2pro-macos `99d2b9a`): pressed within 150 ms of each other on a lit
screen and let go before the power key's long press (0.9 s), they take a picture of the screen, as on Android. The driver sets bit 3 of its report once;
`baldur-osk` reads it and types Shift-Command-3, not while the screen is locked. Held longer the two are the power key's long press. In the dark the power key only turns the screen on.
The price: volume down pressed alone is told 150 ms later. `baldur-power-shot=0` switches it off. For a test without hands `sysctl debug.baldur_press=5` presses both, 2 volume
up, 4 volume down; reading it says how often the two were pressed. The power key alone cannot be pressed that way. Host test: `tests/key_combo.cpp`.

macOS keeps the flags of the last keyboard event for the clicks that follow. The keyboard program sent Shift-Command-3 with the flags and nothing after it, so both stayed down until the next
key. The same happened, unnoticed, after a capital letter and after the Copy and Paste keys of the on-screen keyboard. Since kernel 160 every modifier that went out with a key is taken back
after it, and `osk_look.m` checks after each of its steps that nothing stays down (the old code fails it).

## SysCfg and thermal levels

SysCfg: 24 bytes 0xff, "nothing recorded". Without the service each sandboxed process that uses MobileGestalt waits 5 s (says upstream; not measured
here). It only helps processes that start after it. Thermal: CPU 90 / 105 / 112 C and battery 41 / 45 / 51 C give moderate / heavy / trapping. It only
reports; warnings to powerd stop at 10, because 100 and more put a Mac to sleep.

## Software ACM (administrator password dialogs)

**Recommendation: leave it off.** The kernel contains Apple's own `AppleCredentialManager`, put there on purpose by UniXNU's OS profile, and
`acm_fastsim=1` runs Apple's software dispatcher in it: m3-log17 has `isFastSim = YES`, `ready=YES`, and clients open it. On onepluspad-2pro exactly
that fixed the administrator dialogs. No log shows a failing dialog here; try one first.

Only if it fails: `[os_overrides."macos-27.3-26C5035r".kernel.prelink] extra_args = ["--root", "!com.apple.driver.AppleCredentialManager"]` and
`acm=3` in place of `acm_fastsim=1`. No linked kext imports from Apple's kext, and neither AppleKeyStoreState nor BaldurMacos27Services mentions it; its
sysctl `security.mac.acm.root_pivot_occurred` and the TRM service go with it. While Apple's kext is there, `acm=…` does nothing but log
`NOT started (-16)`. The replacement never says that a policy is satisfied and refuses unknown commands. Like upstream, it does not check
entitlements: any process that may open the service can make contexts.

## Board differences

| what | iceland (OPD2513) | TB323FU | live.dts |
|---|---|---|---|
| PON 0x1300 bit 6 (resin) | volume up | **volume down** | `pon_hlos@1300/resin`, code 0x72 (line 10010) |
| PON 0x1300 bit 7 | power | the same | `pwrkey`, code 0x74 (10004) |
| third key | volume down, pmh0101 gpio6 | **volume up, TLMM gpio101**, low when pressed, pull-up | `gpio_keys/vol_up` (39255), `key-vol-up-default-state` (5790) |
| SPMI arbiter | v8, core 0x0c400000, map 0x0c403000, owner 0x0c42a000, observer 0x0c4c0000 | the same | `arbiter@c400000` (9842) |
| SMEM, its mutex | 0x81d00000 + 2 MiB, TCSR mutex 3 at 0x01f43000 | the same | `smem_region@81d00000` (436), `syscon@1f40000` (912) |
| doorbell | IPCC 0x01106000, client 13, signals 0 (GLINK) and 2 (SMP2P) | the same | `ipcc@1106000` (892), `remoteproc-soccp@a3380000` (11702) |
| SMP2P | items 617 in, 616 out, ping bit 8, pong bit 9, host 19 | the same | `smp2p-soccp` (1170) |
| battery | 12140 mAh | 9000 mAh, one voltage of up to 4.5 V | Android's power_supply |

## Tests on the Mac

The host tests (`experiments/platform-tests/run.sh battery|buttons|poweroff`) build the real source files against models, with the address and undefined-behaviour
sanitizers; then `host/build/<name> <scenario>`. Battery: 16 scenarios with a made-up SOCCP (among them: silent, crashing, small FIFOs, unread messages of
the boot loader); each fails if anything but a question is sent. Buttons: 6. Power-off: 14. `acm/tests/minimal_acm_host_test.c`: upstream's test,
extended. These tests check the logic, not the hardware facts.
