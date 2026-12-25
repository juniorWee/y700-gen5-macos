// SPDX-License-Identifier: BSD-2-Clause-Patent
// The highest clock the temperatures allow the GPU, with the boot argument iceland-gpu-thermal=2 (IcelandGpuPower.cpp; without it the older rule there,
// which is keyed to the battery from 40.5 C). Pure logic without a kernel call: tests/gpu_thermal.cpp runs exactly this.
//
// The chip protects itself by its own sensors; the battery comes last, as the only reading we have of the case and the cells.
//   GPU, the hottest of its 11 sensors. Android's trip is 105 C (live.dts gpuss-0..10: tj_cfg, one level down every 12 ms), the reset 125 C. Here, looked
//     at every 100 ms: from 95 C one level down every 200 ms while it does not fall, to 646 MHz at the least; from 100 C two levels a look, to the lowest;
//     at 105 C the lowest at once. Under 90 C one level up a second. Measured at 1200 MHz and 90 % busy or more: 81 C at most (battery up to 38 C).
//   Memory (the same controller's sensor 11): Android's trip is 100 C, so it counts as 5 C more on the GPU's scale.
//   CPU: its clocks and the chip's firmware look after it (BaldurCpuFreq.cpp: 93, 100, 104 C; the firmware holds 105 C). The GPU gives way only when that
//     is not enough: 104 C for half a second, one level, to 902 MHz at the least; 110 C, 646 MHz at once (Android's emergency trip is 112 C).
//   Battery: from 45 C 1050 MHz, 46.5 C 902, 48 C 646, 50 C the lowest; each is left 1 C lower. 45 C is where macOS is told "heavy" and 51 C "trapping"
//     (BaldurThermalLevel.cpp), 45 C the usual limit for charging lithium cells. live.dts has no battery trip that means anything (125 C placeholders).
//     Without a reading: 902 MHz.
// What Android does on this tablet for the hand on the back is stricter: it reads a board sensor (quiet-therm) we have no driver for, and gives the GPU
// 902 MHz from 44 C, 646 from 46, 539 from 48, 222 from 50; in game mode 58 to 62 C (joonhoekim/tb323fu-linux, baldur-skin-thermal.dtsi, from the vendor's
// thermal-engine files). This rule is meant for a tablet on a desk. The idea of a loop on the junction with a band below the trip is A830Dcvs.h's (MIT)
// and UniXNU-iceland's icegpu_thermal; the code is ours.
#pragma once
#include <stdint.h>

namespace baldur_thermal {

constexpr int32_t kNone = -1000;                         // no reading; temperatures are tenths of a degree
constexpr uint64_t kLookMs = 100, kDownMs = 200, kUpMs = 1000;
constexpr int32_t kUp = 900, kSoft = 950, kHard = 1000, kTrip = 1050, kMemoryExtra = 50;
constexpr int32_t kCpuUp = 1000, kCpuHot = 1040, kCpuTrip = 1100;
constexpr unsigned kCpuLooks = 5;
constexpr int32_t kBatteryBack = 10;

struct Rows {uint32_t top, high, mid, low, least;};      // of the clock table: the highest allowed, 1050, 902 and 646 MHz, the lowest allowed
struct Seen {uint64_t ms; int32_t gpu, memory, cpu, battery;};
struct Stage {int32_t from; uint32_t Rows::*row;};
constexpr Stage kBattery[] = {{450, &Rows::high}, {465, &Rows::mid}, {480, &Rows::low}, {500, &Rows::least}};
constexpr unsigned kStages = sizeof kBattery / sizeof *kBattery, kSaveStage = 3;

constexpr bool known(int32_t t) { return t > -400; }
constexpr uint32_t less(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint32_t down(uint32_t row, uint32_t by, uint32_t least)      // never up
{
    return row <= least ? row : row - least > by ? row - by : least;
}

struct Cap {
    uint32_t chip = 0;                                   // what the chip's sensors allow; 0 before the first look
    unsigned stage = 0, cpuLooks = 0;
    int32_t before = kNone;
    uint64_t changedMs = 0;
    bool saveMemory = false;                             // so hot that the memory's bandwidth is to go down too
    const char *why = "nothing";

    uint32_t look(const Seen &s, const Rows &r)
    {
        if (!chip) chip = r.top, changedMs = s.ms;
        const uint32_t guard = battery(s.battery, r);
        const int32_t memory = known(s.memory) ? s.memory + kMemoryExtra : kNone;
        int32_t die = known(s.gpu) ? s.gpu : kNone;
        const bool byMemory = memory > die;
        if (byMemory) die = memory;
        const bool blind = die == kNone && !known(s.cpu);
        if (die == kNone && !blind) die = s.cpu;         // the same piece of silicon, and the hotter part of it

        const uint32_t was = chip, now = less(chip, guard);   // a step down starts at the clock in force
        const char *reason = byMemory ? "memory" : "GPU";
        if (blind) chip = less(chip, r.low), reason = "no sensor";
        else if (die >= kTrip) chip = less(chip, r.least);
        else if (die >= kHard) chip = down(now, 2, r.least);
        else if (die >= kSoft && die >= before && s.ms - changedMs >= kDownMs) chip = down(now, 1, r.low);

        cpuLooks = s.cpu >= kCpuHot ? cpuLooks + 1 : 0;
        if (s.cpu >= kCpuTrip && chip > r.low) chip = r.low, reason = "CPU";
        else if (cpuLooks >= kCpuLooks) {
            cpuLooks = 0;
            if (const uint32_t lower = down(less(chip, guard), 1, r.mid); lower < chip) chip = lower, reason = "CPU";
        }
        if (!blind && chip == was && die < kUp && s.cpu < kCpuUp && chip < r.top && s.ms - changedMs >= kUpMs) ++chip;
        if (chip > r.top) chip = r.top;
        if (chip != was) changedMs = s.ms;
        if (chip < was) chipWhy = reason;
        before = die;

        saveMemory = die >= kHard || stage >= kSaveStage;
        const uint32_t cap = less(chip, guard);
        why = cap >= r.top ? "nothing" : chip <= guard ? chipWhy : known(s.battery) ? "battery" : "battery not read";
        return cap;
    }

private:
    const char *chipWhy = "nothing";

    uint32_t battery(int32_t t, const Rows &r)
    {
        if (known(t)) {
            while (stage < kStages && t >= kBattery[stage].from) ++stage;
            while (stage && t < kBattery[stage - 1].from - kBatteryBack) --stage;
        }
        const uint32_t row = stage ? r.*kBattery[stage - 1].row : r.top;
        return known(t) ? row : less(row, r.mid);
    }
};

}  // namespace baldur_thermal
