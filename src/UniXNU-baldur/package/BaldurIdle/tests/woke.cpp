// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of Woke.h.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "Woke.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_idle;

static size_t scn(char *out, size_t size, const char *format, ...)      // as the kernel's: what it has written, not what it wanted to
{
    va_list a;
    va_start(a, format);
    const int n = std::vsnprintf(out, size, format, a);
    va_end(a);
    return size ? size_t(n) < size ? size_t(n) : size - 1 : 0;
}

int main()
{
    static uint32_t counts[kLines];
    char text[200];
    CHECK(wokeText(text, sizeof text, counts, 0, scn) == 18 && !std::strcmp(text, "counting for 0 ms;"));
    counts[27] = 500, counts[3] = 20, counts[1023] = 1, counts[0] = 7;
    const size_t n = wokeText(text, sizeof text, counts, 1234, scn);
    CHECK(!std::strcmp(text, "counting for 1234 ms; 0:7 3:20 27:500 1023:1") && n == std::strlen(text));
    CHECK(wokeText(text, sizeof text, counts, 1234, scn) == n);         // looking changes nothing

    for (uint32_t &c : counts) c = UINT32_MAX;
    for (size_t size : {60, 61, 77, 200}) {                             // too little room: whole lines only, and it ends inside
        std::memset(text, '#', sizeof text);
        const size_t used = wokeText(text, size, counts, 9, scn);
        CHECK(used < size && std::strlen(text) == used && !std::strcmp(text + used - 10, "4294967295") && (size == sizeof text || text[size] == '#'));
    }

    std::memset(counts, 0, sizeof counts);
    static WokeSince since;
    uint32_t times;
    since.look(counts);
    CHECK(since.busiest(times) == kLines);
    counts[27] = 5, counts[8] = 50;
    since.look(counts);
    CHECK(since.busiest(times) == 8 && times == 50 && since.busiest(times) == 27 && times == 5 && since.busiest(times) == kLines);
    counts[27] = 9;
    since.look(counts);
    CHECK(since.busiest(times) == 27 && times == 4 && since.busiest(times) == kLines);
    std::puts("woke: ok");
    return 0;
}
