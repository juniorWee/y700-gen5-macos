# What a GPU job of 50 to 98 ms is made of

29 December 2026. Work folder: `work/drivers/slow-jobs/`. The complaint: the first full screens of a window with the 4K monitor stutter; round 210 shows single jobs of WindowServer that hold the GPU
for 50 to 98 ms. The first suspect was our own rule `nm-fbf-gmem=4` (tiles by the record): a pass it has not met goes to system memory, and with many new passes at once everything goes there.
**The records at hand cannot say what is in these jobs, and what they do say speaks against that suspect.** So there is no first-time rule yet. There is a record that names the part of the job that took the
time, `nm-fbf-gmem=5`, and what it must show for which cure is fixed below, before the first round.

## What is known

| | What | How it is known |
|---|---|---|
| shown | The ten long jobs of round 210 (180 to 230 s) really hold the GPU: they are not waiting for other jobs, and the plug-in's own stream has no wait in it that another job must end | `baldur-queue=1`; the plug-in's source |
| shown | Jobs of this length come **without the rule** too: `com.apple.WebKit`, where it does not exist, has 122, 136 and 225 ms with streams of 40 to 92 KiB (round 211, no monitor) | `read_queue.py 211` |
| shown | WindowServer has them with hardly any drawing: 41 ms with a stream of 3 KiB, 46.5 ms with 9 KiB and four draws (round 211; both at clock level 5, a low one, which makes a job some times longer, not fifty times) | the same, and the plug-in's lines |
| shown | The peak at the first Apps window (45 to 254 ms) stands in rounds from before the rule and in one with everything in tiles | rounds 116 to 119, 141, 146; 160 to 211 |
| points against the rule | What a first pass in system memory loses is 1.6 to 2.3 ms for a heavy one (round 144), and no single pass in 1740 profiled submits took more than 3.9 ms. For 50 ms, more than twenty heavy passes would have to be new in one submit | rounds 116 to 151 |
| points against the drain | The wait before each reading draw costs about 1.2 us: 10 ms in a whole second of 8000 such draws | the same profiles |
| **not known** | What is in a long job. The profiler looks at one submit in 64 and has never met one: its longest has 15.7 ms | |

What fits lengths and small streams, and is **not shown**: a copy that the command processor makes word by word. It does so when source and target are not alike in the last six bits of address or row length, and with
small copies. By the comment in `emitter.cpp` that runs at about 1 GB/s, against 35 GB/s of the 2D engine: about 23 ms for a surface of 3040 x 1904, 33 ms for one of 3840 x 2160, out of a stream of a few KiB.
Other candidates: the first use of a shader or of fresh memory.

## The record

