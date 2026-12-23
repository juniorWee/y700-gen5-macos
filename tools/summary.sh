#!/bin/bash
# The lines that matter of one test: usage summary.sh N (logs/m3-logN from pull-log.sh, logs/labN from pull-lab.py)
L=$(cd "$(dirname "$0")/.." && pwd); N=$1; f=$(ls -d $L/logs/m3-log$N/*/ | tail -1)msgbuf.txt; lab=$L/logs/lab$N
line() { printf '\n== %s\n' "$1"; }
show() { grep -a -E "$1" "$f" | cut -c1-260 | "${@:2}"; }
line "$f"; wc -l < "$f"; grep -a -o 'build-tag=[a-z0-9-]*' "$f" | head -1
line "drivers started"; show 'BALDUR Drivers:' cat
line "GPU"; show 'AGXAccelerator published|given to Metal|back to software|FAULT|iceland-gpu:.*(fail|error|timeout)|reached run' tail -12
line "GPU live (first, last)"; show '\[gpu\] live' head -4; show '\[gpu\] live' tail -4
line "GPU plug-in messages"; grep -a -E 'NM-V2|nmv2|NMAdreno' "$f" | grep -v 'cache' | cut -c1-260 | awk '!seen[substr($0,30,90)]++' | head -30
line "clock"; show 'BALDUR Clock' cat
line "backlight"; show 'BALDUR Backlight' head -12
line "platform"; show 'BALDUR Platform' head -45
line "USB"; show 'BALDUR Usb|BALDUR USB' head -30
line "Wi-Fi"; show 'BALDUR Wi-?[Ff]i|BaldurWifi|ath12k' head -40
line "audio"; show 'BALDUR Audio' head -30
line "bluetooth"; show 'BALDUR Bluetooth|BALDUR Bt' head -30
line "restart"; show 'BALDUR Lab|BALDUR Restart|file systems took|PSCI|BootReset|\[panic\]|panic\(' tail -12
line "reports"; ls "$lab" 2>/dev/null | tr '\n' ' '; echo
line "crashes of this boot"; tar tzf "$lab"/*crashes.tar.gz 2>/dev/null | sed 's#.*/##' | cut -c1-80 | sort | uniq -c | head -20
line "busiest programs"; [ -f "$lab"/*-top.txt ] && awk '/^PID/{n++} n==2' "$lab"/*-top.txt | head -14
