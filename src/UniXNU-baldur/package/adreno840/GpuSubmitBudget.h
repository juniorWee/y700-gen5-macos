// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef BALDUR_GPU_SUBMIT_BUDGET_H
#define BALDUR_GPU_SUBMIT_BUDGET_H

#include <stdint.h>

namespace baldur_gpu_budget {

// Count only work already on the shared hardware ring. A short CPU-side
// delay may let WindowServer submit before more application work goes in.
// Jobs already on the ring keep their order.
class Budget {
    static constexpr uint32_t kMaxPending = 2;
    bool bypass_ = false;
    uint32_t resumeFence_ = 0;

public:
    static constexpr unsigned kMaxWaitUs = 8000;

    bool admits(uint32_t submitted, uint32_t completed)
    {
        const uint32_t pending = submitted - completed;
        // A wrapped fence delta is valid, but a completion ahead of the
        // sampled submission is not a usable backlog measurement.
        if (pending > UINT32_MAX / 2) return true;
        if (bypass_ && completed - resumeFence_ <= UINT32_MAX / 2) bypass_ = false;
        return bypass_ || pending < kMaxPending;
    }

    // A pending job can depend on work that has yet to be submitted.
    // Resume normal submission while the work that caused the timeout is
    // pending. New work can arrive without letting the entire ring go idle.
    void onTimeout(uint32_t submitted) {
        resumeFence_ = submitted;
        bypass_ = true;
    }
};

} // namespace baldur_gpu_budget
#endif
