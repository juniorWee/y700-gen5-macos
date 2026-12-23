// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of the kernel's half of the sleep: the section "baldur sleep" is cut out of the patched osfmk/arm64/cpu.c (run.sh) and runs
// here with eight threads as cores. An IPI is a flag that ends a wait; the counter is the Mac's clock at 19.2 MHz, XNU's clock is 5/4 of it.
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define CORES 8

// ---- the counter and the cores ----
static uint64_t ticks(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000 * 192 / 10; }
typedef struct cpu_data { uint64_t cpu_base_timebase; } cpu_data_t;
static cpu_data_t cpus[CORES];
static struct { pthread_mutex_t lock; pthread_cond_t ring; int pending; uint64_t timer, control; atomic_int preemption, taken, busy; } core[CORES];
static __thread int me = 0, masked = 0;
static uint64_t rtclock_base_abstime, commpage;
static atomic_int strayTo = -1;

#define os_atomic_load(p, m) atomic_load(p)
#define os_atomic_store(p, v, m) atomic_store(p, v)
#define os_atomic_or(p, v, m) atomic_fetch_or(p, v)
#define os_atomic_andnot(p, v, m) atomic_fetch_and(p, ~(v))
#define os_atomic_inc(p, m) atomic_fetch_add(p, 1)
#define os_atomic_xchg(p, v, m) atomic_exchange(p, v)
static bool swapped(_Atomic uint32_t *p, uint32_t from, uint32_t to) { return atomic_compare_exchange_strong(p, &from, to); }
#define os_atomic_cmpxchg(p, a, b, m) swapped(p, a, b)

static uint64_t rsr(const char *name)
{
    if (!strcmp(name, "CNTVCT_EL0")) return ticks();
    if (!strcmp(name, "CNTFRQ_EL0")) return 19200000;
    if (!strcmp(name, "CNTV_CTL_EL0")) return core[me].control;
    pthread_mutex_lock(&core[me].lock);
    const int pending = core[me].pending;
    if (!strcmp(name, "S3_0_C12_C12_0")) core[me].pending = 0, atomic_fetch_add(&core[me].taken, pending);
    pthread_mutex_unlock(&core[me].lock);
    return pending ? 0 : 1023;
}
static void wsr(const char *name, uint64_t value)
{
    if (!strcmp(name, "CNTV_CVAL_EL0")) core[me].timer = value;
    if (!strcmp(name, "CNTV_CTL_EL0")) core[me].control = value;
}
#define __builtin_arm_rsr64(n) rsr(n)
#define __builtin_arm_wsr64(n, v) wsr(n, v)
#undef __builtin_arm_isb
#define __builtin_arm_isb(x) atomic_signal_fence(memory_order_seq_cst)
#define __builtin_arm_dsb(x) atomic_thread_fence(memory_order_seq_cst)
#define CNTV_CTL_EL0_ENABLE 1ull
#define CNTV_CTL_EL0_IMASKED 2ull

// ---- XNU, as much as the section uses ----
typedef int boolean_t; typedef int kern_return_t; typedef int wait_result_t; typedef void *event_t; typedef int integer_t;
#define TRUE 1
#define FALSE 0
#define KERN_SUCCESS 0
#define MAX_CPUS CORES
#define MAXPRI_KERNEL 95
#define THREAD_UNINT 0
#define THREAD_AWAKENED 0
#define THREAD_CONTINUE_NULL NULL
#define THREAD_NULL NULL
#define PROCESSOR_NULL NULL
#define PROCESSOR_OFF_LINE 0
#define SIGPnop 0
#undef __unused
#define __unused __attribute__((unused))
typedef struct processor { int id, state; } *processor_t;
static struct processor processors[CORES];
#define master_processor (&processors[0])
typedef struct thread { pthread_t p; } *thread_t;
static __thread event_t awaited;
static pthread_mutex_t sched = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t schedRing = PTHREAD_COND_INITIALIZER;
static uint32_t wakeups; static __thread uint32_t wakeupsSeen;

