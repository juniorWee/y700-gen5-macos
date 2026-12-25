// SPDX-License-Identifier: BSD-2-Clause-Patent
// xcrun clang++ -std=c++20 -O1 -fsanitize=address,undefined -Wall -Wextra package/adreno840/tests/gpu_thermal.cpp -o /tmp/gpu_thermal && /tmp/gpu_thermal
// iceland-gpu-thermal=2: what each temperature does to the highest clock, and the loop against a simple model of the chip.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include "../GpuThermal.h"
#define CHECK(x) do { if (!(x)) std::printf("FAILED line %d: %s\n", __LINE__, #x), std::exit(1); } while (0)
using namespace baldur_thermal;

namespace {

// This tablet's table (IcelandHfi.c), rows 5 to 18 allowed as on the boot line.
constexpr uint32_t kMHz[] = {0, 160, 191, 222, 282, 342, 382, 422, 461, 500, 578, 646, 726, 826, 902, 1000, 1050, 1100, 1200};
constexpr Rows kRows = {18, 16, 14, 11, 5};

struct Bench {
    Cap cap;
    Seen s = {1000, 700, 700, 850, 330};
    uint32_t row = 0;
    uint32_t looks(unsigned n = 1) { while (n--) s.ms += kLookMs, row = cap.look(s, kRows); return row; }
};

void batteryIsTheLastGuard()
{
    // Rounds 85 to 96: at these temperatures the older rule had come down to 902, 826 and 500 MHz.
    for (const Seen &hot : {Seen{0, 742, 700, 930, 411}, Seen{0, 789, 700, 899, 431}, Seen{0, 659, 700, 709, 441}, Seen{0, 623, 700, 682, 445},
                            Seen{0, 824, 700, 946, 367}, Seen{0, 828, 700, 954, 401}, Seen{0, 710, 700, 1009, 321}}) {
        Bench b;
        b.s = hot, b.s.ms = 1000;
        CHECK(b.looks(600) == 18 && !strcmp(b.cap.why, "nothing") && !b.cap.saveMemory);
    }
    Bench b;
    const struct {int32_t at; uint32_t row;} way[] = {{449, 18}, {450, 16}, {464, 16}, {465, 14}, {479, 14}, {480, 11}, {499, 11}, {500, 5}, {560, 5},
                                                      {490, 5}, {489, 11}, {470, 11}, {469, 14}, {455, 14}, {454, 16}, {440, 16}, {439, 18}};
    for (const auto &step : way) {
        b.s.battery = step.at;
        CHECK(b.looks(3) == step.row && b.cap.saveMemory == (b.row <= 11));
        CHECK(b.row == 18 || !strcmp(b.cap.why, "battery"));
    }
    b.s.battery = 520;                                   // straight there, not level by level
    CHECK(b.looks() == 5);
    b.s.battery = 330;
    CHECK(b.looks() == 18);
    b.s.battery = kNone;                                 // the battery's channel is gone: 902 MHz until it is back
    CHECK(b.looks(20) == 14 && !strcmp(b.cap.why, "battery not read"));
    b.s.battery = 330;
    CHECK(b.looks() == 18);
    b.s.battery = 485;
    CHECK(b.looks() == 11);
    b.s.battery = kNone;                                 // lost while it was hot: no higher than before
    CHECK(b.looks(20) == 11);
}

void gpuSteps()
{
    Bench b;
    b.s.gpu = 949;
    CHECK(b.looks(50) == 18);
    b.s.gpu = 950;                                       // steady at 95 C: a level every 200 ms, not below 646 MHz
    CHECK(b.looks() == 17 && b.looks() == 17 && b.looks() == 16 && b.looks(2) == 15 && !strcmp(b.cap.why, "GPU"));
    CHECK(b.looks(100) == 11);
    b.s.gpu = 930;                                       // between: held
    CHECK(b.looks(100) == 11);
    b.s.gpu = 899;                                       // one level a second
    CHECK(b.looks() == 12 && b.looks(9) == 12 && b.looks() == 13 && b.looks(50) == 18 && b.looks(50) == 18);
    b.s.gpu = 990, b.looks();                            // already falling: held although above 95 C
    const uint32_t held = b.row;
    for (int32_t t = 985; t >= 950; t -= 5) {
        b.s.gpu = t;
        CHECK(b.looks() == held);
    }

    Bench c;
    c.s.gpu = 1000;
    CHECK(c.looks() == 16 && c.looks() == 14 && c.cap.saveMemory && c.looks(20) == 5);
    Bench d;
    d.s.gpu = 1050;                                      // Android's trip: the lowest at once
    CHECK(d.looks() == 5 && d.cap.saveMemory);
    d.s.gpu = 700;
    CHECK(d.looks(9) == 5 && d.looks(1) == 6 && d.looks(120) == 18);

    Bench e;                                             // a step starts at the clock in force, not above it
    e.s.battery = 470;
    CHECK(e.looks(5) == 14);
    e.s.gpu = 960;
    CHECK(e.looks() == 13);
}

void memoryCpuAndBlind()
{
    Bench b;
    b.s.memory = 899;
    CHECK(b.looks(20) == 18);
    b.s.memory = 900;                                    // its trip is 100 C, so 90 C is what 95 C is for the GPU
    CHECK(b.looks() == 17 && !strcmp(b.cap.why, "memory"));
    b.s.memory = 1000;
    CHECK(b.looks() == 5);

    Bench c;
    c.s.cpu = 1045;
    CHECK(c.looks(4) == 18);
    c.s.cpu = 1000;                                      // peaks of the start: nothing (104.3 C is the highest ever logged)
    CHECK(c.looks() == 18);
    c.s.cpu = 1045;
    CHECK(c.looks(5) == 17 && !strcmp(c.cap.why, "CPU") && c.looks(200) == 14);
    c.s.cpu = 1010;                                      // not cool enough to go up again
    CHECK(c.looks(50) == 14);
    c.s.cpu = 990;
    CHECK(c.looks(50) > 14);
    c.s.cpu = 1100;
    CHECK(c.looks() == 11);
    c.cap.chip = 8, c.s.cpu = 1045;                      // never up because of the CPU
    CHECK(c.looks(50) == 8);

    Bench d;
    d.s.gpu = d.s.memory = kNone;                        // no GPU sensor: the CPU's stands in, as in the older rule
    CHECK(d.looks(20) == 18);
    d.s.cpu = 960;
    CHECK(d.looks() == 17);
    d.s.cpu = kNone;
    CHECK(d.looks(100) == 11 && !strcmp(d.cap.why, "no sensor"));
    d.s.gpu = 600;
    CHECK(d.looks(100) == 18);
}

void anyInput()
{
    std::mt19937 random(7);
    const auto t = [&](int from, int to) { return random() % 12 ? from + int32_t(random() % unsigned(to - from)) : kNone; };
    for (int run = 0; run < 400; ++run) {
        Rows r;
        r.least = 1 + random() % 6;
        r.top = r.least + random() % (19 - r.least);
        const auto within = [&](uint32_t row) { return row > r.top ? r.top : row < r.least ? r.least : row; };
        r.high = within(16), r.mid = within(14), r.low = within(11);
        Cap cap;
        uint64_t ms = random();
        uint32_t before = r.top;
        for (int i = 0; i < 2000; ++i) {
            const Seen s = {ms += 90 + random() % 60, t(300, 1300), t(300, 1100), t(300, 1200), t(100, 560)};
            const uint32_t row = cap.look(s, r);
            CHECK(row >= r.least && row <= r.top);
            if (s.gpu >= kTrip || s.battery >= 500) CHECK(row == r.least);
            if (s.battery >= 480) CHECK(row <= r.low);
            if (s.battery >= 465 || !known(s.battery)) CHECK(row <= r.mid);
            if (s.battery >= 450) CHECK(row <= r.high);
            if (s.gpu >= kHard) CHECK(row == r.least || row < before);
            before = row;
        }
    }
}

// A full load for 20 minutes against a chip whose hottest spot follows its power within 0.4 s, 45 C above the case at 1200 MHz (round 96: 81 C with the
// battery at 37 C), with sensors that jitter. The case is given: the model says nothing about how warm the tablet gets.
void modelOfTheChip()
{
    for (const int32_t box : {370, 440, 500, 560, 620}) {
        std::mt19937 random(3);
        Bench b;
        double die = box / 10.0 + 20, most = 0, clock = 0;
        unsigned changes = 0;
        b.s.battery = 440, b.s.memory = 700, b.s.cpu = 940;
        uint32_t row = 18;
        for (int look = 0; look < 12000; ++look) {
            const double heat = 45 * std::pow(kMHz[row] / 1200.0, 2.2);
            die += (box / 10.0 + heat - die) * (1 - std::exp(-0.1 / 0.4));
            b.s.gpu = int32_t(die * 10) + int32_t(random() % 9) - 4;
            const uint32_t next = b.looks();
            changes += next != row, row = next;
            if (die > most) most = die;
            clock += kMHz[row];
        }
        clock /= 12000;
        std::printf("  case %.0f C: %.0f MHz on average, chip %.1f C at most, %u changes in 20 min\n", box / 10.0, clock, most, changes);
        CHECK(most < 100);
        CHECK(box > 440 ? clock > 900 : clock == 1200);
    }
}

}  // namespace

int main()
{
    batteryIsTheLastGuard();
    gpuSteps();
    memoryCpuAndBlind();
    anyInput();
    modelOfTheChip();
    std::puts("gpu_thermal: all passed");
}
