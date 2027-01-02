// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: c++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined -I.. idle_policy.cpp -o /tmp/idle_policy && /tmp/idle_policy
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "IdlePolicy.h"
using namespace baldur_idle;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

// One core living through idles of the given lengths (us). An idle ends at its length; the timer is known only to be at `timer`.
struct Life {
    Learned learned;
    uint64_t wfi = 0, ret = 0, wrong = 0, entries = 0;
    void idle(uint64_t length, uint64_t timer, uint32_t level, bool lit = true, uint64_t limit = 500)
    {
        const Wait w = choose({level, timer, limit, lit}, kSmallUs, learned);
        uint64_t deep = 0;
        if (w == Wait::Ret) deep = length, wfi += 0;
        else if (w == Wait::WfiThenRet && length > kSmallUs.residency) deep = length - kSmallUs.residency;
        wfi += length - deep, ret += deep;
        if (deep) ++entries, wrong += deep < kSmallUs.residency;
        if (timer >= kSmallUs.residency) learned.add(length >= kSmallUs.residency);
    }
};

// The firmware as the PSCI specification has it when the system coordinates: a cluster's state is refused while its other cores are up, the chip's while
// any other is or the other cluster is not in its own. A core stays down until somebody wakes it; the boot core (0) has a timer that brings it back.
struct FakeFirmware {
    static inline std::mutex lock;
    static inline std::condition_variable changed;
    static inline uint32_t state[8], woken, chips, clusters, slow;
    static inline bool answersInvalid;
    uint32_t cpu;

    int32_t suspend(uint32_t asked) const
    {
        for (uint32_t n = slow * (cpu == 6 || cpu == 7); n; --n) __asm__ volatile("nop");        // the way into the firmware takes its time
        std::unique_lock held(lock);
        const auto down = [&](uint32_t from, uint32_t to) {
            for (uint32_t n = from; n < to; ++n)
                if (n != cpu && !state[n]) return false;
            return true;
        };
        if (asked != kSmallUs.power && answersInvalid) return -2;
        if (asked == kClusterUs.power && !(cpu < 6 ? down(0, 6) : down(6, 8))) return kPsciDenied;
        if (asked == kChipUs.power && !(down(0, 8) && (state[6] == kClusterUs.power || state[7] == kClusterUs.power))) return kPsciDenied;
        CHECK(asked == kSmallUs.power || asked == kClusterUs.power || asked == kChipUs.power);
        clusters += asked == kClusterUs.power;
        if (asked == kChipUs.power) ++chips;                                            // the boot core only: read without the lock below
        if (!cpu) return 0;
        state[cpu] = asked;
        changed.notify_all();
        changed.wait(held, [&] {return woken >> cpu & 1;});
        woken &= ~(1u << cpu);
        state[cpu] = 0;
        return 0;
    }
    bool pending() const {std::lock_guard held(lock); return woken >> cpu & 1;}
    void pause() const {std::this_thread::yield();}
    static void wake(uint32_t cores) {std::lock_guard held(lock); woken |= cores; changed.notify_all();}
    static bool allDown() {std::unique_lock held(lock); return changed.wait_for(held, std::chrono::seconds(5), [] {return std::count(state + 1, state + 8, 0u) == 0;});}
};

