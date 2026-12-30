#!/bin/bash
# Build NMAdrenoMetal.bundle (the Metal plug-in for the Adreno 840) from source on this Mac.
#
#   bash tools/build-nm-bundle.sh [REF]      REF: a commit or branch of ref/mzakamin-hub_iceland-gpu-userland
#
# The steps are those of that repository's .github/workflows/nm.yml, run locally: NativeMetal at its pinned commit plus the
# repository's patch series, Mesa's compiler libraries at the pinned commit and tree, the Rust core, the C++ parts, the link, the
# PAC rewrite and the 4 KiB ad-hoc signature. No prebuilt binary is used. Everything is written under work/nm.
# Default REF: the bundle of mzakamin's installed system 7.16r5e (16 Dec 2026).
# NM_PATCHES selects a full local series, including optional mesa/*.patch.
# NM_OFFLINE=1 requires a disposable NM_WORK with cached ux/ and mesa/ checkouts
# plus ref/NativeMetal, the host tools and the Rust crates already available.
set -euo pipefail
L=$(cd "$(dirname "$0")/.." && pwd)
REF=${1:-9a11129dc5baef7d607f2d6d1e11ef2c34dcd530}
SRC=$L/ref/mzakamin-hub_iceland-gpu-userland
W=${NM_WORK:-$L/work/nm}          # another folder and patch set, to try a newer series beside the one in use
P=${NM_PATCHES:-$L/patches/nm}
P=$(cd "$P" && pwd -P)
if [ -f "$P/0009-count-compiles-and-no-second-vertex-compile.patch" ] &&
   [ ! -f "$P/mesa/0023-ir3-option-no-binning-variant.patch" ]; then
  echo "This series needs mesa/0023-ir3-option-no-binning-variant.patch" >&2; exit 1
fi
case ${NM_OFFLINE:-0} in
  0) ;;
  1)
    : "${NM_WORK:?set NM_WORK to a disposable copy for an offline build}"
    export CARGO_NET_OFFLINE=true PIP_NO_INDEX=1 GIT_NO_LAZY_FETCH=1 GIT_ALLOW_PROTOCOL=file
    ;;
  *) echo "NM_OFFLINE must be 0 or 1" >&2; exit 1 ;;
esac
source "$L/venv/bin/activate"
export HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_CLEANUP=1 HOMEBREW_NO_ENV_HINTS=1

TARGET=arm64e-apple-macos27.0
RUST=1.98.0
SDK_PATH=$(xcrun --sdk macosx --show-sdk-path)
MESA_OPTS="-Dbuildtype=release -Dgallium-drivers= -Dvulkan-drivers= -Dfreedreno-kmds= -Dplatforms= -Dglx=disabled
  -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled
  -Dxmlconfig=disabled -Dshader-cache=enabled -Dtools=freedreno -Dbuild-tests=false -Dvideo-codecs=
  -Dvulkan-layers= -Dzstd=disabled -Db_staticpic=true"
MESA_LIBS="src/freedreno/ir3/libfreedreno_ir3.a src/freedreno/isa/libir3encode.a src/freedreno/isa/libir3decode.a
  src/freedreno/common/libfreedreno_common.a src/compiler/nir/libnir.a src/compiler/isaspec/libisaspec.a
  src/compiler/libcompiler.a src/util/libmesa_util.a src/c11/impl/libmesa_util_c11.a
  src/util/libmesa_util_simd.a src/util/blake3/libblake3.a"

step() { echo "== $(date +%H:%M:%S) $*"; }
# The proxy drops long downloads now and then.
retry() { local n; for n in 1 2 3 4 5 6; do "$@" && return 0; echo "retry $n: $1 $2"; sleep 5; done; return 1; }
mkdir -p "$W"; cd "$W"
W=$(pwd -P)
if [ "$W" = / ] || [ "$W" = "$HOME" ] || [ "$W" = "$L" ] || [ "$W" = "$P" ] ||
   [ -e .git ] || [ -L mesa ] || [ -L ux ]; then
  echo "NM_WORK must be a disposable build directory" >&2; exit 1
fi

