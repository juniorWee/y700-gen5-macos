#!/bin/bash
# Read the log window from the pinned file on Android and decode it. usage: pull-log.sh N
set -e
L=~/Y700-macOS-lab; N=$1
adb shell -n "su -c '/data/local/tmp/pinfile readat /data/local/tmp/macos-root.img /dev/block/sda14 53653536768 33554432 > /data/local/tmp/log.bin; chmod 644 /data/local/tmp/log.bin'"
adb pull /data/local/tmp/log.bin $L/logs/m3-log$N.bin </dev/null
cd $L/src/UniXNU-sheng; $L/venv/bin/python scripts/read-sheng-log.py --decode $L/logs/m3-log$N.bin --out $L/logs/m3-log$N >/dev/null
ls -d $L/logs/m3-log$N/*/
