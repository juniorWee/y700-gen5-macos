#!/bin/bash
# Android hangs at its logo after macOS: save why, before it is restarted. usage: android-stuck.sh OUTDIR   (reads only, about 20 s; the result is private)
# What to look at first: stacks.txt (who waits for whom), glink.txt (the driver's own notes about the battery processor's link).
O=$1; umask 077; mkdir -p "$O"
timeout 25 adb shell "su -c sh" > "$O/stacks.txt" 2>&1 <<'IN'
cat /proc/uptime; getprop ro.boot.bootreason; getprop sys.boot.reason
for s in /sys/class/remoteproc/*; do echo "$s $(cat $s/name) $(cat $s/state)"; done
for d in $(ps -A -o STAT,PID | grep '^D' | awk '{print $2}'); do echo "-- $d $(cat /proc/$d/comm)"; cat /proc/$d/stack; done
grep -i -E 'glink|smp2p|ipcc|soccp|adsp' /proc/interrupts
IN
timeout 25 adb shell "su -c sh" > "$O/glink.txt" 2>&1 <<'IN'
D=/sys/kernel/debug; [ -d $D/ipc_logging ] || { D=/data/local/tmp/dbg; mkdir -p $D; mount -t debugfs none $D; }
ls $D/ipc_logging | tr '\n' ' '; echo
for f in $D/ipc_logging/*; do case $(basename $f) in *glink*|*soccp*|*smp2p*|*battery*|*ucsi*|*pmic*) echo "==== $f"; timeout 3 cat $f/log | tail -150;; esac; done
[ $D = /data/local/tmp/dbg ] && { umount $D; rmdir $D; }
IN
timeout 15 adb exec-out "su -c dmesg" > "$O/dmesg.txt" 2>&1
timeout 15 adb logcat -b all -d > "$O/logcat.txt" 2>&1
wc -l "$O"/*.txt | tail -1