step "host tools"
# Homebrew does not put its rustup in the path.
command -v rustup > /dev/null || export PATH=$(brew --prefix rustup)/bin:$PATH
if [ "${NM_OFFLINE:-0}" = 1 ]; then
  rustup run "$RUST" rustc --version
  [ "$(meson --version)" = 1.7.2 ] && [ -x /opt/homebrew/opt/bison/bin/bison ] ||
    { echo "offline build requires meson 1.7.2 and bison"; exit 1; }
  python3 -c "import mako, yaml, packaging"
else
  retry rustup toolchain install "$RUST" --profile minimal --component rust-src --component llvm-tools --no-self-update
  retry python3 -m pip install --quiet 'meson==1.7.2' 'mako==1.3.10' pyyaml packaging
  [ -x /opt/homebrew/opt/bison/bin/bison ] || retry brew install bison
fi
export PATH=/opt/homebrew/opt/bison/bin:$PATH
bison --version | head -1; flex --version; meson --version

step "sources ($REF)"
rm -rf ci && mkdir ci && git -C "$SRC" archive "$REF" | tar -xf - -C ci
git -C "$SRC" rev-parse "$REF^{commit}" > ref.txt
NM_REPO=$(sed -n 's/^ *NM_REPO: *//p' ci/.github/workflows/nm.yml | head -1)
NM_COMMIT=$(sed -n 's/^ *NM_COMMIT: *//p' ci/.github/workflows/nm.yml | head -1)
rm -rf nm && git init -q nm
if ! git -C nm fetch -q --depth 1 "$L/ref/NativeMetal" "$NM_COMMIT" 2>/dev/null; then
  [ "${NM_OFFLINE:-0}" != 1 ] || { echo "NativeMetal $NM_COMMIT missing offline"; exit 1; }
  retry git -C nm fetch -q --depth 1 "$NM_REPO" "$NM_COMMIT"
fi
git -C nm checkout -q FETCH_HEAD
[ "$(git -C nm rev-parse HEAD)" = "$NM_COMMIT" ]
git -C nm -c user.name=ci -c user.email=ci@invalid -c commit.gpgsign=false am -q "$W"/ci/patches/nativemetal-nm/*.patch
echo "NativeMetal $NM_COMMIT + $(git -C nm rev-list --count "$NM_COMMIT"..HEAD) patches"
# Add changes to the AIR compiler to the inputs of nm-build-tag.py after
# git am. The exact 0009 paired with Mesa 0023 already shipped with day116's
# tag. Keep that one build reproducible, even if its patch is renamed.
day116_air=2d927e46a3dcee2f9030c7a1dec68a24e14ca7298e4b8cde8da9ba28fede69ff
for p in "$P"/*.patch; do
  [ -f "$p" ] || continue
  echo "local: $(basename "$p")"
  patch -s -d nm -p1 < "$p"
  if LC_ALL=C grep -Eq '^(\+\+\+|---)[[:space:]]+[^/]+/cpp/air-to-nir/' "$p"; then
    if [ "$(shasum -a 256 < "$p" | cut -d' ' -f1)" != "$day116_air" ]; then
      cp "$p" "ci/patches/nativemetal-nm/9-local-${p##*/}"
    fi
  fi
done
ux=$(python3 -I -c "import json;print(json.load(open('ci/pins/inputs.json'))['unixnu']['commit'])")
if [ ! -f "ux/$ux" ]; then
  [ "${NM_OFFLINE:-0}" != 1 ] || { echo "UniXNU $ux missing offline"; exit 1; }
  rm -rf ux && git init -q ux && retry git -C ux fetch -q --depth 1 https://github.com/UniXNU/UniXNU "$ux"
  git -C ux checkout -q FETCH_HEAD -- scripts/rust-pac-rewrite.py && touch "ux/$ux"
