// SPDX-License-Identifier: BSD-2-Clause-Patent
// SleepKept.h: what a chip lost is named, and nothing is read whose clock stands or whose domain is off.
#include "../SleepKept.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
using namespace baldur_kept;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

struct Chip {
    mutable std::map<uint64_t, uint32_t> r;
    uint32_t at(uint64_t where) const { if (!r.count(where)) r[where] = uint32_t(where * 2654435761u) & ~kStands; return r[where]; }
    uint32_t gcc(uint32_t offset) const { CHECK(offset < kGccBytes); return at(kGcc + offset); }
    mutable unsigned written = 0;
    void gcc(uint32_t offset, uint32_t value) const { CHECK(offset < kGccBytes); ++written, r[kGcc + offset] = value; }
    uint32_t gpuCc(uint32_t offset) const { CHECK(!(gcc(kGpuAhb) & kStands)); return at(kGpuCc + offset); }
    uint32_t rd(unsigned n, uint32_t offset) const
    {
        const Place &p = kPlaces[n];
        CHECK(offset + 4 <= p.bytes && !(offset & 3));
        if (p.at < kGcc + kGccBytes && p.at >= kGcc && p.needs == Needs::Nothing) return gcc(uint32_t(p.at - kGcc) + offset);
        if (p.needs == Needs::Clocks) {                             // a bus error, were it the tablet
            CHECK(offset < 0x700 || offset >= 0x800);               // a FIFO loses what is read
            for (const uint32_t clock : p.clocks) CHECK(!(gcc(clock) & kStands));
        }
        if (p.needs == Needs::Graphics) return gpuCc(offset);
        if (p.needs == Needs::GraphicsDomain) CHECK((gpuCc(kGpuDomain) & kDomainOn) && !(gpuCc(0x7000) & kStands) && !(gpuCc(0x90d4) & kStands));
        return at(p.at + offset);
    }
};
static unsigned byName(const char *name)
{
    for (unsigned n = 0; n < kCount; ++n) if (!std::strcmp(kPlaces[n].name, name)) return n;
    std::printf("no place %s\n", name), std::exit(1);
}

