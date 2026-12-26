// SPDX-License-Identifier: BSD-2-Clause-Patent
// iceland-gpu-floor against the real table: clang++ -std=c++20 -Wall -Wextra package/adreno840/tests/gpu_floor.cpp (scripts/run-host-tests.sh gpu_floor)
#include "../GpuFloor.h"
#include "../IcelandHfi.c"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

#define CHECK(x) do {if (!(x)) {std::printf("gpu_floor.cpp:%d: %s\n", __LINE__, #x); std::exit(1);}} while (0)

int main()
{
    using baldur_floor::choose;
    constexpr uint32_t top = IHF_GPU_LEVELS - 1;
    const auto is = [&](bool given, uint32_t asked, uint32_t mhz, bool refused, uint32_t rows = top) {
        const auto f = choose(given, asked, ihf_gpu_levels, rows);
        return f.mhz == mhz && f.refused == refused;
    };
    CHECK(is(false, 0, 902, false) && is(false, 726, 902, false));                      // no word: as ever
    unsigned rows = 0;
    for (uint32_t mhz = 0; mhz <= 3000; ++mhz) {                                        // exactly the table's clocks, each as itself
        bool in = false;
        for (uint32_t row = 1; row <= top; ++row) in |= ihf_gpu_levels[row].khz == mhz * 1000;
        CHECK(is(true, mhz, in ? mhz : 902, !in));
        rows += in;
    }
    CHECK(rows == top && is(true, 726, 726, false) && is(true, 902, 902, false));
    for (uint32_t bad : {0u, 1u, 12u, 700u, 725u, 727u, 1201u, 726000u, 726000000u, 4294967u, 4295693u, 0x80000000u, 0xffffffffu}) CHECK(is(true, bad, 902, true));
    CHECK(is(true, 1200, 902, true, top - 1) && is(true, 726, 726, false, 12));         // a chip whose table ends earlier
    std::puts("gpu_floor: all passed");
}