fi
pin() { python3 -I -c "import json,sys;print(json.load(open('ci/pins/inputs.json'))['mesa_nm'][sys.argv[1]])" "$1"; }
mesa_url=$(pin mirror); mesa_base=$(pin base); mesa_tree=$(pin tree); mesa_pin=$(pin pin)
grep -q "mesa-$mesa_pin" nm/cpp/compiler-shim/src/compiler_shim.cpp || { echo "Mesa pin $mesa_pin is not NativeMetal's"; exit 1; }
[ "$(pin series_patches)" = 0 ] || { echo "this script does not apply a mesa-iceland-nm series"; exit 1; }
if [ "$(git -C mesa rev-parse HEAD 2>/dev/null)" != "$mesa_base" ]; then
  [ "${NM_OFFLINE:-0}" != 1 ] || { echo "Mesa $mesa_base missing offline"; exit 1; }
  rm -rf mesa && git init -q mesa && retry git -C mesa fetch -q --depth 1 "$mesa_url" "$mesa_base" && git -C mesa checkout -q FETCH_HEAD
fi
git -C mesa checkout -q -f HEAD && git -C mesa clean -qfd
[ "$(git -C mesa rev-parse HEAD)" = "$mesa_base" ]
[ "$(git -C mesa rev-parse 'HEAD^{tree}')" = "$mesa_tree" ]
for p in nm/patches/000*.patch; do echo "mesa: $p"; patch -s -d mesa -p1 < "$p"; done
# Include these changes in both the AIR disk-cache tag and the Mesa rebuild key.
# ci/ was just re-created from REF. No patches can carry over from a previous run.
mesa_patches=(nm/patches/000*.patch)
for p in "$P"/mesa/*.patch; do
  [ -f "$p" ] || continue
  echo "local mesa: ${p##*/}"
  patch -s -d mesa -p1 < "$p"
  cp "$p" "ci/patches/mesa-iceland-nm/9-local-${p##*/}"
  mesa_patches+=("$p")
done
NM_BUILD_TAG=$(python3 -I ci/scripts/nm-build-tag.py "$NM_COMMIT" ci)
[[ "$NM_BUILD_TAG" =~ ^[0-9a-f]{12}$ ]]
echo "build tag $NM_BUILD_TAG"; echo "$NM_BUILD_TAG" > build-tag.txt

key=$(cat "${mesa_patches[@]}" <(echo "$MESA_OPTS $MESA_LIBS $TARGET $mesa_tree $(xcodebuild -version | tr -d '\n')") | shasum -a 256 | cut -c1-16)
if [ ! -f "build-mesa/.done-$key" ]; then
  step "Mesa compiler libraries"
  cat > cross.ini <<EOF
[binaries]
c = ['xcrun', 'clang', '-target', '$TARGET', '-isysroot', '$SDK_PATH']
cpp = ['xcrun', 'clang++', '-target', '$TARGET', '-isysroot', '$SDK_PATH']
objc = ['xcrun', 'clang', '-target', '$TARGET', '-isysroot', '$SDK_PATH']
ar = ['xcrun', 'ar']
strip = ['xcrun', 'strip']
[host_machine]
system = 'darwin'
cpu_family = 'aarch64'
cpu = 'arm64e'
endian = 'little'
EOF
  rm -rf build-mesa
  # shellcheck disable=SC2086
  meson setup build-mesa mesa --cross-file cross.ini $MESA_OPTS > mesa-setup.log 2>&1 || { tail -40 mesa-setup.log; exit 1; }
  # shellcheck disable=SC2086
  ninja -C build-mesa $MESA_LIBS > mesa-build.log 2>&1 || { tail -60 mesa-build.log; exit 1; }
  touch "build-mesa/.done-$key"
fi

step "Rust core"
export RUSTC_BOOTSTRAP=1 MACOSX_DEPLOYMENT_TARGET=27.0
# Keep this cross-build separate from host mocks, even when the caller
# exports CARGO_TARGET_DIR. The link step reads the archive from nm/target.
RUSTFLAGS="--print native-static-libs" cargo "+$RUST" build --manifest-path nm/Cargo.toml -p native-metal-v2-ffi \
  --target-dir "$W/nm/target" --release --target arm64e-apple-darwin -Z build-std=std,panic_unwind -v > rust-build.log 2>&1 || { tail -60 rust-build.log; exit 1; }
sed -n 's/.*native-static-libs: //p' rust-build.log | tail -n 1 > rust-native-libs.txt
[ -s rust-native-libs.txt ]
echo "rust native libs: $(cat rust-native-libs.txt)"

