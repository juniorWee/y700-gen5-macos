#!/bin/bash
# One whole test without anyone at the tablet: into fastboot, boot IMAGE from RAM, wait until Android is back, fetch the kernel log (logs/m3-logN)
# and the pictures and reports (logs/labN). The image needs baldur-lab=<s> to restart by itself; else someone has to press the power key.
# usage: lab-run.sh IMAGE N [tries for fastboot, default 15] [minutes until Android must be back, default 20]
# Nothing is written to a partition except the test's own data inside the pinned file. Only with the user's go-ahead for reboots.
set -u
L=$(cd "$(dirname "$0")/.." && pwd); I=$1; N=$2; TRIES=${3:-15}; MINUTES=${4:-20}
[ -f "$I" ] || { echo "no image $I"; exit 1; }
[ -e "$L/logs/m3-log$N.bin" ] && { echo "log $N exists"; exit 1; }
booted() { [ "$(timeout 8 adb shell -n getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ]; }
infastboot() { fastboot devices 2>/dev/null | grep -q fastboot; }
say() { echo "$(date +%T) $*"; }
if ! infastboot; then
  for t in $(seq 1 "$TRIES"); do
    for i in $(seq 1 90); do booted && break; infastboot && break 2; sleep 2; done
    say "to fastboot, try $t"
    bash $L/tools/trace-reboot.sh "lab$N-$t" adb | grep -v kmsg
    infastboot && break
    # Android came up instead: let it finish before the next try
    for i in $(seq 1 60); do booted && break; sleep 2; done
  done
fi
infastboot || { say "never reached fastboot"; exit 2; }
say "booting $(basename "$I") $(shasum -a 256 "$I" | cut -c1-16)"
fastboot boot "$I" 2>&1 | tail -2
[ "${PIPESTATUS[0]}" = 0 ] || { say "fastboot boot failed"; exit 3; }
sleep 60
seen=0
for i in $(seq 1 $((MINUTES * 20))); do
  booted && break
  infastboot && { say "fastboot instead of Android"; fastboot reboot; sleep 20; }
  # Test 26: Android was up but its audio service hung and the system never finished starting; one more restart cured it.
  if [ "$(timeout 5 adb get-state 2>/dev/null)" = device ]; then seen=$((seen + 1)); fi
  if [ $seen = 60 ]; then say "Android hangs while starting, restarting it once"
    D=$L/logs/android-stuck$N; mkdir -p "$D"; chmod 700 "$D"
    timeout 30 adb shell -n "su -c dmesg" > "$D/dmesg.txt" 2>/dev/null
    timeout 30 adb shell -n "su -c 'logcat -b main,system -d | grep -i -E \"AHAL|AGM|PAL|health|battery|charger|soccp|glink\" | tail -3000'" > "$D/logcat.txt" 2>/dev/null
    adb reboot; seen=61; sleep 30; fi
  sleep 3
done
booted || { say "Android is not back after $MINUTES minutes"; exit 4; }
say "Android is back"; sleep 5
bash $L/tools/pull-log.sh "$N"
$L/venv/bin/python -I $L/tools/pull-lab.py "$N"
say done
