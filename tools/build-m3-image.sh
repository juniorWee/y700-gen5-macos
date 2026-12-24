#!/bin/bash
# Build kernel, UEFI firmware, payload and boot image for macOS 27.3 on baldur. usage: build-m3-image.sh LOG
set -eo pipefail
mkdir -p "$(dirname "$1")"; LOG=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
L=$(cd "$(dirname "$0")/.." && pwd); source $L/tools/board-identity.sh
cd $L/src/UniXNU; source $L/venv/bin/activate
export BALDUR_WIFI_FW_DIR=$L/local/wifi-fw BALDUR_ATH12K_DIR=$L/work/drivers/wifi/Ath12kWifi BALDUR_IONETWORKING_DIR=$L/work/drivers/wifi/IONetworkingFamily-188
export BALDUR_TOUCH_FW_DIR=$L/local/touch-fw
export BALDUR_GPU_FW_DIR=$L/local/gpu-fw
export BALDUR_NM_BUNDLE=${BALDUR_NM_BUNDLE:-$L/work/nm/out/NMAdrenoMetal.bundle}
if [ -f $L/local/autologin.json ]; then export BALDUR_AUTOLOGIN=$L/local/autologin.json; fi
export PATH="$L/src/Mu-Silicium/Mu_Basecore/BaseTools/Source/C/bin:$PATH"
C=(-D ../UniXNU-baldur --os macos-27.3-26C5035r)
A=("${C[@]}" --uefi ../Mu-Silicium --edk2 ../Mu-Silicium/Mu_Basecore --clang-bin $L/toolchain/clang --target DEBUG
   --local-module driver:ShengUfs=$L/src/ShengUfs --unique-chip-id "$(cat $L/local/unique_chip_id)" --data-ramdisk $L/work/seed/data-seed.img)
{
python ./unixnu defconfig "${C[@]}" baldur_macos_defconfig
python ./unixnu build kernel "${C[@]}" --kernelcache out/ipsw/26C5035r/kernelcache.decompressed --local-module driver:ShengUfs=$L/src/ShengUfs -j 8
python ./unixnu build package "${A[@]}" -j 8
python ./unixnu build firmware "${A[@]}" -j 8
python ./unixnu build payload "${A[@]}" -j 8
python ./unixnu bootimg "${A[@]}" --dtb $L/hwinfo/vb_dtb_12.dtb
} > "$LOG" 2>&1