void descent()
{
    // who asks for what: the last of the big cluster for the cluster, the boot core for the chip once all others are on their way
    CHECK(sleepState(3, 0, 0xfe) == kSmallUs.power && sleepState(3, 0, 0xff) == kSmallUs.power);
    CHECK(sleepState(6, 0, 0x40) == kSmallUs.power && sleepState(7, 0, 0xc0) == kClusterUs.power && sleepState(6, 0, 0xfe) == kClusterUs.power);
    CHECK(sleepState(0, 0, 0xff) == kChipUs.power && sleepState(0, 0, 0xfd) == kSmallUs.power && sleepState(7, -1, 0xff) == kSmallUs.power);
    CHECK(sleepState(7, 6, 0xff) == kSmallUs.power && sleepState(6, 6, 0xff) == kChipUs.power && sleepState(2, 6, 0x3f) == kClusterUs.power);

    // eight cores as threads, many times: the two big ones race for being the last, and the chip's state must be granted every time
    for (unsigned round = 0; round < 400; ++round) {
        FakeFirmware::slow = round % 5 * 3000;
        Descent way;
        std::atomic<bool> over{false};
        std::vector<std::thread> cores;
        for (uint32_t cpu = 1; cpu < 8; ++cpu) cores.emplace_back([&, cpu] {while (!over) CHECK(!way.go(cpu, 0, FakeFirmware{cpu}));});
        const auto chip = [&] {
            const uint32_t before = FakeFirmware::chips;
            CHECK(FakeFirmware::allDown());
            // a core that is just waking up or going down again: the boot core rests lightly that time and tries again after its timer
            for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20); FakeFirmware::chips == before && std::chrono::steady_clock::now() < until;)
                (void)way.go(0, 0, FakeFirmware{0}), std::this_thread::yield();
            return FakeFirmware::chips == before + 1;
        };
        CHECK(chip());
        FakeFirmware::wake(1u << (round % 7 + 1));      // a stray interrupt: that core goes down again, and so does the chip
        CHECK(chip() && way.chip == 2 && !way.refusal);
        over = true;
        for (uint32_t cpu = 1; cpu < 8; ++cpu) FakeFirmware::wake(1u << cpu);
        for (auto &core : cores) core.join();
        CHECK(!way.asking);
        FakeFirmware::woken = 0;
    }

    // the watching core is ready before the firmware has the others: it asks again at once, until an interrupt comes
    struct Late {
        unsigned *left;
        bool rings;
        int32_t suspend(uint32_t asked) const {return asked != kChipUs.power || !*left ? 0 : (--*left, kPsciDenied);}
        bool pending() const {return rings;}
        void pause() const {}
    };
    for (const bool rings : {false, true}) {
        unsigned left = 50;
        Descent late;
        late.asking = 0xfe;
        CHECK((late.go(0, 0, Late{&left, rings}) == 0) == !rings && late.chip == !rings && late.denied == rings && left == (rings ? 49 : 0) && late.asking == 0xfe);
    }

    // a firmware that does not know the larger states: every core still rests in its own, and the boot core is told
    FakeFirmware::answersInvalid = true;
    Descent way;
    way.asking = 0x40;
    FakeFirmware::wake(1u << 7);
    CHECK(!way.go(7, 0, FakeFirmware{7}) && way.refusal == -2 && way.asking == 0x40);
    way.asking = 0xfe;
    CHECK(way.go(0, 0, FakeFirmware{0}) == -2 && !way.chip && way.asking == 0xfe);
}

// A whole test as BaldurSleep.cpp runs it: RINGS says in which sleeps the power chips' clock rings without a fault. Returns which sleeps were the deepest, as bits.
uint32_t sleeps(uint32_t count, bool deep, bool line, uint32_t rings)
{
    uint32_t deepest = 0, proofs = 0;
    for (uint32_t n = 0; n < count; ++n) {
        const TestSleep s = nextSleep(n, {deep, line, true}, proofs, deepest != 0);
        CHECK(s.retain == (n > 0) && s.line == (line && n > 1));
        CHECK(!s.deep || (s.line && s.retain && deep));                 // never without both alarms
        CHECK(s.lists == (s.deep && deepest != 0));                     // the lists never in the first of the deep ones
        deepest |= uint32_t(s.deep) << n;
        proofs = s.line && (rings >> n & 1) ? proofs + 1 : 0;
    }
    return deepest;
}

void order()
{
    CHECK(sleeps(6, true, true, ~0u) == 0b110000);                      // the lightest, retention, twice with the clock, then the deepest
    CHECK(sleeps(6, true, false, ~0u) == 0 && sleeps(6, false, true, ~0u) == 0 && sleeps(6, false, false, ~0u) == 0);
    CHECK(sleeps(8, true, true, 0b11110111) == 0b11000000);             // it did not ring in the fourth: two more that prove it
    CHECK(sleeps(8, true, true, 0b00011111) == 0b110000);               // it failed in a deep one: no other after it
    CHECK(!nextSleep(4, {true, false, true}, 9, true).deep && !nextSleep(4, {false, true, true}, 9, true).deep && nextSleep(4, {true, true, false}, 2, false).deep);
    CHECK(!nextSleep(4, {false, true, true}, 9, true).lists && !nextSleep(4, {true, true, true}, 2, false).lists);       // not granted yet: no lists
    CHECK(!nextSleep(5, {true, true, false}, 3, true).lists && nextSleep(5, {true, true, true}, 3, true).lists);         // only when asked for
    CHECK(sleeps(8, true, true, 0b11) == 0);                            // rings without the line count for nothing
}

