# Memory and system cache clock (`BaldurPower/BaldurMemory.cpp`)

Status 2026-12-24: runs on the tablet, the memory answers (log 55). Off without `baldur-mem`.

| `baldur-membench` | 1 (no requests) | 2 (follows the work) | 3 (highest) | Android |
|---|---|---|---|---|
| read, one core | 41.3 GB/s | 45.8 | 53.5 | 69.8 |
| read, several cores | 41.5 GB/s | 46.6 | 69.1 | 76.7 |
| write, one core | 19.6 GB/s | 21.9 | 29.6 | |
| copy, one core | 23.6 GB/s | 29.9 | 40.7 | |
| one access in 128 MiB | 170 ns | 153 | 138 | 90 |

**Open:** mode 2 stays far below mode 3. In these figures it followed the clocks alone, because the bandwidth counter was refused in every start (below). Kernel 118
(26 December, not yet run on the tablet) can read it; the rounds to run are in `performance.md`, "The memory path". What mode 3 costs in power is not measured.

Android raises the memory (547 MHz to 5.3 GHz) and the system cache (350 MHz to 1.35 GHz) with the processors' clocks, their cache misses and the bandwidth.
In macOS nothing asked for the processors: the memory only runs as fast as the display and the GPU need it.

| `baldur-mem` | |
|---|---|
| 0 or absent | nothing |
| 1 | reads only: bandwidth and the memory's real clock in the log |
| 2 | requests follow the work |
| 3 | always the highest, for comparison |

`sysctl debug.baldur_mem` changes it while macOS runs, `baldur-mem-ab=<s>` takes 1 and 2 in turns.

**The boot program's request** (`baldur-mem-base=1`, live `debug.baldur_mem_base`, default 0). A request only adds to the others, the highest counts. The boot program has
asked for the word 0x6119e3b3 through this very interface (`MC0`, `SH0`), and nobody takes it back: the memory never runs below 3187 MHz, whatever else is asked for. With
this word the driver asks for less in its place, and `baldur-mem=2` really leads: from 547 MHz on. It never goes below step 3 of 9 with a picture on the panel and step 5 with
one on a monitor, and gives the boot program's exact word back when it is switched off. PiPiGaui found the request first, on the same model.

| on battery, in turns, 29 December 2026 | the boot program's request stays | taken over |
|---|---|---|
| picture on, brightness 0, desktop, 4 rounds of 70 s | 2330 mW (2376 2349 2360 2235) | 2203 (2332 2123 2188 2169) |
| dark, 4 rounds of 70 s | 832 mW (816 883 792 837) | 765 (690 865 765 738) |

Each second step ran 0.4 to 1 C cooler than the one before it, so a little of the difference is the tablet cooling down.

- Requests: buses `MC4` and `SH5` of the command database, through request slot 7 of the RPMh interface at 0x18920000. The device tree reserves that slot for this
  (`qcom,dcvs-fp`), no other driver uses it. A request only adds to those of others; taking it back leaves things as they were before.
- What is asked for: `MemoryPolicy.h`, with the tables of the device tree (`qcom,memlat`, `qcom,llcc-ddr-vote`). Up at once, down after five calm looks (100 to 200 ms).
- Bandwidth: counter `qcom,bwmon-ddr` at 0x31091000, polled, interrupt off (`BandwidthCounter.h`). Until kernel 117 its register was taken whole: 0x30000300 after 48 MiB, where
  only 0x300 is the count, in 64 KiB; so it was never used. From 118 on 16, 48 and 400 MiB are read at the start. If the count is wider than 12 bits, the average between two
  looks is taken; with 12 bits, which are full at 256 MiB, the highest of the counter's own windows of 2 ms since the last look. If neither fits, the clocks decide alone.
- The system cache's slices are another driver, `BaldurLlcc.cpp`, with its own word `baldur-llcc`: `performance.md`, "The memory path".
- In a sleep: with `baldur-mem=2 baldur-mem-base=1` the driver takes both requests back first (`baldur_memory_rest`), so the memory itself may rest.
- Real clock: 0x310ba050 holds the memory clock's period in picoseconds.

Log (`BALDUR Memory:`): `tried: A MHz, asked for the highest (answered) B MHz, taken back (answered) C MHz` says whether the memory follows. Then a line every 20 s.

Measure: `/private/var/ngpu/bin/baldur-membench` (bandwidth and access time). The same source builds for Android, see its first lines.

Facts from the published Linux drivers for this SoC (dcvs_fp, bcm-voter, bwmon, clk-debug) and this tablet's device tree; the code is written anew.
