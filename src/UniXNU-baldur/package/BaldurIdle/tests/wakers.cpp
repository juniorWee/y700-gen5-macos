// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of Wakers.h, eight threads at once included.
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "Wakers.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_idle;

static size_t scn(char *out, size_t size, const char *format, ...)
{
    va_list a;
    va_start(a, format);
    const int n = std::vsnprintf(out, size, format, a);
    va_end(a);
    return size ? size_t(n) < size ? size_t(n) : size - 1 : 0;
}
template <unsigned Rows> static std::string all(const Wakers<Rows> &w, size_t size = 100000)
{
    std::vector<char> b(size + 8, '#');
    const size_t n = w.text(b.data(), size, [](uint32_t kind, uint64_t key) { return kind == kThread ? 0 : 0xf000 + key; }, scn);
    CHECK(n == std::strlen(b.data()) && n < size && b[size] == '#');
    return b.data();
}

int main()
{
    static Wakers<64> w;
    unsigned asked = 0;
    const auto name = [&asked](const char *text) { return [text, &asked](char *out, size_t size) { ++asked, std::snprintf(out, size, "%s", text); }; };
    CHECK(all(w) == "0 without a row\n");
    for (unsigned n = 0; n < 3; ++n) w.add(kThread, 7, name("kernel_task/net"));
    w.add(kTimerCall, 7, name("timer"));                            // the same key in another kind is another one
    w.add(kDriverTimer, 9, name(std::string(200, 'x').c_str()));     // too long a name: cut, and it ends
    CHECK(asked == 3);
    const std::string t = all(w);
    CHECK(t.find("\nt 3 kernel_task/net\n") != t.npos && t.find("\nc 1 timer +f007\n") != t.npos && t.find("\nd 1 " + std::string(119, 'x') + " +f009\n") != t.npos);
    CHECK(all(w, 150) == "0 without a row\n");                       // no room for a line: none, not half of one

    // A stack of three frames: the places in it, and never a look outside of it, wherever the frames point.
    alignas(16) uintptr_t stack[64] = {};
    const uintptr_t low = uintptr_t(stack), high = low + sizeof stack;
    const auto frame = [&](unsigned at, uintptr_t next, uintptr_t back) { stack[at] = next, stack[at + 1] = back; return low + at * sizeof(uintptr_t); };
    uintptr_t pc[6];
    const uintptr_t last = frame(4, frame(20, frame(62, 0, 0x33), 0x22), 0x11);
    CHECK(places(low, high, last, pc, 6) == 3 && pc[0] == 0x11 && pc[1] == 0x22 && pc[2] == 0x33);
    CHECK(places(low, high, last, pc, 2) == 2);
    CHECK(places(low, high, 0, pc, 6) == 0 && places(low, high, high, pc, 6) == 0 && places(low, high, high - 8, pc, 6) == 0 && places(low, high, last + 8, pc, 6) == 0);
    frame(20, high + 160, 0x22);                                    // on to another stack: ends
    CHECK(places(low, high, last, pc, 6) == 2);
    frame(20, last, 0x22);                                          // round and round: ends
    CHECK(places(low, high, last, pc, 6) == 2);
    frame(4, 0, 0);                                                 // nothing yet
    CHECK(places(low, high, last, pc, 6) == 0);

    static Wakers<5> small;                                         // full: the ones it knows go on, the others are counted together
    for (uint64_t k = 1; k <= 8; ++k) small.add(kThread, k, name("a"));
    for (uint64_t k = 1; k <= 8; ++k) small.add(kThread, k, name("a"));
    const std::string s = all(small);
    CHECK(s.rfind("6 without a row\n", 0) == 0 && size_t(std::count(s.begin(), s.end(), '\n')) == 6 && s.find(" 1 a") == s.npos);

    static Wakers<128> many;                                        // eight at once: nothing lost, nobody twice
    std::vector<std::thread> crowd;
    for (unsigned c = 0; c < 8; ++c)
        crowd.emplace_back([] {
            for (unsigned n = 0; n < 100000; ++n) many.add(n % 3, 1 + n % 40, [](char *out, size_t size) { std::snprintf(out, size, "x"); });
        });
    for (std::thread &c : crowd) c.join();
    unsigned rows = 0;
    uint64_t times = 0;
    for (const Waker &r : many.row) rows += r.key != 0, times += r.times;
    CHECK(rows == 120 && times == 800000 && !many.lost);
    std::puts("wakers: ok");
    return 0;
}