static int cpu_number(void) { return me; }
static cpu_data_t *cpu_datap(int cpu) { return &cpus[cpu]; }
static cpu_data_t *getCpuDatap(void) { return &cpus[me]; }
static processor_t cpu_to_processor(int cpu) { return &processors[cpu]; }
static int ml_get_boot_cpu_number(void) { return 0; }
static int ml_get_max_cpu_number(void) { return CORES - 1; }
static uint64_t ml_get_hwclock(void) { return ticks() * 5 / 4; }
static uint64_t mach_absolute_time(void) { return ml_get_hwclock() + cpus[me].cpu_base_timebase; }
static void commpage_update_timebase(void) { commpage = rtclock_base_abstime; }
static void delay(int us) { usleep((useconds_t)us); }
static processor_t thread_bind(processor_t p) { static __thread processor_t bound; processor_t before = bound; bound = p; if (p) me = p->id; return before; }
static void assert_wait(event_t e, int how __unused) { pthread_mutex_lock(&sched); awaited = e; wakeupsSeen = wakeups; pthread_mutex_unlock(&sched); }
static void clear_wait(thread_t t __unused, int why __unused) { awaited = NULL; }
static thread_t current_thread(void) { static __thread struct thread self; return &self; }
static void thread_block(void *c __unused)
{
    if (awaited) {
        pthread_mutex_lock(&sched);
        while (wakeupsSeen == wakeups) pthread_cond_wait(&schedRing, &sched);
        awaited = NULL;
        pthread_mutex_unlock(&sched);
    }
    while (atomic_load(&core[me].busy)) usleep(100);         // whoever has preemption off keeps the core
}
static void thread_wakeup(event_t e __unused) { pthread_mutex_lock(&sched); ++wakeups; pthread_cond_broadcast(&schedRing); pthread_mutex_unlock(&sched); }
struct start { void (*body)(void *, wait_result_t); void *argument; };
static void *begin(void *p) { struct start s = *(struct start *)p; free(p); s.body(s.argument, 0); return NULL; }
static int kernel_thread_start_priority(void (*body)(void *, wait_result_t), void *argument, int priority __unused, thread_t *out)
{
    struct start *s = malloc(sizeof *s); *s = (struct start){body, argument};
    *out = malloc(sizeof **out);
    return pthread_create(&(*out)->p, NULL, begin, s);
}
static void thread_set_thread_name(thread_t t __unused, const char *n __unused) { }
static int thread_kern_get_pri(thread_t t __unused) { return 31; }
static void thread_kern_set_pri(thread_t t __unused, int p __unused) { }
static int thread_kern_get_kernel_maxpri(void) { return 95; }
static void disable_preemption(void) { atomic_fetch_add(&core[me].preemption, 1); }
static void enable_preemption(void) { CHECK(atomic_fetch_sub(&core[me].preemption, 1) > 0); }
static int cpu_signal(cpu_data_t *target, int what __unused, void *a __unused, void *b __unused)
{
    const int n = (int)(target - cpus);
    pthread_mutex_lock(&core[n].lock);
    core[n].pending = 1;
    pthread_cond_signal(&core[n].ring);
    pthread_mutex_unlock(&core[n].lock);
    return 0;
}
static boolean_t ml_set_interrupts_enabled(boolean_t on)
{
    const boolean_t before = !masked;
    masked = !on;
    if (on) {
        pthread_mutex_lock(&core[me].lock);
        const int pending = core[me].pending;
        core[me].pending = 0;
        pthread_mutex_unlock(&core[me].lock);
        if (pending && rand() % 4 == 0) cpu_signal(&cpus[rand() % CORES], SIGPnop, NULL, NULL);   // a handler that calls another core
    }
    return before;
}
static atomic_int resynced;
static void timer_resync_deadlines(void) { atomic_fetch_add(&resynced, 1); CHECK(core[me].control == 1); }
static void ClearIdlePop(boolean_t wfi) { CHECK(!wfi && masked); }

#include "section.inc"

// ---- the board ----
static int lookFor, looked, linesOff, linesCalls, awakeWhy;
static void before(void) { }
static void lines(bool off) { linesOff = off; ++linesCalls; }
static void boardWait(int cpu)
{
    CHECK(masked && cpu == me && atomic_load(&core[me].preemption) > 0);
    pthread_mutex_lock(&core[cpu].lock);
    const bool own = core[cpu].control == 1;
    while (!core[cpu].pending && !(own && ticks() >= core[cpu].timer)) {
        if (!own) { pthread_cond_wait(&core[cpu].ring, &core[cpu].lock); continue; }
        struct timespec at = {0, 200000};
        pthread_cond_timedwait_relative_np(&core[cpu].ring, &core[cpu].lock, &at);
    }
    pthread_mutex_unlock(&core[cpu].lock);
    if (rand() % 8 == 0) return;                              // a state may end for no reason
}
static int look(bool first)
{
    CHECK(me == 0 && masked && linesOff && atomic_load(&baldur_park_at[BALDUR_STOP]) == 0xfe);
    if (first) looked = 0;
    const int to = atomic_exchange(&strayTo, -1);
    if (to >= 0) cpu_signal(&cpus[to], SIGPnop, NULL, NULL);
    return ++looked > lookFor ? 7 : 0;
}
static void awake(int why) { awakeWhy = why; }
static const struct baldur_sleep_board board = {sizeof board, 5, before, lines, boardWait, look, awake};

