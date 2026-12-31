#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The lab's round for the Apps window and the resize (lab.sh, frame_drops) on this Mac with every program that would touch it replaced by one that only says
# what it was asked: are the quotes right, does each report come, does the second start of the right program follow.   usage: sh tests/lab_frames.sh
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d /tmp/baldur-lab-frames.XXXXXX)
trap 'rm -rf "$t"' EXIT
mkdir "$t/bin"
stub() { printf '#!/bin/sh\n%s\n' "$2" >"$t/bin/$1"; chmod +x "$t/bin/$1"; }
stub launchctl 'shift 2; exec "$@"'
stub sudo 'while :; do case $1 in -H) shift;; -u) shift 2;; *) break;; esac; done; exec "$@"'
stub baldur-smooth 'echo "smooth $*"; echo "resized 0"; case "$*" in *--apps*) echo "    came: 聚焦, 900x600 points, layer 8 (pid 4711)";; esac; echo "said on stderr" >&2'
stub baldur-screens 'echo "screens $*"'
stub open "echo \"open \$*\" >>'$t/asked'"
stub pkill "echo \"pkill \$*\" >>'$t/asked'"
stub sysctl "case \$1 in -n) case \$2 in *load|*mem) echo 2;; *boost) echo 0;; *boottime) echo \"{ sec = \$(date +%s), usec = 0 }\";; esac;; *=*) echo \"sysctl \$*\" >>'$t/asked';; *) echo \"\$*\";; esac"
stub ps 'case "$*" in *4711*) echo /System/Library/CoreServices/Spotlight.app/Contents/MacOS/Spotlight;; *) echo "  78   9.5 /x/com.apple.WebKit.WebContent"; echo "  77  62.5 /x/com.apple.WebKit.WebContent";; esac'
stub pgrep 'exit 1'
stub sample 'echo "sample of $1" >"${6:-/dev/null}"; echo "sample $*"'
stub dmesg "n=\$(cat '$t/looks' 2>/dev/null || echo 0); echo \$((n + 1)) >'$t/looks'; echo \"[  1\$((n / 4)).009494]: BALDUR Load: 60 s by the work, \$((n / 4))\"
"'printf "[  106.483851]: Waking up[iceland-gpu] live L5(342MHz) bw=3\n[  136.7]: [iceland-gpu] live L5(342MHz)\n"'
stub log 'echo "x nmv2-shaders so far: compiled 1 shaders"; echo "y other"'
stub nc "[ -s '$t/once' ] && exec /bin/sleep 1; echo 1 >'$t/once'; echo 'GET /t?page%3A%20252%20sizes%2C%201 HTTP/1.1'"
stub caffeinate :
stub sleep 'exec /bin/sleep $(echo "$1 / 15" | /usr/bin/bc -l)'
stub date "[ \"\$1\" = +%s ] || { echo today; exit; }; n=\$(cat '$t/now' 2>/dev/null || echo 1000); n=\$((n + 3)); echo \$n >'$t/now'; echo \$n"
# the functions only, without the start and the loop at the end
sed -n '/^limited() {/,/^lab=0$/p' "$here/lab.sh" | sed '$d' | sed "s|>/dev/baldurlab.report|>>$t/reports|; s|/private/var/ngpu/bin|$t/bin|g; s|/Users/Shared/baldur-frames|$t/frames|g
    s|\\[ -c /dev/baldurpace \\]|true|g" >"$t/functions.sh"
cat >"$t/run.sh" <<E2
PATH=$t/bin:/usr/bin:/bin:/usr/sbin:/sbin
. $t/functions.sh
desktop_there() { :; }
console_user() { user=\$(id -un); uid=\$(id -u); }
exec 3</dev/null
restart=\$1
line_words="baldur-lab=\$1 \$2"
started=0
step() { report "\$@"; }
frame_drops
E2
sh "$t/run.sh" 890 "nm-keep=10 xnm-keep=1" 2>"$t/errors"            # the guards that limited() ends are named there
a=$t/reports
need() { grep -aq -- "$1" "$a" || { echo "MISSING: $1"; cat "$a" "$t/asked"; exit 1; }; }
for r in apps-first.txt gpu-clock-apps-first.txt apps-plug-in.txt apps-anew.txt apps-anew-clocks.txt apps-anew-samples.txt.gz resize-safari.txt move-safari.txt resize-safari-boost.txt \
    resize-safari-clocks.txt resize-safari-again.txt resize-safari-samples.txt.gz resize-safari-empty.txt resize-safari-sixty.txt resize-safari-every.txt resize-own.txt resize-text.txt resize-glass.txt \
    resize-text-clocks.txt plug-in.txt apps-late.txt dmesg.txt.gz; do grep -aq "$r\$" "$a" || { echo "no report $r"; exit 1; }; done