`nm-fbf-gmem=5` is `nm-fbf-gmem=4` and a record in every process (patch `patches/nmslow/0015`, plug-in `work/nmslow`). Every submit gets the profiler's timestamps, nobody waits for them, and a submit of 20 ms and more
gives up to eight lines `nmv2-slow`: how much of it went to passes in system memory, passes in tiles, compute, copies and what lies between; its four heaviest parts (target, draws, how many of them read the target,
the rule's times for it, `rec=-/-` when it had none); the three heaviest draws or tiles of the heaviest pass; what the process does for the first time. The first number is the fence, by which the kernel's line `BALDUR Queue: long:` names the
same job. WindowServer's lines are in the kernel's log as well, the other programs' only in the unified log (`slow-jobs.txt` of the lab).

It costs: each timestamp waits for an idle GPU, up to about 2.5 ms in a submit that uses all 1024. Speeds of this image are not to be compared with others, and a job of just over 20 ms may be one only because of the record.

Reader: `work/drivers/slow-jobs/tools/read_slow.py N N`, or `--log N FROM TO` for the owner's steps.

## Fixed before the first round

**Images** (`local/scripts/slow-lab.sh`): `slow`, unattended, two starts (first Apps window, Safari three times), and `slow-day`, the owner with the monitor: open a window, enlarge it to the full screen on
the monitor, three different programs, each for the first time after the start.

Both are on kernel 151, the one that lay in `out/` (round 210 ran on 147). Between them are the USB timer and a switch for the processor's clocks; the recording `baldur-queue=1` is the same.

**A round counts** if the line "every submit is timed" is there for WindowServer (and in the unattended round for WebKit), the GPU did not hang, at least three jobs are known to both the kernel and the plug-in, and
the plug-in tells of at least half of the kernel's long jobs. The unattended rounds answer for themselves; for the monitor only the owner's round does.

**A cause is named** if it has more than half of a job's time, and it is the round's verdict if its jobs have more than half of all the time of long jobs. For the unattended rounds both starts must say the same.

| Verdict of `read_slow.py` | Then |
|---|---|
| `FIRST PASS`: passes that read the target, in system memory, without a time yet | the suspect was right: the first-time rule below |
| `KNOWN PASS`: such passes with a time | the rule decides wrongly or too late: look at the times beside `rec=` |
| `COPIES, CP` | copy these through the 2D engine or a shader whatever the last six bits say. No rule for passes |
| `COPIES, 2D`; `NEW TARGET` | look at the memory: fresh pages, compression, the first touch |
| `NEW SHADER`; `NEW IN PASS` | the first use of a shader costs it: load it before it is needed, or find out what in it is slow once |
| `OUTSIDE`: the job held the GPU much longer than the plug-in's stream took | the ring and the kernel, not the plug-in |
| `BETWEEN`; `SPREAD`; `OTHER PASS`; `COMPUTE`; `MIXED` | no cure from this round; its lines say where to look next |

**The first-time rule, only after `FIRST PASS`.** A signature without a time would go by the nearest one that has: same target size, same shaders but for the lengths of their runs, a number of draws within a quarter; failing
that, tiles from 4 times the target in covered pixels on. It may stay if:

1. the long jobs of the same steps with `FIRST PASS` lose at least half of their time against this round's;
2. round 144's four conditions still hold: the 16-draw pass and the large 6-draw pass in tiles at about 1.3 ms; every other pass on the full target in system memory under 1500 us; both drags at least at 131 and 130 pictures
   a second and at most 12 to 14 % late by a finger; no block or line in the photographs that was not there before;
3. against day108's own numbers the drag does not lose: at least 150 pictures a second by a finger with at most 5 % late, 140 and 10 % by the program.

## Checked, and not

- On the Mac: 48 modes of the emitter's test give the same command streams with and without the patch when the word is off; the record's slots, copies, sums and first-time marks; the plug-in's own suite; the reader against made-up logs for every verdict (`work/drivers/slow-jobs/tests/run.sh`).
- **Not:** the few lines that arm the record and read it back in the real plug-in run on no host test; they are compiled only. The first start shows whether they work: without the line "every submit is timed" the round says nothing.
- **Not:** what the mark `new-target` misses: memory that a copy or a compute job wrote first, and textures that are read for the first time.

## Rounds 217 and 218 (29 December): single draws of a few shaders

Two unattended starts of `slow`, both whole: the line "every submit is timed" is there, no hang, no recovery. The reader's verdict is `MIXED`: by its categories no one cause has half of the time (`FIRST PASS` 342 ms in 6 jobs, `SPREAD` 317 in 4,
`OTHER PASS` 203 in 3, `KNOWN PASS` 62 in 2, in round 218). **So by what was fixed before, no cure follows, and the first-time rule is not built.**

Counted afterwards, not asked before: nearly all of the time of the draws that the record names lies in **three shader addresses**.

| Address | Draws | Together | Slowest |
|---|---|---|---|
| `011c2000` | 18 | 373 ms | 62.6 ms, 3040 x 1904 |
| `00549000` | 18 | 300 ms | 41.3 ms, 3040 x 1904 |
| `098b1000` | 7 | 58 ms | 12.4 ms, 1709 x 1175 |
| all others | 14 | about 10 ms | 7.9 ms |

- The same address over the same area takes 0.17 ms or 62.6 ms, once within one pass. An address can be used again for another shader, so this is not yet proof that it is the same one.
- It is not the first use: one such draw took 33.8 ms and in the next submit 33.9 ms, there in tiles.
- It goes with the clock, as computing does and copying would not: WebKit's passes of 804 x 268 pixels take 19.4 ms at level 13 and 13.9 ms at level 18.
- No copy in any of these jobs (`copies 0.0`): the guess above, copies made word by word, is wrong for them.

Next: which functions these are, and what their translated code does in 6 to 22 ns a pixel.
