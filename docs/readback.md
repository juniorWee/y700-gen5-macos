# A picture that is read back before the GPU has finished it

29 December 2026. Work folder: `work/drivers/readback/`. Seen first in the resize rounds (docs/performance.md): pictures that Safari's test page paints on a canvas and reads back
(`toDataURL`) are black from the top down to a ragged edge. That is wrong output, not slowness, and it can hit every program that reads back what the GPU drew.

## The cause

**On a Mac.** CoreGraphics draws a canvas on the GPU into an IOSurface, commits, calls `waitUntilScheduled` (not `waitUntilCompleted`) and then locks the surface with
`IOSurfaceLock`. The lock is what waits: Apple's graphics driver fastens its unfinished work to the surface, and the kernel's lock waits for that.

**Here.** Our graphics driver and our Metal plug-in fasten nothing to a surface. `waitUntilScheduled` comes back once the work is handed to the GPU, as it should, and then the lock comes back at once, as it
should not. The processor reads from the top while the GPU still draws; what was not drawn yet is empty, and a JPEG makes that black.

| | What | How it is known |
|---|---|---|
| shown | On a Mac CoreGraphics commits, waits for "scheduled" only, then locks and copies; ImageIO's JPEG writer takes the same way | the debugger on a program of ours, macOS 27.2 |
| shown | On a Mac the lock after "scheduled" waits until the GPU is done (7 to 15 ms for work of that length) and no pixel is wrong; without the lock all are; with `kIOSurfaceLockAvoidSync` the lock refuses | `baldur-readback`, 60 cases of 6 readings, and with `--no-lock` |
| shown | The kernel's lock waits through the device caches bound to the surface (`IOSurface::lockSurface`, `synchronize_device_caches`, `IOSurfaceDeviceCache::wait`) and a list of transactions | Apple's kernelcache of 26C5035r, disassembled |
| shown | Neither our kernel driver nor the plug-in binds a device cache, makes a fence or adds a transaction | search of the sources |
| points to it | The black pictures' lower edge has steps about 32 canvas pixels wide, one or two rows high: the shape of drawing under way rather than of cache lines, memory pages or JPEG blocks | log 199's screenshot, enlarged |
| shown | It is there since the page exists: rounds 160 and 161, on the base before UniXNU 44ed3bf as after it, and none of our changes ever touched this. No earlier test read a canvas back, so it is most likely as old as the port | screenshots of 160, 161 and 199 |
| **a guess** | WebKit takes the same way for `toDataURL` | it uses CoreGraphics' canvas; not traced inside WebKit |
| **a guess** | On the tablet nothing else is wrong as well, for instance caches that are not written back | the shape speaks against it; the test below decides |

**Who else is hit.** Everybody who waits for "scheduled" only, or uses a scheduled handler, and then locks. Whoever calls `waitUntilCompleted`, uses a completed handler or a shared event, or
copies into a buffer and waits for that, should be right already; the test looks at each. Which way Photoshop or DaVinci Resolve take is not known.

## The change, behind a word