step "C++"
N=nm; M=mesa; B=build-mesa; o=objs; rm -rf $o && mkdir -p $o
cxx="xcrun clang++ -target $TARGET -isysroot $SDK_PATH -std=c++20 -O3 -DNDEBUG -Wall -Wno-unused-function
     -fno-exceptions -fno-cxx-exceptions -fno-rtti -fvisibility-inlines-hidden"
inc="-I$N/schema/include -I$N/cpp/pm4-a740/include -I$N/cpp/pm4-a740/third_party/mesa-registers/generated -I$N/cpp/pm4-a8xx/include -I$N/cpp/pm4-a830/include"
air="-DNM_ICELAND_BUILD_TAG=\"$NM_BUILD_TAG\"
     -DHAVE_FUNC_ATTRIBUTE_PACKED=1 -DNM_AIR_HAS_MESA=1 -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 -DHAVE_PTHREAD=1
     -DHAVE_TIMESPEC_GET=1 -DHAVE_STRUCT_TIMESPEC=1
     -I$N/cpp/air-to-nir/include -I$N/cpp/air-to-nir/src -isystem $M/include -isystem $M/src -isystem $M/src/compiler
     -isystem $M/src/compiler/nir -isystem $M/src/freedreno -isystem $M/src/freedreno/common -isystem $M/src/freedreno/ir3
     -isystem $B/src -isystem $B/src/compiler -isystem $B/src/compiler/nir -isystem $B/src/freedreno/ir3 -isystem $B/src/freedreno/isa"
{
  for f in $N/cpp/pm4-a740/src/*.cpp; do $cxx $inc -c "$f" -o "$o/pm4_$(basename "$f" .cpp).o"; done
  for f in $N/cpp/pm4-a8xx/src/*.cpp; do $cxx $inc -c "$f" -o "$o/pm4a8_$(basename "$f" .cpp).o"; done
  $cxx $inc -c $N/cpp/pm4-a830/src/descriptors_a830.cpp -o $o/pm4a8_descriptors_a830.o
  $cxx $inc -I$N/cpp/compiler-shim/include -c $N/cpp/compiler-shim/src/compiler_shim.cpp -o $o/shim_compiler_shim.o
  for f in mtlb_parser bitcode_reader air_metadata air_to_nir ir3_pipeline air_to_nir_cabi air_cache; do
    $cxx $air -c $N/cpp/air-to-nir/src/$f.cpp -o $o/air_$f.o; done
} > cxx-build.log 2>&1 || { tail -60 cxx-build.log; exit 1; }
rm -f libpm4_a740.a libair_to_nir.a
xcrun ar rcs libpm4_a740.a $o/pm4_*.o $o/pm4a8_*.o $o/shim_*.o
xcrun ar rcs libair_to_nir.a $o/air_*.o

step "link, PAC rewrite, checks"
out=out; rm -rf $out && mkdir -p $out
xcrun clang -target $TARGET -isysroot "$SDK_PATH" -O2 -c $N/objc/NativeAdrenoMetalV2/RustPacBoundary.c -o objs/pac.o
xcrun clang++ -target $TARGET -isysroot "$SDK_PATH" -std=c++20 -O3 -DNDEBUG -fobjc-arc -fno-exceptions \
  -fno-cxx-exceptions -fno-objc-exceptions -fno-objc-arc-exceptions -fno-rtti -fvisibility-inlines-hidden \
  -fno-objc-msgsend-selector-stubs -Wno-deprecated-declarations \
  -I$N/schema/include -I$N/objc/NativeAdrenoMetalV2 -I$N/cpp/air-to-nir/include -I$N/cpp/pm4-a740/include \
  -I$N/cpp/pm4-a740/third_party/mesa-registers/generated -I$N/cpp/pm4-a8xx/include \
  -c $N/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm -o objs/nmv2.o > $out/objc-compile.txt 2>&1 || { tail -60 $out/objc-compile.txt; exit 1; }
rust_a=$N/target/arm64e-apple-darwin/release/libnative_metal_v2_ffi.a
sysroot=$(rustup run "$RUST" rustc --print sysroot)
host=$(rustup run "$RUST" rustc -vV | sed -n 's/^host: //p')
objcopy="$sysroot/lib/rustlib/$host/bin/llvm-objcopy"
pac_imports="_pthread_create __tlv_atexit _atexit ___cxa_atexit __dyld_register_func_for_add_image __Unwind_Backtrace _dlsym"
renames=""
for s in $pac_imports; do w=${s#_}; w=${w#_}; w=${w#_}; renames="$renames --redefine-sym=$s=_nmb_pac_$w"; done
mkdir -p pac
"$objcopy" $renames "$rust_a" pac/libnative_metal_v2_ffi.a
nm="${objcopy%/*}/llvm-nm --no-llvm-bc -u -j"
$nm "$rust_a" 2>/dev/null | sort -u > $out/rust-imports-before.txt
$nm pac/libnative_metal_v2_ffi.a 2>/dev/null | sort -u > $out/rust-imports.txt
left=""
for s in $pac_imports; do
  w=${s#_}; w=${w#_}; w=${w#_}
  if grep -q -x -F -- "$s" $out/rust-imports.txt; then left="$left $s"; fi
  if grep -q -x -F -- "$s" $out/rust-imports-before.txt && ! grep -q -x -F -- "_nmb_pac_$w" $out/rust-imports.txt; then
    left="$left $s(wrapper-unbound)"; fi
done
[ -z "$left" ] || { echo "Rust objects still import unwrapped:$left"; exit 1; }
echo "PAC import wrappers bound: $(grep -c '^_nmb_pac_' $out/rust-imports.txt || true)"
libs="libpm4_a740.a libair_to_nir.a pac/libnative_metal_v2_ffi.a"
for l in $MESA_LIBS; do libs="$libs $B/$l"; done
bin=$out/NMAdrenoMetal
# shellcheck disable=SC2046,SC2086
xcrun clang++ -target $TARGET -isysroot "$SDK_PATH" -bundle -Wl,-undefined,error -Wl,-dead_strip -Wl,-map,$out/link.map \
  -F"$SDK_PATH/System/Library/PrivateFrameworks" -framework IOGPU -framework Metal -framework IOSurface \
  -framework IOKit -framework Foundation -lz objs/nmv2.o objs/pac.o $libs $(cat rust-native-libs.txt) -o $bin
python3 -I ux/scripts/rust-pac-rewrite.py $bin $out/link.map libnative_metal_v2_ffi.a | tee $out/pac-rewrite.txt
grep -q ', 0 x30 left' $out/pac-rewrite.txt
xcrun lipo -archs $bin | grep -qx arm64e
xcrun vtool -show-build $bin | grep -q 'minos 27.0'
xcrun otool -L $bin > $out/otool-L.txt
xcrun nm -m $bin > $out/nm-all.txt
if grep -qiE 'vulkan|libvk|turnip|llvm' $out/otool-L.txt || grep -qE '(^|[ _])(vk[A-Z]|tu_|_tu_|LLVM)' $out/nm-all.txt; then echo "Vulkan / Turnip / LLVM in the image"; exit 1; fi
echo "A8XX entry points: $(grep -c 'nm_pm4_a8xx_' $out/nm-all.txt || true)"
bundle=$out/NMAdrenoMetal.bundle
mkdir -p $bundle/Contents/MacOS && mv $bin $bundle/Contents/MacOS/NMAdrenoMetal
cat > $bundle/Contents/Info.plist <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleExecutable</key><string>NMAdrenoMetal</string>
  <key>CFBundleIdentifier</key><string>org.iceland.NMAdrenoMetal</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>NMAdrenoMetal</string>
  <key>CFBundlePackageType</key><string>BNDL</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>LSMinimumSystemVersion</key><string>27.0</string>
  <key>MetalPluginClassName</key><string>NMAdrenoMetalDevice</string>
  <key>MetalPluginName</key><string>NMAdrenoMetal</string>
  <key>NSPrincipalClass</key><string>NMAdrenoMetalDevice</string>
</dict>
</plist>
EOF
plutil -lint $bundle/Contents/Info.plist
codesign --force --sign - --pagesize 4096 $bundle
codesign --verify --strict $bundle
shasum -a 256 $bundle/Contents/MacOS/NMAdrenoMetal | tee $out/sha256.txt
step "NM-LINK-PASS"
