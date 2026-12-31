// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-queue=1: the kernel's log says who was ahead of the desktop on the GPU's ring, whenever a picture came late (GpuQueue.h, docs/desktop-queue.md).
// A recording, off without the word: it gives the driver memory for its rows, has the ring write the GPU's clock before and after every job (two short
// packets a job) and reads the rows twice a second on a thread of its own. Nothing is ordered, held back or interrupted differently.
//   BALDUR Queue: turn, WindowServer    every 10 s with late ones: how many, and whose their waiting was
//   BALDUR Queue: late                  one that was finished more than 20 ms after it was given
//   BALDUR Queue: long                  any job that held the GPU for 20 ms
//   BALDUR Queue: LOST                  rows that were written over before they were read, or late ones that found no room in the log
// sysctl -n debug.baldur_queue: the driver's clock now, ms, by which the lines say when a job was given.
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/sysctl.h>

#include "GpuQueue.h"

extern "C" {
extern volatile uint64_t (*native_adreno_tl)[8];                                // NativeAdrenoSubmit.cpp: rows of finished jobs, written under the driver's lock
extern volatile uint32_t native_adreno_tl_cap, native_adreno_tl_count;
extern volatile uint32_t native_adreno_job_time[8];                             // [7]: how many rows of the next have been written
extern volatile uint64_t native_adreno_slow_jobs[16][8];                        // the newest jobs over 8 ms, with their size
extern uint64_t (*native_adreno_vm_now_us)(void);
void proc_name(int pid, char *buf, int size);
bool baldur_gpu_queue_start(void);
}

namespace {

using namespace baldur_queue;
enum : uint32_t {kRows = 4096, kKept = 8192, kPauseMs = 500, kLines = 400, kLinesAtOnce = 12, kNames = 32};
constexpr uint64_t kLateUs = 12000, kTellUs = 20000, kLongUs = 20000;           // two refreshes of 165 Hz; a good three

Job *gKept;
uint32_t gCount, gRead, gLateLines, gLongLines, gLost, gUntold;
uint64_t gFrom, gTo;                                                            // when those were given, at the most
struct Name {int32_t pid; bool server;} gNames[kNames];                         // who was asked about lately; asked again every ten seconds
uint32_t gNamed;

const char *name(int32_t pid, char (&text)[33])
{
    text[0] = 0;
    if (pid < 0) strlcpy(text, "several", sizeof text);
    else if (pid) proc_name(pid, text, sizeof text);
    else strlcpy(text, "the turn", sizeof text);
    if (!text[0]) strlcpy(text, "gone", sizeof text);
    return text;
}
void lose(uint64_t from, uint64_t to)
{
    if (!gTo || from < gFrom) gFrom = from;
    if (to > gTo) gTo = to;
}
bool isServer(int32_t pid)
{
    for (uint32_t i = 0; i < gNamed; ++i)
        if (gNames[i].pid == pid) return gNames[i].server;
    char who[33];
    const bool server = !strcmp(name(pid, who), "WindowServer");
    if (gNamed < kNames) gNames[gNamed++] = {pid, server};
    return server;
}
unsigned ms(uint64_t us) { return unsigned(us / 1000); }

// How many buffers of commands a slow job had and how large they were; the driver keeps that for the newest sixteen.
void size(uint32_t fence, unsigned &parts, unsigned &kib)
{
    parts = kib = 0;
    for (const auto &row : native_adreno_slow_jobs)
        if (uint32_t(row[0]) == fence) parts = unsigned(row[0] >> 32 & 0xff), kib = unsigned(row[2] >> 10);
}
void tellLate(const Job &j, const Answer &a)
{
    char who[33], first[33], list[200] = "";
    size_t at = 0;
    for (const Other &o : a.other)
        if (o.jobs && at < sizeof list - 60) at += size_t(snprintf(list + at, sizeof list - at, "%s%s[%d] %u jobs %u us", at ? ", " : "; others: ", name(o.pid, who), o.pid, o.jobs, unsigned(o.us)));
    if (!a.known) return IOLog("BALDUR Queue: late: %s fence %u, done %u us after it was given at %u ms, no times from the GPU\n", name(j.pid, who), j.fence, unsigned(a.done), ms(j.given));
    unsigned parts, kib;
    size(a.ahead.fence, parts, kib);
    IOLog("BALDUR Queue: late: %s fence %u, done %u us after it was given at %u ms: waited %u (the desktop's own %u, others %u, one of them %u, nobody %u, unknown %u), ran %u, seen %u later; "
          "longest ahead: %s[%d] fence %u %u us, %u parts, %u KiB, level %u%s\n", name(j.pid, who), j.fence, unsigned(a.done), ms(j.given), unsigned(a.waited), unsigned(a.desktop),
          unsigned(a.others), unsigned(a.one), unsigned(a.nobody), unsigned(a.unknown), unsigned(a.ran), unsigned(a.late), a.longest ? name(a.ahead.pid, first) : "none", a.ahead.pid,
          a.ahead.fence, unsigned(a.longest), parts, kib, a.ahead.level, list);
}
void tellLong(const Job &j, uint64_t took, uint64_t ran)
{
    char who[33];
    unsigned parts, kib;
    size(j.fence, parts, kib);
    IOLog("BALDUR Queue: long: %s[%d] fence %u held the GPU %u us (%u until its last stamp), %u parts, %u KiB, level %u, given at %u ms\n", name(j.pid, who), j.pid, j.fence, unsigned(took),
          unsigned(ran), parts, kib, j.level, ms(j.given));
}
void tellSum(const char *what, const Sum &s)
{
    if (s.late) IOLog("BALDUR Queue: %s: %u jobs, %u later than %u ms (at most %u us), these waited %u ms: the desktop's own %u, others %u, nobody %u, unknown %u; ran %u ms, seen %u ms later; "
                      "%u without times\n", what, s.jobs, s.late, unsigned(kLateUs / 1000), unsigned(s.most), ms(s.waited), ms(s.desktop), ms(s.others), ms(s.nobody), ms(s.rest), ms(s.ran),
                      ms(s.after), s.unknown);
}

void watch(void *, wait_result_t)
{
    Sum turn, server;
    uint32_t looks = 0, judged = 0, last = 0, lost = 0, untold = 0;
    bool begun = false;
    for (;;) {
        IOSleep(kPauseMs);
        // Jobs of the look before are judged now: whatever was ahead of them has its row. Only rows that were there half a second ago are read, so they are whole.
        const uint32_t whole = gCount ? gKept[gCount - 1].fence : 0, to = last;
        const bool some = gCount != 0;
        last = __atomic_load_n(&native_adreno_tl_count, __ATOMIC_ACQUIRE);
        for (; int32_t(to - gRead) > 0; ++gRead) {
            Job j = parse(native_adreno_tl[gRead & (kRows - 1)]);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            const uint32_t now = __atomic_load_n(&native_adreno_tl_count, __ATOMIC_ACQUIRE);
            if (now - gRead >= kRows - 1) {                                     // written over meanwhile: on with the oldest that is safe
                const uint32_t next = now - (kRows - 256);
                gLost += next - gRead, gRead = next - 1;
                lose(gCount ? gKept[gCount - 1].given : 0, native_adreno_vm_now_us());
                continue;
            }
            if (gCount == kKept) memmove(gKept, gKept + kKept / 2, sizeof(Job) * (kKept / 2)), gCount = kKept / 2;      // more than two looks can bring
            j.desktop = !j.pid || isServer(j.pid);
            insert(gKept, gCount++, j);
        }
        unsigned lines = 0;
        for (int way = 0; way < 2; ++way) {                                     // the late ones first: room in the log is for them
            for (uint32_t i = 0; some && i < gCount; ++i) {
                const Job &j = gKept[i];
                if (before(whole, j.fence)) break;
                if (begun && !before(judged, j.fence)) continue;
                if (way) {
                    if (j.to - j.from < kLongUs && j.seen - j.given < kLongUs) continue;
                    const uint64_t took = held(gKept, gCount, i);
                    if (took >= kLongUs && gLongLines < kLines / 2 && lines < kLinesAtOnce) ++gLongLines, ++lines, tellLong(j, took, j.to - j.from);
                    continue;
                }
                if (!j.desktop) continue;
                Answer a;
                a.done = j.seen > j.given ? j.seen - j.given : 0;
                if (a.done >= kLateUs) a = ask(gKept, gCount, i);
                (j.pid ? server : turn).add(a, kLateUs);
                if (a.done < kTellUs) continue;
                if (gLateLines < kLines && lines < kLinesAtOnce) ++gLateLines, ++lines, tellLate(j, a);
                else ++gUntold, lose(j.given, j.given);
            }
        }
        if (some) judged = whole, begun = true;
        if (gLost != lost || gUntold != untold) {
            IOLog("BALDUR Queue: LOST: %u rows and %u late ones without a line, given between %u and %u ms\n", gLost - lost, gUntold - untold, ms(gFrom), ms(gTo));
            lost = gLost, untold = gUntold, gFrom = gTo = 0;
        }
        if (++looks % (10000 / kPauseMs) == 0) tellSum("turn", turn), tellSum("WindowServer", server), turn = {}, server = {}, gNamed = 0;
    }
}

int clockSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    const uint64_t now = native_adreno_vm_now_us() / 1000;
    return SYSCTL_OUT(request, &now, sizeof now);
}
struct sysctl_oid gClockOid;

}  // namespace

