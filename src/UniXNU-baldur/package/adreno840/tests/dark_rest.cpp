// SPDX-License-Identifier: BSD-2-Clause-Patent
// DarkRest.h: no job ever runs while nobody asks for memory, whoever comes first. Step by step, and with real threads against each other.
//   xcrun clang++ -std=c++20 -Wall -Wextra package/adreno840/tests/dark_rest.cpp -o /tmp/rest && /tmp/rest
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include "../DarkRest.h"

#define CHECK(ok) do { if (!(ok)) { std::printf("FAILED line %d: %s\n", __LINE__, #ok); std::exit(1); } } while (0)

struct Chip {
    std::mutex m;
    std::atomic<bool> memory{true}, refuses{false};
    std::atomic<uint32_t> given{0}, done{0}, told{0}, votes{0};
    void lock() { m.lock(); }
    void unlock() { m.unlock(); }
    bool busy() { return given.load() != done.load(); }
    bool away() { if (refuses) return false; ++votes; memory = false; return true; }
    bool back() { if (refuses) return false; ++votes; memory = true; return true; }
    void tell() { ++told; }
};
using baldur_dark_rest::Rest;

static void steps()
{
    Chip chip;
    Rest rest;
    CHECK(!rest.rests());
    CHECK(rest.rest(chip) && rest.rests() && !chip.memory);
    CHECK(rest.rest(chip) && rest.rests() && chip.votes == 1);      // asked twice: as before
    rest.comes(chip);                                               // a job: memory first, and the clock thread hears of it once
    CHECK(chip.memory && !rest.rests() && chip.told == 1 && rest.woken() == 1);
    CHECK(!rest.rest(chip) && chip.memory);                         // on its way
    ++chip.given;
    rest.given();
    CHECK(!rest.rest(chip) && chip.memory && !rest.rests());        // in the ring
    rest.comes(chip), ++chip.given, rest.given();                   // more jobs cost nothing
    CHECK(chip.told == 1 && chip.votes == 2);
    chip.done = 2;
    CHECK(rest.rest(chip) && !chip.memory);
    CHECK(rest.wake(chip) && chip.memory && !rest.rests());         // light
    CHECK(rest.wake(chip) && chip.votes == 4);                      // and nothing twice

    chip.refuses = true;                                            // its controller does not answer
    CHECK(!rest.rest(chip) && !rest.rests() && chip.memory);
    chip.refuses = false;
    CHECK(rest.rest(chip));
    chip.refuses = true;
    rest.comes(chip), ++chip.given, rest.given();
    CHECK(rest.rests() && chip.told == 2);                          // the clock thread is told and tries itself
    CHECK(!rest.wake(chip) && rest.rests());
    chip.refuses = false;
    CHECK(rest.wake(chip) && chip.memory);
}

static void threads()
{
    Chip chip;
    Rest rest;
    std::atomic<bool> end{false};
    std::atomic<uint32_t> starved{0}, rested{0};
    std::thread clock([&] {
        while (!end) {
            if (rest.rest(chip)) ++rested;
            for (volatile int i = 0; i < 40; i = i + 1) {}
        }
    });
    std::thread gpu([&] {                                           // works through the ring: at no job may the memory be away
        while (!end || chip.busy())
            if (chip.busy()) { if (!chip.memory) ++starved; ++chip.done; }
    });
    for (uint32_t i = 0; i < 1500000; ++i) {
        rest.comes(chip);
        ++chip.given;
        rest.given();
        for (volatile uint32_t k = 0; k < i % 97; k = k + 1) {}
    }
    end = true;
    clock.join(), gpu.join();
    std::printf("dark rest: %u rests, %u woken by a job, %u jobs without memory\n", rested.load(), rest.woken(), starved.load());
    CHECK(!starved && rested > 1000 && rest.woken() > 1000);
}

int main()
{
    steps();
    threads();
    std::puts("dark rest: ok");
}