need 'started anew: Spotlight'
! grep -aq '^keep.txt.gz$' "$a" || { echo 'keep.txt.gz without its word'; exit 1; }
need 'smooth --user [0-9]* --resize 2 --move 1'
need 'smooth --user [0-9]* --resize 2 --whose 4'
need 'screens --place com.apple.Safari 60 50 1240 780'
need '^    page: 252 sizes, 1$'
need '^\[  106.483851\] \[iceland-gpu\] live L5'
grep -q 'pkill -x Spotlight' "$t/asked"
is() { [ "$2" = "$3" ] || { echo "$1: $2, not $3"; exit 1; }; }
is "the page rule's two words" "$(grep 'open -a Safari .*page.html --args -WebKitExperimentalPreferPage' "$t/asked" | sed 's/.* //' | tr '\n' ' ')" 'YES NO '
is 'highest clocks asked for' "$(grep -c 'baldur_mem=3' "$t/asked")" 3
is 'memory at the end' "$(grep 'baldur_mem=' "$t/asked" | tail -1)" 'sysctl debug.baldur_mem=2'
is 'boost at the end' "$(grep 'cpu_boost=' "$t/asked" | tail -1)" 'sysctl debug.baldur_cpu_boost=0'
is 'processors at the end' "$(grep 'cpu_load=' "$t/asked" | tail -1)" 'sysctl debug.baldur_cpu_load=2'
[ ! -e "$t/frames" ] || { echo "left behind: $t/frames"; exit 1; }
# the archives have to open: nothing of standard error before them
python3 -I - "$a" <<'E3'
import sys, zlib
data = open(sys.argv[1], 'rb').read()
for name, word in ((b'apps-anew-samples.txt.gz\n', b'sample of Spotlight'), (b'resize-safari-samples.txt.gz\n', b'sample of 77')):
    at = data.index(name) + len(name)
    text = zlib.decompressobj(31).decompress(data[at:])
    assert word in text and b'said on stderr' in text and b'sample of WindowServer' in text, (name, text)
E3
# with the plug-in's record of what it imports: one report more, asked for by its beginning
rm -f "$t/once" "$t/reports" "$t/asked"
stub log 'case "$*" in *"BEGINSWITH \"nmv2-keep\""*) echo "x nmv2-keep n=1";; *) echo "x nmv2-shaders so far: compiled 1 shaders";; esac'
sh "$t/run.sh" 890 nm-keep=1 2>"$t/errors"
for r in resize-safari-sixty.txt resize-safari-every.txt plug-in.txt keep.txt.gz apps-late.txt dmesg.txt.gz; do need "$r\$"; done
python3 -I - "$a" <<'E5'
import sys, zlib
data = open(sys.argv[1], 'rb').read()
at = data.index(b'keep.txt.gz\n') + len(b'keep.txt.gz\n')
assert zlib.decompressobj(31).decompress(data[at:]) == b'x nmv2-keep n=1\n'
E5
# baldur-lab=891 and 2250: one setting against another in turns, with one made-up clock for the sleeps, the tools, the page and the kernel's Load lines
step=$(sed -n '/^step() {/,/^}$/p' "$here/lab.sh")
stub clock "[ -n \"\$1\" ] && echo \$((\$(cat '$t/now') + \$1)) >'$t/now'; cat '$t/now'"
stub note "echo \"\$(cat '$t/now') \$*\" >>'$t/told'"
stub date '[ "$1" = +%s ] && exec clock; echo today'
stub sleep 'clock "$1" >/dev/null'
stub open 'note size open'
stub baldur-screens "case \"\$*\" in *Safari*' 1240 '*) [ -e '$t/no-place' ] && exit 1;; esac; note size \"\$*\"; clock 1 >/dev/null"
stub baldur-smooth "echo \"smooth \$*\"; f=\$(cat '$t/floors')
case \"\$*\" in *'--resize 5') n=48; [ \$(grep -c 'begin.*--resize 5' '$t/told') = \$(cat '$t/late') ] && n=70;; *'--resize 2 --move 1') n=\$(cat '$t/drag');; *'--apps 1') n=12;; *) n=30;; esac
note \"begin \$f \$*\"; clock \$n >/dev/null; case \"\$*\" in *--resize*) note size resized;; esac; note \"end \$f \$*\""
stub sysctl "case \$1 in
-n) case \$2 in *cpu_floors) cat '$t/floors';; *boottime) echo '{ sec = 0, usec = 0 }';; *) echo 2;; esac;;
*cpu_floors=*) [ -e '$t/no-set' ] || echo \"\${1#*=}\" >'$t/floors'; note \"\$1\";; *) echo \"\$*\";; esac"
stub dmesg "awk -v now=\$(cat '$t/now') 'BEGIN { for (at = '\$([ -e '$t/no-line' ] && echo 99999 || cat '$t/first')'; at <= now; at += 60.11) printf \"[  %.6f]: %sBALDUR Load: 60 s by the work (cluster 1)\\n\", at, ++k % 3 ? \"\" : \"Sandbox: homed(605) deny(1) file-read-data /a\"
    if (now > ('\$([ -e '$t/no-word' ] && echo 9999 || echo 0)')) printf \"[  %.6f]: [iceland-gpu] live L5(342MHz) bw=3 busy=0%% cap=L18(1200MHz) g=47.7C c=51.0C b=%s, since\\n\", now, '\$([ -e '$t/no-cool' ] && [ \$(cat '$t/now') -gt 900 ] && echo '\"45.2C\"' || echo '\"41.7C\"')' }'"
