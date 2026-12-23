# baldur-sd: the microSD slot of the Y700 Gen 5 under macOS

Status 2026-12-23: compiles for the 26C5035r kernel with no symbol missing, not in an image yet; **nothing has run on the tablet**. Tested on the
Mac against a model of the controller and of a card (`package/BaldurSd/tests/run.sh`). Package `package/BaldurSd`, archive `libBaldurSd.a`, build
`scripts/build-baldur-sd.py` (after the sheng storage archive). Firmware: none. User space: nothing to install. exFAT and FAT32 are Apple's own
FSKit modules in macOS 27, as for a USB stick; APFS is in the kernel. `baldur-sd` is 0 unless a boot argument says otherwise.

## Boot arguments

| argument | effect |
|---|---|
| `baldur-sd=0` or absent | nothing: no thread, no log |
| `baldur-sd=1` | power, identification, a few blocks read twice; only their checksums are logged. No DMA, no disk. The card then loses its power |
| `baldur-sd=2` | a removable disk, read only. No write command is ever sent |
| `baldur-sd=3` | read and write |
| `baldur-sd-mhz=25\|37\|50` | High Speed clock at 3.3 V, default 37 (37.5 MHz, about 18 MB/s, as Lenovo's Android); 50 gives 25 MB/s |
| `baldur-sd-uhs=1\|2` | 1.8 V: 1 up to 100 MHz without tuning (50 MB/s), 2 up to 202 MHz with tuning (100 MB/s). Default 0 |
| `baldur-sd-dma=0` | the processor moves the data; for finding faults |
| `baldur-sd-idle=<s>` | after so long without a request the card loses its power; default 60, 0 never |

## Test rounds

Use a card with nothing on it that matters. After each round look for `WRITE ... FAILED`, `read of ... again` and `after errors`.

1. `baldur-sd=1`, card in: the `card:` line and five checksums. Pull it, put it in again: the same checksums.
2. `baldur-sd=2`: the card appears; compare a large file with its checksum from the Mac. Pull it while a copy runs, put it back.
3. `baldur-sd=3`: copy files, eject, compare on the Mac. Then restart and power off right after a copy.
4. `baldur-sd-mhz=50`, then `baldur-sd-uhs=1`, last `baldur-sd-uhs=2`, each with rounds 2 and 3.

## What the log shows

Lines begin with `BALDUR Sd:`. `next: ...` lines are written to flash at once: **if the machine stops, the last one names the step.** In order:

- `next: clocks, rails, card switch`, `as found: ...`, `card switch (GPIO 55) ... a card|empty`, `next: disk`, `an empty drive is there`
- `a card is there`, `controller 1xxxxxxx, host version ...`, `card: SDXC "SN128" maker 03, ... 3.3 V, 37.5 MHz, 18 MB/s; class 10 U3 V30 A1`
  (no serial number is logged)
- `next: SMMU`, `SMMU: stream 0x540 sees the pool`, `next: DMA with a 64-bit list`, `reads 4096 KB in ... KB/s (DMA)`
- `ejected: the card has no power and can be pulled`, `N reads, N writes, N failed, N rests`, `the card is pulled`
- at the end: `the system goes down: the card is written out`, `slot off`

| line | meaning |
|---|---|
| `clock ... stays off`, `the clock source does not take` | clock controller; the controller was not touched |
| `request ... got no answer`, `the request slot stays taken by` | power firmware, or another driver holds the way to it |
| `the controller does not ask for power ...: set all the same` | odd, but handled |
| `the card does not start, try 1: no answer` | no power at the card, pads or level shifter; try another card |
| `DMA does not work this way`, `the SMMU refused the controller ...` | then the processor moves the data, slower |
| `100000 kHz: data checksum` | this speed does not hold; the next lower one is used |
| `WRITE of ... FAILED` | macOS was told; not repeated |
| `the card is stuck: power off and on`, `it is left alone until it is pulled` | the card hangs |

## What it does

1. One thread owns the slot. It looks at the card switch every 200 ms; after 300 ms of rest it switches clocks and rails on and identifies the card.
2. The speed goes up in steps. 16 blocks read at 25 MHz are the measure: a speed counts only if it brings the same bytes three times.
3. DMA counts only after 96 blocks came the same way as through the processor. The controller sees 1 MiB of ours at 0x40000000 and nothing else.
4. A read that fails is tried twice more, the last time slower. **A write is sent once.** What the card reports later (CMD13) counts as its failure.
5. A pulled card ends every wait within milliseconds; open requests get "no media". Another card never gets the writes of the first: after
   every rest and every restart of the card its CID and CSD are compared.
6. Flush asks the card until it is done. The card's own write cache is never switched on. Eject, restart and power-off flush, then switch the
   power off, signal lines first.

macOS sees a removable, ejectable drive that is always there, with or without a card.

## Board

Lines: `hwinfo/live.dts`.

| what | value | where |
|---|---|---|
| controller | `sdhci@8804000`, sdhci-msm v5, 4 bits, no command queue | 17521 |
| card's supply, signal supply | L9B_E0 2.96 V, L8B_E0 2.96 or 1.8 V; nobody else uses them | 8150, 8132 |
| pads, card switch | 0x0f1dd000; GPIO 55, high = card, pull-up | 5896 |
| clocks, reset | GCC 0x114000 (reset, clocks), PLL votes 0x152020 (only set) | 9525 |
| SMMU stream | 0x540, coherent | 17535 |
| bus vote | SN3, raised once, never lowered | 17540 |
| request slot | 0, in turns by `sm8750_rpmh_drv2_owner`; every other user of slot 0 must take that word too | 7700 |
| level shifter | BH201 between controller and slot | `qcom,uses_level_shifter`; Linux on this tablet |

Interrupts are not used. Our UEFI has no driver for the slot; whatever state is found, the slot is switched off before its first use.

## Left out on purpose

Linux calibrates the BH201's transmit side for 202 MHz with a **write command to block 0** that the card is meant to refuse. If a card accepts it, its
partition table is gone. This driver does not do it; with `baldur-sd-uhs=2` some cards will therefore fall back to 100 MHz.
Also left out: cards over 2 TB (SDUC), SD Express, cards locked with a password, MMC, erase (TRIM), command queues.

## Not known until it has run

- Whether 50 MHz holds at 3.3 V: Lenovo's driver stays at 37.5 MHz because of the level shifter.
- 100 and 202 MHz want a higher level of the CX rail. There is no vote for it; other drivers probably keep it up.
- The answer to the controller's question about power, and whether the level shifter needs more than the 100 ms it gets.
- Whether the hypervisor gives a stream entry for 0x540. Without one: no DMA; slower, and the processor is busy with it.
- How macOS behaves with a disk that comes and goes: no removable disk has run in this port yet.
- System sleep: nothing is done for it. The idle rest covers the card's power only.
