#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copy the firmware and calibration files the drivers need from YOUR OWN rooted TB323FU into local/ and hwinfo/, under the names the build wants.
#
#   bash tools/pull-firmware.sh --dry-run        only print what would be copied; the tablet is not touched
#   bash tools/pull-firmware.sh                  copy everything (about 150 MB, most of it the start partition that holds the device tree)
#   bash tools/pull-firmware.sh --only gpu,wifi  some groups: facts,uefi,dtb,gpu,touch,wifi,audio,video,sensors,display,speaker,clock
#   bash tools/pull-firmware.sh --force          also copy what is there already (after an Android update)
#
# The tablet must run Android with USB debugging and give root to "adb shell su". It is only read: nothing is written, installed, restarted or
# switched there. Every single file is compared with a checksum made on the tablet. The results are private: firmware belongs to Lenovo, Qualcomm
# and others, calibration to your tablet alone. Git ignores local/ and hwinfo/; never pass them on.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DRY=0 FORCE=0 ONLY="" MISSED=0 LACK=0
P=/vendor/firmware W=/vendor/firmware_mnt/image/peach S=/mnt/vendor/persist

# how | group | needed | where it goes | where it lies on the tablet
#   file: one file    files: every file that matches    tree: folders with their paths    part: a partition (@ is the running slot, _a or _b)
LIST="
part|uefi|yes|hwinfo/uefi.img|uefi@
part|dtb|yes|hwinfo/vendor_boot.img|vendor_boot@
file|gpu|yes|local/gpu-fw/gen80200_sqe.fw|$P/gen80200_sqe.fw
file|gpu|yes|local/gpu-fw/gen80200_aqe.fw|$P/gen80200_aqe.fw
file|gpu|yes|local/gpu-fw/gen80200_gmu.bin|$P/gen80200_gmu.bin
file|gpu|yes|local/gpu-fw/gen80200_zap.mbn|$P/gen80200_zap.mbn
file|touch|yes|local/touch-fw/novatek_ts_fw.bin|$P/novatek_ts_fw.bin
file|wifi|yes|local/wifi-fw/amss20.bin|$W/amss20.bin
file|wifi|yes|local/wifi-fw/phy_ucode20.elf|$W/phy_ucode20.elf
file|wifi|yes|local/wifi-fw/aux_ucode20.elf|$W/aux_ucode20.elf
file|wifi|yes|local/wifi-fw/bdwlan.elf|$W/bdwlan.elf
file|wifi|yes|local/wifi-fw/regdb.bin|$W/regdb.bin
file|wifi|yes|local/wifi-fw/qdss_trace_config_v2.cfg|$W/qdss_trace_config_v2.cfg
files|wifi|no|local/wifi-fw/bdwlan/|$W/bdwlan.*
file|audio|yes|local/audio-fw/aw882xx_acf.bin|$P/aw882xx_acf.bin
file|video|no|local/video-fw/vpu40_2v.mbn|$P/vpu40_2v.mbn
tree|sensors|no|local/sensors-fw/|/vendor/etc/sensors $S/sensors /odm/etc/sensor
files|display|no|local/display-fw/persist-|$S/display/panel_*_cali_p3.txt
file|speaker|no|local/audio-tuning/dax-default.xml|/vendor/etc/dolby/dax-default.xml
"
why() {
  case $1 in
    uefi) echo "six Qualcomm modules our UEFI starts first; tools/extract_uefi.py takes them out" ;;
    dtb) echo "the stock device tree; tools/vendor-boot-dtb.py takes out the one this tablet uses" ;;
    gpu) echo "Adreno 840" ;;
    touch) echo "Novatek touch controller" ;;
    wifi) echo "WCN7860. bdwlan/ holds the other board files, only for a radio that asks for another one (docs/baldur-wifi.md)" ;;
    audio) echo "settings of the two AW88461 amplifiers" ;;
    video) echo "video decoder; without it films are decoded by the processor" ;;
    sensors) echo "accelerometer and light sensor: Android's settings and YOUR tablet's calibration; without them no rotation" ;;
    display) echo "YOUR panel's factory colour table; without it the vendor's typical white is used" ;;
    speaker) echo "the vendor's measured correction for the speakers; without it they sound flat" ;;
    clock) echo "UTC minus the clock chip's counter; changes with every forced restart, so run package/BaldurClock/measure.py before each build" ;;
    facts) echo "model, slot, Android version, place of userdata: for board.toml and for bug reports, no serial number" ;;
  esac
}