int main()
{
    order();
    // level 0 and 1 never leave WFI
    for (uint32_t level : {0u, 1u}) CHECK(choose({level, kNever, kNever, false}, kSmallUs, {}) == Wait::Wfi);
    // a fresh core trusts its timer
    CHECK(choose({2, 560, 500, true}, kSmallUs, {}) == Wait::Ret);
    CHECK(choose({2, 559, 500, true}, kSmallUs, {}) == Wait::Wfi);
    CHECK(choose({2, 600, 500, true}, kLargeUs, {}) == Wait::Wfi);
    CHECK(choose({2, kNever, 500, true}, kLargeUs, {}) == Wait::Ret);
    // the latency limit
    CHECK(choose({3, kNever, 221, true}, kSmallUs, {}) == Wait::Wfi && choose({3, kNever, 222, true}, kSmallUs, {}) == Wait::Ret);
    CHECK(allowed(true, 10, 1000, 500, 100) == 100 && allowed(true, 1000, 1000, 500, 100) == 500 && allowed(false, 0, 1000, 500, 100) == kNever);
    CHECK(allowed(true, 10, 0, 500, 100) == 500 && allowed(true, 10, 1000, 50, 100) == 50);

    // a desktop at rest: 4 ms idles, now and then a short one
    Life rest;
    for (int n = 0; n < 1000; ++n) rest.idle(n % 10 ? 4000 : 100, 5000, 2);
    CHECK(rest.ret > rest.wfi * 50 && rest.wrong <= 100);
    // busy: interrupts every 200 us although the timer is far away. After the first few it stays out of the state
    Life busy;
    for (int n = 0; n < 1000; ++n) busy.idle(200, 10000, 2);
    CHECK(busy.entries <= 3);
    // the same, then quiet: level 2 needs a few long ones to believe it, level 3 loses no more than the first 560 us of each
    Life two = busy, three = busy;
    two.wfi = two.ret = three.wfi = three.ret = 0;
    for (int n = 0; n < 20; ++n) two.idle(20000, 50000, 2), three.idle(20000, 50000, 3);
    CHECK(two.ret >= 10 * 20000 && two.wfi >= 20000 && three.wfi <= 6 * 560);
    // a dark panel needs only half of them long
    Learned half;
    for (int n = 0; n < 100; ++n) half.add(n & 1);
    CHECK(choose({2, kNever, 500, true}, kSmallUs, half) == Wait::Wfi && choose({2, kNever, kNever, false}, kSmallUs, half) == Wait::Ret);
    // the counters stay bounded
    Learned full;
    for (int n = 0; n < 100000; ++n) full.add(true);
    CHECK(full.longs <= 1032 && full.shorts == 0);
    for (int n = 0; n < 100; ++n) full.add(false);
    CHECK(full.longs <= 7 && full.shorts > 1000 && !full.likely(false));

    // the cluster state
    CHECK(!wholeCluster(0x1f, 0x3f, kNever, 0, kClusterUs) && wholeCluster(0xff, 0x3f, kNever, 5, kClusterUs));
    CHECK(wholeCluster(0xc0, 0xc0, 10144, 1000, kClusterUs) && !wholeCluster(0xc0, 0xc0, 10143, 1000, kClusterUs));
    CHECK(!wholeCluster(0xc0, 0xc0, 999, 1000, kClusterUs) && !wholeCluster(0xc0, 0xc0, 1000, 1000, kClusterUs));

    // the power key in a system sleep: down since before, released, pressed, released
    SleepKey key;
    key.begin();
    for (int n = 0; n < 50; ++n) CHECK(!key.look(true, 10));
    CHECK(!key.look(false, 10) && !key.look(false, 10) && !key.look(true, 10) && !key.look(true, 10) && key.look(false, 10));
    key.begin();                                 // held: patience
    CHECK(!key.look(false, 3) && !key.look(true, 3) && !key.look(true, 3) && key.look(true, 3));
    // twenty looks a second: a tap of 60 ms is seen, and three seconds of holding wake without letting go
    key.begin();
    CHECK(!key.look(false, 60) && !key.look(true, 60) && key.look(false, 60));

    // with an interrupt of its own: between looks that come every 10 s a tap is long over, and one that is still down is waited for, so that its driver
    // does not take it for a press of its own
    key.begin();
    for (int n = 0; n < 100; ++n) CHECK(key.watching() && !key.look(true, 10));          // the press that made the tablet sleep
    CHECK(!key.look(false, 60) && !key.watching());
    key.rang();
    CHECK(key.watching() && key.look(false, 60));
    key.begin();
    key.rang(), key.rang();
    CHECK(!key.look(true, 60) && key.watching() && key.look(false, 60));
    key.begin(), key.rang();
    int patience = 0;
    while (!key.look(true, 60)) CHECK(++patience < 60);
    CHECK(patience > 50);

    // when it wakes by itself: as asked; a key that cannot be read, or not any more, never leaves it asleep
    CHECK(sleepLimit(120, true, 0, 200) == 120 && sleepLimit(0, true, 200, 200) == 0 && sleepLimit(0, true, 201, 200) == 1);
    CHECK(sleepLimit(0, false, 0, 200) == 60 && sleepLimit(30, false, 0, 200) == 30 && sleepLimit(600, false, 0, 200) == 60);
    // The alarm: in time for the hypervisor's watchdog as long as it runs, rare without it, and always there for the limit.
    for (const bool watched : {true, false}) for (const uint32_t limit : {0u, 1u, 18u, 60u, 1800u, 7200u}) {
        uint32_t slept = 0, rang = 0;
        while (limit ? slept < limit : slept < 20000) {
            const uint32_t in = alarmIn(limit, slept, watched);
            CHECK(in && (!watched || in + kReserve < 30) && (!limit || slept + in <= limit));
            slept += in, ++rang;
        }
        CHECK(!limit || slept == limit);
        if (limit == 1800) CHECK(rang == (watched ? 225 : 3));
        if (limit == 18) CHECK(rang == (watched ? 3 : 1));
    }
    CHECK(alarmIn(18, 8, false) == 10 && alarmIn(60, 61, false) == 1 && alarmIn(60, 60, true) == 1);
    CHECK(alarmIn(sleepLimit(7200, false, 0, 200), 0, false) == 60);                        // a key that cannot be read: not ten minutes
    // For as long as asked only with the audio DSP at rest and no cover to watch; under its minute otherwise. One that only proves the clock is short.
    CHECK(sleepMost(1800, false, true, false) == 1800 && !sleepMost(0, false, true, false));
    CHECK(sleepMost(1800, false, false, false) == 45 && sleepMost(0, false, false, false) == 45 && sleepMost(0, false, true, true) == 45);
    CHECK(sleepMost(30, false, false, true) == 30 && sleepMost(0, true, false, true) == kProvingSeconds && sleepMost(10, true, true, false) == 10);
    CHECK(kProvingSeconds > 2 * 8 && kUnserved < 55);
    {   // macOS's own sleeps after a start, as the log of 1 January has them: short until the real one, which is the fifth
        const TestWishes all = {true, true, true};
        uint32_t proofs = 0, tries = 0, real = 0;
        bool granted = false, sent = false;
        for (uint32_t n = 1; n <= 6; ++n) {
            const bool deep = proofs >= kProofs, lists = deep && granted, proving = stillProving(all, proofs, granted, sent, tries);
            CHECK(sleepMost(1800, proving, true, false) == (n < 5 ? kProvingSeconds : 1800));
            if (!proving && !real) real = n;
            tries += proving, ++proofs, sent = sent || lists, granted = granted || deep;
        }
        CHECK(real == 5 && tries == 4);
        for (proofs = 0, tries = 0; stillProving(all, proofs, false, false, tries);) ++tries;      // its clock never rings: no night of 18 s sleeps
        CHECK(tries == kMostProving);
        CHECK(!stillProving({false, true, true}, 0, false, false, 0) && !stillProving({true, false, true}, 0, false, false, 0));     // nothing to prove
        CHECK(!stillProving({true, true, false}, 2, true, false, 3) && stillProving(all, 2, true, false, 3));                  // without lists it is done earlier
    }

    // the interrupt distributor: never the cores' own word, never the kernel's calls (1004 and up)
    CHECK(lineWords(0x037a041f) == 32 && lineWords(0x1e) == 31 && lineWords(0) == 0 && lineWords(0xffffffff) == 0);
    CHECK(!deviceLines(0, ~0u) && deviceLines(1, 0x80000001) == 0x80000001 && deviceLines(31, ~0u) == 0xfff && !deviceLines(32, ~0u));
    descent();
    std::puts("idle policy: all right");
}
