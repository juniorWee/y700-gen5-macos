// SPDX-License-Identifier: BSD-2-Clause-Patent
// The charge limit: what is asked of the battery manager in the SOCCP, in which order, and when it is given up. Pure logic without a kernel
// call, so that the host tests run exactly this; BaldurBattery.cpp sends the messages and brings the answers.
//
// The firmware keeps the limit by itself: it stops at the end threshold and charges again at the start threshold, 5 % below. So a macOS that
// hangs with a limit set leaves a tablet that charges between 75 and 80 %, never one that runs empty on the cable.
//
// These are the only messages that set anything, and the only values they can carry:
//   0x48 {1, end, end - start}   "charge control limit": end 55..100 %, always 5 % apart. The range is the one of Android's own driver here.
//   0x31 {0, 24, 0 or 1}         "charge control enable", what Android's charge_control_en writes.
// No voltage, no current, no temperature, no "input suspend" and no "charging enabled" switch: with those the battery could run empty on a cable.
//
// Facts: Android's qti_battery_charger.ko of this tablet (opcodes, property numbers, layouts), Linux drivers/power/supply/qcom_battmgr.c (the
// first word of 0x48 is "enable"; Android's module leaves it 0 and uses property 24 instead) and joonhoekim/tb323fu-linux, where the Linux form
// works on this tablet: a held battery still reads "charging" with less than 300 mA, and charging can stall below the limit until the limit has
// once been below the charge.
#pragma once
#include <stdint.h>

namespace baldur_charge {

constexpr int32_t kLowest = 55, kHighest = 100, kBand = 5, kIdleMa = 300;
constexpr uint32_t kOpGet = 0x30, kOpSet = 0x31, kOpLimit = 0x48, kIdEnable = 24, kIdStart = 25, kIdEnd = 26;
constexpr uint64_t kRetryMs = 30000, kStallMs = 180000, kNudgeEveryMs = 1800000, kNudgeMs = 4000;
constexpr unsigned kTries = 3;

struct Request {uint32_t opcode, word[3];};             // after the owner and the message type
struct Reading {
    int32_t percent = -1, status = 0, currentMa = 0;    // status as Linux's; current: positive while the battery takes charge
    bool external = false;
};

constexpr bool valid(uint32_t percent) { return !percent || (percent >= uint32_t(kLowest) && percent <= uint32_t(kHighest)); }

// The two messages that undo everything, in the order that is right even if only the first arrives.
constexpr Request kRaise = {kOpLimit, {1, uint32_t(kHighest), uint32_t(kBand)}}, kDisable = {kOpSet, {0, kIdEnable, 0}};

enum class Event : uint8_t {None, Surveyed, NoLimitHere, Applied, Normal, Failed, GivenUp, Nudged, Paused, Resumed};

struct Limiter {
    // What the firmware said last.
    int32_t enabled = -1, start = -1, end = -1;
    // What it was told: -1 not known, 0 normal charging, else the limit.
    int32_t told = -1;
    bool surveyed = false, unsupported = false, wrote = false, setting = false;
    // Wishes.
    int32_t asked = 0;                                  // 0 or 55..100
    int32_t fallback = 0;                               // the boot argument's, while nobody asks
    int32_t holdAt = 0;                                 // the charge to rest at; 0: not asked for
    bool holdWanted = false;
    // Safety.
    bool paused = false;
    uint64_t starvingMs = 0, nudgedMs = 0, notBeforeMs = 0;
    int32_t failedFor = -1;
    unsigned failures = 0, surveys = 0;
    Reading now;

    // ---- the running sequence: each step goes out when the one before was answered ----
    enum Step : uint8_t {AskEnable, AskStart, AskEnd, SetEnd, SetLow, Pause, Enable, Raise, Disable};
    enum Purpose : uint8_t {Nothing, Survey, Apply, Undo, Nudge};
    Step steps[10] = {};
    uint8_t count = 0, at = 0;
    Purpose purpose = Nothing;
    int32_t goal = 0;
    uint64_t pauseUntilMs = 0;

    bool busy() const { return at < count; }
    void add(Step s) { if (count < sizeof steps / sizeof *steps) steps[count++] = s; }
    void begin(Purpose p, int32_t g) { purpose = p; goal = g; count = at = 0; pauseUntilMs = 0; }

