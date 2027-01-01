// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include "../GpuSubmitBudget.h"

int main()
{
    baldur_gpu_budget::Budget budget;
    assert(budget.admits(20, 20));
    assert(budget.admits(21, 20));
    assert(!budget.admits(22, 20));
    assert(!budget.admits(52, 20));

    // A timed-out waiter must be able to submit work needed by the ring.
    budget.onTimeout(52);
    assert(budget.admits(52, 20));
    assert(budget.admits(52, 51));
    assert(!budget.admits(54, 52));

    // Wraparound preserves the backlog; an inconsistent sample is ignored.
    assert(!budget.admits(0, UINT32_MAX - 1));
    assert(budget.admits(0, UINT32_MAX));
    assert(budget.admits(100, 101));
    budget.onTimeout(UINT32_MAX);
    assert(budget.admits(1, UINT32_MAX - 1));
    assert(!budget.admits(2, 0));
}
