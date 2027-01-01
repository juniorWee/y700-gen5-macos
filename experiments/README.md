# Experiments

Things that are written but in no image, and tests that do not belong to one driver.

| Folder | What |
| --- | --- |
| `kernel/baldur-shutdown.patch` | Tells the restart driver earlier whether macOS restarts or switches off, and shortens the kernel's wait for busy drivers. Not used |
| `kernel/iokit-usb-ports-stay-on.patch` | USB ports never suspend themselves, for a controller whose next transfer hangs after that. From UniXNU-iceland. Not needed here so far |
| `platform-tests/` | `./run.sh`: battery, keys and restart from `package/BaldurPlatform` against models, on a Mac |
| [metal-a840/](metal-a840/README.md) | Optional NativeMetal compiler service, Tier 2 and fragment barycentrics with standalone readback tests. Separate from the system plug-in. |
| `opengl-rig/` | Apple's OpenGL on our Metal plug-in, on a Mac without an Adreno: finds missing methods, refused calls and crashes. See its [README](opengl-rig/README.md) |
| `sleep-test/` | `./run.sh`: the kernel's half of the system sleep with eight threads as cores, on a Mac. See [docs/baldur-sleep.md](../docs/baldur-sleep.md) |
| `securetoken-tests/` | `python3 test_securetoken.py`: the key store's password check for "Open Anyway", on a Mac. See [docs/baldur-securetoken.md](../docs/baldur-securetoken.md) |
| `gpuhang-tests/` | `python3 run-host-tests.py`: the GPU hang rule (`baldur-gpuhang-mode=2`, `baldur-gpuhang-long`) over the real submit code with pretended registers, on a Mac. See [docs/performance.md](../docs/performance.md), "The hang rule" |
