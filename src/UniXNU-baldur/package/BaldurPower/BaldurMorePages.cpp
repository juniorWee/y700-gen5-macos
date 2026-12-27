// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB323FU (SM8850P): 892 MiB of RAM lie below macOS's window, in two runs that the loader does not hand over. This tests their pages and, if the boot
// argument asks for it, gives macOS the ones that nobody else owns.
// Boot argument baldur-more-memory: 0 or absent nothing at all; 1 only tests; 2 tests, then gives the run at 0x8b0000000 (133 MiB); 3 tests, then gives
// both. Which run may be touched at all is decided in the kernel (osfmk/arm64/baldur_more_memory.h, patch 0135): the one at 0x880000000 is left out,
// because its first 96 MiB are the hypervisor's to lend. The loader's table has to be in the image (owned_memory_outside_ranges in board.toml).
// The order: a pattern into every page and back once, back again after 60 s, then macOS gets the run or, if it is not to have it, the pattern is
// read a last time just before the lab collects its reports. Each step that could end macOS without a panic is on the flash before it begins.
#include <IOKit/IOLib.h>
#include <arm64/baldur_more_memory.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include "MorePages.h"

extern "C" void baldur_more_pages_start(void);
extern "C" bool ml_memory_probe_store(vm_offset_t va, uint64_t value);     // of our kernel (machine_routines.c)
extern "C" vm_map_address_t phystokv(uint64_t pa);
extern "C" volatile uint32_t boot_log_state;                                // BootLog.c: 2 once lines reach the flash
extern "C" void boot_log_flush_now(void);

#define LOG(format, ...) IOLog("BALDUR MoreMemory: " format "\n", ##__VA_ARGS__)

namespace {

using namespace baldur_more;

constexpr uint32_t kWait = 60, kLine = 64, kLoads = 32, kSlowNs = 20, kTries = 8;
uint64_t gStart;

uint32_t milliseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - gStart, &ns);
    return uint32_t(ns / 1000000);
}

void sleepUntil(uint32_t second)
{
    while (milliseconds() / 1000 < second) IOSleep(500);
}

