#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# baldur-watch on this Mac beside a program that works 300 ms and rests 300 ms in turns: are its times right, and at the right place.   usage: sh tests/watch.sh
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d /tmp/baldur-watch.XXXXXX)
trap 'rm -rf "$t"' EXIT
cat >"$t/turns.c" <<'E'
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000; }
int main(void)
{
    for (int i = 0; i < 5; ++i) {
        const uint64_t from = now();
        while (now() - from < 300000) { }
        printf("%llu %llu\n", from, now());
        fflush(stdout);
        usleep(300000);
    }
}
E
cc -O1 -o "$t/baldur turns" "$t/turns.c"
cc -O2 -Wall -Wextra -Werror -o "$t/watch" "$here/threads/baldur-watch.c"
"$t/baldur turns" >"$t/truth" &
sleep 0.15
"$t/watch" 2 "baldur turns" "nobody of that name" >"$t/told"
wait
python3 -I - "$t/truth" "$t/told" <<'E'
import re, sys
truth, told = [tuple(map(int, l.split())) for l in open(sys.argv[1])], open(sys.argv[2]).read()
start = int(re.search(r'^watch: from (\d+) us', told)[1])
rows = [tuple(map(int, r)) for r in re.findall(r'^p (\d+) \d+: (\d+) (\d+)/(\d+) \| (\d+) ', told, re.M)]
assert len(re.findall('^process ', told, re.M)) == 1 and 'baldur turns' in told
worked = sum(max(0, min(b, start + 2000000) - max(a, start)) for a, b in truth)
main, every = sum(r[1] for r in rows), sum(r[4] for r in rows)
assert abs(main - worked) < 0.1 * worked and abs(every - worked) < 0.1 * worked, (worked, main, every)       # a busy Mac may take the processor away for a while
outside = sum(r[1] for r in rows if not any(a - 20000 < start + r[0] < b + 20000 for a, b in truth))
assert outside < 5000, outside
inside = [r for r in rows if any(a + 20000 < start + r[0] < b - 20000 for a, b in truth)]
assert sum(r[2] for r in inside) == sum(r[3] for r in inside) > 200, inside
assert len(rows) > 150 and sum(r[3] for r in rows if not r[1]) > 200, len(rows)                  # a row that is empty says that it was looked at
others = re.findall(r'^o (\d+): (\d+):(.*); \d+$', told, re.M)
assert len(others) >= 18 and any('baldur turns' in o[2] for o in others), others
print('ok', worked, main, every)
E
