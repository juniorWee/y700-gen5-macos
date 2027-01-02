// SPDX-License-Identifier: BSD-2-Clause-Patent
// How an idle core waits: plain WFI, or the SM8850's retention state. Nothing here touches hardware (tests/idle_policy.cpp).
// All times are in one unit, whatever it is; the driver uses ticks of the 19.2 MHz counter.
#pragma once
#include <stdint.h>

namespace baldur_idle {

constexpr uint64_t kNever = UINT64_MAX;

// One state as Android's device tree describes it (hwinfo/live.dts, cpu-idle-states and domain-idle-states).
struct State {
    uint32_t power;                       // PSCI power_state
    uint64_t entry, exit, residency;      // the residency is where the state starts to save anything
    uint64_t latency() const { return entry + exit; }
};
constexpr State kSmallUs{0x00000004, 93, 129, 560}, kLargeUs{0x00000004, 172, 130, 686}, kClusterUs{0x01000054, 2150, 1983, 9144},
    kChipUs{0x0200c354, 2800, 4400, 10150};

enum class Wait : uint8_t { Wfi, WfiThenRet, Ret };

// What the last idles of this core were like, when its timer alone would have allowed the state. Old ones fade by an eighth each time,
// as in Linux's TEO governor, so about ten idles decide.
struct Learned {
    uint32_t longs = 0, shorts = 0;
    void add(bool wasLong)
    {
        longs -= longs >> 3;
        shorts -= shorts >> 3;
        (wasLong ? longs : shorts) += 128;
    }
    bool likely(bool strict) const { return strict ? longs >= 2 * shorts : longs >= shorts; }
};

struct Ask {
    uint32_t level;       // baldur-cpuidle: below 2 always WFI
    uint64_t untilTimer;  // this core's own next timer; kNever if none
    uint64_t allowed;     // the longest wake-up that is all right now
    bool lit;             // the panel
};

inline Wait choose(const Ask &a, const State &ret, const Learned &learned)
{
    if (a.level < 2 || ret.latency() > a.allowed || a.untilTimer < ret.residency) return Wait::Wfi;
    if (learned.likely(a.level == 2 && a.lit)) return Wait::Ret;
    // The last ones were short, this one may not be: wait shallow for as long as the state needs to pay, then go down. Costs at most twice
    // what knowing the future would.
    return a.level >= 3 && a.untilTimer >= 2 * ret.residency ? Wait::WfiThenRet : Wait::Wfi;
}

// The longest wake-up allowed: none is too long on a dark panel; a finger on the glass wants it short.
inline uint64_t allowed(bool lit, uint64_t sinceTouch, uint64_t touchHold, uint64_t litLimit, uint64_t touchLimit)
{
    if (!lit) return kNever;
    return sinceTouch < touchHold && touchLimit < litLimit ? touchLimit : litLimit;
}

// Level 4. The last core of a cluster asks for the cluster's state instead of its own when no core of it has a timer before that pays.
inline bool wholeCluster(uint32_t waiting, uint32_t all, uint64_t earliestTimer, uint64_t now, const State &cluster)
{
    return (waiting & all) == all && earliestTimer > now && (earliestTimer == kNever || earliestTimer - now >= cluster.residency);
}

// The power key while the system sleeps. It may still be down from before; a press then counts once it is over, so that the key driver does
// not see it, or after `patience` looks.
class SleepKey {
    bool armed = false;
    uint32_t held = 0;

public:
    void begin() { armed = false, held = 0; }
    void rang() { armed = true, held += !held; }        // its own interrupt: it was pressed, even if it is up again by now
    bool watching() const { return !armed || held; }    // look often: it has not been seen up yet, or it is down
    bool look(bool down, uint32_t patience)     // true: wake up
    {
        if (!armed) {
            armed = !down;
            return false;
        }
        if (down) return ++held >= patience;
        return held != 0;
    }
};

// A system sleep down to the chip's own deepest state (baldur-sleep-deep). The system coordinates it: each core asks for its own state, the last of a
// cluster for the cluster's, and the last of all for the chip's. That one is the boot core, the only one with a timer to come back by.
constexpr uint32_t kSmallCores = 0x3f, kLargeCores = 0xc0;
constexpr int32_t kPsciDenied = -3;             // a core below is not down (yet)

// ASKING: the cores that are down or on their way, this one included.
inline uint32_t sleepState(uint32_t cpu, int boot, uint32_t asking)
{
    if (boot < 0) return kSmallUs.power;
    const uint32_t cluster = 1u << cpu & kSmallCores ? kSmallCores : kLargeCores;
    if (int(cpu) == boot) return (asking & 0xff) == 0xff ? kChipUs.power : kSmallUs.power;
    return !(cluster >> boot & 1) && (asking & cluster) == cluster ? kClusterUs.power : kSmallUs.power;
}

struct Descent {
    uint32_t asking = 0;
    uint32_t chip = 0, denied = 0;              // how often the chip's state was granted; how often it or the cluster's was not
    int32_t refusal = 0;                        // the last other answer

