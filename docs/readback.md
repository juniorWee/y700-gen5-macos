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

**What it does not mend:** a scheduled *handler* followed by a lock (the handler may run on the thread that the end of the work needs); a lock taken by another program, or by one that waited for another queue; a drawable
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
