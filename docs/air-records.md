# AIR records in Metal libraries

[twhicewind-ctrl reported two reader errors](https://github.com/UniXNU/NativeMetal/issues/161)
in DaVinci Resolve 21.2.1. The day116 reader rejects LLVM function records 35 and 24 in small
independent examples. The tests here use only generated bitcode and three Metal functions written
for this port. No application files are needed. The effect on Resolve itself is unknown.

## What changes

Patch `patches/nmair/0020-read-legacy-stores-and-debug-locations.patch` applies after the complete
`nmread` series. It stands alone. The daily plug-in retains its original reader.

* Record 35 carries a source location. It and the other named debug annotations occupy no instruction
  slot or value ID. Record 60 is a list of block-address users and remains unsupported.
* Record 24 stores through a typed pointer. The value always takes one field, even when it refers to an
  instruction in a later block. Record 44 adds a type for a forward reference. The two forms must produce
  the same pointer, value, alignment and volatile flag.
* An alignment that cannot fit the reader's 32-bit field is rejected before shifting.

## Repeat the checks

Start with [a populated day116 build](from-zero.md#building-the-day116-plug-in). Use a new directory and
the local source caches. Keep the old build for comparison. The commands below require the installed Metal
toolchain. Omit `--apple` to run just the bitcode tests. To have LLVM check the four standard modules as well,
add `--llvm-dis /path/to/llvm-dis` with an installed copy that prints opaque pointers.

```sh
python3 -IB experiments/air-records/test.py work/nmread/nm --before --apple
trial=$(mktemp -d "$PWD/work/nm-air.XXXXXXXX")
mkdir "$trial/build"
cp -R patches/nmread "$trial/series"
cp patches/nmair/0020-*.patch "$trial/series/"
cp -R work/nmread/mesa work/nmread/ux "$trial/build/"
NM_OFFLINE=1 NM_WORK="$trial/build" NM_PATCHES="$trial/series" \
    bash tools/build-nm-bundle.sh 9a11129dc5baef7d607f2d6d1e11ef2c34dcd530
python3 -IB experiments/air-records/test.py "$trial/build/nm" --apple
```

The test checks 20 pairs of stores, the debug record dispatch and rejection of unrelated records.
The Apple compiler builds vertex, fragment and compute functions with and without line tables. The
baseline run requires all three debug entries to fail on record 35. The patched run compares the instruction
summaries, including operands and the value of each constant. The three pairs matched on Xcode 27.2.
The tests stop at the reader and metadata. They do not exercise the GPU or measure compilation speed.

The new cache tag is `2c99a4839690`. Local AIR compiler patches now enter the tag calculation.
The exact 0009 from day116 retains the original tag with Mesa 0023, `c390c9c40f02`.