    // The channel is new: nothing is known, a sequence that was under way is void.
    void restart()
    {
        begin(Nothing, 0);
        surveyed = setting = false;
        told = -1;
    }

    int32_t wish() const                                // 0: none
    {
        const int32_t limit = asked ? asked : fallback;
        int32_t w = limit > 0 && limit < kHighest ? limit : 0;
        if (holdWanted && holdAt && (!w || holdAt < w)) w = holdAt;
        return w;
    }
    int32_t want() const                                // what the firmware is to be told
    {
        if (paused) return 0;
        const int32_t w = wish();
        return w == failedFor && failures >= kTries ? 0 : w;    // given up: normal charging
    }
    void hold(bool on)
    {
        if (on == holdWanted) return;
        holdWanted = on;
        holdAt = 0;
        paused = false;
        settleHold();
    }
    void settleHold()                                   // at 100 % the limit is 99, or the firmware would go on topping up
    {
        if (holdWanted && !holdAt && now.percent >= 0) holdAt = now.percent < kLowest ? kLowest : now.percent > 99 ? 99 : now.percent;
    }

    // The next message, or false. It stays the same until answered() is called.
    bool next(uint64_t ms, bool mayWrite, Request *out)
    {
        if (unsupported) return false;
        if (!busy()) plan(ms, mayWrite);
        if (!busy()) return false;
        switch (steps[at]) {
        case AskEnable: *out = {kOpGet, {0, kIdEnable, 0}}; return true;
        case AskStart: *out = {kOpGet, {0, kIdStart, 0}}; return true;
        case AskEnd: *out = {kOpGet, {0, kIdEnd, 0}}; return true;
        case SetEnd: wrote = true; *out = {kOpLimit, {1, uint32_t(goal), uint32_t(kBand)}}; return true;
        case SetLow: wrote = true; *out = {kOpLimit, {1, uint32_t(kLowest), uint32_t(kBand)}}; return true;
        case Enable: wrote = true; *out = {kOpSet, {0, kIdEnable, 1}}; return true;
        case Raise: *out = kRaise; return true;
        case Disable: *out = kDisable; return true;
        case Pause:
            if (!pauseUntilMs) pauseUntilMs = ms + kNudgeMs;
            if (ms < pauseUntilMs) return false;
            pauseUntilMs = 0;
            ++at;
            return next(ms, mayWrite, out);
        }
        return false;
    }

    void plan(uint64_t ms, bool mayWrite)
    {
        if (!surveyed) {
            if (ms < notBeforeMs) return;
            begin(Survey, 0);
            add(AskEnable), add(AskStart), add(AskEnd);
            return;
        }
        if (!mayWrite || ms < notBeforeMs) return;
        const int32_t w = want();
        if (w == told) return;
        if (w) {
            begin(Apply, w);
            add(SetEnd), add(AskEnable), add(AskStart), add(AskEnd);
        } else {
            begin(Undo, 0);
            add(Raise), add(Disable), add(AskEnable), add(AskEnd);
        }
    }

