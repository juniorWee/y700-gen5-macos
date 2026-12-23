# source this in bash: environment for compiling one baldur driver archive against the built XNU tree (no kernel build).
export L=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
export UNIXNU_DEVICE=$L/src/UniXNU-baldur UNIXNU_ROOT=$L/src/UniXNU UNIXNU_XNU_ARCH=arm64e UNIXNU_IOS_VERSION=27.0
export BALDUR_WIFI_FW_DIR=$L/local/wifi-fw BALDUR_ATH12K_DIR=$L/work/drivers/wifi/Ath12kWifi BALDUR_IONETWORKING_DIR=$L/work/drivers/wifi/IONetworkingFamily-188
export BALDUR_TOUCH_FW_DIR=$L/local/touch-fw BALDUR_GPU_FW_DIR=$L/local/gpu-fw
export TREE=$L/src/UniXNU/out/baldur/macos-27.3-26C5035r/baldur_macos/tree KERNEL=$L/src/UniXNU/out/baldur/macos-27.3-26C5035r/baldur_macos/kernel/kernel.macho
source $L/venv/bin/activate; cd $TREE