usage() { sed -n '3,12s/^# \{0,1\}//p' "$0"; exit "${1:-0}"; }
while [ $# -gt 0 ]; do
  case $1 in
    --dry-run) DRY=1 ;;
    --force) FORCE=1 ;;
    --only) [ $# -gt 1 ] || usage 2; ONLY=,$2,; shift ;;
    -h|--help) usage ;;
    *) echo "unknown argument $1" >&2; usage 2 ;;
  esac
  shift
done
want() { [ -z "$ONLY" ] || case $ONLY in *",$1,"*) true ;; *) false ;; esac; }

if [ $DRY = 1 ]; then
  echo "Would be copied from the tablet (nothing is done now). Folder: $ROOT"
  last=""
  while IFS='|' read -r how group needed to from; do
    [ -n "$how" ] && want "$group" || continue
    if [ "$group" != "$last" ]; then echo; echo "$group: $(why "$group")"; last=$group; fi
    case $how in part) from="/dev/block/by-name/$(echo "$from" | sed 's/@/<running slot>/') (whole partition)" ;; files) to="$to*" ;; esac
    if [ "$needed" = yes ]; then mark="needed  "; else mark="optional"; fi
    if [ $FORCE = 0 ] && [ "$how" != files ] && [ "$how" != tree ] && [ -e "$ROOT/$to" ]; then mark="there   "; fi
    echo "  $mark  $to"; echo "              from $from"
  done <<END
$LIST
END
  for group in clock facts; do
    want $group || continue
    echo; echo "$group: $(why $group)"
    if [ $group = clock ]; then echo "  optional  local/clock/rtc-offset.json"; else echo "  always    hwinfo/facts.txt"; fi
  done
  echo; echo "Not copied, because the drivers read it on the tablet at every start: Bluetooth firmware (partition bluetooth_a/_b), audio DSP firmware (modem_a/_b)."
  exit 0
fi

command -v adb > /dev/null || { echo "adb is missing: brew install android-platform-tools" >&2; exit 1; }
root() { adb exec-out "su -c '$1'" < /dev/null; }
word() { root "$1" 2>/dev/null | tr -d '\r' | head -1; }
[ "$(adb get-state 2>/dev/null)" = device ] || { echo "no tablet: connect one with USB debugging allowed (adb devices)" >&2; exit 1; }
[ "$(word 'id -u')" = 0 ] || { echo "no root: \"adb shell su\" must work without a question (allow Shell in the root manager)" >&2; exit 1; }
model=$(word 'getprop ro.product.model')
case $model in *TB323FU*) ;; *) echo "this is a \"$model\", not a TB323FU: its files would not fit this board" >&2; exit 1 ;; esac
slot=$(word 'getprop ro.boot.slot_suffix')
case $slot in _a|_b) ;; *) echo "the running slot is not known (\"$slot\")" >&2; exit 1 ;; esac
umask 077
mkdir -p "$ROOT/local" "$ROOT/hwinfo"; chmod 700 "$ROOT/local" "$ROOT/hwinfo"