static int entered, left;
static void quiesce(void) { CHECK(masked); ++entered; }
static void active(void) { CHECK(masked && commpage == rtclock_base_abstime); ++left; }

int main(void)
{
    for (int n = 0; n < CORES; ++n) {
        pthread_mutex_init(&core[n].lock, NULL); pthread_cond_init(&core[n].ring, NULL);
        core[n].control = 1, processors[n] = (struct processor){n, 1};
    }
    uint64_t slept = 0;
    CHECK(baldur_sleep_run(NULL, NULL) == BALDUR_NO_BOARD && !baldur_sleep_allowed(false) && !baldur_sleep_take(&slept));
    struct baldur_sleep_board other = board; other.size = 8;
    CHECK(baldur_sleep_arm(&other, 1) == BALDUR_NO_BOARD && !baldur_sleep_allowed(false));
    CHECK(baldur_sleep_arm(&board, 0) == 0 && !baldur_sleep_allowed(false));
    CHECK(baldur_sleep_arm(&board, 1) == 0 && baldur_sleep_allowed(false) && !baldur_sleep_allowed(true));
    baldur_sleep_force(true); CHECK(baldur_sleep_allowed(true)); baldur_sleep_force(false);

    struct baldur_sleep_told t;
    unsigned strays = 0, taken = 0;
    for (int n = 0; n < 200; ++n) {
        lookFor = n % 10; linesCalls = 0;
        if (n % 3 == 0) atomic_store(&strayTo, rand() % CORES);
        // The Mac may stop this thread between two readings: the counter is read on both sides of the clock.
        const uint64_t outer = ticks(), clock = mach_absolute_time(), inner = ticks();
        CHECK(baldur_sleep_run(quiesce, active) == 7 && awakeWhy == 7);
        const uint64_t innerEnd = ticks(), passed = mach_absolute_time() - clock, outerEnd = ticks();
        baldur_sleep_last(&t, sizeof t);
        CHECK(t.why == 7 && t.missing == 0 && t.looks == (uint32_t)lookFor && linesCalls == 3 && !linesOff);
        // not a tick is lost or invented (2: the simulated clock's rounding), and the clock did stand still
        CHECK(t.slept >= (uint64_t)lookFor * 5 * 24000);
        CHECK(passed + t.slept <= (outerEnd - outer) * 5 / 4 + 2 && passed + t.slept + 2 >= (innerEnd - inner) * 5 / 4);
        CHECK(baldur_sleep_take(&slept) && slept == t.slept && !baldur_sleep_take(&slept));
        for (int c = 0; c < CORES; ++c) CHECK(cpus[c].cpu_base_timebase == rtclock_base_abstime);
        CHECK(!masked && atomic_load(&core[0].preemption) == 0 && core[0].control == 1 && atomic_load(&baldur_park_at[BALDUR_PARK]) == 0);
        strays += t.stray, taken += t.taken;
    }
    CHECK(entered == 200 && left == 200);

    // A core that is busy for longer than a second: nothing sleeps, no clock moves, and the next time all is well again.
    atomic_store(&core[3].busy, 1);
    const uint64_t base = rtclock_base_abstime;
    CHECK(baldur_sleep_run(quiesce, active) == BALDUR_NO_PARK);
    baldur_sleep_last(&t, sizeof t);
    CHECK(t.missing == 0x08 && t.slept == 0 && t.park_us >= 1000000 && entered == 200 && rtclock_base_abstime == base && !linesOff);
    CHECK(baldur_sleep_take(&slept) && slept == 0);
    atomic_store(&core[3].busy, 0);
    lookFor = 3;
    for (int n = 0; n < 20; ++n) CHECK(baldur_sleep_run(quiesce, active) == 7);
    baldur_sleep_last(&t, sizeof t);
    CHECK(t.runs == 221 && t.missing == 0 && !masked);
    printf("sleep protocol: all right (%u + %u stray calls taken, last: %u + %u us in, %u us out)\n", strays, taken, t.park_us, t.stop_us, t.back_us);
    return 0;
}