int main()
{
    for (const Place &p : kPlaces) {
        CHECK(p.count <= kMost && p.count);
        for (unsigned i = 1; i < p.count; ++i) CHECK(p.list[i] > p.list[i - 1]);
    }
    Chip chip;
    chip.r[kGpuCc + kGpuDomain] = kDomainOn;
    static Seen seen[kCount];
    note(chip, seen);
    for (unsigned n = 0; n < kCount; ++n) {
        const Found f = compare(chip, seen, n);
        CHECK(f.wasRead && f.compared && !f.lost && f.count == kPlaces[n].count);
    }
    // One engine forgets everything: only that one is named, with its first register.
    const unsigned touch = byName("the touch panel's engine"), radio = byName("Bluetooth's engine"), unit = byName("the graphics block's address unit");
    for (const uint16_t offset : kEngine) chip.r[kPlaces[touch].at + offset] = 0xdead0000u + offset;
    Found f = compare(chip, seen, touch);
    CHECK(f.compared && f.lost == f.count && f.first == 0x24 && f.after == 0xdead0024u && f.before == (uint32_t((0x1a80000ull + 0x24) * 2654435761u) & ~kStands));
    CHECK(!compare(chip, seen, radio).lost);
    // A clock that stands: before the sleep nothing is known; only after it, that much is said and nothing is read.
    chip.r[kGcc + 0xa8630] |= kStands;
    f = compare(chip, seen, radio);
    CHECK(f.wasRead && !f.compared && !f.lost);
    CHECK(!compare(chip, seen, byName("Bluetooth's clock")).lost);  // its state is no setting
    static Seen later[kCount];
    note(chip, later);
    CHECK(!later[radio].read && !compare(chip, later, radio).wasRead);
    // The graphics block's domain went: its address unit is not touched, and its own switch is not taken for a lost setting.
    chip.r[kGpuCc + kGpuDomain] &= ~kDomainOn;
    CHECK(!compare(chip, seen, unit).compared);
    CHECK(!compare(chip, seen, byName("the graphics block's clocks")).lost);
    // Its domain is on but one of the clocks that carry the reads stands.
    chip.r[kGpuCc + kGpuDomain] |= kDomainOn;
    for (const uint32_t clock : {0x7000u, 0x90d4u}) {
        chip.r[kGpuCc + clock] |= kStands;
        CHECK(!compare(chip, seen, unit).compared);
        chip.r[kGpuCc + clock] &= ~kStands;
        CHECK(compare(chip, seen, unit).compared);
    }
    // Not even the way to its registers.
    chip.r[kGcc + kGpuAhb] |= kStands;
    CHECK(!compare(chip, seen, byName("the graphics block's clocks")).compared && !compare(chip, seen, unit).compared);
    // The clock votes: untouched if they stayed, given again and named if not, and never made up.
    Votes votes = {};
    CHECK(!giveVotes(chip, votes) && !chip.written);
    chip.r[kGcc + 0x52000] = 0x00e9b17f, chip.r[kGcc + 0x5214c] = 0, noteVotes(chip, votes);
    CHECK(!giveVotes(chip, votes) && !chip.written);
    chip.r[kGcc + 0x52000] = 0, chip.r[kGcc + 0x5214c] = 5;
    CHECK(giveVotes(chip, votes) == 0x21 && chip.written == 2 && chip.gcc(0x52000) == 0x00e9b17f && !chip.gcc(0x5214c));
    // Votes that go for the sleep: only the named bits of the groups asked for, all of them back, and what the chip lost by itself is still told apart.
    const uint32_t real[kVoteCount] = {0x00e9b17f, 0x5c3c027f, 0x00f50000, 0x87c20f00, 0x00000011, 0};      // the tablet's, log 118
    const auto as = [&](const uint32_t (&w)[kVoteCount]) { for (unsigned n = 0; n < kVoteCount; ++n) if (chip.gcc(kVotes[n]) != w[n]) return false; return true; };
    const auto set = [&](const uint32_t (&w)[kVoteCount]) { for (unsigned n = 0; n < kVoteCount; ++n) chip.r[kGcc + kVotes[n]] = w[n]; };
    set(real), noteVotes(chip, votes), chip.written = 0;
    CHECK(!takeVotes(chip, votes, 0) && !chip.written && as(real));
    const uint32_t serial[kVoteCount] = {0x00e9b17f, 0x4000027f, 0x00f40000, 0x80000000, 0x11, 0}, all[kVoteCount] = {0x00a0217f, 0x40000200, 0x00f00000, 0, 0x01, 0};      // Android's own, in the dark
    CHECK(takeVotes(chip, votes, 1) == 18 && chip.written == 3 && as(serial));
    CHECK(!giveVotes(chip, votes) && as(real));
    noteVotes(chip, votes);
    CHECK(takeVotes(chip, votes, kAllGroups) == 33 && as(all) && !giveVotes(chip, votes) && as(real));
    noteVotes(chip, votes), (void)takeVotes(chip, votes, 1), chip.r[kGcc + 0x52000] = 0, chip.r[kGcc + 0x52008] = 0;
    CHECK(giveVotes(chip, votes) == 3 && as(real));
    noteVotes(chip, votes);
    CHECK(!giveVotes(chip, votes));                         // the sleep after: nothing is remembered as taken
    Votes none = {};
    CHECK(!takeVotes(chip, none, kAllGroups) && as(real));
    // The graphics block switched off by ourselves: neither lost nor silent. Everybody else is compared all the same.
    static Seen block[kCount];
    note(chip, block);
    for (unsigned n = 0; n < kCount; ++n) {
        const bool graphics = kPlaces[n].needs == Needs::Graphics || kPlaces[n].needs == Needs::GraphicsDomain;
        const uint32_t was = block[n].value[0];
        block[n].read = true, block[n].value[0] = ~was;
        CHECK(compare(chip, block, n, true).wasRead == !graphics && compare(chip, block, n).wasRead);
        CHECK(!graphics || (!compare(chip, block, n, true).lost && !compare(chip, block, n, true).compared));
        block[n].value[0] = was;
    }
    // Their clocks: waited for when they ran before, not when they stood already.
    for (const Place &p : kPlaces) if (p.needs == Needs::Clocks) for (const uint32_t clock : p.clocks) chip.r[kGcc + clock] &= ~kStands;
    static Seen ran[kCount];
    note(chip, ran);
    CHECK(clocksRun(chip, ran));
    chip.r[kGcc + 0xa8630] |= kStands;
    CHECK(!clocksRun(chip, ran));
    note(chip, ran);
    CHECK(clocksRun(chip, ran));
    std::printf("what the chip still knows: good\n");
}