sum() { shasum -a 256 "$1" | cut -d' ' -f1; }
# one FROM TO: copy by way of a temporary name, so a broken copy never carries the right name.
one() {
  local from=$1 to=$2 there here
  if [ $FORCE = 0 ] && [ -s "$to" ]; then echo "  there     ${to#$ROOT/}"; return 0; fi
  there=$(word "sha256sum \"$from\"" | cut -d' ' -f1)
  [ ${#there} = 64 ] || return 1
  mkdir -p "$(dirname "$to")"
  root "cat \"$from\"" > "$to.part"
  here=$(sum "$to.part")
  if [ "$here" != "$there" ]; then rm -f "$to.part"; echo "  the copy of $from differs from the original: try again" >&2; return 1; fi
  mv "$to.part" "$to"
  echo "  copied    ${to#$ROOT/} ($(wc -c < "$to" | tr -d ' ') bytes, $(echo "$here" | cut -c1-12))"
}
lost() { if [ "$1" = yes ]; then echo "  MISSING   $2, needed" >&2; MISSED=$((MISSED + 1)); else echo "  not there $2, optional"; LACK=$((LACK + 1)); fi; }

last=""
while IFS='|' read -r how group needed to from <&3; do
  [ -n "$how" ] && want "$group" || continue
  if [ "$group" != "$last" ]; then echo "$group: $(why "$group")"; last=$group; fi
  case $how in
    file) one "$from" "$ROOT/$to" || lost "$needed" "$from" ;;
    part) one "/dev/block/by-name/$(echo "$from" | sed "s/@/$slot/")" "$ROOT/$to" || lost "$needed" "$from" ;;
    files)
      names=$(root "ls $from" 2>/dev/null | tr -d '\r')
      [ -n "$names" ] || { lost "$needed" "$from"; continue; }
      for name in $names; do one "$name" "$ROOT/$to$(basename "$name")" || lost "$needed" "$name"; done ;;
    tree)
      # Links are followed: the DSP wants files. The paths stay as they are on the tablet.
      if [ $FORCE = 0 ] && [ -n "$(ls -A "$ROOT/$to" 2>/dev/null)" ]; then echo "  there     $to"; continue; fi
      mkdir -p "$ROOT/$to"
      for folder in $from; do
        folder=${folder#/}
        if [ -z "$(word "ls -d /$folder")" ]; then echo "  not there /$folder"; continue; fi
        root "cd / && tar -chf - $folder 2>/dev/null" | tar -xf - -C "$ROOT/$to" || { lost "$needed" "/$folder"; continue; }
        echo "  copied    $to$folder ($(find "$ROOT/$to$folder" -type f | wc -l | tr -d ' ') files)"
      done ;;
  esac
done 3<<END
$LIST
END

if want uefi && [ -s "$ROOT/hwinfo/uefi.img" ]; then
  out=$ROOT/src/Mu-Silicium/Binaries/baldur
  if [ $FORCE = 0 ] && [ -e "$out/manifest.json" ]; then echo "  there     ${out#$ROOT/}"
  elif [ -d "$ROOT/src/Mu-Silicium" ]; then
    python3 -I "$ROOT/tools/extract_uefi.py" "$ROOT/hwinfo/uefi.img" "$out" | tail -1 | sed 's/^/  taken out /'
    for file in EnvDxeEnhanced SmemDxe DALSys HWIODxeDriver ChipInfo PlatformInfoDxeDriver; do
      [ -s "$out/QcomPkg/Drivers/$file/$file.efi" ] || lost yes "module $file in uefi$slot"
    done
    [ -s "$out/RawFiles/SecParti.cfg" ] || lost yes "SecParti.cfg in uefi$slot"
  else echo "  src/Mu-Silicium is not there: run tools/setup-sources.sh, then this again" >&2; MISSED=$((MISSED + 1)); fi
fi
if want dtb && [ -s "$ROOT/hwinfo/vendor_boot.img" ]; then
  index=$(word 'grep -o "androidboot.dtb_idx[^0-9]*[0-9]*" /proc/bootconfig' | tr -dc '0-9')
  if [ -z "$index" ]; then echo "  Android does not say which device tree it uses: run tools/vendor-boot-dtb.py by hand" >&2; MISSED=$((MISSED + 1))
  else
    [ "$index" = 12 ] || echo "  NOTE: this tablet uses tree number $index, the lab's uses 12. The build reads hwinfo/vb_dtb_12.dtb whatever its number was."
    python3 -I "$ROOT/tools/vendor-boot-dtb.py" "$ROOT/hwinfo/vendor_boot.img" "$index" "$ROOT/hwinfo/vb_dtb_12.dtb" | sed 's/^/  /' || MISSED=$((MISSED + 1))
  fi
fi
if want clock; then
  echo "clock: $(why clock)"
  BALDUR_CLOCK_DIR=$ROOT/local/clock python3 "$ROOT/src/UniXNU-baldur/package/BaldurClock/measure.py" < /dev/null > /dev/null && echo "  measured  local/clock/rtc-offset.json" || lost no "a usable clock offset"
fi
if want facts; then
  echo "facts: $(why facts)"
  node=$(basename "$(word 'readlink -f /dev/block/by-name/userdata')")
  start=$(word "cat /sys/class/block/$node/start") size=$(word "cat /sys/class/block/$node/size")
  {
    echo "model $model"; echo "android $(word 'getprop ro.build.display.id')"; echo "slot $slot"
    echo "userdata /dev/block/$node"
    # sysfs counts in 512 bytes, board.toml in 4096
    if [ -n "$start" ] && [ -n "$size" ]; then echo "board.toml first_lba = $((start / 8))"; echo "board.toml last_lba = $(((start + size) / 8 - 1))"; fi
    echo "free in userdata $(root 'df -k /data' | tr -d '\r' | awk 'NR == 2 { printf "%.1f GiB", $4 / 1048576 }')"
  } | tee "$ROOT/hwinfo/facts.txt" | sed 's/^/  /'
fi
chmod -R go= "$ROOT/local" "$ROOT/hwinfo"
echo
if [ $MISSED = 0 ]; then echo "everything needed is there ($LACK optional thing(s) not)"; else echo "$MISSED needed thing(s) missing: the build will stop without them" >&2; exit 1; fi
