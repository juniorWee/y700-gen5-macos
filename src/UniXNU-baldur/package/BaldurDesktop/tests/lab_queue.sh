#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The lab's round baldur-lab=390 (lab.sh, desktop_queue) on this Mac, with every program that would touch it replaced by one that only says what it was asked:
# are the quotes right, does each report come, are the kernel's lines in it.   About two seconds.   usage: sh tests/lab_queue.sh
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d /tmp/baldur-lab-queue.XXXXXX)
trap 'rm -rf "$t"' EXIT
mkdir "$t/bin" "$t/reports"
stub() { printf '#!/bin/sh\n%s\n' "$2" >"$t/bin/$1"; chmod +x "$t/bin/$1"; }
stub launchctl 'shift 2; exec "$@"'
stub sudo 'while :; do case $1 in -H) shift;; -u) shift 2;; *) break;; esac; done; exec "$@"'
stub baldur-smooth 'echo "smooth $*"'
stub baldur-screens 'echo "screens $*"'
stub open "[ -r \"\$3\" ] && grep -q '120 The quick' \"\$3\" && echo \"open \$*\""
stub pkill "echo \"pkill \$*\" >>'$t/asked'"
stub sysctl 'case $* in *baldur_queue) echo 7000;; *) echo "{ sec = $(date +%s), usec = 0 }";; esac'
stub pgrep 'exit 1'
stub dmesg 'echo "[  80.1]: Sandbox: x(1) deny(1) yBALDUR Queue: late: WindowServer fence 7, done 99000 us"; echo "[  81.0]: BALDUR Wifi: nothing of ours"
echo "[  82.0]: BALDUR Dp: display: scanned directly: waited for the GPU 5 us a picture"; echo "[  83.0]: BALDUR Turn: processors 1 of them"; echo "[  84.0]: [iceland-gpu] live L14(902MHz)"'
stub caffeinate :
stub sleep :
sed -n '/^limited() {/,/^lab=0$/p' "$here/lab.sh" | sed '$d' | sed "s|/private/var/ngpu/bin|$t/bin|g; s|/Users/Shared/baldur-queue|$t/shared|g; s|-c /dev/baldurpace|-d $t|" >"$t/functions.sh"
cat >"$t/run.sh" <<E2
PATH=$t/bin:/usr/bin:/bin:/usr/sbin:/sbin
. $t/functions.sh
desktop_there() { :; }
console_user() { user=\$(id -un); uid=\$(id -u); }
limited() { shift; "\$@"; }
report() { n=\$((\${n_reports:-100} + 1)); n_reports=\$n; /bin/sh -c "\$3" >"$t/reports/\$n-\$1" 2>&1; }
exec 3</dev/null
restart=390
desktop_queue
E2
sh "$t/run.sh" 2>"$t/errors"
no() { echo "WRONG: $1"; cat "$t/errors" "$t/asked"; head -50 "$t"/reports/*; exit 1; }
for name in apps safari-1 safari-2 safari-3; do
    f=$(ls "$t"/reports/*-queue-$name.txt)
    grep -qx 'BALDUR Queue: late: WindowServer fence 7, done 99000 us' "$f" && grep -q '^BALDUR Dp: .*waited for the GPU 5 us' "$f" && grep -qx 'BALDUR Turn: processors 1 of them' "$f" &&
        grep -qx '\[iceland-gpu\] live L14(902MHz)' "$f" || no "the kernel's lines in $name"
    ! grep -q 'Wifi\|NOT' "$f" && grep -qx ended "$f" && [ "$(tail -1 "$f")" = 'that was all' ] && grep -qx 'from 7000 to 7000 ms' "$f" || no "$name"
    case $name in
    apps) grep -q 'smooth --user [0-9]* --apps 2$' "$f" ;;
    *) grep -q 'smooth --user [0-9]* --watch 9$' "$f" && grep -q '^open -a Safari ' "$f" && grep -q 'screens --place com.apple.Safari 60 50 1240 780$' "$f" && grep -q 'smooth --user [0-9]* --safari 1$' "$f" ;;
    esac || no "what $name asked for"
done
[ "$(ls "$t/reports" | wc -l)" -eq 5 ] || no 'five reports'
[ "$(grep -c 'pkill -U [0-9]* -x Safari' "$t/asked")" -eq 3 ] || no 'Safari ended three times'
[ ! -e "$t/shared" ] || no 'its folder is still there'
[ "$(grep -c '"\$value" -eq 390\|"\$lab" -eq 390' "$here/lab.sh")" -eq 2 ] || no 'the two places that know the number'
# Safari does not open: each report says so. It is there already: one report says so, and it is left alone.
stub open 'exit 1'
rm "$t"/reports/*
sh "$t/run.sh" 2>"$t/errors"
[ "$(cat "$t"/reports/*-queue-safari-*.txt | grep -c 'NOT OPENED')" -eq 3 ] || no 'a start that was none'
stub pgrep ':'
rm "$t"/reports/* "$t/asked"
sh "$t/run.sh" 2>"$t/errors"
[ "$(cat "$t"/reports/*-queue-safari-*.txt)" = 'NOT A START: Safari is there already' ] && [ ! -e "$t/asked" ] || no 'somebody else'"'"'s Safari'
[ ! -s "$t/errors" ] || no 'something on stderr'
echo "lab_queue: all right"