`nm-read=1` on the boot line (`patches/nmread/0015`, plug-in only, no kernel): `waitUntilScheduled` comes back only when the GPU has finished the last command buffer, up to and with this one in its
queue, that writes a surface. "Finished" is after the plug-in has copied back and released what it writes by way of a shadow. The plug-in cannot know who is going to read, so everybody who waits for "scheduled" after
writing a surface waits longer; Metal allows a late return. Left as they are: WindowServer; work that writes only the drawables of a `CAMetalLayer` (known by the surface's name); calls from inside handlers. The added wait
ends after two seconds, and then the program may still read too early; such waits are counted. While macOS runs, `notifyutil -s org.baldur.readwait 2 -p org.baldur.readwait` is off and 1 is on, as long as some program
holds that name; off, nothing is looked up either.

**What it does not mend** (for the handler see "Who reads that early?" at the end): a scheduled *handler* followed by a lock (the handler may run on the thread that the end of the work needs); a lock taken by another program, or by one that waited for another queue; a drawable
that is read back after "scheduled"; a lock without waiting taken by a program that never waited for "scheduled". The full way is Apple's: fasten the work to the surface, in the kernel driver or with a transaction of the
surface. It reaches every lock, WindowServer's and the plug-in's own as well, and so can stall the desktop. It is worth its risk only if programs turn out to need it.

## The round (written before the image was built)

Image `readback`, two starts, each by itself, nobody at the tablet. In each start the switch goes off, on, on, off; each time

- `baldur-readback`: a shader works for about 12 ms and writes a pattern that the processor can work out, as compute and as render work, in 640x400, 1280x800 and 2560x1600; it is read in ten ways,
  six times each. Then CoreGraphics draws canvases by itself and reads them in three ways, each reading compared with a new one of the same canvas 300 ms later;
- a page in Safari: twelve canvases of 640x400 and four of 1600x1000 for each of `toDataURL` (PNG, JPEG), `toBlob` and `getImageData`, read at once and half a second later, each with a block of a known colour that is drawn last; then a canvas of 1600x1000 painted
  as often as Safari lets it for 4 s.

Then the Safari window is resized with the switch off, on, on, off, on, off, off, on, two movements each.

`python3 -I work/drivers/readback/tools/read_readback.py N N` reads and judges.

**A start counts** if every report is there and whole and no reading failed (work of the GPU that failed, a lock refused, a wait that ran out); the switch says in each what was asked for; the plug-in's lines from
Safari's GPU process show the switch both off and on; the shader's work took at least 5 ms in every size; and with the switch off at least five of the six readings after "scheduled" began in the first half of that time,
in every size and kind.

1. **The cause is this one.** With the switch off, in both parts: after "scheduled" and a lock (to read, to write, and after an empty command buffer behind the work) more than half of the 18 readings of every size and kind
   are wrong, and so are at least three of Safari's 64 canvases. In all four parts: after `waitUntilCompleted`, the completed handler, the shared event, the copy into a buffer and `getBytes` no pixel is wrong, and nowhere is
   a pixel still wrong once the GPU is done.
2. **The change mends it.** With the switch on, in both parts, no pixel is wrong in those three ways, in CoreGraphics' three ways and in any of Safari's canvases, and no wait ran into the two seconds.
3. **It costs little enough.** On against off, sums over the start: Safari's window is told at least 95 % as many sizes a second; the share of pictures later than 1/60 s is at most 3 points higher; the
   large canvas is painted at least 95 % as often.

- **Yes, for everyday use:** all three in both starts.
- **Right but too dear:** 1 and 2 in both starts, 3 missed in one: not for everyday; the kernel's way is looked at next.
- **Another cause as well:** a control of condition 1 is wrong, or wrong pixels stay: the change is not judged, the memory is looked at first.
- **Else no verdict.**

**Told beside it, deciding nothing:** the scheduled handler, which should stay wrong with the switch on; the lock without waiting, wrong when off and right when on; how long each way takes; how often and how long the
plug-in waited.

**What a yes does not say.** Two starts have, with the switch on, 48 small and 16 large canvases for each way of Safari's. If none of them is wrong, up to one in 16 of the small and one in 6 of the large ones could still
be, with 95 % certainty. It shows that the change mends the pictures, not that Safari takes exactly the way described above, and nothing about programs that were not run.

## Rounds 205 and 214 (29 December): no verdict yet, by a fault of the round

Both ended cleanly, and by the conditions above **neither counts**. Two things were wrong, one in the reader and one in the round.

**The reader asked for the wrong number of movements. Its rule was changed after the rounds, with their numbers known.** "Two movements each" are four on the tablet: `baldur-smooth --resize 2` first
finds the place to hold the window, then moves it once to warm up ("resized 0", which it leaves out of its own sums), then twice for measuring. The page tells the sizes of all four. The reader wanted exactly two lines
"resized", as in the examples that its test had made up, and so would have refused every start. Now it wants the three lines and the page's four words with the numbers they must have, and measures by the last two of each: the
border is the tool's own. The limits of condition 3 are as they were. The same revision made the reader stricter, for the change and against it alike: it refuses a movement that the tool calls not counted, a number of canvases other than
asked for, a lock refused with the switch off, two reports of one name, and one round given twice. **From here on the reader stays as it is for the two new starts.**

| Condition 3 | Round 205 | Round 214 | Limit |
|---|---|---|---|
| sizes a second, off / on | 32.0 / 30.9 (97 %) | 29.9 / 30.5 (102 %) | at least 95 % |
| later than 1/60 s, off / on | 1.8 % / 1.9 % | 2.0 % / 1.8 % | at most 3 points more |
| the large canvas a second, off / on | 164.7 / 164.5 | 164.6 / 164.3 | at least 95 % |

Counted over everything the reports tell, as the old lines would have summed it, the sizes were 32.1 / 31.6 and 31.5 / 31.8, the late pictures 1.6 / 1.9 % and 1.7 / 1.5 %. Either way both rounds are within the limits.

**The round cut its first report short.** The kernel's early log is told 30 s after the lab begins, and whoever opens the lab's device ends the report that is being written. So the report of part 1 (off) stops
in the middle of the smallest render size: the two larger ones and CoreGraphics are missing, in both starts. Nothing in the reader can bring that back. Condition 1 asks for both parts without the switch, and that stays.
The round now measures into a file, waits until the early log has been told, and only then tells it; a measurement that the clock ended says so. Its rehearsal on the Mac fails with the old order. **Two new starts are needed.**

What the two starts do show, without being a verdict:

| | Switch off | Switch on |
|---|---|---|
| after "scheduled", then a lock (three ways, every size and kind that was told) | 342 of 342 wrong | 0 of 432 |
| Safari's canvases | 252 of 256 wrong | 0 of 256 |
| CoreGraphics (part 4 only when off) | 42 of 72 wrong | 0 of 144 |
| the controls (`waitUntilCompleted`, completed handler, shared event, copy, `getBytes`) | 0 wrong | 0 wrong |
| pixels still wrong once the GPU is done | none | none |
| waits that ran into the two seconds | | none |

## Who reads that early?

A scheduled *handler* and then a lock stays wrong with the switch on, 6 of 6 in every size. **No program was found that does this and needs the lock to wait.** The search was small, and that none exists is not shown.

| | What | How it is known |
|---|---|---|
| shown | In the calls that were traced, CoreImage waits for its work by handlers and not by Metal's `waitUntilScheduled` or, when it draws into a surface, `waitUntilCompleted`. But `render:toCVPixelBuffer:` and `render:toIOSurface:` wait for the *completed* work: they come back when the GPU is done | `work/drivers/readback/mac/coreimage.m` on macOS 27.2 with an M3, 4 runs each; the debugger shows `CI::RenderTask::waitUntilCompleted` |
| shown | `createCGImage:fromRect:`, read afterwards, calls `waitUntilCompleted` | the same |
| shown | CoreImage's `startTaskToRender:` comes back 3.5 to 5.3 ms before the GPU is done. A program that then only locks would read too early here. On the Mac the lock waited in 6 of 8 runs and not in 2, so it is not safe there either; Apple's header tells the program to wait for the task before the processor reads | the same; `CIRenderDestination.h` |
| shown | CoreGraphics' three ways and Safari's four ways of reading a canvas came out right with the switch on, 400 of 400. Whether a handler plays a part in them was not looked at | rounds 205 and 214 |
| points to it | Of the Mac's 4113 own libraries, 31 paths (some twice, for iPad apps) add a scheduled handler. The names of the functions suggest showing a picture for some (`presentDrawable:`, CoreAnimation, SkyLight, the wallpaper) and passing the handler on to the caller for others (CoreRE, Jet). A picture that is shown is read by the GPU or the display, not by a lock. What the handlers do was read for CoreImage only: two of three write trace marks | `mac/who_waits.m`, code read, not run |
| **not known** | What SceneKit, VFX, Portrait, HDRProcessing, ANGLE and WebGPU do in their handlers; what other makers' programs do: Chrome, Electron and Qt contain the call. Photoshop and DaVinci Resolve were not looked at | |

**For the everyday image:** the handler is wrong with the switch and without it alike, so it is no fault that the change brings. Whether `nm-read=1` becomes everyday is still decided by two starts that count and by the limits
above, not by this. If a program shows black or old pixels with `nm-read=1`, a handler is one of the first things to look for; the full way in the kernel driver would cover it.

## Rounds 221 to 223 (29 December, kernel 153): one start counts, and why the others do not

| Round | Counts | What it says |
|---|---|---|
| 221 | yes | off: 216 of 216 wrong after "scheduled", Safari 126 of 128 canvases; on: 0 of 324, 0 of 128. Resized 31.1 times a second off, 30.4 on; late 2.2 and 2.1 %; the large canvas 164.4 times a second in both |
| 222, 223 | no | the same up to part 3; in part 4 Safari could not open the page ("Cannot open file"), and nothing after it was told |

**The test's own fault.** Safari opens the last start's tab again. That was `page-4.html`, which this start had not written yet; the tab failed, and Safari then refused the same name when it was there. The picture at 262 s shows both tabs. The round before 221
had left no such tab. The pages now lie in a folder named after the start (`patches/0003`), nothing else is changed. Two new starts follow, 224 and 225, and only they are judged together.

## Rounds 224 and 225 (29 December, kernel 153): yes, for everyday use

Both starts count, and all three conditions hold in both.

| | Off | On |
|---|---|---|
| Read after "scheduled", both starts | 432 of 432 wrong | 0 of 648 |
| Safari's canvases | 256 of 256 wrong | 0 of 256 |
| Sizes a second while the window is resized, 224 / 225 | 28.3 / 29.1 | 29.0 / 28.1 |
| Pictures later than 1/60 s | 2.3 / 2.5 % | 1.8 / 2.5 % |
| The large canvas, times a second | 164.7 / 164.5 | 164.6 / 164.3 |

No wait ran into its two seconds; the longest in Safari was 15.6 ms. No hang, no panic. `nm-read=1` goes into the next everyday candidate. That line has no room left for the word, so the plug-in has to have it on by itself there, with `nm-read=0`
as the way back. The scheduled handler stays as it was, wrong with and without.
