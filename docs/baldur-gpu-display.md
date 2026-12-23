# Display turn by the GPU, GPU sleep and GPU recovery

Three additions to `package/BaldurGopDisplay` and `package/adreno840`. All are off unless a boot argument says otherwise.

## Turning the picture

macOS draws in landscape, the panel is portrait, so every picture is turned by 90 degrees before it is shown. The processors do that by default
(1.4 to 1.6 ms a picture). The display controller of this chip cannot rotate.

| argument | meaning |
|---|---|
| `baldur-turn-diff=1` | write only the 16 x 16 tiles that changed. It still has to read the whole picture |
| `baldur-gpu-turn=1` | the GPU turns the picture and the display's thread waits for it |
| `baldur-gpu-turn=2` | the GPU does it right behind WindowServer's own work |
| `baldur-gpu-turn=5`, `6` | as 1 and 2, and also looks into the processors' caches; only if stale pixels show |

Measured (tests 36, 39, 40): the GPU needs 1.2 ms a picture, done 1.3 to 3 ms after it was given to it. But it stands in line behind the programs' own
work, so more pictures miss their refresh than with the processors (8 % instead of 5 %). The processors stay the default.

Log: two `BALDUR Turn:` lines every 10 s at first, then every 5 minutes; `BALDUR GpuTurn: ...` for the GPU. After a lost, wrong or late picture the
processors take over for the rest of that start.

## GPU sleep

`baldur-gpupower=1` only measures (`BALDUR GpuPower: <s>s busy=...% gaps=...`), 2 lets the GPU core lose its power between pictures while the panel is
dark, 3 also while it is lit, 4 also stops its controller on a dark panel. Levels 2 to 4 need `baldur-gpuidle=1` for the panel's state.

## Recovery after a hang

`baldur-gpurecover=1` writes the registers to the log, 2 restarts the GPU, 3 also its controller. The program that hung it gets an error for that one
piece of work, everything else goes on (`patches/nm/0002-lost-fence.patch` in the Metal plug-in). `baldur-gpuhang=<s>` makes one hang on purpose:
`BALDUR GpuRecover: restart done ...`, then `hang test verdict: ... PASS`.

Test 40 with level 2: the hang was noticed after 1.4 s and the GPU ran again 22 ms after that. WindowServer, the programs and the video decoder went on.

## Page tables

Every program has a GPU address space of its own. `baldur-gpu-aperture` (default 1) asks the secure world once to let the GPU write its own page table
register, so it changes from one program to the next by itself; without that the processors do it and wait for an idle GPU each time. The driver tests
one change before it relies on it. Log: `BALDUR Gpu: page tables switched by the GPU itself`.
