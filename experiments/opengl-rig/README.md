# Apple's OpenGL on our Metal plug-in, on a Mac

macOS has no OpenGL driver of its own any more: AppleMetalOpenGLRenderer draws OpenGL through Metal. This rig puts our Metal plug-in, with its mock
transport as an Adreno 840, into a process of an ordinary Apple silicon Mac, so that Apple's renderer drives it. Every call, shader compile and packet is
real; nothing is drawn, because there is no Adreno. That is enough to find missing methods, refused calls and crashes without a tablet.

    bash tools/build-nm-bundle.sh                   # once: the plug-in's sources and Mesa's libraries, in work/nm
    bash experiments/opengl-rig/rig.sh build
    bash experiments/opengl-rig/rig.sh run /private/tmp/baldur-gl-rig/gl-wide      # 41 features of OpenGL 2.1 to 4.1
    bash experiments/opengl-rig/rig.sh run /private/tmp/baldur-gl-rig/gl-window    # two windows for four seconds

| file | what it is |
| --- | --- |
| `rig.mm` | hands our device to Metal's list of devices; every batch also goes through the A8XX emitter |
| `rig-window.cpp` | the kernel's part of a window: which surface belongs to which drawable |
| `rig-only-mock-emits-packets.patch` | only for the rig: the mock transport stops before the packets |
| `gl-wide.c` | the features, each in a process of its own |
| `hang.c`, `pm4look.py` | a program that hangs, for the rig itself; a look into the packet streams `RIG_RD=PATH` leaves behind |

`gl-window` is `package/BaldurDesktop/gl/baldur-gl-window.m` of the board repository; with `--colours` and without the rig it checks a real GPU.
What was found with all this: [docs/baldur-opengl.md](../../docs/baldur-opengl.md). Licence: BSD-2-Clause-Patent.
