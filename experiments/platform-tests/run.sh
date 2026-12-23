#!/bin/bash
# Host tests of package/BaldurPlatform: ./run.sh [battery|buttons|poweroff] ; the real sources, with register accesses and SMCs turned into calls.
set -e
H=$(cd $(dirname $0) && pwd); D=$H/../../src/UniXNU-baldur/package; B=$H/build; mkdir -p $B
python3 - $D/BaldurPlatform $B <<'PY'
import re, sys
src, out = sys.argv[1:]
h = open(src + '/BaldurPlatform.h').read()
a = "return *reinterpret_cast<volatile uint32_t *>(va + at);"
b = '*reinterpret_cast<volatile uint32_t *>(va + at) = value;\n        __asm__ volatile("dsb sy" ::: "memory");'
assert h.count(a) == 1 and h.count(b) == 1
h = h.replace(a, "return host_rd(va + at);").replace(b, "host_wr(va + at, value);")
open(out + '/BaldurPlatform.h', 'w').write(h)
for f in ('BaldurBattery.cpp', 'BaldurButtons.cpp', 'BaldurPowerOff.cpp'):
    s = open(src + '/' + f).read()
    if f == 'BaldurPowerOff.cpp':
        s, n = re.subn(r'int32_t psci\(uint32_t function\)\n\{.*?\n\}\n', 'int32_t host_psci(uint32_t);\nint32_t psci(uint32_t function) { return ::host_psci(function); }\n', s, flags=re.S)
        assert n == 1
        s = s.replace('int32_t host_psci(uint32_t);\n', '').replace('namespace {\n', 'int32_t host_psci(uint32_t);\nnamespace {\n', 1)
    open(out + '/' + f, 'w').write(s)
PY
CF="-g -O1 -fsanitize=address,undefined -Wall -Wno-unused-function -Wno-format -I$B -I$H -I$H/shim -I$D/BaldurPlatform -I$D/BaldurQcom -I$D/BaldurTouch"
Q=""; for q in QcomGlink QcomSmem QcomSmp2p; do cc $CF -std=c11 -c $D/BaldurQcom/$q.c -o $B/$q.o; Q="$Q $B/$q.o"; done
case "${1:-all}" in battery|all) c++ -std=c++20 $CF $H/hostkit.cpp $H/battery_test.cpp $B/BaldurBattery.cpp $Q -o $B/battery;; esac
case "${1:-all}" in buttons|all) [ -f $H/buttons_test.cpp ] && c++ -std=c++20 $CF $H/hostkit.cpp $H/buttons_test.cpp $B/BaldurButtons.cpp -o $B/buttons;; esac
case "${1:-all}" in poweroff|all) [ -f $H/poweroff_test.cpp ] && c++ -std=c++20 $CF $H/hostkit.cpp $H/poweroff_test.cpp $B/BaldurPowerOff.cpp -o $B/poweroff;; esac
for t in battery buttons poweroff; do [ ! -x $B/$t ] || { echo "== $t"; $B/$t | tail -1; }; done
[ ! -x $B/buttons ] || for t in level1 wrongblock stuck pinused noclass; do $B/buttons $t | tail -1; done
[ ! -x $B/battery ] || for t in stays late fresh nopong refused small tiny silent dies garbage crashed deaf mute; do $B/battery $t | tail -1; done
