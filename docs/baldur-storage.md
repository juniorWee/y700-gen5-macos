# Storage: UFS through a pinned file, and what was done for speed

The driver is UniXNU's [ShengUfs](https://github.com/UniXNU/ShengUfs) with `patches/ShengUfs.patch`. The macOS image lies in one file inside
Android's F2FS data partition; Android pins it, so its blocks never move. `src/UniXNU-baldur/tools/pinned-extents-header.py` writes the list of its pieces into the
driver, and every write is checked against that list: nothing outside the file can be written.

Status 2026-12-23: the pinned file is **verified** (everything macOS does on this tablet goes through it). What follows ran on the
tablet in log 55 (2026-12-24): 962,432 blocks written, read back and compared, none wrong, no request failed.

| `baldur-diskbench`, log 55 | |
|---|---|
| read 1 MiB in order | 2050 MB/s |
| read 1 MiB, four at once | 4465 MB/s |
| write 1 MiB in order | 1458 MB/s |
| read 4 KiB anywhere, one / eight at once | 73 / 343 MB/s, 55 / 94 us each |
| write 4 KiB anywhere | 168 MB/s |

## The controller and the processors' caches

Until now every transfer had cache maintenance around it: each 64 bytes of a buffer were written back or thrown away by the processor. The device tree
says `dma-coherent` for this controller, so it should be able to use the caches directly. The sibling port
[onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) measured 1.6 to 2.2 times the speed for long transfers and about twice for
small ones (SM8750).

Two things are needed for it, both in `SmmuTakeover.h`: a translation table whose entries say "cacheable, inner shareable", and in the SMMU's
`CBAR` register the same as default attributes. Each table has an address space number of its own; with number 0 it would share TLB entries with
the other devices' tables.

**It is proved at every start, not believed.** Six reads of a known block:

1. Three into a buffer whose stale copy lies in the cache. Is the new data seen without maintenance, the controller's *writes* reach the caches.
2. Three with the command itself only in the caches, and a different, valid command in memory. The block that comes back tells which one the
   controller read: its *reads* reach the caches, or not. Nothing is written to the flash for this.

Only if all six are right the maintenance is left out. Otherwise the translation goes back to what it was, and everything works as before. Upstream's
proof has the first half only. In our model a controller that can do just that half passes it, and then writes old data to the disk; `tests/ufs` shows
it.

## Reads at the same time

The driver can have four reads of one request under way. With the pinned file each was done alone, because a run of blocks may continue somewhere
else in the partition. Now each run is looked up first; the few that cross into another piece (788 pieces in 50 GB here) are read alone, all others
together.

Lists of memory pieces are no longer built on the stack (upstream's fix of 19 December): a request comes from deep inside APFS.

## Arguments

| argument | effect |
|---|---|
| `native-ufs-coherent=0` | cache maintenance as before. Absent or 1: the proof above, then without |
| `native-ufs-wb=0` | the flash's fast write buffer (WriteBooster) stays as Android left it. Absent or 1: switched on where the flash has it |
| `native-ufs-ah8=<ms>` | the link sleeps after so many ms without a command. Absent: never. Not tried here |

## What to look at

| line or place | meaning |
|---|---|
| `NativeUfs: stage 1 on, bank N, ASID N` | the table is in use |
| `NativeUfs: the controller uses the processors' caches (1)` | proved; no maintenance from now on |
| `NativeUfs: the controller does not use …` | the number says at which read; everything as before |
| `sysctl debug.baldur_ufs` | counters: `coh=1`, commands in flight, retries, reads through the file's list and how many had to be cut |
| `baldur-diskbench [DIRECTORY [MiB]]` | in `/private/var/ngpu/bin`: speed past macOS's file cache, and every block compared with what was written |

Tests: `bash src/UniXNU-baldur/tests/ufs/run.sh` (after `tools/setup-sources.sh`): the driver's real command path against a model of controller, flash
and caches, in four kinds of coherence, with and without the pinned file.

# The kernel's part

Three patches in `src/UniXNU-baldur/patches/xnu-12377/`, compiled, not yet run here:

| patch | what it does |
|---|---|
| `0131-shared-auth-cache.patch` | The shared cache's pages with signed pointers exist once for all processes. Before, each process got its own copies at every start, although all processes sign with the same keys here. `shared-auth=0` switches it off. Counters: `sysctl vm.shared_region_auth_remaps vm.shared_region_common_auth_mappings` |
| `0132-16-bit-asids.patch` | Each process has an address space number of its own. With 8 bits 400 to 500 processes shared 255, and cores threw away TLB entries when two with the same number followed each other |
| `0133-compressor-reserve-4k.patch` | The memory compressor's reserve is 2 MiB as on Apple's kernels, not a quarter of it |

The first and the third come from onepluspad-2pro-macos, where they are in daily use; the second is a setting that UniXNU's iPadOS kernels for this chip use too.
