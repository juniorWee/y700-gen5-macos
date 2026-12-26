// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of WorkMath.h: a check that cannot see a mistake is worse than none.
#include "../WorkMath.h"
#include <assert.h>

int main(void)
{
    // Many steps at once are the same as one after the other.
    const WorkStep one = {1664525u, 1013904223u};
    for (uint32_t count = 0; count < 3000; count = count * 3 / 2 + 1) {
        uint32_t x = 0x12345678u;
        for (uint32_t i = 0; i < count; ++i) x = work_apply(one, x);
        assert(x == work_apply(work_steps(one, count), 0x12345678u));
    }
    const WorkStep a = work_steps(one, 5000000000ull), b = work_then(work_steps(one, 4999999999ull), one);
    assert(a.a == b.a && a.c == b.c);

    // The long kernels' check: right, one lane wrong, a thread that never ran, and pieces lost at the end.
    enum { kThreads = 100 };
    static uint32_t state[kThreads * 8];
    const WorkStep all = work_steps(one, 777);
    for (uint32_t i = 0; i < kThreads * 8; ++i) state[i] = work_apply(all, work_start(i / 8, i % 8));
    WorkLong r = work_check_long(state, kThreads, one, 777);
    assert(!r.wrong && !r.untouched);
    state[8 * 5 + 7] ^= 1;
    for (uint32_t lane = 0; lane < 8; ++lane) state[8 * 9 + lane] = work_start(9, lane);
    r = work_check_long(state, kThreads, one, 777);
    assert(r.wrong == 2 && r.untouched == 1);
    r = work_check_long(state, kThreads, one, 778);
    assert(r.wrong == kThreads);

    // Bytes and numbers.
    static uint8_t p[10000], q[10000];
    for (unsigned i = 0; i < sizeof p; ++i) p[i] = q[i] = (uint8_t)(i * 7);
    WorkBytes w = work_compare_bytes(p, q, sizeof p, 0);
    assert(!w.most && !w.over);
    q[9999] = (uint8_t)(p[9999] ^ 0x80), q[17] = (uint8_t)(p[17] + 1);
    w = work_compare_bytes(p, q, sizeof p, 1);
    assert(w.most == 128 && w.over == 1);
    assert(work_compare_bytes(p, q, sizeof p, 0).over == 2);
    const float f[4] = {1, 2, NAN, 4}, g[4] = {1, 2.5f, 3, 4};
    const WorkFloats n = work_compare_floats(f, g, 4, 0.5);
    assert(n.over == 1 && isinf(n.most));
    assert(work_hash(0, p, 9999) != work_hash(0, q, 9999) && work_hash(0, p, 17) == work_hash(0, q, 17));
    assert(work_psnr(0, 10) == 99 && fabs(work_psnr(65025, 1)) < 1e-9);

    // Lines as they stand in the logs, with another message in front.
    WorkKernel k = work_kernel("7 duplicate reports for Sandbox: homed(579) deny(1)[iceland-gpu] live L16(1050MHz) bw=11 busy=53% cap=L16(1050MHz) g=80.1C c=96.1C b=36.5C, "
                               "since the last line 974 MHz on average, 79% at 902 and up\n[  348.1]: [iceland-gpu] live L18(1200MHz) bw=11 busy=99% cap=L17(1100MHz) g=81.3C "
                               "c=88.0C b=37.1C, since the last line 919 MHz on average, 71% at 902 and up\nBALDUR GpuRecover: hang #2 fence=5/6 completed=5\n");
    assert(k.live && k.mhz == 1200 && k.busy == 99 && k.cap == 1100 && k.average == 919 && k.gpu == 81.3 && k.cpu == 88.0 && k.battery == 37.1 && k.hangs == 2 && !k.given_up);
    k = work_kernel("BALDUR GpuRecover: no restart (mode=2 attempts=32 refused=1 given-up=1): the device is lost\n");
    assert(!k.live && k.given_up);
    k = work_kernel("[iceland-gpu] live L16(1050MHz) bw=11 bu");      // cut off
    assert(!k.live);
    printf("OK\n");
    return 0;
}
