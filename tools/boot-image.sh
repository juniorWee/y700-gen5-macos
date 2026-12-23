#!/bin/bash
# Reboot to fastboot and boot an image from RAM (nothing is flashed). `adb reboot bootloader` often lands back in Android on this tablet
# (tools/to-fastboot.sh says why and goes round it); notice that and try again. usage: boot-image.sh IMAGE [TRIES]
I=$1; TRIES=${2:-5}
[ -f "$I" ] || { echo "no image $I"; exit 1; }
say() { echo "$(date +%T) $*"; }
infb() { fastboot devices 2>/dev/null | grep -q fastboot; }
say "image $(shasum -a 256 "$I" | cut -c1-16)"
for t in $(seq 1 "$TRIES"); do
  if ! infb; then
    say "try $t: reboot to fastboot"
    old=$(timeout 10 adb shell -n cat /proc/sys/kernel/random/boot_id 2>/dev/null)
    if bash "$(dirname "$0")/to-fastboot.sh"; then :
    elif [ $((t % 2)) = 1 ]; then timeout 15 adb reboot bootloader; else timeout 15 adb shell -n "su -c 'sync; svc power reboot bootloader'"; fi
    for i in $(seq 1 120); do
      infb && break
      new=$(timeout 5 adb shell -n cat /proc/sys/kernel/random/boot_id 2>/dev/null)
      if [ -n "$new" ] && [ "$new" != "$old" ]; then
        say "try $t: back in Android"
        until [ "$(timeout 5 adb shell -n getprop sys.boot_completed 2>/dev/null)" = 1 ]; do sleep 2; done
        sleep 15; break
      fi
      sleep 1
    done
  fi
  if infb; then
    say "in fastboot, sending"
    fastboot boot "$I" 2>&1 | tail -4; r=${PIPESTATUS[0]}
    say "fastboot boot exit $r"; exit "$r"
  fi
done
say "gave up after $TRIES tries"; exit 1
