#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Fetch every source tree the build needs, at the commits this port was built with, and put our changes on top.
#
#   bash tools/setup-sources.sh                    everything
#   bash tools/setup-sources.sh --check            only look: what is there, what is missing, what differs
#   bash tools/setup-sources.sh --only NAMES       some of it: unixnu,mu-silicium,shengufs,ath12k,ionetworking,metal,camera,log,host
#   bash tools/setup-sources.sh --reference DIR    take objects from another finished checkout of this repository instead of the network
#   bash tools/setup-sources.sh --refresh          copy our UEFI platform again after the board repository has changed
#
# It can be run again at any time: what is already right is left alone, an interrupted download goes on, and a tree that stands at another
# commit or has other changes stops the script. It never resets or deletes anything. Needs about 2.5 GB and git; macOS only for the last step.
# No Apple files and no firmware are fetched here: see docs/from-zero.md for those.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BOARD=$ROOT/src/UniXNU-baldur
CHECK=0 REFRESH=0 REF="" ONLY="" BAD=0

# name | folder | repository | commit | what it is for
PINS='
unixnu|src/UniXNU|https://github.com/UniXNU/UniXNU.git|44ed3bf26dbbb74b9711cd4b975dabee67ca78bf|kernel build, boot loader, payload
mu-silicium|src/Mu-Silicium|https://github.com/Project-Silicium/Mu-Silicium.git|08e225dcf92bf954fae48ac6eda3d2d572191d12|UEFI
shengufs|src/ShengUfs|https://github.com/UniXNU/ShengUfs.git|31f953f472bc6c06a0483585583283a7fb3ff2ce|storage driver
ath12k|work/drivers/wifi/Ath12kWifi|https://github.com/UniXNU/Ath12kWifi.git|1846d2db2bc0adba9ce5a3de7283a958544ef94c|Wi-Fi driver core
ionetworking|work/drivers/wifi/IONetworkingFamily-188|https://github.com/apple-oss-distributions/IONetworkingFamily.git|bb910e2b458939f6b1f53c0fa6907f258b431ea4|headers for the network interface
metal|ref/mzakamin-hub_iceland-gpu-userland|https://github.com/mzakamin-hub/iceland-gpu-userland.git|9a11129dc5baef7d607f2d6d1e11ef2c34dcd530|Metal plug-in (tools/build-nm-bundle.sh)
camera|ref/joonhoekim_tb323fu-linux|https://github.com/joonhoekim/tb323fu-linux.git|26d6c9172850e6606d3244f5f6ea3ac8faa09ca1|camera sensor register tables
log|src/UniXNU-sheng|https://github.com/UniXNU/UniXNU-sheng.git|358df514adf25918951b6391954964776d215315|log decoder (tools/pull-log.sh)
'
# Submodules of the UEFI tree. The rest (other phones'"'"' firmware, test suites inside OpenSSL and libspdm, 0.6 GB) is not built.
MU_SUBMODULES='Common/Mu
Common/Mu_OEM_Sample
Silicium-ACPI
Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl
Mu_Basecore'
CORE_SUBMODULES='BaseTools/Source/C/BrotliCompress/brotli
MdeModulePkg/Library/BrotliCustomDecompressLib/brotli
MdeModulePkg/Universal/RegularExpressionDxe/oniguruma
MdePkg/Library/BaseFdtLib/libfdt
MdePkg/Library/MipiSysTLib/mipisyst
SecurityPkg/DeviceSecurity/SpdmLib/libspdm'

usage() { sed -n '3,14s/^# \{0,1\}//p' "$0"; exit "${1:-0}"; }
while [ $# -gt 0 ]; do
  case $1 in
    --check) CHECK=1 ;;
    --refresh) REFRESH=1 ;;
    --only) [ $# -gt 1 ] || usage 2; ONLY=,$2,; shift ;;
    --reference) [ $# -gt 1 ] || usage 2; REF=$(cd "$2" && pwd) || exit 1; shift ;;
    -h|--help) usage ;;
    *) echo "unknown argument $1" >&2; usage 2 ;;
  esac
  shift
done

