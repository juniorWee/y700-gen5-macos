// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of LastClocks.h: what runs is named, what stands is not, nothing is written, nothing outside the block is read.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include "LastClocks.h"
#include "SleepKept.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_last_clocks;

struct Chip {
    std::map<uint32_t, uint32_t> r;
    uint32_t references = 0;
    uint32_t tcsr(uint32_t at) const { CHECK(at >= 0x44 && at <= 0x5c && (at & 7) == 4); return references >> (at - 0x44) / 8 & 1; }
    uint32_t gcc(uint32_t at) const { CHECK(at + 4 <= baldur_kept::kGccBytes && !(at & 3)); const auto i = r.find(at); return i == r.end() ? 0 : i->second; }
};
static std::string all(const Seen &seen, unsigned bytes)
{
    std::string out;
    char text[64];
    for (unsigned from = 0; row(seen, from, text, bytes); out += text) CHECK(std::strlen(text) < bytes);
    return out;
}
int main()
{
    Chip chip;
    Seen seen;
    for (unsigned n = 1; n < kCount; ++n) CHECK(kBranches[n] > kBranches[n - 1]);       // each once
    for (const uint32_t at : kBranches) chip.r[at] = kStands;
    note(chip, seen);
    CHECK(seen.taken && all(seen, 64).empty() && !seen.domains && !seen.plls && !seen.references);
    chip.r[0x71004] = 1, chip.r[kBranches[0]] = 1, chip.r[kBranches[kCount - 1]] = 0x22, chip.r[0x6c000] = kDomainOn, chip.r[0x50018] = kDomainOn, chip.r[0] = kPllActive, chip.r[0x9000] = kStands, chip.references = 6;
    note(chip, seen);
    char want[64];
    std::snprintf(want, sizeof want, " %x 71004 %x", kBranches[0], kBranches[kCount - 1]);
    CHECK(all(seen, 64) == want && all(seen, 12) == want && seen.domains == 0x22 && seen.plls == 1 && seen.references == 6);
    for (const uint32_t at : kBranches) chip.r[at] = 0;
    note(chip, seen);
    unsigned words = 0;
    for (const char c : all(seen, 60)) words += c == ' ';
    CHECK(words == kCount);
    std::printf("what runs at the last moment: good\n");
}