sed -e "s/^step() .*//" -e 's/^frame_drops$//' "$t/run.sh" >"$t/pairs.sh"
{ echo 'limited() { shift; "$@"; }'; echo "$step"; echo 'frame_drops; note over'; } >>"$t/pairs.sh"
pairs() {       # the clock when the round begins, the first Load line's, what goes wrong, baldur-lab=, the floors the image was started with
    lab=${4:-891}
    rm -f "$t/reports" "$t/told" "$t/once" "$t"/no-*
    echo "$1" >"$t/now"; echo "$2" >"$t/first"; echo "${5:-0}" >"$t/floors"; echo 28 >"$t/drag"; echo 99 >"$t/late"
    case $3 in no-*) : >"$t/$3";; slow-drag) echo 44 >"$t/drag";; slow-take) echo 2 >"$t/late";; esac
    sh "$t/pairs.sh" "$lab" "$6" 2>"$t/errors"
    [ ! -e "$t/frames" ] || { echo "left behind: $t/frames"; exit 1; }
    python3 -I - "$t/told" "$a" "$2" "$3" "$lab" "${5:-0}" <<'E4'
import re, sys
count_stop = lambda d: d.count(b'STOPPED before minute 14: the battery has 45 C')
told, data, first, wrong = [l.strip().split(' ', 2) for l in open(sys.argv[1])], open(sys.argv[2], 'rb').read(), float(sys.argv[3]), sys.argv[4]
told = [(int(l[0]), l[1], l[2] if len(l) > 2 else '') for l in told]
names = re.findall(rb'^(?:.*[^a-z0-9.-])?(pair-[a-z0-9-]+|apps-first|dmesg|gpu-clock-pairs(?:-to-\d+)?)\.txt(?:\.gz)?$', data, re.M)
lab, boot, count = int(sys.argv[5]), sys.argv[6], data.count
other = '10'[int(boot)]
order, opened = ('01100110', '0110') if lab == 891 else (boot * 7 + other * 14 + boot * 7, (boot + other * 2 + boot) * 2)
if wrong == 'no-cool':
    order = order[:13]
    assert count_stop(data) == 1
if wrong == 'no-word': order = ''
if wrong in ('no-cool', 'no-word'): opened = ''
minutes = [b'pair-0-load'] + [n for i, f in enumerate(order, 1) for n in (b'pair-%d-floors-%c' % (i, ord(f)), *([b'gpu-clock-pairs-to-%d' % i] if lab == 2250 and not i % 7 else []), b'pair-%d-load' % i)]
rest = [b'pair-drag-%d-floors-%c' % (i, ord(f)) for i, f in enumerate('0110' if opened else '', 1)] + [b'dmesg'] + [b'pair-apps-%d-floors-%c' % (i, ord(f)) for i, f in enumerate(opened, 1)]
if lab == 2250:
    minutes.insert(0, b'pair-start')
    assert count(b'started with floors ' + boot.encode() + b', the boot line asks for ' + boot.encode()) == 1 and not count(b'this start does not count')
