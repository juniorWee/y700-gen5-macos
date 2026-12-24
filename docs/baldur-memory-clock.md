# Memory and system cache clock (`BaldurPower/BaldurMemory.cpp`)

Status 2026-12-24: runs on the tablet, the memory answers (log 55). Off without `baldur-mem`.

| `baldur-membench` | 1 (no requests) | 2 (follows the work) | 3 (highest) | Android |
|---|---|---|---|---|
| read, one core | 41.3 GB/s | 45.8 | 53.5 | 69.8 |
| read, several cores | 41.5 GB/s | 46.6 | 69.1 | 76.7 |
| write, one core | 19.6 GB/s | 21.9 | 29.6 | |
| copy, one core | 23.6 GB/s | 29.9 | 40.7 | |
| one access in 128 MiB | 170 ns | 153 | 138 | 90 |

**Open:** mode 2 stays far below mode 3, so its policy asks for too little or too late under full load. What mode 3 costs in power is not measured.

Android raises the memory (547 MHz to 5.3 GHz) and the system cache (350 MHz to 1.35 GHz) with the processors' clocks, their cache misses and the bandwidth.
In macOS nothing asked for the processors: the memory only runs as fast as the display and the GPU need it.

| `baldur-mem` | |
|---|---|
| 0 or absent | nothing |
| 1 | reads only: bandwidth and the memory's real clock in the log |
| 2 | requests follow the work |
| 3 | always the highest, for comparison |

`sysctl debug.baldur_mem` changes it while macOS runs, `baldur-mem-ab=<s>` takes 1 and 2 in turns.

- Requests: buses `MC4` and `SH5` of the command database, through request slot 7 of the RPMh interface at 0x18920000. The device tree reserves that slot for this
  (`qcom,dcvs-fp`), no other driver uses it. A request only adds to those of others; taking it back leaves things as they were before.
- What is asked for: `MemoryPolicy.h`, with the tables of the device tree (`qcom,memlat`, `qcom,llcc-ddr-vote`). Up at once, down after five calm looks (100 to 200 ms).
- Bandwidth: counter `qcom,bwmon-ddr` at 0x31091000, polled, interrupt off. At the start 48 MB are read to see whether it counts right; if not, clocks decide alone.
- Real clock: 0x310ba050 holds the memory clock's period in picoseconds.

Log (`BALDUR Memory:`): `tried: A MHz, asked for the highest (answered) B MHz, taken back (answered) C MHz` says whether the memory follows. Then a line every 20 s.

Measure: `/private/var/ngpu/bin/baldur-membench` (bandwidth and access time). The same source builds for Android, see its first lines.

Facts from the published Linux drivers for this SoC (dcvs_fp, bcm-voter, bwmon, clk-debug) and this tablet's device tree; the code is written anew.