say() { echo "== $*"; }
ok() { echo "   ok       $*"; }
did() { echo "   done     $*"; }
# With --check a fault is counted and the next thing is looked at; without it the script stops.
bad() { echo "   PROBLEM  $*" >&2; BAD=$((BAD + 1)); [ $CHECK = 1 ] || exit 1; }
want() { [ -z "$ONLY" ] || case $ONLY in *",$1,"*) true ;; *) false ;; esac; }
retry() { local n; for n in 1 2 3 4 5; do "$@" && return 0; echo "   try $n failed, again in 5 s: $1 $2" >&2; sleep 5; done; return 1; }

# take DIR URL COMMIT [REFERENCE]: DIR becomes a checkout of exactly COMMIT, one commit deep.
take() {
  local dir=$1 url=$2 commit=$3 ref=${4:-} have="" name=${1#$ROOT/} git_dir objects
  if [ -e "$dir/.git" ]; then
    have=$(git -C "$dir" rev-parse -q --verify HEAD 2>/dev/null) || have=""
    if [ "$have" = "$commit" ]; then ok "$name at $(echo "$commit" | cut -c1-12)"; return 0; fi
    if [ -n "$have" ]; then
      bad "$name stands at $have, this port was built with $commit. Move that folder away, or check the commit out yourself"; return 1
    fi
  elif [ -d "$dir" ] && [ -n "$(ls -A "$dir")" ]; then
    bad "$name exists, is not empty and is not a Git checkout"; return 1
  fi
  if [ $CHECK = 1 ]; then bad "$name"; return 1; fi
  mkdir -p "$dir"
  if [ -z "$(git -C "$dir" rev-parse -q --git-dir 2>/dev/null | grep -x .git)" ]; then git init -q "$dir"; fi
  git -C "$dir" config remote.origin.url "$url"
  git -C "$dir" config remote.origin.fetch '+refs/heads/*:refs/remotes/origin/*'
  git_dir=$(cd "$dir" && cd "$(git rev-parse --git-dir)" && pwd)
  if [ -n "$ref" ] && [ -e "$ref/.git" ] && git -C "$ref" cat-file -e "$commit^{commit}" 2>/dev/null; then
    # Borrow the other checkout's objects. It may itself be shallow, so this one is marked as one commit deep too.
    objects=$(cd "$ref" && cd "$(git rev-parse --git-path objects)" && pwd)
    echo "$objects" > "$git_dir/objects/info/alternates"
    echo "$commit" > "$git_dir/shallow"
  else
    retry git -C "$dir" fetch -q --depth 1 origin "$commit" || { bad "$name: $url does not give $commit"; return 1; }
  fi
  git -C "$dir" checkout -q -f --detach "$commit"       # only reached while HEAD is empty: nobody's work is there
  [ "$(git -C "$dir" rev-parse HEAD)" = "$commit" ] || { bad "$name: checkout went wrong"; return 1; }
  did "$name at $(echo "$commit" | cut -c1-12)"
}

# submodule PARENT PATH [REFERENCE PARENT] [COMMIT]: the commit comes from PARENT, the address from its .gitmodules. COMMIT holds a driver at another
# one ("held" in upstream.lock.json); it is staged, because the builder checks out what the index names and would move the driver without a word.
submodule() {
  local parent=$1 path=$2 ref=${3:-} held=${4:-} commit url="" key value
  commit=$(git -C "$parent" rev-parse -q --verify "HEAD:$path") || { bad "$path is not in ${parent#$ROOT/}"; return 1; }
  commit=${held:-$commit}
  while read -r key value; do
    if [ "$value" = "$path" ]; then url=$(git -C "$parent" config -f .gitmodules --get "${key%.path}.url"); break; fi
  done <<LIST
$(git -C "$parent" config -f .gitmodules --get-regexp '^submodule\..*\.path$')
LIST
  [ -n "$url" ] || { bad "$path has no address in .gitmodules"; return 1; }
  take "$parent/$path" "$url" "$commit" "${ref:+$ref/$path}" || return 1
  if [ $CHECK = 0 ]; then
    git -C "$parent" submodule --quiet init -- "$path"
    git -C "$parent" submodule absorbgitdirs -- "$path" 2>/dev/null || true
    [ -z "$held" ] || git -C "$parent" update-index --cacheinfo "160000,$held,$path"
  elif [ -n "$held" ] && [ "$(git -C "$parent" rev-parse -q --verify ":$path")" != "$held" ]; then bad "$path is held at $held, which is not staged"; return 1
  fi
}

# put REPOSITORY PATCH: applies PATCH once.
put() {
  local name=${2#$ROOT/}
  if git -C "$1" apply --reverse --check "$2" 2>/dev/null; then ok "$name is applied"; return 0; fi
  if [ $CHECK = 1 ]; then bad "$name is not applied to ${1#$ROOT/}, or that place was changed since"; return 1; fi
  git -C "$1" apply --check "$2" || { bad "$name does not fit ${1#$ROOT/}: were files there changed by hand?"; return 1; }
  git -C "$1" apply "$2"
  did "$name"
}

# same SOURCE TARGET: TARGET is a copy of SOURCE.
same() {
  local name=${2#$ROOT/}
  if [ -e "$2" ]; then
    if diff -rq -x .DS_Store "$1" "$2" > /dev/null; then ok "$name"; return 0; fi
    if [ $REFRESH = 0 ] || [ $CHECK = 1 ]; then
      bad "$name differs from ${1#$ROOT/} (diff -r shows how). To take the repository's version: --refresh"; return 1
    fi
  elif [ $CHECK = 1 ]; then bad "$name"; return 1
  fi
  mkdir -p "$(dirname "$2")"
  if [ -d "$1" ]; then mkdir -p "$2"; cp -R "$1/." "$2/"; else cp "$1" "$2"; fi
  diff -rq -x .DS_Store "$1" "$2" > /dev/null || { bad "$name: files in it that are not in the repository, remove them by hand"; return 1; }
  did "$name"
}

pin() { echo "$PINS" | awk -F'|' -v n="$1" -v c="$2" '$1 == n { print $c }'; }
get() { say "$(pin "$1" 2): $(pin "$1" 5)"; take "$ROOT/$(pin "$1" 2)" "$(pin "$1" 3)" "$(pin "$1" 4)" "${REF:+$REF/$(pin "$1" 2)}"; }

command -v git > /dev/null || { echo "git is missing" >&2; exit 1; }
[ -f "$BOARD/board.toml" ] || { echo "$BOARD/board.toml is missing: run this from a full clone of the repository" >&2; exit 1; }
export GIT_TERMINAL_PROMPT=0

if want unixnu && get unixnu; then
  U=$ROOT/src/UniXNU
  for path in $(git -C "$U" config -f .gitmodules --get-regexp '^submodule\..*\.path$' | cut -d' ' -f2); do
    held=$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1])).get("held", {}).get(sys.argv[2], ""))' "$BOARD/upstream.lock.json" "$path")
    submodule "$U" "$path" "${REF:+$REF/src/UniXNU}" "$held" || true
  done
  for file in "$BOARD"/patches/unixnu/*.patch; do put "$U" "$file" || true; done
fi

if want mu-silicium && get mu-silicium; then
  M=$ROOT/src/Mu-Silicium
  for path in $MU_SUBMODULES; do submodule "$M" "$path" "${REF:+$REF/src/Mu-Silicium}" || true; done
  if [ -e "$M/Mu_Basecore/.git" ]; then
    for path in $CORE_SUBMODULES; do submodule "$M/Mu_Basecore" "$path" "${REF:+$REF/src/Mu-Silicium/Mu_Basecore}" || true; done
  fi
  put "$M" "$BOARD/firmware/mu-silicium/bootshim-dtb-mailbox.patch" || true
  put "$M" "$BOARD/firmware/mu-silicium/quiet-panel-log.patch" || true
  same "$BOARD/firmware/mu-silicium/baldurPkg" "$M/Platforms/Lenovo/baldurPkg" || true
  same "$BOARD/firmware/mu-silicium/baldur.toml" "$M/Resources/Configs/baldur.toml" || true
fi

if want shengufs && get shengufs; then put "$ROOT/src/ShengUfs" "$ROOT/patches/ShengUfs.patch" || true; fi

# freebsd DIR: the module's own fetch script clones the FreeBSD branch releng/15.1 and then refuses it, because that branch has moved on since
# the module was written (seen 23 December 2026). So the locked commit is fetched by its number here, only the folders the module names.
freebsd() {
  local dir=$1/deps/freebsd url commit paths
  lock() { python3 -I -c 'import json,sys; v=json.load(open(sys.argv[1]))["freebsd"][sys.argv[2]]; print(v if isinstance(v, str) else "\n".join(p.strip("/") for p in v))' "$1/tools/source-lock.json" "$2"; }
  url=$(lock "$1" url) commit=$(lock "$1" commit) paths=$(lock "$1" paths)
  [ "$(git -C "$dir" rev-parse -q --verify HEAD 2>/dev/null)" != "$commit" ] || return 0
  mkdir -p "$dir"
  if [ -e "$dir/.git" ]; then
    [ -z "$(git -C "$dir" status --porcelain --untracked-files=no 2>/dev/null)" ] || { bad "${dir#$ROOT/} has changes"; return 1; }
  else git init -q "$dir"; git -C "$dir" remote add origin "$url"; fi
  retry git -C "$dir" fetch -q --depth 1 --filter=blob:none origin "$commit" || return 1
  git -C "$dir" sparse-checkout init --cone
  git -C "$dir" sparse-checkout set --skip-checks $paths
  retry git -C "$dir" checkout -q --detach "$commit"
}

if want ath12k && get ath12k; then
  # Linux 7.0.14 (parts), FreeBSD 15.1 (parts) and wpa_supplicant 2.12: the module has its own list with commits and checksums.
  # Our changes to them (package/BaldurWifi/ath12k and core) are applied by scripts/build-baldur-wifi.py to a copy in the build folder.
  A=$ROOT/work/drivers/wifi/Ath12kWifi D=work/drivers/wifi/Ath12kWifi/deps
  if (cd "$A" && python3 tools/fetch-sources.py --check) > /dev/null 2>&1; then ok "$D: Linux, FreeBSD and wpa_supplicant"
  elif [ $CHECK = 1 ]; then bad "$D"
  else
    for part in linux freebsd wpa_supplicant-2.12.tar.gz wpa_supplicant-2.12; do
      if [ -n "$REF" ] && [ ! -e "$A/deps/$part" ] && [ -e "$REF/$D/$part" ]; then
        mkdir -p "$A/deps"; cp -cR "$REF/$D/$part" "$A/deps/$part" 2>/dev/null || cp -R "$REF/$D/$part" "$A/deps/$part"
      fi
    done
    freebsd "$A" || bad "$D/freebsd"
    export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=advice.detachedHead GIT_CONFIG_VALUE_0=false
    retry bash "$A/tools/fetch-sources.sh" > /dev/null || bad "$D: the module's tools/fetch-sources.sh failed"
    did "$D: Linux, FreeBSD and wpa_supplicant"
  fi
fi

if want ionetworking; then get ionetworking || true; fi
if want metal; then get metal || true; fi
if want camera; then get camera || true; fi
if want log; then get log || true; fi

if want host; then
  say "programs on this Mac"
  if [ "$(uname -s)-$(uname -m)" != Darwin-arm64 ]; then
    echo "   skipped: the kernel and the Metal plug-in are only built on an Apple silicon Mac"
  else
    # The UEFI build wants one folder with clang, lld-link and the llvm tools in it.
    llvm=$(brew --prefix llvm 2>/dev/null) || llvm=/opt/homebrew/opt/llvm
    lld=$(brew --prefix lld 2>/dev/null) || lld=/opt/homebrew/opt/lld
    left=""
    for tool in clang clang++ llvm-ar llvm-dlltool llvm-lib llvm-nm llvm-objcopy llvm-ranlib llvm-rc ld.lld lld-link; do
      from=$llvm/bin/$tool; case $tool in *lld*) from=$lld/bin/$tool ;; esac
      if [ -x "$ROOT/toolchain/clang/$tool" ]; then continue; fi
      if [ -x "$from" ] && [ $CHECK = 0 ]; then mkdir -p "$ROOT/toolchain/clang"; ln -sf "$from" "$ROOT/toolchain/clang/$tool"; else left="$left $tool"; fi
    done
    if [ -z "$left" ]; then ok "toolchain/clang"; else bad "toolchain/clang:$left (brew install llvm lld, then run this again)"; fi
    if [ ! -x "$ROOT/venv/bin/python" ] && [ $CHECK = 0 ]; then
      for python in python3.12 python3.13 python3.11 python3.14 python3; do command -v $python > /dev/null && break; done
      $python -c 'import sys; sys.exit(sys.version_info < (3, 11))' || bad "Python 3.11 or newer (brew install python@3.12)"
      $python -m venv "$ROOT/venv"
    fi
    if [ -x "$ROOT/venv/bin/python" ]; then
      if ! "$ROOT/venv/bin/python" -c 'import mako, yaml, packaging, PIL, mesonbuild' 2>/dev/null && [ $CHECK = 0 ]; then
        retry "$ROOT/venv/bin/python" -m pip install --quiet --disable-pip-version-check mako==1.3.10 meson==1.7.2 pyyaml packaging pillow
      fi
      if "$ROOT/venv/bin/python" -c 'import mako, yaml, packaging, PIL, mesonbuild' 2>/dev/null; then ok "venv ($("$ROOT/venv/bin/python" -V))"; else bad "Python packages in venv/"; fi
    else bad "venv/"; fi
    left=""
    for pair in dtc:dtc fdtput:dtc mcopy:mtools cmake:cmake ninja:ninja unifdef:unifdef flex:flex timeout:coreutils adb:android-platform-tools ipsw:blacktop/tap/ipsw; do
      command -v "${pair%%:*}" > /dev/null || left="$left ${pair#*:}"
    done
    # Homebrew keeps these two out of the path; tools/build-nm-bundle.sh looks for them where they are.
    [ -x "$(brew --prefix bison 2>/dev/null)/bin/bison" ] || left="$left bison"
    command -v rustup > /dev/null || [ -x "$(brew --prefix rustup 2>/dev/null)/bin/rustup" ] || left="$left rustup"
    [ -f "$(brew --prefix openssl@3 2>/dev/null)/include/openssl/evp.h" ] || left="$left openssl@3"
    if [ -z "$left" ]; then ok "Homebrew programs"; else
      echo "   missing: brew install$(echo "$left" | tr ' ' '\n' | sort -u | tr '\n' ' ')" >&2; BAD=$((BAD + 1)); fi
    if xcrun --sdk iphoneos --show-sdk-path > /dev/null 2>&1; then ok "$(xcodebuild -version | tr '\n' ' ')"; else echo "   missing: Xcode with the iOS SDK (not only the command line tools)" >&2; BAD=$((BAD + 1)); fi
  fi
fi

if [ -z "$ONLY" ]; then
  say "what only you can supply (docs/from-zero.md); names of files, nothing is read"
  while IFS='|' read -r file what; do
    [ -n "$file" ] || continue
    if [ -e "$ROOT/$file" ]; then echo "   there    $file"; else echo "   not yet  $file: $what"; fi
  done <<LIST
src/Mu-Silicium/Binaries/baldur/QcomPkg|tools/pull-firmware.sh
hwinfo/vb_dtb_12.dtb|tools/pull-firmware.sh
local/gpu-fw/gen80200_sqe.fw|tools/pull-firmware.sh
local/wifi-fw/amss20.bin|tools/pull-firmware.sh
local/unique_chip_id|a number of your own
src/ShengUfs/PinnedExtentsTable.h|where the macOS file lies on YOUR tablet
src/UniXNU/out/ipsw/26C5035r/kernelcache.decompressed|unixnu ipsw fetch
work/seed/data-seed.img|scripts/make-macos-data-seed.py of UniXNU
work/nm/out/NMAdrenoMetal.bundle|tools/build-nm-bundle.sh
LIST
fi
if [ $BAD = 0 ]; then say "sources complete"; else say "$BAD thing(s) missing or different"; exit 1; fi
