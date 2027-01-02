#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The wait of patches/xnu-12377/0130-baldur-s2idle.patch, taken out of the patch and run against an interrupt controller made up for it. The controller is
this tablet's, with a hypervisor below: an interrupt that was handed over stays pending until the core acknowledges it, whatever its source does since."""
import re, subprocess, sys, tempfile
from pathlib import Path

patch = (Path(__file__).resolve().parents[3] / "patches/xnu-12377/0130-baldur-s2idle.patch").read_text()
part = re.search(r"\+/\* baldur sleep: the wait, begin.*?\n(.*?)\+/\* baldur sleep: the wait, end \*/", patch, re.S)
if not part:
    sys.exit("the wait is not in the patch")
code = "\n".join(line[1:] for line in part[1].splitlines())

HOST = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ISB_SY 15
#define __builtin_arm_isb(x) ((void)0)
#define __builtin_arm_rsr64(name) reg_read(name)
#define __builtin_arm_wsr64(name, value) reg_write(name, value)
#define CNTV_CTL_EL0_ENABLE 1
struct baldur_sleep_board { void (*wait)(int); uint32_t line; };
struct baldur_sleep_told { uint32_t looks, early, taken, line; };
enum { IPI = 0, TIMER = 27, LINE = 778, OTHER = 500, HZ = 19200000 };
static uint64_t now, cval, ctl, line_at, waits, acknowledged[1024];
static bool pending[1024], active, line_up;
static void sources(void)
{
	if ((ctl & 1) && !(ctl & 2) && now >= cval) pending[TIMER] = true;
	if (line_at && now >= line_at) line_up = true;
	if (line_up) pending[LINE] = true;
}
static uint64_t first(void)
{
	sources();
	for (unsigned n = 0; n < 1024; ++n) if (pending[n]) return n;
	return 1023;
}
static uint64_t reg_read(const char *name)
{
	const uint64_t id = first();
	if (!strcmp(name, "S3_0_C12_C12_2")) return id;
	if (id < 1020) pending[id] = false, active = true, ++acknowledged[id];        /* ICC_IAR1_EL1 */
	return id;
}
static void reg_write(const char *name, uint64_t value)
{
	sources();
	if (!strcmp(name, "CNTV_CVAL_EL0")) cval = value;
	else if (!strcmp(name, "CNTV_CTL_EL0")) ctl = value;
	else active = false;                                                          /* ICC_EOIR1_EL1 */
}
static uint64_t baldur_counter(void) { return now += 20; }
static void rest(int cpu)
{
	(void)cpu;
	if (++waits > 100000) printf("the wait ends at once, again and again\n"), exit(1);
	if (first() < 1020) return;
	uint64_t next = UINT64_MAX;
	if (ctl & 1) next = cval;
	if (line_at && !line_up && line_at < next) next = line_at;
	if (next > now) now = next;
	sources();
}
'''
TESTS = r'''
#define CHECK(x) do { if (!(x)) printf("line %d: %s\n", __LINE__, #x), bad = 1; } while (0)
static int bad;
int main(void)
{
	const struct baldur_sleep_board board = {rest, LINE};
	struct baldur_sleep_told told = {0};
	bool stray = false;
	/* twenty seconds of looks, twenty a second: one wait each */
	for (int n = 0; n < 400; ++n) baldur_rest(&board, 0, baldur_counter() + HZ / 20, &told, &stray);
	CHECK(waits <= 401 && told.early <= 1 && !stray && !active);
	CHECK(now > 19ull * HZ && now < 21ull * HZ);
	/* the board's line rings after 3 of 10 seconds: the board hears of it at once and silences it; then it is quiet */
	waits = told.early = 0;
	const uint64_t from = now, until = now + 10ull * HZ;
	line_at = now + 3ull * HZ;
	baldur_rest(&board, 0, until, &told, &stray);
	CHECK(now - from < 4ull * HZ && line_up && told.line == LINE && told.early == 1);
	line_at = 0, line_up = false;
	for (int n = 0; n < 4 && now < until; ++n) baldur_rest(&board, 0, until, &told, &stray);
	CHECK(now >= until && waits <= 6);
	/* a source that nobody can silence: the board is asked every time */
	line_up = true, waits = 0;
	for (int n = 0; n < 3; ++n) baldur_rest(&board, 0, now + HZ, &told, &stray);
	CHECK(waits == 3 && pending[LINE]);
	line_up = false, pending[LINE] = false;
	/* a call between cores that was still on its way: taken, and remembered */
	pending[IPI] = true, waits = 0;
	baldur_rest(&board, 0, baldur_counter() + HZ, &told, &stray);
	CHECK(stray && told.taken == 1 && waits <= 3 && !pending[IPI]);
	/* another device's is its driver's */
	pending[OTHER] = true;
	baldur_rest(&board, 0, baldur_counter() + HZ, &told, &stray);
	CHECK(pending[OTHER] && !acknowledged[OTHER]);
	pending[OTHER] = false;
	/* a core that stands still: an old timer interrupt is taken, the board's line is not its business */
	uint32_t line = 1023;
	ctl = 2, pending[TIMER] = true;
	CHECK(baldur_take(&line, 0) == BALDUR_NOTHING && line == TIMER && !pending[TIMER] && !active);
	pending[LINE] = true;
	CHECK(baldur_take(&line, 0) == BALDUR_DEVICE && pending[LINE]);
	printf(bad ? "FAILED\n" : "sleep_wait: all passed\n");
	return bad;
}
'''
with tempfile.TemporaryDirectory() as folder:
    source, program = Path(folder) / "t.c", Path(folder) / "t"
    source.write_text(HOST + code + TESTS)
    subprocess.run(["xcrun", "clang", "-std=gnu17", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-o", program, source], check=True)
    sys.exit(subprocess.run([program]).returncode)
