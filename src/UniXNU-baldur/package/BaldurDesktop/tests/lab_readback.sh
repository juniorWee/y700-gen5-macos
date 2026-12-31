#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The lab's round baldur-lab=720 (lab.sh, readback_round) on this Mac, with every program that would touch it replaced by one that only says what it was asked:
# are the quotes right, does each report come, is the switch what the report's name says.   About 40 seconds.   usage: sh tests/lab_readback.sh
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d /tmp/baldur-lab-readback.XXXXXX)
trap 'rm -rf "$t"' EXIT
mkdir "$t/bin" "$t/reports"
stub() { printf '#!/bin/sh\n%s\n' "$2" >"$t/bin/$1"; chmod +x "$t/bin/$1"; }
stub launchctl 'shift 2; exec "$@"'
stub sudo 'while :; do case $1 in -H) shift;; -u) shift 2;; *) break;; esac; done; exec "$@"'
stub baldur-readback "[ -z \"\$REPORTING\" ] || echo \"baldur-readback while a report is open\" >>'$t/asked'; echo 'readback: done in 1.0 s, 0 parts not measured'"
stub baldur-smooth 'echo "smooth $*"'
stub baldur-screens 'echo "screens $*"'
stub open "echo \"open \$*\" >>'$t/asked'; echo \"\$3\" | sed 's/.*page-\\([0-9]\\).html/\\1/' >'$t/part'"
stub pkill "echo \"pkill \$*\" >>'$t/asked'"
stub sysctl 'echo "{ sec = $(date +%s), usec = 0 }"'
stub dmesg 'echo dmesg'
stub log 'echo "x nmv2-read-wait on=1 waits=1"'
stub caffeinate :
# the page answers with its ninth line and then with sizes, each once
stub nc "p=\$(cat '$t/part' 2>/dev/null) || exec /bin/sleep 0.1; rm '$t/part'; echo \"GET /t?part%20\$p%3A%20%239%209%20of%209%3A%20painted%203%20times HTTP/1.1\""
# the name's state, kept as notifyd keeps it
stub notifyutil "case \$1 in -w) exec /bin/sleep 1000;; -s) echo \$3 >'$t/state'; echo \"\$2 \$3\" >>'$t/asked';; -g) echo \"\$2 \$(cat '$t/state')\";; esac"
sed -n '/^limited() {/,/^lab=0$/p' "$here/lab.sh" | sed '$d' | sed "s|/private/var/ngpu/bin|$t/bin|g; s|/Users/Shared/baldur-canvas|$t/canvas|g" >"$t/functions.sh"
cat >"$t/run.sh" <<E2
PATH=$t/bin:/usr/bin:/bin:/usr/sbin:/sbin
. $t/functions.sh
desktop_there() { :; }
console_user() { user=\$(id -un); uid=\$(id -u); }
report() { n=\$((\${n_reports:-100} + 1)); n_reports=\$n; echo "report \$1" >>"$t/asked"; REPORTING=1 /bin/sh -c "\$3" >"$t/reports/\$n-\$1" 2>&1; }
exec 3</dev/null
early_told=$t/early-told
{ sleep 6; echo "the early log is told" >>"$t/asked"; : >"\$early_told"; } &
restart=720
readback_round
E2
sh "$t/run.sh" 2>"$t/errors"
no() { echo "WRONG: $1"; cat "$t/errors" "$t/asked"; head -50 "$t"/reports/*; exit 1; }
i=0
for way in off on on off; do
    i=$((i + 1))
    grep -qx "switch $way" "$t"/reports/*-readback-$i-$way.txt && grep -q '^readback: done' "$t"/reports/*-readback-$i-$way.txt || no "readback-$i-$way"
    grep -qx "switch $way" "$t"/reports/*-canvas-$i-$way.txt && grep -q "^    part $i: #9 9 of 9: painted 3 times$" "$t"/reports/*-canvas-$i-$way.txt || no "canvas-$i-$way"
done
! grep -q 'while a report is open' "$t/asked" || no 'the kernel'"'"'s early log would cut that report short'
[ "$(grep -n 'the early log is told' "$t/asked" | cut -d: -f1)" -lt "$(grep -n '^report ' "$t/asked" | head -1 | cut -d: -f1)" ] || no "a report before the kernel's early log was through"
i=0
for way in off on on off on off off on; do
    i=$((i + 1))
    grep -qx "switch $way" "$t"/reports/*-resize-$i-$way.txt && grep -q 'smooth --user [0-9]* --resize 2$' "$t"/reports/*-resize-$i-$way.txt &&
        grep -q 'screens --place com.apple.Safari 60 50 1240 780' "$t"/reports/*-resize-$i-$way.txt || no "resize-$i-$way"
done
grep -q nmv2-read-wait "$t"/reports/*-plug-in.txt || no plug-in
[ "$(ls "$t/reports" | wc -l)" -eq 18 ] || no 'eighteen reports'
[ "$(tail -1 "$t/state")" = 2 ] || no 'the switch at the end'
[ ! -e "$t/canvas" ] || no 'its folder is still there'
sed -n '/<<.PAGE.$/,/^PAGE$/p' "$here/lab.sh" | grep -q "BLOCK" || no 'the page'
! grep -v ' Terminated: 15 ' "$t/errors" || no 'something on stderr'          # the shell names the guards and the holder that it ends
echo "lab_readback: all right"
