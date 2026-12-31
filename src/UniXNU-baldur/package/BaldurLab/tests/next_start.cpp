// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: c++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined -I.. next_start.cpp -o next_start && ./next_start
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "NextStart.h"
using namespace baldur_next;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main()
{
    CHECK(!wanted(0, ""));                                                      // the day image: a restart shows the menu
    CHECK(wanted(300, "") && wanted(120, ""));                                  // a test comes back to Android
    CHECK(wanted(0, "android") && wanted(300, "android"));
    CHECK(!wanted(0, "menu") && !wanted(300, "menu"));                          // R4: the counter, not the word
    for (const char *other : {"macos", "Android", "androi", "androids", "1", " android"}) CHECK(!wanted(0, other) && wanted(300, other));
    CHECK(!std::memcmp(&kAndroid, "UNXDROID", 8) && kPlace % 8 == 0 && kPage + kInPage == kPlace && kInPage + 8 <= kPageBytes);
    alignas(64) uint64_t line[8];
    std::memset(line, 0x5a, sizeof line);
    line[0] = 0x54524154534e5855ull;                                            // the counter in front of it stays as it is
    CHECK(ask(line + (kPlace & 63) / 8));
    for (unsigned i = 0; i < 8; ++i) CHECK(line[i] == (i == 0 ? 0x54524154534e5855ull : i == 2 ? kAndroid : 0x5a5a5a5a5a5a5a5aull));
    CHECK(forget(line + 2) && line[2] == 0 && line[0] == 0x54524154534e5855ull && line[3] == 0x5a5a5a5a5a5a5a5aull);
    line[2] = 7;                                                                // not ours: it stays
    CHECK(forget(line + 2) && line[2] == 7);
    struct Chip {
        uint8_t reg[256] = {};
        int writes = 0, failAt = -1;
        bool mute = false, deaf = false;
        bool read(uint8_t at, uint8_t *v) { *v = reg[at]; return !mute; }
        bool write(uint8_t at, uint8_t v)
        {
            CHECK(at == kMarkAt || at == kMarkAt + 1);
            if (writes++ == failAt) return false;
            if (!deaf) reg[at] = v;
            return true;
        }
        bool marked() const { return reg[kMarkAt] == 0x44 && reg[kMarkAt + 1] == 0xbb; }
    };
    Chip c;
    CHECK(setMark(c, false) == Mark::Done && !c.writes);                        // nothing there, nothing to do
    CHECK(setMark(c, true) == Mark::Done && c.marked() && c.writes == 2);
    CHECK(setMark(c, true) == Mark::Done && c.writes == 2);                     // no needless writes
    CHECK(setMark(c, false) == Mark::Done && !c.reg[kMarkAt] && !c.reg[kMarkAt + 1]);
    for (bool android : {true, false}) for (int at : {0, 1}) {                  // cut short after either write: no mark, and the next try repairs it
        Chip half;
        if (!android) CHECK(setMark(half, true) == Mark::Done);
        half.writes = 0, half.failAt = at;
        CHECK(setMark(half, android) == Mark::Failed && half.marked() == (!android && at == 0));
        half.failAt = -1;
        CHECK(setMark(half, android) == Mark::Done && half.marked() == android);
    }
    for (int at : {0, 1}) {
        Chip other;
        other.reg[kMarkAt + at] = 9;
        CHECK(setMark(other, true) == Mark::Taken && setMark(other, false) == Mark::Taken && !other.writes);
    }
    Chip mute, deaf;
    mute.mute = deaf.deaf = true;
    CHECK(setMark(mute, true) == Mark::Failed && !mute.writes && setMark(deaf, true) == Mark::Failed);
    std::puts("all passed");
}
