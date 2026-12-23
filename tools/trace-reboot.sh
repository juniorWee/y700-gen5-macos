#!/bin/bash
# One reboot to the bootloader with the kernel log streamed to the Mac. usage: trace-reboot.sh TAG METHOD(adb|svc|fastbootd)
L=$(cd "$(dirname "$0")/.." && pwd); mkdir -p $L/logs; K=$L/logs/reboot-$1.kmsg
adb shell -n "su -c 'dmesg -n 8 2>/dev/null; dmesg -w'" > "$K" 2>&1 & S=$!
sleep 4; old=$(adb shell -n cat /proc/sys/kernel/random/boot_id)
echo "$(date +%T) reboot via $2"
case $2 in
  adb) timeout 15 adb reboot bootloader;;
  svc) timeout 15 adb shell -n "su -c 'sync; svc power reboot bootloader'";;
  fastbootd) timeout 15 adb reboot fastboot;;
esac
for i in $(seq 1 100); do
  f=$(fastboot devices 2>/dev/null); if [ -n "$f" ]; then echo "$(date +%T) fastboot: $(fastboot getvar is-userspace 2>&1 | head -1)"; break; fi
  n=$(timeout 5 adb shell -n cat /proc/sys/kernel/random/boot_id 2>/dev/null); [ -n "$n" ] && [ "$n" != "$old" ] && { echo "$(date +%T) back in Android"; break; }
  sleep 1
done
kill $S 2>/dev/null; wc -l "$K"