assert names == [b'apps-first'] + minutes + ([b'pair-stopped'] if wrong in ('no-cool', 'no-word') else []) + rest + [b'gpu-clock-pairs'], names
takes = [(b, e, w.split()[0]) for (b, k, w), (e, l, v) in zip([x for x in told if x[1] == 'begin'], [x for x in told if x[1] == 'end']) if w.endswith('--resize 5')]
over = told[-1][0]
assert over < lab + 30, over                                  # the restart comes 44 s after that second of this clock
assert [x for x in told if x[1].startswith('debug')][-1][1].endswith('=' + boot)
if wrong == 'no-set': assert count(b'NOT SET') == 8, count(b'NOT SET')
elif wrong == 'no-place': assert count(b'NOT PLACED') == 12, count(b'NOT PLACED')
elif wrong == 'no-word': assert not takes and count(b'STOPPED before minute 1: nothing is known of the battery') == 1
elif wrong == 'slow-take':                                     # a minute counts by its two lines alone: those that do still lie between them
    assert count(b'LATE') == 1 and not count(b'NO LOAD LINE')
    ends = [re.search(rb'pair-%d-load\.txt\n\[ *([0-9.]+)\]' % i, data) for i in range(9)]
    good = [i for i in range(8) if ends[i] and ends[i + 1] and abs(float(ends[i + 1][1]) - float(ends[i][1]) - 60.11) < 0.01]
    assert 4 <= len(good) < 8 and all(float(ends[i][1]) <= takes[i][0] and takes[i][1] <= float(ends[i + 1][1]) for i in good), (good, takes)
elif wrong == 'no-line': assert count(b'NO LOAD LINE') == 9 and len(takes) == 8
else:
    assert not re.search(rb'NOT |NO LOAD', data), re.findall(rb'.*(?:NOT |NO LOAD).*', data)
    lines = [float(x) for x in re.findall(rb'pair-\d+-load\.txt\n\[ *([0-9.]+)\]: BALDUR Load', data)]
    assert len(lines) == len(order) + 1 and all(abs(b - a - 60.11) < 0.01 for a, b in zip(lines, lines[1:])), lines
    sets = [(at, w[-1]) for at, w, _ in told if w.startswith('debug.baldur_cpu_floors')]
    for i, (begin, end, floors) in enumerate(takes):          # each take between its two lines, with its own setting, which is not changed before the second line
        assert lines[i] <= begin and end <= lines[i + 1] and floors == order[i], (i, lines, takes)
        assert not [s for s in sets if lines[i] + 3 < s[0] < lines[i + 1]], (i, sets)
    page = [at for at, w, _ in told if w == 'size']
    seen = [int(x) for x in re.findall(rb'^seen at (\d+) s', data, re.M)]
    assert len(seen) == len(lines) and all(0 <= b - a < 3 for a, b in zip(lines, seen)), (lines, seen)
    if not opened: sys.exit(0)
    shown = [x for x in page if x <= [e for e, k, w in told if k == 'end' and '--move' in w][-1]]
    assert max(b - a for a, b in zip(shown, shown[1:])) < 90, shown     # the page does not go in between: the time a finger needs to its first new size is in it
    assert page[-1] + 90 >= [e for e, k, w in told if k == 'end' and '--apps' in w][-1] and over >= page[-1] + 90
    skipped = count(b'not tried')
    assert skipped == 0 or wrong == 'slow-drag' and skipped <= 4, skipped
