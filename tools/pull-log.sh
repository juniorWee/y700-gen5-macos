#!/bin/bash
# Read the log window from the pinned file on Android and decode it. usage: pull-log.sh N
set -e
L=$(cd "$(dirname "$0")/.." && pwd); N=$1
# The log window is the last 32 MiB of the pinned file (log=1); the file grew from 50 GB to 431 GiB on 26 December, so take its size each time.
SIZE=$(adb shell -n "su -c 'stat -c %s /data/local/tmp/macos-root.img'" | tr -d '\r')
adb shell -n "su -c '/data/local/tmp/pinfile readat /data/local/tmp/macos-root.img /dev/block/by-name/userdata $((SIZE - 33554432)) 33554432 > /data/local/tmp/log.bin; chmod 644 /data/local/tmp/log.bin'"
mkdir -p $L/logs
adb pull /data/local/tmp/log.bin $L/logs/m3-log$N.bin </dev/null
cd $L/src/UniXNU-sheng; $L/venv/bin/python scripts/read-sheng-log.py --decode $L/logs/m3-log$N.bin --out $L/logs/m3-log$N >/dev/null
ls -d $L/logs/m3-log$N/*/
