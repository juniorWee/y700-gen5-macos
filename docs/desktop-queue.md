# Who is ahead of the desktop on the GPU

For contention between applications and the desktop, see the [optional submission budget](#application-submission-budget).

29 December 2026. Work folder: `work/drivers/queue/`. The complaint: when Safari opens for the first time and goes to full screen, panel and monitor stutter; later enlargements are better. The first reading
was that the desktop's own job (about 1 ms) queues behind other programs' jobs. **Where it can be checked, that is not so**; for Safari's own first start it is not known. So no cure was built, and kernel 147
got a recording instead; what it must show for which cure was fixed below, before the first round. **After five rounds both cures are on hold** ("Both cures on hold" at the end): the jobs in front are single
slow draws, in WindowServer itself as in WebKit, and the draws are what is looked into now (`docs/slow-gpu-jobs.md`).

## What is known

One hardware ring takes all jobs in the order in which they are given. The display's job ("the turn", which puts macOS's picture onto the panel) is given as soon as macOS hands over the picture, right behind
WindowServer's job that draws it. So "done after" in the driver's line `BALDUR Turn` **contains WindowServer's own drawing of that picture**. No order of the ring makes that part shorter.

| | What | How it is known |
|---|---|---|
| shown | The 125 ms of start 207 belong to the first **Apps window**, not to Safari: the line of 188.8 s covers 178.5 to 188.8 s, the picture of 185 s shows the Apps window, Safari opens at about 191 s | kernel log and screenshots |
| shown | The same peak stands in the unattended rounds without a monitor, 89 to 254 ms at the first Apps window | 23 rounds between 161 and 200 |
| points to it | There the long job is WindowServer's own: in ten starts the longest wait of WindowServer for its own fence equals the turn's "at most" of the same moment (253.7 and 254 ms, 191.5 and 191, 162.1 and 163, ...) | the lab's reports of all graphics calls |
| points to it | Of 3058 such reports, 12 have WindowServer waiting more than 30 ms, and in none of the 12 did another program wait even 60 % as long | the same. Weak spot: a program that gives a job and does not wait for it is not seen |
| **not known** | Safari's first start and full screen in start 207: turns at most 93 and 78 ms, the monitor's waits 51 to 58 ms. In the unattended rounds Safari's first start has only 15 to 37 ms | nothing in the log names the jobs |

The clock is no explanation for the Apps window: the GPU ran at 902 MHz, the highest level, 99 % busy (round 200).

## Why neither cure now

- **(a) Two rings, the desktop's interrupting the others'** (as in yzddmr6/onepluspad-2pro-macos): large, its registers are unverified on this GPU, and the turn has to be changed first. It helps only against other programs' jobs.
- **(b) Holding other programs back while the desktop is at work:** smaller, but costs them speed. It, too, helps only against other programs' jobs.

By what is known, both would leave the 125 ms as they are, because the job in front is most likely the desktop's own.

## The recording

Boot word `baldur-queue=1`, off without it. The ring writes the GPU's clock before and after each job (two packets of four words), the driver keeps its existing table of finished jobs, and a thread reads it twice
a second (`GpuQueue.h`, `GpuQueue.cpp`). No job is ordered, held or interrupted differently. For each late job of the desktop the time from its giving to its start is split into:

- **the desktop's own** jobs ahead of it, and **other programs'** (which, how many, the longest one with its size and clock level);
- **nobody:** the job before had been seen finished, and the GPU had not begun this one;
- **unknown:** a job without times or a missing one ahead; or the job ahead had been read to its end and the next one came only later, so that drawing cannot be told from a GPU that wakes up.

The GPU's clock is set against the driver's by all kept jobs around, up to 8192: none starts before it is given, none is seen finished before its end. If that leaves more than 1 ms open, the job counts as one
without times.

## Fixed before the first round

**Rounds.** Two starts of `baldur-lab=390`: the first Apps window, Safari's first start and full screen, then Safari ended and started again twice. Read by `read_queue.py N N`. Safari's first phase decides, by the
turns in it (what was given to the GPU between its two time marks) that took over 20 ms.