    // Firmware: suspend(state) returns when an interrupt is pending or with an error; pending(); pause() some microseconds. The answer is that of the
    // last call; not 0: the core has not slept.
    template <typename Firmware> int32_t go(uint32_t cpu, int boot, const Firmware &firmware)
    {
        const uint32_t bit = 1u << cpu;
        // One core only sees the set become full, so one only asks for the larger state.
        const uint32_t state = sleepState(cpu, boot, __atomic_or_fetch(&asking, bit, __ATOMIC_SEQ_CST));
        int32_t answer = firmware.suspend(state);
        // A core below has said that it goes, but the firmware does not have it yet. It is not asked again later: nothing wakes it. For the watching core later is
        // its next alarm: refused once and not asking again, it kept the block awake for 5.4 of 14 seconds (sleep16, sleep 6).
        for (unsigned n = 0; answer == kPsciDenied && state != kSmallUs.power && n < 1000 && !firmware.pending(); ++n) {
            firmware.pause();
            answer = firmware.suspend(state);
        }
        if (!answer && state == kChipUs.power) (void)__atomic_add_fetch(&chip, 1, __ATOMIC_RELAXED);
        if (answer == kPsciDenied) (void)__atomic_add_fetch(&denied, 1, __ATOMIC_RELAXED);
        else if (answer) __atomic_store_n(&refusal, answer, __ATOMIC_RELAXED);
        if (answer && state == kClusterUs.power) answer = firmware.suspend(kSmallUs.power);
        (void)__atomic_and_fetch(&asking, ~bit, __ATOMIC_SEQ_CST);
        return answer;
    }
};

// Sleep N since the start, from 0 on, in a test and in daily use: what is new comes alone. Waking from the deepest state has never been tried when it comes, so it comes last and has two
// alarms, the core's timer and the power chips' clock. PROOFS: how many of the lighter sleeps before it, without a gap, that clock ended without a fault.
// The controller's own lists (SleepLists.h) come once the chip has GRANTED the deepest state in a sleep before.
struct TestSleep { bool retain, deep, line, lists; };
struct TestWishes { bool deep, line, lists; };
constexpr uint32_t kProofs = 2;
inline TestSleep nextSleep(uint32_t n, const TestWishes &wanted, uint32_t proofs, bool granted)
{
    const bool deep = wanted.deep && wanted.line && proofs >= kProofs;
    return {n > 0, deep, wanted.line && n > 1, deep && wanted.lists && granted};
}

// A sleep that macOS begins by itself goes the same way: two in retention, one in the deepest state, one in which the controller shows that it sends its lists, and only then the real one. Until
// then it is a proof as well and kept as short: at 30 minutes each, the first two hours of a night after every start were no deep sleep. A tablet that cannot prove it does not go on trying: after
// kMostProving it sleeps as long as it may, in what it has.
constexpr uint32_t kMostProving = 8;
inline bool stillProving(const TestWishes &wanted, uint32_t proofs, bool granted, bool listsSent, uint32_t tries)
{
    return wanted.deep && wanted.line && tries < kMostProving && (proofs < kProofs || !granted || (wanted.lists && !listsSent));
}

// How long the system may sleep before it wakes by itself, in seconds; 0: for ever. A key that cannot be read must not leave it asleep: then a
// minute at most, and at once when the key stopped answering on the way.
inline uint32_t atMost(uint32_t asked, uint32_t most) { return most && (!asked || asked > most) ? most : asked; }
inline uint32_t sleepLimit(uint32_t asked, bool key, uint32_t unread, uint32_t tooManyUnread)
{
    return atMost(asked, !key ? 60 : unread > tooManyUnread ? 1 : 0);
}

// The alarm of the power chips' clock, in seconds from now. WATCHED: the hypervisor's watchdog runs, and somebody has to serve it before it barks after 30 s. In the
// chip's deepest state it is off, and then every alarm only brings the whole chip up, for about 34 ms each: 213 times in the half hour of 1 January 2027. So one in
// ten minutes is left, should the last one get lost, and the one at the LIMIT. SLEPT: seconds so far.
constexpr uint32_t kWatchedAlarm = 8, kFreeAlarm = 600;
constexpr uint32_t kReserve = 2;                 // the core's own timer comes so much later, and only if the alarm did not
inline uint32_t alarmIn(uint32_t limit, uint64_t slept, bool watched)
{
    const uint32_t every = watched ? kWatchedAlarm : kFreeAlarm;
    return !limit || limit > slept + every ? every : limit > slept ? uint32_t(limit - slept) : 1;
}

// The same, known before it begins. PROVING: a sleep whose only purpose is that the alarm clock rings, on the way to the deepest state: two of its
// rounds of 8 s are enough. QUIET: the audio DSP waits for nothing (baldur_sensors_rest); it crashes when nobody answers it for about a minute.
// COVER: the magnet of the cover is only read awake.
constexpr uint32_t kProvingSeconds = 18, kUnserved = 45;
inline uint32_t sleepMost(uint32_t asked, bool proving, bool quiet, bool cover)
{
    return atMost(asked, proving ? kProvingSeconds : !quiet || cover ? kUnserved : 0);
}

// The interrupt distributor's enable words. Word 0 are the cores' own; 1004 and up stand for the kernel's calls between cores (ArmCpu's
// armcpu-spi-ipi, not used here) and are never touched.
constexpr uint32_t kLineWords = 32;
inline uint32_t lineWords(uint32_t typer) { return typer == UINT32_MAX || !(typer & 0x1f) ? 0 : (typer & 0x1f) + 1; }
inline uint32_t deviceLines(uint32_t word, uint32_t enabled) { return !word || word >= kLineWords ? 0 : word == 31 ? enabled & 0xfff : enabled; }

}  // namespace baldur_idle
