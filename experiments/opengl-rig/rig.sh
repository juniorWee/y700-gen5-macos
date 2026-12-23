#!/bin/bash
# The rig: our Metal plug-in, with its mock transport as an Adreno 840, under Apple's own OpenGL renderer on this Mac.
#   rig.sh build             builds it from work/nm (tools/build-nm-bundle.sh) into /private/tmp (about a minute, no network)
#   rig.sh run PROGRAM ...   runs PROGRAM (arm64e, not hardened) in it. RIG_RD=PATH keeps every packet stream as PATH-N.rd for pm4look.py
# Calls, shader compiles and packets are real; nothing is drawn. Needs Rust 1.98.0 and the results of tools/build-nm-bundle.sh in work/nm.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); L=$(cd "$here/../.." && pwd); W=${RIG_DIR:-/private/tmp/baldur-gl-rig}
if [ "$1" = run ]; then
  shift
  out=$(NM_V2_MOCK_DEVICE=a840 DYLD_INSERT_LIBRARIES="$W/librig.dylib" "$@" 2>&1) && status=0 || status=$?
  printf '%s\n' "$out"
  case $out in *"rig: in place"*) exit $status ;; *) echo "RIG NOT LOADED: this was another driver"; exit 99 ;; esac
fi
mkdir -p "$W/lib" "$W/pac"; cd "$W"
rm -rf "$W/nm"      # always the present sources
cp -Rc "$L/work/nm/nm" nm
F=nm/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm
grep -q 'nm-gl-mipmaps=0' $F || patch -s -p1 -d nm < "$L/patches/nm/0005-opengl-mipmaps.patch"
patch -s -p1 -d nm < "$here/rig-only-mock-emits-packets.patch"
sed -i '' 's/if (!st || !st->_acceleratorPort) return 0;/return st ? 0x7777 : 0; \/\/ rig: rig-window.cpp answers/' $F
grep -q 'rig-window.cpp answers' $F
cp "$L/work/nm/libpm4_a740.a" "$L/work/nm/libair_to_nir.a" lib/
M=$L/work/nm/build-mesa/src
for l in freedreno/ir3/libfreedreno_ir3 freedreno/isa/libir3encode freedreno/isa/libir3decode freedreno/common/libfreedreno_common compiler/nir/libnir \
         compiler/isaspec/libisaspec compiler/libcompiler util/libmesa_util c11/impl/libmesa_util_c11 util/libmesa_util_simd util/blake3/libblake3; do cp "$M/$l.a" lib/; done
export PATH=$(brew --prefix rustup)/bin:$PATH RUSTC_BOOTSTRAP=1 MACOSX_DEPLOYMENT_TARGET=27.0 CARGO_TARGET_DIR=$W/cargo
cargo +1.98.0 build --offline --manifest-path nm/Cargo.toml -p native-metal-v2-ffi --release --features host-mock --target arm64e-apple-darwin \
  -Z build-std=std,panic_unwind > rust.log 2>&1 || { tail -30 rust.log; exit 1; }
sysroot=$(rustup run 1.98.0 rustc --print sysroot); host=$(rustup run 1.98.0 rustc -vV | sed -n 's/^host: //p'); names=()
for s in _pthread_create __tlv_atexit _atexit ___cxa_atexit __dyld_register_func_for_add_image __Unwind_Backtrace _dlsym; do
  w=${s#_}; w=${w#_}; w=${w#_}; names+=("--redefine-sym=$s=_nmb_pac_$w"); done
"$sysroot/lib/rustlib/$host/bin/llvm-objcopy" "${names[@]}" cargo/arm64e-apple-darwin/release/libnative_metal_v2_ffi.a pac/libnative_metal_v2_ffi.a
SDK=$(xcrun --sdk macosx --show-sdk-path)
inc="-Inm/schema/include -Inm/objc/NativeAdrenoMetalV2 -Inm/cpp/air-to-nir/include -Inm/cpp/pm4-a740/include -Inm/cpp/pm4-a740/third_party/mesa-registers/generated -Inm/cpp/pm4-a8xx/include"
cxx="xcrun clang++ -target arm64e-apple-macos27.0 -isysroot $SDK -std=c++20 -fobjc-arc $inc"
$cxx -O1 -g -DNM_V2_HOST_TEST=1 -fno-exceptions -fno-cxx-exceptions -fno-objc-exceptions -fno-objc-arc-exceptions -fno-rtti -fvisibility-inlines-hidden \
  -fno-objc-msgsend-selector-stubs -Wno-deprecated-declarations -DIOConnectCallScalarMethod=rig_IOConnectCallScalarMethod -c $F -o front.o
$cxx -O1 -g -c "$here/rig.mm" -o rig.o
$cxx -O1 -g -c "$here/rig-window.cpp" -o rig-window.o
xcrun clang -target arm64e-apple-macos27.0 -isysroot "$SDK" -O2 -c nm/objc/NativeAdrenoMetalV2/RustPacBoundary.c -o pac.o
xcrun clang++ -target arm64e-apple-macos27.0 -isysroot "$SDK" -dynamiclib -Wl,-dead_strip -Wl,-map,link.map -F"$SDK/System/Library/PrivateFrameworks" \
  -framework IOGPU -framework Metal -framework IOSurface -framework IOKit -framework Foundation -lz front.o rig.o rig-window.o pac.o lib/libpm4_a740.a lib/libair_to_nir.a \
  pac/libnative_metal_v2_ffi.a lib/libfreedreno_ir3.a lib/libir3encode.a lib/libir3decode.a lib/libfreedreno_common.a lib/libnir.a lib/libisaspec.a \
  lib/libcompiler.a lib/libmesa_util.a lib/libmesa_util_c11.a lib/libmesa_util_simd.a lib/libblake3.a -lc -lm -o librig.dylib
python3 -I "$L/work/nm/ux/scripts/rust-pac-rewrite.py" librig.dylib link.map libnative_metal_v2_ffi.a
codesign --force --sign - librig.dylib
xcrun clang -target arm64e-apple-macos14.0 -isysroot "$SDK" -O1 -w "$here/gl-wide.c" -o gl-wide -framework OpenGL
xcrun clang -target arm64e-apple-macos14.0 -isysroot "$SDK" -O1 -fobjc-arc "$L/src/UniXNU-baldur/package/BaldurDesktop/gl/baldur-gl-window.m" -o gl-window \
  -framework AppKit -framework Foundation -framework OpenGL
echo "rig: $W/librig.dylib, exercises: $W/gl-wide, $W/gl-window"