**A start counts** if all four reports are whole, Safari was really started and opened, the GPU did not hang, and in the deciding phase no record was lost, at least three turns were late and at most 20 % of their
waiting is unknown. A turn without times counts with its whole length as unknown. **Both starts must say the same.** Otherwise there is no verdict.

| The late turns together | Then |
|---|---|
| waited for less than half of their time | neither; their own running or the noticing of their end is what takes long |
| more than half of the waiting behind other programs, and in more than half of the turns where that is so one job makes up at least half of it | cure (a): only interrupting helps against one long job |
| more than half behind other programs, several shorter jobs | cure (b): let them have only a bounded time queued ahead of the desktop |
| more than half behind the desktop's own jobs | neither; look into WindowServer's drawing (passes, first use of pipelines and textures) |
| more than half with nobody on the GPU | neither; look at late handing over and at the GPU's waking |

"More than half" has to hold even with half of the unknown part against it.

**If the rounds have too few late pictures**, they do not show the owner's case, which had a monitor. Then the same table is applied to two starts of the owner's own steps with the monitor and `baldur-queue=1` in the
everyday image (`read_queue.py --log N FROM TO`). For the panel the turns count, for the monitor WindowServer's own late jobs, because the monitor shows its picture without a turn.

**A cure, if one follows,** is judged on Safari's first start and full screen, at least two starts with and two without it, in turn:

- the turn's "done after ... at most" and the monitor's longest wait for the GPU: the worst start with the cure better than the best one without, and the middle at most half;
- GPU hangs and recoveries: 0;
- the usual benchmarks: the middle not below the lowest of the runs without it;
- a boot word for the way back; a sysctl only if switching with jobs on the ring is shown to be safe. No clock or heat limit beyond stock.

## Rounds 210 and 211 (29 December): with the monitor it is the desktop's own jobs

**Round 210**, the owner with the 4K monitor, kernel 147, `read_queue.py --log 210 180 230` (the first Safari and its first full screens). Every late picture waited behind WindowServer's **own** jobs: 100 %, other
programs 0 %, for the panel's turns (at most 147.8 ms) and for WindowServer (at most 146.9 ms). Ten jobs of WindowServer held the GPU for 20 ms or more, the longest 98, 92, 92, 90, 63, 55 and 50 ms, mostly at 1000 to 1200 MHz.
Later full screens were better, as the owner had said.

**Round 211**, the unattended one without a monitor, gives **no verdict**: records were lost in Safari's first phase. What it does show: when Safari is started again, the desktop waits behind single jobs of WebKit
of 110 to 225 ms (97 to 99 % of the waiting).

So with the monitor neither cure above helps. What is in such a job is the next question: `docs/slow-gpu-jobs.md`.

## Round 215 (29 December), and both unattended starts together: no verdict

`read_queue.py 211 215`. Both ended cleanly, no hang, no recovery.

| Phase | Round 211 | Round 215 |
|---|---|---|
| first Apps window | lines lost (15); the turn at most 201.7 ms, all behind the desktop's own jobs | lines lost (19); at most 139.4 ms, all behind its own |
| Safari's first start and full screen, **the one that decides** | **lines lost (10)**; at most 137.1 ms, others 77 %, own 23 % | **whole:** 3 late turns, at most 138.9 ms, others 89 % (WindowServer's jobs: 99 %), single jobs of WebKit of up to 136 ms |
| Safari's second and third start | 2 late turns each, others 99 % | 3 and 2, others 99 % |

By the conditions a start with lost lines does not count, so there is **no verdict**. Round 215 alone would point to cure (a).

**What was lost** are not jobs. Each time the kernel says "0 rows": the record had every job, but one look, every half second, prints at most a fixed number of lines, and behind one job of 140 ms more
jobs than that are late at once. So a larger table or reading more often would not help. If the recording is needed again, that limit (`kLinesAtOnce` in `GpuQueue.cpp`) has to go up; it was left as it is, because nothing waits for it.

