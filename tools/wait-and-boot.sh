#!/bin/bash
# Wait for the tablet to appear in fastboot (entered by hand), then boot an image from RAM. Never reboots it. usage: wait-and-boot.sh IMAGE [SECONDS]
I=$1; [ -f "$I" ] || { echo "no image $I"; exit 1; }
echo "$(date +%T) waiting, image $(shasum -a 256 "$I" | cut -c1-16)"
for i in $(seq 1 "${2:-900}"); do
  if fastboot devices 2>/dev/null | grep -q fastboot; then
    echo "$(date +%T) in fastboot, sending"; sleep 1
    fastboot boot "$I" 2>&1 | tail -4; r=${PIPESTATUS[0]}; echo "$(date +%T) fastboot boot exit $r"; exit "$r"
  fi
  sleep 1
done
echo "$(date +%T) no fastboot"; exit 1
