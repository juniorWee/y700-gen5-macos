<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# NativeMetal experiments on Adreno 840

These source patches and small command-line tests are separate from the default build.
Keep the system plug-in in place. **Never enable these options for the whole desktop.**
A system-wide Tier 2 override prevented WindowServer from starting on the TB323FU.

## What to test

- **0017** lets a process request the existing system compiler service for
  `newLibraryWithSource` with `NATIVE_METAL_MSL_COMPILER=xpc`. The normal in-process
  compiler can collide with LLVM symbols in an application's own libraries.
  WindowServer is excluded. A sandbox may deny the service.
- **0018** requires the XPC option, chip ID `0x44050a31`, and an exact match between
  `NM_A840_TRIAL_PROCESS` and the executable name. WindowServer is excluded.
  Set these before the first device query. The opt-in exposes the existing Tier 2
  resource paths and enables fragment barycentrics. The patch also handles empty
  render passes and selected device pointers in compute atomics. Descriptor error
  checks and AIR metadata parsing are shared throughout this experimental build.
- **Mesa 0024** lowers per-vertex input reads in IR3. The rasterizer may start at
  any corner. Comparing the flat vertex ID with the three corner IDs restores
  submission order. The two halves of the ID fit exactly in float32. The vertex
  and fragment variants have distinct cache keys.

This covers center interpolation on triangles. Varying slots 30 and 31 must be
available. Centroid and sample interpolation are rejected. Clipping, strips and
the full Tier 2 limits remain unverified. A process name selects a code path and
provides no security boundary.

## Build and check

Start at the repository root with the [build prerequisites](../../docs/from-zero.md)
and the sources required by [build-nm-bundle.sh](../../tools/build-nm-bundle.sh).
Use a fresh build directory. The builder replaces its source and output directories.
The experiment uses the nmread series through 0016 and its Mesa series through 0023.

```bash
set -eu
exp="$PWD/experiments/metal-a840"
mkdir -p work
scratch=$(mktemp -d "$PWD/work/metal-a840.XXXXXXXX")
cp -R patches/nmread "$scratch/series"
cp "$exp"/*.patch "$scratch/series/"
cp "$exp"/mesa/*.patch "$scratch/series/mesa/"
NM_PATCHES="$scratch/series" NM_WORK="$scratch/build" \
    bash tools/build-nm-bundle.sh 9a11129dc5baef7d607f2d6d1e11ef2c34dcd530
for name in bary tier; do
    xcrun clang -target arm64-apple-macos15.0 -O2 -fobjc-arc -Wall -Werror \
        -framework Metal -framework Foundation -framework IOKit \
        "$exp/tests/$name.m" -o "$scratch/$name"
    codesign -s - -f "$scratch/$name"
done
```

For a reference on a Mac with hardware support, run the tests without a bundle
or either opt-in variable. Each program uses the default Metal device in that case.

```bash
"$scratch/bary"
"$scratch/bary" indexed
for mode in raw encoded gpu; do "$scratch/tier" "$mode"; done
```

On the tablet the probes require their own copy of the **trusted, locally built**
bundle next to the two executables. Run from that directory in a fresh process
each time. The loader checks the principal class against the requested file.
The ordinary build uses system class names. Loading two copies into a GUI client
can cause Objective-C class collisions. Use only the standalone probes here.

```bash
probe() {
    local name=$1
    shift
    TEST_METAL_BUNDLE="$PWD/NMAdrenoMetal.bundle" \
    NATIVE_METAL_MSL_COMPILER=xpc NM_A840_TRIAL_PROCESS="$name" "./$name" "$@"
}
probe bary
probe bary indexed
for mode in raw encoded gpu; do probe tier "$mode"; done
```

As a negative control, use a different executable name in the variable or omit
the XPC option. On the A840 the Tier 2 probe should decline before submission.

## Evidence and limits

On the M4 reference, each draw mode checked 23,328 interior pixels over 24 cases
(two windings, three rotations, two clip-W sets and two interpolation modes).
The perspective reference follows the measured M4 behavior for this shader,
including a potentially negative third component. Each Tier 2 mode checked 64
values with four textures, two samplers and an indirect buffer. The GPU copy
finishes before a second queue uses the table.

Earlier TB323FU tests on macOS 27.3 with the same driver patches and a separate
Objective-C class namespace passed both sets of readbacks. An independent
compiler probe with an application-provided LLVM library completed without
loading the in-process compiler. The experimental build here was checked on the
host. These results do not establish compatibility with stock Blender. The
application-specific loader and shader changes needed for the GUI and EEVEE
are outside this experiment.

## Credits

The NativeMetal patches target [UniXNU/NativeMetal at e6fc4808](https://github.com/UniXNU/NativeMetal/tree/e6fc48081f8ccf01c17d11fe4aabb98128549158)
with [Iceland's pinned series](https://github.com/mzakamin-hub/iceland-gpu-userland/tree/9a11129dc5baef7d607f2d6d1e11ef2c34dcd530).
The touched files at this revision carry MIT notices. See the [upstream notice](https://github.com/mzakamin-hub/iceland-gpu-userland/blob/9a11129dc5baef7d607f2d6d1e11ef2c34dcd530/NOTICE)
for the licence history. The [Y700 port by MiaM1ku](https://github.com/MiaM1ku/Y700-5th-Gen-macOS)
documented the compiler-service approach.

The corner ordering technique and Mesa patch come from [yzddmr6's TurnipMetal work](https://github.com/yzddmr6/onepluspad-2pro-macos/commit/52275b231fe6321b0566c56cbfff55e5313ed143).
The original `userland/metal/mesa/0023-ir3-Read-an-input-at-a-corner-of-the-triangle.patch`
and MIT sidecar are unchanged except for the filenames. Mesa is pinned at
`1b7dfc3d56f45fedf0c2c76cf12c6804b3c45e49`. See [LICENSE](LICENSE) for patch
terms. The test programs and this guide use the repository's BSD-2-Clause-Patent licence.
