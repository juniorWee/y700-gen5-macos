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
constexpr State kSmallUs{0x00000004, 93, 129, 560}, kLargeUs{0x00000004, 172, 130, 686}, kClusterUs{0x01000054, 2150, 1983, 9144};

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

// How long the system may sleep before it wakes by itself, in seconds; 0: for ever. A key that cannot be read must not leave it asleep: then a
// minute at most, and at once when the key stopped answering on the way.
inline uint32_t sleepLimit(uint32_t asked, bool key, uint32_t unread, uint32_t tooManyUnread)
{
    const uint32_t most = !key ? 60 : unread > tooManyUnread ? 1 : 0;
    return most && (!asked || asked > most) ? most : asked;
}

// The interrupt distributor's enable words. Word 0 are the cores' own; 1004 and up stand for the kernel's calls between cores (ArmCpu's
// armcpu-spi-ipi, not used here) and are never touched.
constexpr uint32_t kLineWords = 32;
inline uint32_t lineWords(uint32_t typer) { return typer == UINT32_MAX || !(typer & 0x1f) ? 0 : (typer & 0x1f) + 1; }
inline uint32_t deviceLines(uint32_t word, uint32_t enabled) { return !word || word >= kLineWords ? 0 : word == 31 ? enabled & 0xfff : enabled; }

}  // namespace baldur_idle
