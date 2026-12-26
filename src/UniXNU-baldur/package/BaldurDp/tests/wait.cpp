// SPDX-License-Identifier: BSD-2-Clause-Patent
// The monitor's waiting (BaldurDpWait.h) against a GPU and a display controller with a clock of their own. tests/run.sh builds and runs it.
#include "../BaldurDpWait.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace baldur_dp_wait;

#define CHECK(x) do {if (!(x)) {std::printf("wait.cpp:%d: %s\n", __LINE__, #x); std::exit(1);}} while (0)

namespace {

constexpr uint64_t kStart = 7 * kMs + 123456, kNever = ~0ull;

// ---- the GPU --------------------------------------------------------------------------------------------------------------------------------

struct FakeGpu {
    uint64_t t = kStart, finished = kNever;                         // when the fence is in memory
    std::vector<uint64_t> interrupts;                               // when they come
    bool attached = true;
    uint64_t from = 0, until = 0;                                   // expect()
    unsigned looks = 0, sleeps = 0;

    uint64_t now() {return t += 50;}
    bool done() {++looks; t += 700; return t >= finished;}          // each step takes a while, so that things happen between two of them
    bool expect(uint64_t at)
    {
        if (!attached) return false;
        CHECK(!until && at > t);
        from = t += 60, until = at;
        return true;
    }
    void cancel() {CHECK(until); until = 0;}
    bool sleep()
    {
        CHECK(until);
        ++sleeps;
        uint64_t first = kNever;
        for (uint64_t i : interrupts)
            if (i >= from && i < first) first = i;                  // also one that came between expect() and here
        const bool woken = first <= until;
        const uint64_t at = woken ? first : until;
        if (at > t) t = at;
        t += 20 * kUs;                                              // until the thread runs
        until = 0;
        return woken;
    }
};

// The mistake that expect() is there against: first the look, then the wait. The model has to show it, or it shows nothing.
Gpu wrongOrder(FakeGpu &io)
{
    for (;;) {
        if (io.done()) return kDone;
        if (!io.expect(io.now() + kGpuLook)) return kNoInterrupts;
        (void)io.sleep();
    }
}

void gpu()
{
    // Finished before, during and after every step of the first round: never later awake than an interrupt and the thread's start take.
    uint64_t worst = 0, worstWrong = 0;
    unsigned missed = 0, runs = 0;
    for (uint64_t at = 0; at < 6 * kMs; at += at < 5000 ? 10 : 1777) {
        for (uint64_t delay : {uint64_t(0), uint64_t(100), uint64_t(3000)}) {      // from the fence in memory to its interrupt
            FakeGpu io, wrong;
            io.finished = kStart + at;
            io.interrupts = {kStart + at / 2, io.finished + delay, io.finished + 90 * kMs};    // the first and the last are other programs'
            wrong = io;
            Counts n{};
            CHECK(forGpu(io, n) == kDone && !io.until);
            CHECK(io.t >= io.finished && n.gpuSleeps == io.sleeps);
            missed += n.gpuMissed, ++runs;
            const uint64_t late = io.t - (io.finished > kStart ? io.finished : kStart);
            if (late > worst) worst = late;
            CHECK(wrongOrder(wrong) == kDone);
            if (wrong.t - wrong.finished > worstWrong) worstWrong = wrong.t - wrong.finished;
        }
    }
    CHECK(worst < 30 * kUs);
    CHECK(worstWrong > kMs);
    CHECK(missed * 50 < runs);                                      // only by chance: finished in the moment the clock rang
    std::printf("  GPU: awake %llu us after the fence at most (in the wrong order %llu)\n", (unsigned long long)(worst / kUs), (unsigned long long)(worstWrong / kUs));

    FakeGpu busy;                                                   // a lively GPU: an interrupt every 300 us, the picture takes 12 ms
    busy.finished = kStart + 12 * kMs;
    for (uint64_t at = 0; at <= 12 * kMs; at += 300 * kUs) busy.interrupts.push_back(kStart + at);
    Counts n{};
    CHECK(forGpu(busy, n) == kDone && busy.sleeps <= 41 && busy.t < busy.finished + 30 * kUs);

    FakeGpu lost;                                                   // the interrupt never comes: the clock finds it, and it is counted
    lost.finished = kStart + 5 * kMs;
    n = {};
    CHECK(forGpu(lost, n) == kDone && n.gpuMissed == 1 && lost.t < lost.finished + kGpuLook + 30 * kUs);

    FakeGpu stuck;                                                  // the GPU hangs: the picture is shown as it is, as before
    n = {};
    CHECK(forGpu(stuck, n) == kLate && !stuck.until && stuck.t >= kStart + kGpuMost && stuck.t < kStart + kGpuMost + kMs && stuck.sleeps <= 201);

    FakeGpu storm;                                                  // the same with others at work
    for (uint64_t at = 0; at < 500 * kMs; at += 100 * kUs) storm.interrupts.push_back(kStart + at);
    n = {};
    CHECK(forGpu(storm, n) == kLate && storm.t < kStart + kGpuMost + kMs);

    FakeGpu none;                                                   // no interrupts at all: the caller asks as before
    none.attached = false;
    none.finished = kStart + kMs;
    n = {};
    CHECK(forGpu(none, n) == kNoInterrupts && none.t < kStart + 10 * kUs && !none.sleeps);
    none = {};
    none.attached = false, none.finished = 0;
    CHECK(forGpu(none, n) == kDone);
}

// ---- the refresh ---------------------------------------------------------------------------------------------------------------------------

struct FakeMonitor {
    uint64_t period = 16666667, phase = 0;                          // refreshes at phase + n * period
    int64_t takes = 0;                                              // the controller takes a picture so long after a refresh (before it, if less than 0)
    uint64_t handed = kStart, pulled = kNever;
    enum {kRuns, kStandsAtNought, kStandsHalfWay, kUnknown} counter = kRuns;
    bool takesNothing = false;
    uint64_t wakes = 30 * kUs;                                      // how late the thread runs
    uint64_t t = kStart;
    unsigned looks = 0, naps = 0;