// kLoads loads of one word, each finished before the next begins.
uint64_t loadsNs(const volatile uint64_t *word)
{
    uint64_t ns = 0;
    const uint64_t from = mach_absolute_time();
    for (uint32_t n = 0; n < kLoads; ++n) {
        (void)*word;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    absolutetime_to_nanoseconds(mach_absolute_time() - from, &ns);
    return ns;
}

struct Pages {
    static volatile uint64_t *at(uint64_t pa) { return reinterpret_cast<volatile uint64_t *>(phystokv(pa)); }
    bool store(uint64_t pa, uint64_t value) { return ml_memory_probe_store(phystokv(pa), value); }
    void write(uint64_t pa, uint64_t value) { *at(pa) = value; }
    uint64_t read(uint64_t pa) { return *at(pa); }
    void out(uint64_t pa)                       // not the kernel's routine: with Apple's processors in mind it can be empty
    {
        const uint64_t va = phystokv(pa) & ~uint64_t(kPageBytes - 1);
        __asm__ volatile("dsb sy" ::: "memory");
        for (uint32_t n = 0; n < kPageBytes; n += kLine) __asm__ volatile("dc civac, %0" : : "r"(va + n) : "memory");
        __asm__ volatile("dsb sy" ::: "memory");
    }
    // Against the same loads from this stack; an interrupt may fall into one try, but not into eight.
    bool quick(uint64_t pa)
    {
        volatile uint64_t mine = 0;
        (void)*at(pa);
        for (uint32_t n = 0; n < kTries; ++n)
            if (loadsNs(at(pa)) <= loadsNs(&mine) + kLoads * kSlowNs) return true;
        return false;
    }
    uint64_t swap(uint64_t pa, uint64_t value) { return __atomic_exchange_n(at(pa), value, __ATOMIC_ACQ_REL); }
    void before(uint64_t pa)
    {
        LOG("next: one atomic instruction in each page from %#llx on", pa);
        boot_log_flush_now();
    }
};

struct Run {
    baldur_range range;
    uint32_t pages, mib;
    uint8_t *bad;
    PageTest<Pages> *test;
    alignas(PageTest<Pages>) uint8_t room[sizeof(PageTest<Pages>)];
    bool given;
} gRuns[BALDUR_MORE_RUNS];
Pages gPages;

void tell(const Run &r, const char *when, const Reading &reading, uint32_t ms)
{
    LOG("%#llx, read %s: %u of %u pages looked at, %u differ, %u ms", r.range.base, when, reading.looked, r.pages, reading.differ, ms);
    for (uint32_t n = 0; n < reading.differ && n < kShown; ++n) {
        const Wrong &w = reading.wrong[n];
        const uint64_t from = addressOf(w.got);
        const bool known = from >= r.range.base && from < r.range.end && !(from & 7);
        LOG("  %#llx: %#018llx instead of %#018llx, %u words of the page%s", w.at, w.got, patternAt(w.at), w.words,
            known ? "; that is another page's pattern" : "");
        if (known) LOG("  it belongs to %#llx", from);
    }
}

bool verdict(const Run &r, uint32_t readings)
{
    const Verdict v = r.test->verdict(readings);
    switch (v.kind) {
    case Verdict::good: LOG("tested %u MiB at %#llx: ok", r.mib, r.range.base); break;
    case Verdict::differs: LOG("tested %u MiB at %#llx: %u pages differ", r.mib, r.range.base, v.pages); break;
    case Verdict::refused: LOG("tested %u MiB at %#llx: writing is refused, %u pages not written", r.mib, r.range.base, v.pages); break;
    case Verdict::notMemory: LOG("tested %u MiB at %#llx: %u pages are not cached memory", r.mib, r.range.base, v.pages); break;
    case Verdict::blind: LOG("tested %u MiB at %#llx: the test does not notice a changed word, so it says nothing", r.mib, r.range.base); break;
    case Verdict::unfinished: LOG("tested %u MiB at %#llx: not finished", r.mib, r.range.base); break;
    }
    boot_log_flush_now();
    return v.kind == Verdict::good;
}

Reading readAll(Run &r, const char *when)
{
    const uint32_t from = milliseconds();
    const Reading reading = r.test->read();
    tell(r, when, reading, milliseconds() - from);
    return reading;
}

// The reason a run is left alone, or true.
bool mayTouch(unsigned index, const baldur_more_run &run)
{
    const uint32_t mib = baldur_range_mib(run.range);
    switch (run.state) {
    case BALDUR_RUN_FREE:
        LOG("run %u, %u MiB at %#llx: no other owner, and free in the firmware's map", index + 1, mib, run.range.base);
        return true;
    case BALDUR_RUN_OWNED:
        LOG("run %u, %u MiB at %#llx: left alone, %#llx to %#llx belongs to %s", index + 1, mib, run.range.base, run.owner.range.base, run.owner.range.end,
            run.owner.name);
        return false;
    case BALDUR_RUN_NOT_LISTED:
        LOG("run %u, %u MiB at %#llx: left alone, the firmware's map does not call all of it free", index + 1, mib, run.range.base);
        return false;
    case BALDUR_RUN_NO_TABLE:
        LOG("run %u, %u MiB at %#llx: left alone, the image has no table of free memory (owned_memory_outside_ranges)", index + 1, mib, run.range.base);
        return false;
    case BALDUR_RUN_BROKEN: break;
    }
    LOG("run %u: left alone, not whole pages", index + 1);
    return false;
}

// The pages mapped, written, read back once and found to be memory.
bool begin(Run &r)
{
    LOG("next: %u MiB at %#llx, one load in each page", r.mib, r.range.base);
    boot_log_flush_now();
    const uint32_t mapped = baldur_more_memory_map(r.range.base, r.range.end);
    if (mapped != r.pages) {
        LOG("tested %u MiB at %#llx: page %u of %u refuses to be read, so all of it is left alone", r.mib, r.range.base, mapped + 1, r.pages);
        return false;
    }
    r.bad = static_cast<uint8_t *>(IOMallocZeroData(PageTest<Pages>::bytesFor(r.pages)));
    if (!r.bad) return false;
    r.test = new (r.room) PageTest<Pages>(gPages, r.range.base, r.pages, r.bad);
    LOG("next: writing %u pages at %#llx", r.pages, r.range.base);
    boot_log_flush_now();
    const uint32_t from = milliseconds();
    const bool written = r.test->write();
    LOG("%#llx: %s, %u ms", r.range.base, written ? "written" : "a store is refused", milliseconds() - from);
    if (written) {
        const bool sees = r.test->seesChange();
        LOG("%#llx: a changed word is %s", r.range.base, sees ? "noticed" : "NOT noticed");
        if (!readAll(r, "at once").differ && sees) (void)r.test->isMemory();
    }
    boot_log_flush_now();
    return true;
}

void leave(Run &r)
{
    if (!r.given) baldur_more_memory_unmap(r.range.base, r.range.end);
    r.test = nullptr;
    if (r.bad) IOFreeData(r.bad, PageTest<Pages>::bytesFor(r.pages));
    r.bad = nullptr;
}

void worker(void *, wait_result_t)
{
    uint32_t lab = 0, collect = 0;
    (void)PE_parse_boot_argn("baldur-lab", &lab, sizeof lab);
    (void)PE_parse_boot_argn("baldur-lab-collect", &collect, sizeof collect);
    while (boot_log_state != 2 && milliseconds() < 60000) IOSleep(100);
    LOG("level %u at %u ms, the log is %s", baldur_more_memory, milliseconds(), boot_log_state == 2 ? "on the flash" : "not on the flash");
    baldur_range free;
    for (unsigned i = 0; baldur_more_memory_free(i, &free); ++i)
        if (free.end > baldur_more_runs[0].base && free.base < baldur_more_owners[BALDUR_MORE_OWNERS - 1].range.end)
            LOG("the firmware's map: free from %#llx to %#llx", free.base, free.end);
    for (unsigned i = 0; i < BALDUR_MORE_RUNS; ++i) {
        baldur_more_run found;
        Run &r = gRuns[i];
        if (!baldur_more_memory_run(i, &found) || !mayTouch(i, found)) continue;
        r.range = found.range;
        r.pages = baldur_range_pages(found.range);
        r.mib = baldur_range_mib(found.range);
        if (!begin(r)) leave(r);
    }
    const uint32_t second = milliseconds() / 1000 + kWait, last = lastReadingAt(lab, collect, second + 5);
    sleepUntil(second);
    for (unsigned i = 0; i < BALDUR_MORE_RUNS; ++i) {
        Run &r = gRuns[i];
        uint64_t base = 0, end = 0;
        if (!r.test) continue;
        (void)readAll(r, "after 60 s");
        const bool good = verdict(r, 2);
        if (!baldur_more_memory_given(i, &base, &end)) continue;        // its pattern stays for the last reading
        if (good && base == r.range.base && end == r.range.end) {
            LOG("next: %u MiB at %#llx become macOS's", r.mib, base);
            boot_log_flush_now();
            const uint32_t pages = baldur_more_memory_give(base, end);
            r.given = pages != 0;
            LOG("macOS has %u of %u pages at %#llx now", pages, r.pages, base);
        } else LOG("%#llx: not given to macOS", r.range.base);
        boot_log_flush_now();
        if (!r.given) leave(r);
    }
    sleepUntil(last);
    for (Run &r : gRuns) {
        if (!r.test) continue;
        if (r.given) LOG("%#llx: macOS uses %u of its %u pages", r.range.base, baldur_more_memory_in_use(r.range.base, r.range.end), r.pages);
        else (void)readAll(r, "before the reports"), (void)verdict(r, 3);
        leave(r);
    }
    boot_log_flush_now();
    (void)thread_terminate(current_thread());
}

}  // namespace

void baldur_more_pages_start(void)
{
    if (!baldur_more_memory || gStart) return;
    gStart = mach_absolute_time();
    if (baldur_more_memory > 3) {
        LOG("there is no level %u: nothing done", baldur_more_memory);
        return;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
