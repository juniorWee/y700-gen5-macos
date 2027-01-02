# baldur-wifi: Wi-Fi (WCN7860 "Peach", 17cb:110e) for macOS on the Y700 Gen 5

**On the tablet level 4 (firmware and one scan) works** since 2026-12-22: link gen 3 x2 after 13 ms, the radio ready after 1.3 s, 39 networks (16 at 2.4 GHz,
23 at 5 GHz), no SMMU fault. The chip reports board id 0xff, so the default `bdwlan.elf` is right. Level 2 shows the networks in macOS's own
menu and ran ten minutes with 31 scans and no error. In the next boot it joined a network with a password from that menu and went online. The rest is comparison with
`hwinfo/live.dts`, Android's sysfs and Linux on this tablet.

`package/BaldurWifi` + `scripts/build-baldur-wifi.py` -> `libBaldurWifi.a`: rails and PCIe 0 link, memory and SMMU entry, the Ath12kWifi core
(Linux ath12k/mac80211/cfg80211 on a shim, compiled from source), en0 as a Wi-Fi interface, and the firmware. Origins and licences: `UPSTREAM`
in the package. mac80211, cfg80211, MHI and QRTR are GPL-2.0: a kernel with this archive is for private use only.

## Boot arguments

| argument | effect |
|---|---|
| `baldur-wifi` | 0/absent: nothing. 1: look (registers, PMIC, SMMU, memory attribute); chip stays off. 3: chip on, link, SMMU entry, stop. 4: firmware and one scan, no en0. 2: everything |
| `log-wifi=1` | the core's debug lines, four times the log budget |
| `wifi-hw-csum=1` | checksums by the radio (default: by macOS) |
| `wcn-hv=1` | upstream's higher rail voltages |
| `en0=0` | no en0 at all, neither ours nor the plain one |
| `baldur-wifi-link` | how deep the PCIe link to the radio may sleep between two packets: 0/absent never, as before; 1 lightly (L0s, L1); 2 deeply (L1.2). At run time `debug.baldur_wifi_link`. Awake the link takes a quarter of a watt with the screen dark. L1.2 only when the chip can wait 228 us, as Android has it on this tablet |
| `baldur-wifi-sleep` | what the radio is told when the whole tablet sleeps: 0/absent nothing, it goes on by itself; 1 that nobody will answer: it stays joined with its own keep-alive every 30 s, its interrupts go off and the protocol on its link goes to M3 (`core/0007`). Nothing is torn down, no firmware is loaded again. On the tablet (30 December) the firmware refuses: ten times "busy", undone, Wi-Fi goes on. 2 the radio goes off: macOS loses the network, the firmware stops (`core/0008`, Linux's suspend of a radio nobody uses), then link, chip, clocks and the vote for the way to the memory (`SN4`) go, in the order of `LinkOff.h`; the power domains stay on. Afterwards all of it comes back, the firmware is loaded anew and macOS joins by itself. At run time `debug.baldur_wifi_sleep` |
| `baldur-awdl` | 0/absent: no awdl0, the radio core never hears of AWDL. 1: awdl0 for AirDrop (needs `baldur-wifi=2`). Other values: as 0 |
| `baldur-awdl-xfer` | 0/absent: as it is. 1 or 2: a faster AirDrop transfer at the station's cost (`core/0003`): while a peer connection is active, 48 or 32 ms at home between visits instead of 96, visits of at least 48 or 64 ms instead of 36, 6 or 8 frames in flight instead of 3. Written on 2026-12-24 after the owner found receiving slow; not measured yet (day97 carries `=2`) |
| `baldur-awdl-find` | absent or 1: while AirDrop looks for peers (sharingd advertises AirDrop, or wifip2pd registered traffic or an advertiser) the radio visits the AWDL channels 96 ms apart, as during a transfer, whatever the joined network does (`core/0006`, kernel 130). 0: the joined network's cadence as before, one visit a second with traffic, and the peers come and go |

Order for a first test: 1, 3, 4, 2. The start function returns at once; a line `next: ...` is flushed to storage before each step that can hang.
| `baldur-wifi-mhz` | For tests: joins only access points on this frequency, for example 5240 |
| `baldur-wifi-debug` | For tests: the core's debug mask (0x212: commands, joins, rules). The log then holds the network's name and addresses |

## Joined, but nothing comes in

Tests 32, 33 and 36 joined the access point at 5240 MHz, sent requests for an address, received not one packet and lost the link after about 12 s
(reason 4). The one at 5805 MHz, of the same network, always worked. ath12k writes the power limit that an access point announces (Power Constraint,
Country) for the whole radio, and the WCN7860 hears nothing after that. `ath12k/0012` gives the limit to the link, as the vendor driver does; it follows
denialwm/linux-perpetua pull request 252, which describes exactly this on a OnePlus 15. `ath12k/0013` takes away the firmware's leave to put both radios
into the 5 GHz band on its own (that project's pull request 264, first in yzddmr6/linux-sm8750-erhai), as Android does here with `enable_sbs=0`.

Verified in test 39 (`baldur-wifi-mhz=5240`): joined 2.8 s after the driver's start, limit 20 dBm asked for by the access point, first packets 0.1 s later, address
at the first request, no loss of the link in 5 minutes. Test 40 joined it again without that argument.

Whatever the cause: an access point that has not sent a single packet 5 s after the join is left for another one of the same network, and is not chosen
again for 10 minutes.

## Kernel patch (required)

`package/BaldurWifi/kernel-patches/0114-baldur-wifi-dma-normal-nc.patch`, after 0113. The radio's memory is 0xb0000000 + 128 MiB, low DDR that is
neither reserved in the device tree nor used by another of our drivers. XNU would map it as device memory, on which the core's copies fault.
The driver reads the attribute back and stops before it powers the chip when the patch is missing.

## Differences to iceland (OnePlus Pad 3 Pro)

| what | iceland | here | where |
|---|---|---|---|
| chip rails | 6 | 7: L3K_E1 1200 mV added | `qcom,cnss-peach` vdd-wlan-ant-share |
| S1J, S2J / S7F / S8F | 1000 / 1340 / 1960 mV | 892 / 1328 / 1876 mV, Android's vote (`wcn-hv=1`: upstream's) | vdd-wlan-*-config |
| Bluetooth antenna rail | - | L6K_E1 1800 mV | `wcn786x` qcom,bt-ant-ldo |
| pmk8850 gpio3 | sleep clock, written | thermistor input, never written | `lcm_therm` |
| PCIe bus vote | QPC0 | SN4 | interconnect of pcie@1c00000 |
| RPMh slot | 0 | 2 | rsc@18900000 qcom,tcs-config |
| BT_EN before Wi-Fi's power-up | untouched | low once, unless Bluetooth used it | Linux on this tablet |
| PARF interrupt mask 0x22c | not set | bits 23-30 on | SPI 141 "msi0" |
| SMMU | Gunyah bypass | free entry with UFS's one-to-one context | iommu-map 0x1400, 0x1401 |
| firmware | files of the OnePlus | this tablet's own | below |

Unchanged and compared: pins 16, 18, 19, 102, 103, 104, 204, 205; GCC votes, domains, resets; the 189-entry PHY table; the BDF table; BAR window.
Not voted: CX at nominal, which Linux asks for at Gen 3 (it is up for other blocks).

Link-descriptor cookies: this core never uses a cookie as an index (it reads only its bank bits and finds the descriptor by physical address), so
the paged cookies that crashed the Gen 4 driver do not apply; ring values used as an index are range checked by `ath12k/0010`.

## Firmware

From the tablet's `/vendor/firmware_mnt/image/peach` into `local/wifi-fw/` (private, mode 600): `amss20.bin`, `phy_ucode20.elf`, `aux_ucode20.elf`,
`bdwlan.elf`, `regdb.bin`, `qdss_trace_config_v2.cfg`, 7.9 MB. The build links them into the kernel (`BALDUR_WIFI_FW_DIR` for another folder), so
the radio works before login and without a volume.

The board file is a guess: 72 variants exist and the board id is not in any log. `bdwlan.elf` is the default one. The log line with `board_id`
decides: if a variant `local/wifi-fw/bdwlan/bdwlan.*` has that id, copy it over `local/wifi-fw/bdwlan.elf` and build again.

## User space: choosing a network

Networks are chosen in **macOS's own Wi-Fi menu or System Settings**. airportd talks to en0 (a user client, else ioctls); the driver passes the
join to `unixnu-wpa_supplicant`, a root daemon that does the WPA handshake. **Without the daemon there are no scans and no joins.**

- Build: `build-baldur-wifi.py OUT macos27` (arm64e, signed ad hoc, 4 KiB pages). It has the shape of `[payload.runtime] wifi_tool`.
- Places: `/private/var/ngpu/bin/unixnu-wpa_supplicant`, `/private/var/ngpu/etc/wifi/wpa_supplicant.conf` (no network in it),
  `/Library/LaunchDaemons/org.unixnu.wifi.supplicant.plist`. Its CDHash must be in our trust bundle; the runtime builder does that by itself.
- Password: typed by the user on the tablet, once, into the Wi-Fi window; macOS keeps it in its keychain. Nothing of ours stores or logs it.
  Easiest with a USB keyboard. Without one: the on-screen keyboard (Y700 menu), one key at a time. On the Gen 4 that keyboard hit wrong keys
  while the picture was rotated in software (its PITFALLS 15): use portrait, or test it in TextEdit first. "Show password" helps.
- Kinds of network: open and WPA2 personal (8 to 63 characters), WPA3 personal is compiled in but untried. No company login (802.1X).
- `baldur-lab=280` restarts the tablet after 280 s, which is too short to type a password: raise it or drop it for level 2.

en0 exists from early boot, long before the radio; until then it answers as switched on and busy. The first "power off" airportd sends at
start-up is ignored once, because this macOS never had a radio and may have "off" stored. A later "off" by the user works.

**After a restart** nothing of ours reconnects, and nothing has to: airportd joins known networks by itself. In lab24 it stored the password in the
system keychain and read it back without an error; no log shows a restart after that yet. The Y700-5th-Gen port needed a password file because its
own daemon read the keychain (-25293); ours never asks for a password there.

## AirDrop (awdl0)

`BaldurWifiAwdl.cpp` (requests, packets), `BaldurWifiAwdlEther.cpp` (the interface), `WifiAwdlCore.h` (sheng's request layouts). The protocol is the
core's `nw_awdl_*.c`: a second device in the firmware (P2P device) that visits channels 6, 44 and 149 with remain-on-channel, a few milliseconds at
a time. The core does nothing for it until macOS switches AWDL on.

- **Joined network first** (`core/0001`): while AWDL only looks around, visits are at least 0.96 s apart when en0 has traffic, 8 s during a download.
  During a transfer (six seconds after the last packet of a connection) 96 ms. Expect a slower network during a transfer, not otherwise.
- **Looking for peers** (`core/0005`, `core/0006`, kernel 130, `work/drivers/airdrop-presence`): a peer heard once stays known 30 s, and while AirDrop looks
  for peers (sharingd advertises AirDrop, or wifip2pd registered traffic or an advertiser: requests 120, 164, 229) the visits are 96 ms apart as during a
  transfer, 36 ms each while en0 is busy, so that the peers are heard and hear the tablet. `baldur-awdl-find=0` keeps the old cadence. Nothing looking:
  the joined network's throughput as before. A peer that left stays known up to 30 s; a phone advertising AirDrop nearby keeps the cadence on.
- **Aggregated frames** (`ath12k/0004`, `0011`): with AWDL on, the chip's monitor filter hands over frames that the core puts back into the normal path.
  Each subframe now keeps the addresses and the "more follow" mark of its frame. Without AWDL none of this code runs.
- **User space**: `vmm-hide=bluetoothd,BlueTool,wifip2pd,sharingd,rapportd`, because sharingd calls AirDrop "not ready" on a virtual machine.
  `airdrop-compat` (UniXNU's library in rapportd) is on by default.
- **Switching it on**: Finder > AirDrop, or Control Center > AirDrop, "Everyone". "Contacts Only" needs Apple certificates that this machine lacks.
  Others report a six-digit code on the first transfer. One port asks to sign out of the Apple Account; with `airdrop-compat` that should not be needed.
- **Tests**: `package/BaldurWifi/tests/run.sh` (address, undefined-behaviour and thread checkers).
- **28 December, the owner at the tablet (day109, log 154):** the phone and the MacBook did not find the tablet at first, set to Everyone, and could send
  after a while. The kernel log has AWDL on and peers at -55 dBm, but they flap: `a peer is reachable` 28 times and `a peer is gone` 27 times in ten minutes,
  `following, peers 1..3` alternating with `leading, peers 0`, `announcements out 902 in 301`, and `Failed to delete host route to fe80::… for interface
  awdl0 with error: 65` at every loss. sharingd advertised its endpoint and Bluetooth saw the devices all the time. The tablet hears a third of what it sends
  and loses the peers between visits.
- **Why, and the rule (kernel 130):** a peer left the core's table 5 s after its last frame, and with the joined network busy the station visited the AWDL
  channels once every 0.96 s for 36 ms (`core/0001`), while the peers' schedule is 16 slots of 64 ms, 1.024 s: the visit drifts through their windows and
  hears each peer every few seconds only, so the timer fired, macOS was told of an absence (and a route it never had: the error 65 is XNU's
  `nd6_alt_node_absent` with nothing to delete, only the line) and the election fell back to the tablet. Meanwhile sharingd advertised its `_airdrop._tcp`
  records (request 120, seven at once, again every 40 s) and wifip2pd posted a peer (415) only twice in ten minutes; no data frame came in. The rule: a peer
  heard once stays known 30 s, and while AirDrop looks for peers the visits are 96 ms apart (above). The status line ends in `gone N visits N` (the core's
  expirations and channel visits); a round proves the rule when `a peer is gone` appears at most once in five minutes with the phone in range, `in` is of
  the order of `out` rather than a third, and a transfer completes each way.
- **28 December, round 163 (kernel 130, `baldur-m3-airdrop-lab.img`, the phone's sheet open, 540 s):** the tablet shows up in the phone's sheet, a bit
  sluggish; the owner called it good enough and closed the feature. Against the proof lines: `AirDrop is looking for peers` after `AWDL on` and on for
  450 s, `visits` about 190 a minute, `packets out 273 in 237` - yes; `a peer is gone` 17 times (7 and 8 per five minutes), `in` a sixth of `out`
  (381 of 2310, three times round 162's rate) - no. The two patches stay as they are. Round 162 (kernel 127 with the same two patches, the MacBook's
  sheet open, the tablet receiving) listed nothing: the tablet heard 82 announcements in 330 s, the Mac heard as little, and its one `/Discover` over
  TCP stalled (20 of 55 unicast frames discarded when the visit ended). `work/drivers/airdrop-presence/README` has both rounds.
- **Against owl and OpenDrop (SEEMOO's open AWDL and AirDrop; `work/drivers/airdrop-presence/ref`):** windows, slots, sequence encoding, election,
  presence mode, the records a Mac needs (Bluetooth advertisement by the sender, `_airdrop._tcp` PTR/SRV/TXT over AWDL, `/Discover`) and the data
  frames are the same in effect. Two things differ. owl follows the master's clock from every frame while the core moves its clock back only after eight
  agreeing frames in three seconds, never met at a frame every four seconds. And the core announces whole 64 ms slots but visits them for 36 ms every
  96 ms at a phase of its own (21 ms of each visit go to the channel switch), while a Mac keeps the slots it announces and gives its station slots of its
  own sequence; owl never leaves its channel. That is why the peers still come and go. The next step, written and host-tested but not built (the
  feature is closed): keep the announced schedule while AirDrop looks for peers, one visit per run of slots, the station on the empty slots
  (`work/drivers/airdrop-presence/proposed`).

| log line | meaning |
|---|---|
| `wifi-awdl: awdl0 is there` | the interface exists |
| `awdl0 failed at: ...` | no AirDrop, Wi-Fi goes on |
| `wifip2pd opened awdl0's request channel` | macOS found it. Missing: wifip2pd does not run or does not see AWDL in the card's abilities |
| `AWDL on` | AirDrop asked for it. Missing with the AirDrop window open: `vmm-hide`, or Bluetooth off |
| `on, following, peers 1; announcements out .. in ..` | in stays 0: the chip delivers no AWDL frames (receive filter); out stays 0: remain-on-channel refused |
| `AirDrop is looking for peers` | sharingd advertises or wifip2pd registered something: visits 96 ms apart until `is not looking` |
| `...; gone N visits N` | the core dropped N peers after 30 s without a frame, and visited the AWDL channels N times; `gone` climbing with the phone in range: the peers are not heard |
| `a peer is reachable, .. dBm -> 0` | macOS may connect. Another number: awdl0 has no route to it |
| `packets out .. in ..` | in stays 0 with a reachable peer: data frames are lost; look at `lost` |

What is known about this chip's firmware, and what is not:

- The Pad 2 Pro's own WCN7860 driver runs AWDL beside a station with a second device (id 1), sends its data as WMI messages and warns that a second
  *peer* on a station device stops the firmware. We create no peer for AWDL. That driver uses a plain station device with channel switches, though;
  ours is a P2P device with remain-on-channel, seen working only on the WCN7850 with this same core.
- This tablet's firmware says at start `offchan_tx_wmi=0 offchan_data_tid=1` (m3-log23, m3-log24), so the core sends unicast data with the off-channel
  data command. Whether the firmware sends it is open. If not, others see the tablet and it sees them, but transfers never start.
- The receive filter that lets AWDL's address through is taken over from the QCC2072 layout (`ath12k/0004`), unproven here.
- If the firmware stops because of any of this, Wi-Fi is gone until the next restart; then drop `baldur-awdl=1`.

## After a failure

The driver logs why, drops the SMMU entry and WLAN_EN and ends or parks its thread; en0 stays, without a link. The power domain, clocks and rails stay on until the
next restart. If the core stops on one of macOS's threads (not expected), that thread never returns and airportd hangs; the desktop goes on.

**The one stop seen here, 28 December:** `bug at Ath12kWifi/shim/src/lx_rt.c:249`, then `stopped: the core found a state it cannot go on from`, in 19 logs from 23 to 28 December, 10 of
them among the 54 lab runs 100 to 155 that shut down. Always at a shutdown, about 85 ms after the network was left: a job of the core waits, the wait runs the job that closes the
interface, and that one cancels the first. Nobody noticed, because the tablet was going down. By the code the job that closes it is the one that runs when the network's daemon goes away (its socket closes), so a crash
of that daemon would stop the radio until the next restart; the switch in the menu closes the interface from the thread's top level and cannot. `core/0004` (UniXNU/Ath12kWifi `eb9c033`
with two differences, no word, kernels 127 (12:12), 130 and 131; 128 and 129 have upstream's form) turns the stop into a line, `workqueue: cancel_work_sync on running work func.. caller..`, and takes out what waits in the queue, as Linux does. Tested on the
Mac only. Proof: shutdowns with that line, or without it, but none with `lx_rt.c:249` (`work/drivers/wifi-cancel/README.md`).

## Shared WCN786x power sequencer (for Bluetooth, USB, video)

File `package/BaldurWifi/BaldurWcnPower.cpp` (from iceland's `package/power/IcelandWcnPower.cpp`), linked in
`libBaldurWifi.a`. The upstream names are kept, so upstream callers work unchanged. **Do not compile a second copy**
(duplicate symbols). Declarations: `package/BaldurWifi/BaldurWcnPower.h` (add `-I package/BaldurWifi`). Log prefix: `BALDUR Wcn:`.
A kernel with Bluetooth needs `build-baldur-wifi.py` in its archive list even when Wi-Fi stays off (`baldur-wifi` absent): our kernel link
refuses an undefined `weak_import`, so the only alternative is a weak hidden stand-in as in `BaldurDriverDefaults.c`.

```c
extern "C" {
/* radio: 0 = WLAN, 1 = Bluetooth. Turns the chip's shared rails, its RF clock and the PCIe NoC vote on, once; later
 * calls return at once. radio 1 additionally votes the Bluetooth antenna LDO L6K_E1 (1800 mV, wcn786x qcom,bt-ant-ldo)
 * and pulses BT_EN: low 100 ms, high, 100 ms, unless this driver has already set it high.
 * 0 = ok, -5 = a vote was refused or timed out, -12 = mapping or memory, else the errors of iceland_wcn_bt_reset
 * (for radio 1 a BT_EN failure is reported too; upstream hid it; BT_EN is not touched when a chip rail failed). A failed
 * call may be repeated. */
int  iceland_wcn_power_get(unsigned radio);
/* BT_EN = pmh0104@9 (SPMI bus 1) gpio5. 0 ok, -12 mapping failed, -13 pin not found / not owned by the application
 * processor, -14 the identity check of the PMIC block failed (nothing was written), -5 the PMIC refused a write,
 * -110 PMIC bus timeout. */
int  iceland_wcn_bt_reset(bool high);
/* Read-only dump of the rails and of BT_EN to the log. */
void iceland_wcn_power_dump(const char *tag);

int  iceland_pcie0_phy_power_get(void);              /* L3I_E0, L1D_E0: Wi-Fi's PCIe PHY only */
int  iceland_usb_power_get(void);                    /* USB PHY / repeater rails, once */
int  iceland_eusb2_repeater_mode(bool host);         /* only votes the USB rails here, see below */
int  iceland_video_rpmh_vote(uint32_t *foundMask);   /* mmcx/mxc nominal, MM0/MM1/SH1/CN0 */
int  iceland_video_rpmh_unvote(void);
}
```

Rules for callers

- Thread context only: the functions take a mutex and sleep (up to about 0.4 s). Never from an interrupt or a timer.
- Nothing powers the rails down again. Wi-Fi and Bluetooth each only drop their own enable pin (WLAN_EN = TLMM gpio16,
  BT_EN = PMIC gpio5), as Android does on this chip.
- **BT_EN belongs to Bluetooth.** Wi-Fi drives it low once before its first power-up (what Linux does on this tablet: the
  PMIC pin keeps its level over a warm reboot), and only if Bluetooth has not used it: after the first
  `iceland_wcn_bt_reset()` or `iceland_wcn_power_get(1)` Wi-Fi never touches BT_EN again. So the start order of the two
  drivers does not matter.
- WLAN_EN, SW_CTRL (TLMM gpio18, function `wcn_sw_ctrl`) and WLAN_SW (gpio19) are set up by Wi-Fi. Bluetooth may read
  gpio18 but must not write it.
- RPMh: this file uses **TCS 2** of the application processor's RSC (upstream: TCS 0), with its own mutex. Our device tree
  has three active slots (0 to 2). Drivers that bring their own RPMh code from iceland use TCS 0, so they do not collide
  with this file, but they do collide with each other: they need one common lock or different slots.
- That slot is polled with its interrupt masked, so nothing here needs the RSC's interrupt line (SPI 5). The mask register is shared by
  all slots and is changed read-modify-write without a lock against other files.
- The bus vote for PCIe goes to SN4 (upstream: QPC0, which is not on the PCIe-to-memory path of this chip).
- `baldur_wifi_bluetooth_pin_low_once()` is Wi-Fi's own. Boot argument `wcn-hv=1`: upstream's higher rail voltages, still inside Android's limits.
- There is no exported `iceland_power_log`; every driver needs its own static logger.
- USB: on this board the USB PHY's repeater is an external NXP PTN3222 on I2C (`hsphy@88e3000 usb-repeater` ->
  `eusb2_repeater@4f`, bus `i2c@a94000`; Android binds `eusb2-repeater-nxp` to 5-004f). The PMIC repeater pmih010x@7 fd00 that
  upstream switches is not in the path, so `iceland_eusb2_repeater_mode()` writes nothing to it: the USB port has to program the NXP
  chip itself.