    // The firmware's answer to the message next() gave; ok false: refused or no answer in time.
    Event answered(bool ok, int32_t value, uint64_t ms)
    {
        if (!busy()) return Event::None;
        const Step s = steps[at++];
        if (ok) {
            if (s == AskEnable) enabled = value;
            if (s == AskStart) start = value;
            if (s == AskEnd) end = value;
        }
        if (purpose == Survey) {
            if (!ok) {                                  // three times: this firmware has no charge limit
                begin(Nothing, 0);
                notBeforeMs = ms + 5000;
                if (++surveys < kTries) return Event::None;
                unsupported = true;
                return Event::NoLimitHere;
            }
            if (busy()) return Event::None;
            begin(Nothing, 0);
            surveys = 0;
            surveyed = true;
            // Normal charging needs no message; a limit nobody here has asked for is left over from a system that stopped without a word.
            told = enabled ? (end >= kHighest ? 0 : -1) : 0;
            return Event::Surveyed;
        }
        // Refused on the way: read-backs that fail count too, a limit that cannot be checked is not left standing.
        if (!ok && purpose != Undo) return failed(ms);
        // The Linux form alone may not set the flag that Android's driver sets: then that is done as well, once.
        if (purpose == Apply && s == AskEnable && !enabled && !setting) {
            setting = true;
            at = count = 0;
            add(Enable), add(AskEnable), add(AskStart), add(AskEnd);
            return Event::None;
        }
        if (busy()) return Event::None;
        const Purpose p = purpose;
        begin(Nothing, goal);
        setting = false;
        if (p == Undo) {
            if (!enabled || end >= kHighest) {
                told = 0;
                return Event::Normal;
            }
            told = -1;
            notBeforeMs = ms + kRetryMs;                // for ever: normal charging is what must be reached
            return Event::Failed;
        }
        if (enabled == 1 && end == goal) {
            told = goal;
            failures = 0;
            failedFor = -1;
            return p == Nudge ? Event::Nudged : Event::Applied;
        }
        return failed(ms);
    }
    Event failed(uint64_t ms)
    {
        const int32_t g = goal;
        begin(Nothing, 0);
        setting = false;
        told = -1;                                      // whatever arrived: want() == 0 from here on leads to Undo
        failures = failedFor == g ? failures + 1 : 1;
        failedFor = g;
        if (failures < kTries) {
            notBeforeMs = ms + kRetryMs;
            return Event::Failed;
        }
        if (asked == g) asked = 0;
        hold(false);
        return Event::GivenUp;
    }

    // A complete set of readings. Finds the two cases in which the limit would be in the battery's way.
    Event reading(const Reading &r, uint64_t ms)
    {
        now = r;
        settleHold();
        if (paused) {
            const int32_t w = wish();
            if (r.external && w > 0 && r.percent < w - kBand) return Event::None;
            paused = false;                             // charged so far, or unplugged: the limit counts again
            starvingMs = 0;
            return Event::Resumed;
        }
        // Below the start threshold on a cable it has to charge. If it does not for three minutes: once in half an hour the limit is moved below
        // the charge and back, which starts this firmware's charger again; otherwise the limit is lifted until the charge has recovered.
        const bool starving = told > 0 && r.external && r.percent < told - kBand && (r.status == 3 || r.currentMa < 0);
        if (!starving || busy()) {
            starvingMs = 0;
            return Event::None;
        }
        if (!starvingMs) starvingMs = ms ? ms : 1;
        if (ms - starvingMs < kStallMs) return Event::None;
        starvingMs = 0;
        if (r.status == 3 && r.percent > kLowest + 1 && (!nudgedMs || ms - nudgedMs >= kNudgeEveryMs)) {
            nudgedMs = ms;
            begin(Nudge, told);
            add(SetLow), add(Pause), add(SetEnd), add(AskEnable), add(AskEnd);
            return Event::None;
        }
        paused = true;
        return Event::Paused;
    }

    // The cable carries the tablet and the battery rests at the limit. The status says "charging" here as well, so the current decides.
    bool held() const
    {
        return told > 0 && now.external && now.percent >= told - kBand && (now.status != 1 || now.currentMa <= kIdleMa);
    }
    // Before macOS goes: is there anything to undo?
    bool mustUndo() const { return wrote && (told != 0 || busy()); }
};

// ---- readings that macOS wants and the firmware does not always give ----

// A charger's contract from the voltage measured at the tablet, which is up to 8 % lower: 4.7 V is a 5 V charger.
constexpr int32_t nominalMv(int32_t mv)
{
    const int32_t contracts[] = {5000, 9000, 12000, 15000, 20000};
    for (int32_t n : contracts)
        if (mv >= n * 92 / 100 && mv <= n * 106 / 100) return n;
    return mv;
}
// Minutes from one charge to another at this current, 1 or more; -1: no sensible answer.
constexpr int32_t minutesFor(int32_t fromMah, int32_t toMah, int32_t ma)
{
    if (ma <= 0) return -1;
    if (toMah <= fromMah) return 1;
    const int64_t m = (int64_t(toMah - fromMah) * 60 + ma / 2) / ma;
    return m < 1 ? 1 : m < 100 * 60 ? int32_t(m) : -1;
}

}  // namespace baldur_charge