// Before the first job. True: the ring is to write its stamps.
bool baldur_gpu_queue_start(void)
{
    uint32_t on = 0;
    (void)PE_parse_boot_argn("baldur-queue", &on, sizeof on);
    if (!on || native_adreno_tl) return false;
    auto *rows = static_cast<volatile uint64_t (*)[8]>(IOMallocZeroData(sizeof(uint64_t) * 8 * kRows));
    gKept = static_cast<Job *>(IOMallocZeroData(sizeof(Job) * kKept));
    thread_t thread = THREAD_NULL;
    native_adreno_tl = rows;                        // the thread sleeps before it looks, and nobody writes rows before the capacity is there
    if (!rows || !gKept || !native_adreno_vm_now_us || kernel_thread_start(watch, nullptr, &thread) != KERN_SUCCESS) {
        native_adreno_tl = nullptr;
        if (rows) IOFreeData(const_cast<uint64_t (*)[8]>(rows), sizeof(uint64_t) * 8 * kRows);
        if (gKept) IOFreeData(gKept, sizeof(Job) * kKept);
        gKept = nullptr;
        return false;
    }
    thread_deallocate(thread);
    native_adreno_tl_cap = kRows;
    gClockOid.oid_parent = &sysctl__debug_children;
    gClockOid.oid_number = OID_AUTO;
    gClockOid.oid_kind = CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gClockOid.oid_name = "baldur_queue";
    gClockOid.oid_handler = clockSysctl;
    gClockOid.oid_fmt = "Q";
    gClockOid.oid_descr = "the graphics driver's clock, ms (package/adreno840/GpuQueue.cpp)";
    gClockOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gClockOid);
    IOLog("BALDUR Queue: every job's times are recorded\n");
    return true;
}
