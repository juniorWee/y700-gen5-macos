// SPDX-License-Identifier: BSD-2-Clause-Patent
// Requests that the last core takes back itself before it goes, one after the other, each answered by the power controller before the next, and gives again in
// the opposite order when it is back. The controller's own two lists (SleepLists.h) are for what the last core lives on: the memory and the way to it.
//
// Why both: Android asks for no level of the main supply, the memories' or the crystal and not for the system's second way to the memory while this tablet still
// runs in the dark, and its lists hold about ten small bus requests. Which request goes which way: kMayGo in SleepLists.h.
//
// Only the last core comes here, all others stopped and no driver's request under way: SleepLists.h's fill() has just looked. It uses a slot for the running state
// and leaves it empty. The requests are not remembered as anybody's (qcom_rpmh_passing_request), because they stand again before anybody asks.
#pragma once
#include <stdint.h>
#include "QcomRpmh.h"

namespace baldur_steps {

constexpr uint32_t kSlotsAt = 0xd00, kSlot = 2;                         // qcom,tcs-offset; the last of the three for the running state
constexpr uint32_t kIssuedAndDone = 1u << 8 | 1u << 16;                 // a command's status
constexpr unsigned kMost = 48, kWaits = 2000, kAgain = 3;               // waits of 10 us each
struct Step {uint32_t address, asleep, awake;};
struct Steps {Step all[kMost]; unsigned count, down, silent;};          // down: how many were asked for, the last one maybe without an answer; silent: no answer on the way up

// Rsc: rd(offset), wr(offset, value) from the begin of the drv's registers. pause(): 10 us.
template <typename Rsc, typename Pause> bool ask(const Rsc &rsc, uint32_t address, uint32_t value, Pause pause)
{
    const QcomRscLayout l = qcom_rsc_layout(rsc.rd(0));
    const uint32_t slot = kSlotsAt + l.tcs_stride * kSlot;
    if (!(rsc.rd(slot + l.status) & 1)) return false;                   // the one before never ended: it must not be written over
    QcomRpmhWrite writes[16];
    const auto apply = [&](unsigned count) { for (unsigned i = 0; i < count; ++i) rsc.wr(kSlotsAt + writes[i].offset, writes[i].value); };
    rsc.wr(kSlotsAt, rsc.rd(kSlotsAt) & ~(1u << kSlot));                // its interrupt: looked at instead
    apply(qcom_rpmh_passing_request(&l, kSlot, &address, &value, 1, writes, 16));
    for (unsigned n = 0; n < kWaits; ++n) {
        pause();
        const uint32_t status = rsc.rd(slot + l.cmd_status);
        if (!(rsc.rd(slot + l.status) & 1) || status == ~0u || (status & kIssuedAndDone) != kIssuedAndDone) continue;
        apply(qcom_rpmh_finish(&l, kSlot, writes, 16));
        return true;
    }
    return false;
}

// Everything stands again, or the controller did not say so (silent). Three times each, because nobody could go on without them.
template <typename Rsc, typename Pause> bool up(const Rsc &rsc, Steps &s, Pause pause)
{
    s.silent = 0;
    for (; s.down; --s.down) {
        const Step &step = s.all[s.down - 1];
        bool good = false;
        for (unsigned n = 0; n < kAgain && !good; ++n) good = ask(rsc, step.address, step.awake, pause);
        s.silent += !good;
    }
    return !s.silent;
}

// false: one was not answered, and all of them stand again.
template <typename Rsc, typename Pause> bool down(const Rsc &rsc, Steps &s, Pause pause)
{
    for (s.down = 0; s.down < s.count;) {
        const Step &step = s.all[s.down++];
        if (ask(rsc, step.address, step.asleep, pause)) continue;
        (void)up(rsc, s, pause);
        return false;
    }
    return true;
}

}  // namespace baldur_steps