E4
}
pairs 44 25.78
pairs 44 10
pairs 50 43
pairs 44 25.78 no-set
pairs 44 25.78 no-place
pairs 44 25.78 no-line
pairs 44 25.78 slow-drag
pairs 44 25.78 slow-take
pairs 44 25.78 "" 2250 0
pairs 50 43 "" 2250 1 baldur-cpu-floors=1
pairs 44 25.78 no-cool 2250 1 baldur-cpu-floors=1
pairs 44 25.78 no-word 2250 0
# baldur-lab=690: the first Apps window looked at; the program that draws it is there again under another number, or is not
stub clock "[ -n \"\$1\" ] && echo \$((\$(cat '$t/now') + \$1)) >'$t/now'; cat '$t/now'"
stub date '[ "$1" = +%s ] && exec clock; case $1 in +*) echo "day $(clock)";; *) echo today;; esac'
stub baldur-watch "note \"watch \$*\"; echo 'watch: from 1 us'"
stub baldur-smooth "note \"smooth \$*\"; echo '    pictures, us: 1 to 2: 3'; clock 11 >/dev/null; echo 'said on stderr' >&2"
stub spindump "note \"spindump \$*\"; while [ \"\$1\" != -o ]; do shift; done; echo 'the stacks' >\"\$2\"; echo 'said by it'"
stub pkill "note \"pkill \$*\"; [ -e '$t/stays-away' ] && echo >'$t/number' || echo \$((\$(cat '$t/number') + 1)) >'$t/number'"
stub pgrep "n=\$(cat '$t/number'); [ -n \"\$n\" ] || exit 1; [ \"\$1\" = -qx ] || echo \$n"
stub launchctl "case \$1 in kickstart) note \"kickstart \$*\"; exit;; esac; shift 2; exec \"\$@\""
stub sysctl "case \$1 in -n) echo '{ sec = 0, usec = 0 }';; *film=0) note film 0; [ -e '$t/film-fails' ] && exit 1;; *film=1) note film 1;; esac; exit 0"
stub log "note \"log \$*\"; echo 'x said'"
sed -e 's/^frame_drops$/apps_look/' "$t/run.sh" | sed "s|/private/var/tmp/baldur-look|$t/look|" >"$t/look.sh"
sed -i '' "s|/private/var/tmp/baldur-look|$t/look|" "$t/functions.sh"
{ echo 'limited() { shift; "$@"; }'; echo "$step"; echo 'apps_look; note over'; } | cat "$t/look.sh" - | sed -e '/^step() { report/d' -e '/^apps_look$/d' >"$t/look2.sh"
looks() {       # what goes wrong
    rm -f "$t/reports" "$t/told" "$t/stays-away" "$t/film-fails"
    [ -z "$1" ] || : >"$t/$1"
    echo 44 >"$t/now"; echo 455 >"$t/number"
    sh "$t/look2.sh" 690 2>"$t/errors"
    [ ! -e "$t/look" ] || { echo "left behind: $t/look"; exit 1; }
    python3 -I - "$t/told" "$a" "$1" <<'E5'
import re, sys, zlib
told, data, wrong = [l.strip().split(' ', 1) for l in open(sys.argv[1])], open(sys.argv[2], 'rb').read(), sys.argv[3]
names = re.findall(rb'^(?:.*[^a-z0-9.-])?(look-[a-z0-9-]+|dmesg)\.txt(\.gz)?$', data, re.M)
order = [('first', 2), ('again', 2)] + [('anew-%d' % i, how) for i, how in enumerate((2, 1, 0, 0, 1, 2), 1)]
want = []
for name, how in order:
    want.append(('look-' + name, ''))
    if how == 2: want.append(('look-%s-stacks' % name, '.gz'))
want += [('look-%s-log' % name, '.gz') for name, how in order if how == 2] + [('dmesg', '.gz')]
assert [(a.decode(), b.decode()) for a, b in names] == want, names
said = [w for _, w in told]
assert sum(w.startswith('watch 9 Siri AI WindowServer Dock ') for w in said) == 6 and sum(w.startswith('spindump Siri AI 8 10 -onlyTarget -proc WindowServer ') for w in said) == 4, said
assert sum(w.startswith('smooth ') and w.endswith('--apps 1 --times 1') for w in said) == 8 and sum(w == 'pkill -9 -x Siri AI' for w in said) == 6
assert said.count('film 1') == 6 and said.count('film 0') == (30 if wrong == 'film-fails' else 6)
assert data.count(b'the film was not kept') == (6 if wrong == 'film-fails' else 0)
assert data.count(b'started anew: ') == (0 if wrong == 'stays-away' else 6) and data.count(b'NOT ANEW') == (6 if wrong == 'stays-away' else 0)
assert sum(w.startswith('kickstart') for w in said) == (6 if wrong == 'stays-away' else 0)
assert data.count(b'pictures, us: 1 to 2: 3') == 8 and data.count(b'watch: from 1 us') == 6 and not data.count(b'NOT MEASURED')
at = data.index(b'look-first-stacks.txt.gz\n') + 25
assert data.count(b'spindump ended with 0') == 4, data.count(b'spindump ended')
assert zlib.decompressobj(31).decompress(data[at:]) == b'the stacks\n'
logs = [w for w in said if w.startswith('log ')]
assert len(logs) == 4 and all('process == "Siri AI" || process == "WindowServer"' in w and '--start day ' in w for w in logs), logs
assert int(told[-1][0]) < 690 - 60, told[-1]                  # the made-up clock knows nothing of the time the stacks take to be written: 60 s of room
E5
}
looks ''
looks stays-away
looks film-fails
echo ok
