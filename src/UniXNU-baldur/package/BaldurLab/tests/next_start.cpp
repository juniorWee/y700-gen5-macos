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
    std::puts("all passed");
}
