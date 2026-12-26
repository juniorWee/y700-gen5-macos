// SPDX-License-Identifier: BSD-2-Clause-Patent
// The charge current of a warm battery: what Android's user space asks of the battery manager in the SOCCP and macOS so far does not. Pure logic
// without a kernel call, so that the host tests run exactly this; BaldurBattery.cpp sends the messages and brings the answers.
//
// Who does what on this tablet:
//   - Stopping at a hot or cold battery is the SOCCP's own doing. Android's qti_battery_charger.ko holds no battery temperature threshold and tells
//     the SOCCP none; macOS attaches to the same running firmware and never restarts it. Nothing here touches that.
//   - Lowering the current step by step is done by Android's thermal-engine with the cooling device of that module ("qcom,thermal-mitigation" in
//     the device tree, 20 steps from 12.4 A to 0.5 A): message 0x31 {0, 10, microampere}. The temperatures are in files we do not have.
//
// So the rows below are what Android was seen to do: 38 of its kernel logs (logs/*.kmsg, the first minute after a start) hold "Lenovo Thermal
// limit fcc_ua" lines next to the temperatures. Two sets of steps show up, one lower than the other. The lower one is taken, by the battery's
// temperature, as macOS does not read the board's (which is 1 to 5 C higher there): 8 A seen from 29.5 C on, 6 A from 30.9, 4 A from 33.7, 3 A from
// 34.7 to 38.3; at 40.7 C, the warmest of all, the higher set's 6 A. Above that nothing is known, so from 41 C on the table's smallest step
// counts: whatever Android asks for there, it cannot be less. With Android's own files (docs/baldur-platform.md) the rows can be made exact.
//
// The only values this can send are steps of Android's table, never 0 (which would end the charger's contract), never more than Android's first
// step or than the firmware's own maximum (property 11). The input stays as it is: the cable goes on carrying the tablet.
#pragma once
#include "BaldurCharge.h"

namespace baldur_charge_heat {

using baldur_charge::Request;

constexpr uint32_t kIdLimit = 10, kIdMaximum = 11;      // microampere, both
constexpr int32_t kUnknown = -1000 /* as baldur_platform_battery_temp_deci says it */, kFirstMa = 12400, kLastMa = 500, kCoolerBy = 20;
constexpr uint64_t kRetryMs = 30000, kLookMs = 60000;
constexpr unsigned kTries = 3;

struct Row {int32_t deci, ma;};                         // from this battery temperature (tenths of a degree) at most this current
constexpr Row kRows[] = {{290, 8000}, {305, 6000}, {335, 4000}, {345, 3000}, {410, kLastMa}};
constexpr int kCount = sizeof kRows / sizeof *kRows;

// The row that counts, -1: none. A row is left 2 C below the temperature that brought it. An unknown temperature is a hot one.
constexpr int rowFor(int before, int32_t deci)
{
    if (deci == kUnknown) return kCount - 1;
    int row = -1;
    for (int n = 0; n < kCount; ++n)
        if (deci >= kRows[n].deci - (n <= before ? kCoolerBy : 0)) row = n;
    return row;
}

enum class Event : uint8_t {None, Surveyed, NotHere, Changed, Applied, Failed};

struct Keeper {
    int32_t maximum = -1, now = -1;                     // what the firmware said last, mA
    int row = -1;
    int32_t deci = kUnknown;
    bool surveyed = false, unsupported = false, wrote = false;

    enum Step : uint8_t {Idle, AskMaximum, AskLimit, Set, Check, Look};
    Step step = Idle;
    int32_t goal = 0;
    unsigned refused = 0;
    uint64_t notBeforeMs = 0, lookedMs = 0;

    bool busy() const { return step != Idle; }
    void restart()                                      // the channel is new: what was under way is void
    {
        step = Idle;
        surveyed = false;
        now = -1;
    }
    void reading(int32_t temperature)
    {
        deci = temperature;
        row = rowFor(row, temperature);
    }
    int32_t ceiling() const { return maximum < kFirstMa ? maximum : kFirstMa; }
    int32_t want() const { return row >= 0 && kRows[row].ma < ceiling() ? kRows[row].ma : ceiling(); }
    // The firmware may round, but neither above the step nor to something much smaller.
    static bool same(int32_t is, int32_t wanted) { return is <= wanted + 50 && is >= wanted - wanted / 10; }

    static Request set(int32_t ma) { return {baldur_charge::kOpSet, {0, kIdLimit, uint32_t(ma) * 1000u}}; }

    // The next message, or false. It stays the same until answered() is called.
    bool next(uint64_t ms, bool mayWrite, Request *out)
    {
        if (unsupported) return false;
        if (!busy()) {
            if (ms < notBeforeMs) return false;
            if (!surveyed) step = AskMaximum;
            else if (mayWrite && !same(now, want())) step = Set, goal = want();
            else if (ms - lookedMs >= kLookMs) step = Look;
            else return false;
        }
        switch (step) {
        case AskMaximum: *out = {baldur_charge::kOpGet, {0, kIdMaximum, 0}}; return true;
        case Set: wrote = true; *out = set(goal); return true;
        default: *out = {baldur_charge::kOpGet, {0, kIdLimit, 0}}; return true;
        }
    }

    // The firmware's answer to the message next() gave; ok false: refused or no answer in time.
    Event answered(bool ok, int32_t value, uint64_t ms)
    {
        const Step s = step;
        const int32_t ma = value / 1000, was = now;
        step = Idle;
        if (s == Idle) return Event::None;
        if (s == AskMaximum || s == AskLimit) {
            // A maximum below the smallest step is no maximum: then nothing is ever written.
            if (!ok || (s == AskMaximum && ma < kLastMa)) {
                notBeforeMs = ms + kRetryMs;
                if (++refused < kTries) return Event::None;
                unsupported = true;
                return Event::NotHere;
            }
            if (s == AskMaximum) {
                maximum = ma;
                step = AskLimit;
                return Event::None;
            }
            refused = 0;
            now = ma;
            lookedMs = ms;
            surveyed = true;
            return Event::Surveyed;
        }
        if (!ok) {
            notBeforeMs = ms + kRetryMs;                // for ever: neither a hot nor a cool battery is to keep the wrong current
            if (s == Look) return Event::None;
            now = -1;
            return Event::Failed;
        }
        if (s == Set) {
            step = Check;
            return Event::None;
        }
        now = ma;
        lookedMs = ms;
        if (s == Look) return now == was ? Event::None : Event::Changed;
        if (same(now, goal)) return Event::Applied;
        notBeforeMs = ms + kRetryMs;
        return Event::Failed;
    }

    // Before macOS goes: Android's first step again, which Android sets at each of its own starts.
    bool mustUndo() const { return wrote && !same(now, ceiling()); }
    Request undo() const { return set(ceiling()); }
};

}  // namespace baldur_charge_heat
