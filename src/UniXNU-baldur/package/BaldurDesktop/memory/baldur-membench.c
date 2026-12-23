// SPDX-License-Identifier: BSD-2-Clause-Patent
// How fast the processors reach the memory: the same source for macOS and, without any library, for Android (so both can be compared on one tablet).
//   baldur-membench [seconds for each figure, default 0.6]
//   for Android: clang --target=aarch64-linux-gnu -ffreestanding -fno-builtin -nostdlib -static -O2 -fno-stack-protector -fuse-ld=lld
// Reading, writing and copying 64 MiB by one core and by four, and the time of one dependent access in a chain through 256 KiB up to 128 MiB.
#include <stdint.h>
#include <stddef.h>
#include <arm_neon.h>
#ifdef __APPLE__
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <pthread/qos.h>
#include <mach/mach_time.h>
static void say(const char *text) { fputs(text, stdout); fflush(stdout); }
static void *memory(size_t bytes) { return mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0); }
static double seconds(void) { static mach_timebase_info_data_t b; if (!b.denom) mach_timebase_info(&b); return (double)mach_absolute_time() * b.numer / b.denom / 1e9; }
static void place(int which) { (void)which; pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0); }
static int split(void) { return fork(); }
static void leave(void) { _exit(0); }
static void join(int child) { waitpid(child, NULL, 0); }
#else
static long call(long n, long a, long b, long c, long d, long e, long f)
{
    register long x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d, x4 __asm__("x4") = e, x5 __asm__("x5") = f;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory", "cc");
    return x0;
}
void *memset(void *p, int v, size_t n) { volatile uint8_t *q = p; while (n--) *q++ = (uint8_t)v; return p; }
static void say(const char *text) { long n = 0; while (text[n]) ++n; call(64, 1, (long)text, n, 0, 0, 0); }
static void *memory(size_t bytes) { return (void *)call(222, 0, (long)bytes, 3, 0x21, -1, 0); }
static double seconds(void) { uint64_t t, f; __asm__ volatile("isb; mrs %0, cntvct_el0; mrs %1, cntfrq_el0" : "=r"(t), "=r"(f)); return (double)t / (double)f; }
static void place(int which) { uint64_t mask = which < 0 ? 0xffull : 1ull << which; call(122, 0, 8, (long)&mask, 0, 0, 0); }
static int split(void) { return (int)call(220, 17, 0, 0, 0, 0, 0); }
static void leave(void) { call(94, 0, 0, 0, 0, 0, 0); for (;;) ; }
static void join(int child) { call(260, child, 0, 0, 0, 0, 0); }
#endif
enum {READ, WRITE, COPY};
static const char *const names[] = {"read", "write", "copy"};
enum {BYTES = 64 << 20};
static uint64_t sink;
static void once(int what, uint8_t *a, uint8_t *b)
{
    uint8x16_t s = vdupq_n_u8(1);
    if (what == READ) {
        for (size_t i = 0; i < BYTES; i += 128) {
            uint8x16x4_t x = vld1q_u8_x4(a + i), y = vld1q_u8_x4(a + i + 64);
            s = veorq_u8(s, veorq_u8(veorq_u8(veorq_u8(x.val[0], x.val[1]), veorq_u8(x.val[2], x.val[3])), veorq_u8(veorq_u8(y.val[0], y.val[1]), veorq_u8(y.val[2], y.val[3]))));
        }
        sink += vgetq_lane_u64(vreinterpretq_u64_u8(s), 0);
    } else if (what == WRITE) {
        uint8x16x4_t x = {{s, s, s, s}};
        for (size_t i = 0; i < BYTES; i += 128) { vst1q_u8_x4(a + i, x); vst1q_u8_x4(a + i + 64, x); }
    } else for (size_t i = 0; i < BYTES; i += 128) { vst1q_u8_x4(b + i, vld1q_u8_x4(a + i)); vst1q_u8_x4(b + i + 64, vld1q_u8_x4(a + i + 64)); }
}
static double rate(int what, uint8_t *a, uint8_t *b, double limit)
{
    const double begin = seconds();
    double now, moved = 0;
    do { once(what, a, b); moved += (double)BYTES * (what == COPY ? 2 : 1); now = seconds(); } while (now - begin < limit);
    return moved / (now - begin) / 1e9;
}
static double chain(uint64_t *a, size_t bytes, double limit)
{
    const size_t step = 128 / 8, n = bytes / 128;
    uint64_t r = 88172645463325252ull;
    for (size_t i = 0; i < n; ++i) a[i * step] = i;
    for (size_t i = n - 1; i; --i) {                                          // Sattolo: one ring through all lines
        r ^= r << 13; r ^= r >> 7; r ^= r << 17;
        const size_t j = r % i;
        const uint64_t t = a[i * step]; a[i * step] = a[j * step]; a[j * step] = t;
    }
    uint64_t at = 0, count = 0;
    for (size_t i = 0; i < n && i < 400000; ++i) at = a[at * step];
    const double begin = seconds();
    double now;
    do { for (int i = 0; i < 100000; ++i) at = a[at * step]; count += 100000; now = seconds(); } while (now - begin < limit);
    sink += at;
    return (now - begin) * 1e9 / (double)count;
}
static char *put(char *p, const char *t) { while (*t) *p++ = *t++; *p = 0; return p; }
static char *number(char *p, double v)
{
    uint64_t tenths = (uint64_t)(v * 10 + 0.5), whole = tenths / 10; char d[24]; int n = 0;
    do d[n++] = (char)('0' + whole % 10); while (whole /= 10);
    while (n) *p++ = d[--n];
    *p++ = '.'; *p++ = (char)('0' + tenths % 10); *p = 0;
    return p;
}
static int work(double limit, const int *cores, int count, const char *who)
{
    char line[256];
    double *result = memory(16384);
    for (int what = READ; what <= COPY; ++what)
        for (int many = 1; many <= count; many = many == 1 && count > 1 ? count : count + 1) {
            int child[8];
            for (int i = 0; i < many; ++i) {
                result[i] = 0;
                if ((child[i] = split())) continue;
                place(cores[i]);
                uint8_t *a = memory(BYTES), *b = memory(BYTES);
                once(WRITE, a, b); once(WRITE, b, a);
                result[i] = rate(what, a, b, limit);
                leave();
            }
            double sum = 0;
            for (int i = 0; i < many; ++i) { join(child[i]); sum += result[i]; }
            char *p = put(line, who); p = put(p, " "); p = put(p, names[what]); p = put(p, many == 1 ? ", one core: " : ", several cores: "); p = number(p, sum); put(p, " GB/s\n");
            say(line);
        }
    static const struct {size_t bytes; const char *name;} sizes[] = {{256 << 10, "256 KiB"}, {4 << 20, "4 MiB"}, {24 << 20, "24 MiB"}, {128 << 20, "128 MiB"}};
    place(cores[0]);
    uint64_t *a = memory(128 << 20);
    for (int i = 0; i < 4; ++i) {
        char *p = put(line, who); p = put(p, " one access, "); p = put(p, sizes[i].name); p = put(p, ": "); p = number(p, chain(a, sizes[i].bytes, limit)); put(p, " ns\n");
        say(line);
    }
    return 0;
}
#ifdef __APPLE__
int main(int n, char **v) { const int any[4] = {-1, -1, -1, -1}; return work(n > 1 ? atof(v[1]) : 0.6, any, 4, "macOS"); }
#else
__attribute__((used)) void run(void)
{
    const int big[4] = {7, 6, 5, 4}, small[1] = {0}, any[4] = {-1, -1, -1, -1};
    work(0.6, any, 4, "Android, free");
    work(0.6, big, 4, "Android, 7 to 4");
    work(0.6, small, 1, "Android, core 0");
    leave();
}
__asm__(".globl _start\n_start: mov x29, #0\n mov x30, #0\n b run\n");
#endif