## Both cures on hold (29 December)

Rounds 217 and 218 show what is in the long jobs, in both programs: **single draws**, nearly all their time in three shader addresses, up to 62.6 ms for one draw (`docs/slow-gpu-jobs.md`). That speaks against both cures, whichever program is in front:

- **with the monitor**, the owner's case, the job in front is WindowServer's own, and neither cure touches that;
- **(b)** can only hold back whole jobs or split them between passes. A single draw of 62 ms is neither;
- **(a)** would have to interrupt in the middle of a draw. Whether that works on this GPU is not verified, and it would leave the slow draw slow;
- a draw that takes 0.17 ms one time and 62.6 ms another, over the same area, is a fault of its own. If it goes, the waiting most likely goes with it.

They are taken up again only if the draws are mended and the desktop still waits behind other programs, by the table above and with a new recording.

## Application submission budget

When several applications keep the GPU busy, turn on **Prioritize Desktop Smoothness**
(桌面流畅优先) in the Y700 menu before starting the workload. Leave it off for peak
application throughput. It cannot shorten a single expensive draw in WindowServer.

The initial setting is off unless the boot arguments include `baldur-gpu-budget=1`.
The setting affects all applications for this boot. The menu reads it each time it
opens and after a change. It stays hidden on kernels without the control. The
driver accepts writes from the console user or an administrator as checked by IOKit.
The only valid values are 0 and 1.

```sh
sysctl debug.baldur_gpu_budget
sysctl -w debug.baldur_gpu_budget=1
sysctl -w debug.baldur_gpu_budget=0
```

[Simon Pham's experiment on the same model](https://github.com/simonpham/legion-y700-gen5-macos/issues/27#issuecomment-8213657693)
motivated this implementation. On the shared ring with interrupt-driven completion,
applications queue in arrival order before fence allocation when at least two jobs
are outstanding. WindowServer, kernel submissions and fence waits retain their
usual paths. The driver skips budgeting with GPU preemption or without reliable
interrupt wakeups.

Only the head of the queue can trigger the 8 ms timeout. Later callers may wait
longer. Outstanding work can depend on a future submission, so the driver lets
applications through until the last fence observed at timeout completes. Newer
jobs can still be outstanding at that point. Turning the setting off releases all
waiters and clears this timeout state. A generation number keeps earlier waiters
out of a newly enabled queue.

### What changed on one TB323FU

On macOS 27.3 with the 165 Hz panel, two Metal compute clients each kept up to
16 command buffers in flight. In each column the order is off → on → off. Each
fixed run sampled the middle five seconds of six. Desktop updates were counted
at display delivery. Throughput counts both clients' completed command buffers.

| Setting selected before starting both clients | Desktop updates/s | Frame interval p95 (ms) | Application completions/s |
|---|---|---|---|
| First run | 54.4 → 50.6 → 60.4 | 19.51 → 20.67 → 16.83 | 1729 → 1616 → 1938 |
| Repeat 1 | 86.4 → 163.8 → 86.6 | 11.85 → 6.32 → 11.82 | 2764 → 1988 → 2764 |
| Repeat 2 | 86.4 → 163.4 → 85.0 | 11.81 → 6.33 → 12.52 | 2751 → 1880 → 2710 |

The slower first run remains unexplained. With both queues already full, switching
on during the two repeats produced 82.0 and 80.9 updates/s and 300 and 294 timeouts.
At depth 8 the same live switch went from 138.6 to 164.5 and back to 138.6 updates/s.
No GPU hangs or resets were observed. These are measurements from an instrumented
test build. The shipping code omits those counters.

Run the driver and menu regressions from the repository root on macOS.

```sh
bash src/UniXNU-baldur/scripts/run-host-tests.sh gpu_submit
bash src/UniXNU-baldur/scripts/run-host-tests.sh BaldurDesktop/menu
```