    uint64_t taken() const                                          // the first refresh whose moment lies after the hand-over
    {
        if (takesNothing) return kNever;
        uint64_t at = phase;
        while (int64_t(at) + takes <= int64_t(handed)) at += period;
        return uint64_t(int64_t(at) + takes);
    }
    uint64_t now() {return t += 50;}
    bool shown() {++looks; t += 500; return t >= taken() || t >= pulled;}
    bool place(uint64_t *since, uint64_t *left)
    {
        t += 500;
        if (counter == kUnknown || t >= pulled) return false;
        *since = counter == kStandsAtNought ? 0 : counter == kStandsHalfWay ? period / 2 : (t + 1000 * period - phase) % period;
        *left = period - *since;
        return true;
    }
    void nap(uint64_t until)
    {
        ++naps;
        CHECK(until > t);
        t = until + wakes;
    }
};

void refresh()
{
    uint64_t worst = 0;
    unsigned mostLooks = 0;
    for (uint64_t hz : {24, 30, 50, 60, 75, 120, 144})
        for (int64_t takes : {-180000, -20000, 0, 60000, 900000, 1700000})     // with early fetching, at the refresh, late in the vertical blank
            for (uint64_t phase = 0; phase < 1000000000ull / hz; phase += 97777) {
                FakeMonitor io;
                io.period = 1000000000ull / hz, io.phase = phase, io.takes = takes;
                Counts n{};
                CHECK(forRefresh(io, n) && io.t >= io.taken() && !n.counterStands && n.pictures == 1);
                const uint64_t late = io.t - io.taken();
                if (late > worst) worst = late;
                if (io.looks > mostLooks) mostLooks = io.looks;
                CHECK(n.second <= 1 && n.lateMost < 2100);
            }
    CHECK(worst < 400 * kUs);                                       // the old loop was up to 500 us late itself
    CHECK(mostLooks <= 20);                                         // the old loop: up to 47 looks a picture at 60 Hz, a processor busy all the while
    std::printf("  refresh: awake %llu us after the picture is shown at most, %u looks at most\n", (unsigned long long)(worst / kUs), mostLooks);

    for (auto counter : {FakeMonitor::kStandsAtNought, FakeMonitor::kStandsHalfWay, FakeMonitor::kUnknown}) {       // of no use: naps
        Counts n{};
        for (unsigned picture = 0; picture < 50; ++picture) {
            FakeMonitor io;
            io.counter = counter, io.phase = picture * 311111;
            CHECK(forRefresh(io, n) && io.t < kStart + 34 * kMs);
            if (picture) CHECK(io.t - io.taken() < 300 * kUs);      // after the first picture that is known
        }
        if (counter == FakeMonitor::kStandsHalfWay) CHECK(n.counterStands);
    }

    FakeMonitor gone;                                               // the cable is pulled, or macOS changes the mode
    gone.pulled = kStart + 3 * kMs, gone.takesNothing = true;
    Counts n{};
    CHECK(forRefresh(gone, n) && gone.t < kStart + 17 * kMs);

    FakeMonitor deaf;                                               // the controller never takes it: the log says so, as before
    deaf.takesNothing = true;
    n = {};
    CHECK(!forRefresh(deaf, n) && deaf.t >= kStart + kRefreshMost && deaf.t < kStart + kRefreshMost + kMs && !n.pictures && !n.counterStands);

    FakeMonitor sleepy;                                             // the thread runs 3 ms late: later, but no refresh is slept through
    sleepy.wakes = 3 * kMs, sleepy.phase = 4 * kMs;
    n = {};
    CHECK(forRefresh(sleepy, n) && sleepy.t < sleepy.taken() + 4 * kMs && n.lateMost >= 3000);
}

// A film: 60 pictures a second handed over 5 ms after each refresh. How much of the time is a processor busy with waiting?
void film()
{
    uint64_t busyOld = 0, busyNew = 0, all = 0;
    for (unsigned picture = 0; picture < 600; ++picture) {
        FakeMonitor io;
        io.phase = kStart - 5 * kMs - picture % 7 * 100 * kUs;
        Counts n{};
        CHECK(forRefresh(io, n) && !n.second);
        busyOld += io.taken() - kStart;                             // IODelay all the way
        busyNew += io.looks * 5 * kUs;                              // generous
        all += io.period;
    }
    std::printf("  a film at 60 a second: a processor waits %.0f %% of the time with =1, %.1f %% with =2 (modelled, not measured)\n", 100.0 * double(busyOld) / double(all),
                100.0 * double(busyNew) / double(all));
    CHECK(busyNew * 50 < busyOld);
}

}  // namespace

int main()
{
    gpu();
    refresh();
    film();
    std::puts("wait: all passed");
}
