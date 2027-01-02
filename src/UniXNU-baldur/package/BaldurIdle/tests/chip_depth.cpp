// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of ChipDepth.h, with the names, their order and the numbers as the tablet's Android showed them on 29 December 2026.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "ChipDepth.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_depth;

struct Bytes {
    std::vector<uint8_t> b;
    mutable unsigned reads = 0;
    void (*on)(Bytes &, uint32_t) = nullptr;
    explicit Bytes(size_t n) : b(n) {}
    uint32_t rd(uint32_t at) const
    {
        CHECK(!(at & 3) && at + 4 <= b.size());
        ++reads;
        if (on) on(const_cast<Bytes &>(*this), at);
        uint32_t v;
        std::memcpy(&v, &b[at], 4);
        return v;
    }
    template <typename T> void put(size_t at, T v) { std::memcpy(&b[at], &v, sizeof v); }
};

static std::vector<std::string> names()
{
    std::vector<std::string> n;
    for (const char *level : {"c0", "c2", "c4"})
        for (int core = 0; core < 8; ++core)
            for (const char *what : {"ent", "tnr"}) n.push_back(std::string(level) + what + "_2" + char('0' + core));
    for (const char *level : {"cl4", "cl5"})
        for (int cluster = 0; cluster < 2; ++cluster)
            for (const char *what : {"ent", "tnr"}) n.push_back(std::string(level) + what + "_1" + char('0' + cluster));
    for (const char *level : {"ss1", "ss2", "ss3"})
        for (const char *what : {"ent", "tnr"}) n.push_back(std::string(level) + what + "_0");
    return n;
}
static Bytes table(const std::vector<std::string> &n)
{
    Bytes t(n.size() * kNameBytes);
    for (size_t i = 0; i < n.size(); ++i) std::memcpy(&t.b[i * kNameBytes], n[i].data(), n[i].size());
    return t;
}

static void smem()
{
    // The global partition with two items in its uncached list, as qcom_smem.c wants it.
    const uint32_t size = 0x4000, toc = size - 0x1000, part = 0x1000;
    std::vector<uint32_t> w(size / 4);
    const auto at = [&](uint32_t o) -> uint32_t & { return w[o / 4]; };
    at(toc) = 0x434f5424, at(toc + 4) = 1, at(toc + 8) = 1;
    at(toc + 32) = part, at(toc + 36) = 0x1000, at(toc + 44) = 0xfffefffe, at(toc + 48) = 64;
    at(part) = 0x54525024, at(part + 4) = 0xfffefffe, at(part + 8) = 0x1000, at(part + 12) = 32 + 16 + 8 + 16 + 32, at(part + 16) = 0x1000;
    at(part + 32) = 0xa5a5 | 600u << 16, at(part + 36) = 8;
    const uint32_t item = part + 32 + 16 + 8;
    at(item) = 0xa5a5 | 631u << 16, at(item + 4) = 32;
    at(item + 16) = 1, at(item + 20) = 236, at(item + 40) = 54107953;
    const QcomSmem s = {reinterpret_cast<volatile uint8_t *>(w.data()), size};
    Rest r = {};
    CHECK(block(s, r) && r.times == 236 && r.ms == 2818);
    at(item) = 0xa5a5 | 630u << 16;
    CHECK(!block(s, r));                                                // no such item yet
    at(item) = 0xa5a5 | 631u << 16, at(item + 4) = 16, at(part + 12) -= 16;
    CHECK(!block(s, r));                                                // too short for what we read
    at(toc) = 0;
    CHECK(!block(s, r));
}

// The sound processor's count lies in the part it shares with us; whoever has no such part, in everybody's.
static void others()
{
    const uint32_t size = 0x4000, toc = size - 0x1000, all = 0x1000, two = 0x2000;
    std::vector<uint32_t> w(size / 4);
    const auto at = [&](uint32_t o) -> uint32_t & { return w[o / 4]; };
    at(toc) = 0x434f5424, at(toc + 4) = 1, at(toc + 8) = 2;
    at(toc + 32) = all, at(toc + 36) = 0x1000, at(toc + 44) = 0xfffefffe, at(toc + 48) = 64;
    at(toc + 32 + 48) = two, at(toc + 36 + 48) = 0x1000, at(toc + 44 + 48) = 2 << 16, at(toc + 48 + 48) = 64;
    const auto part = [&](uint32_t p, uint32_t hosts, uint32_t item, uint32_t times) {
        at(p) = 0x54525024, at(p + 4) = hosts, at(p + 8) = 0x1000, at(p + 12) = 32 + 16 + 32, at(p + 16) = 0x1000;
        at(p + 32) = 0xa5a5 | item << 16, at(p + 36) = 32;
        at(p + 48 + 4) = times, at(p + 48 + 8) = 19200 * 100, at(p + 48 + 16) = 19200 * 90, at(p + 48 + 24) = 19200 * 7;
    };
    part(all, 0xfffefffe, 606, 1), part(two, 2 << 16, 606, 5);
    const QcomSmem s = {reinterpret_cast<volatile uint8_t *>(w.data()), size};
    Rest r = {};
    bool now = false;
    CHECK(counted(s, 2, 606, 19200 * 130, r, &now) && r.times == 5 && r.ms == 7 + 30 && now);           // asleep since 100: up to now it counts
    at(two + 48 + 16) = 19200 * 120;
    CHECK(counted(s, 2, 606, 19200 * 130, r, &now) && r.ms == 7 && !now);
    CHECK(counted(s, 19, 606, 0, r, &now) && r.times == 1 && r.ms == 7 && now);                         // no part of its own; a clock behind: nothing added
    at(two + 32) = 0xa5a5 | 605u << 16;
    CHECK(!counted(s, 2, 606, 0, r, &now));                                                             // its own part has none: not everybody's
}

int main()
{
    smem();
    others();

    const auto n = names();
    CHECK(n.size() == 62 && n[60] == "ss3ent_0" && n[32] == "c4ent_20" && n[54] == "cl5ent_11");
    Bytes head(kHeaderBytes);
    head.put<uint32_t>(28, uint32_t(n.size())), head.put<uint64_t>(32, 0x81f01000), head.put<uint64_t>(40, 0x81f02000), head.put<uint64_t>(8, 4);
    Table t;
    CHECK(!header(head, t) && t.counters == 62 && t.names == 0x81f01000 && t.values == 0x81f02000);
    const Bytes text = table(n);
    CHECK(!entries(text, t));
    for (unsigned c = 0; c < 8; ++c) CHECK(t.times[c] == 32 + 2 * c && t.ms[c] == 33 + 2 * c);
    CHECK(t.times[8] == 52 && t.ms[8] == 53 && t.times[9] == 54 && t.ms[9] == 55 && t.times[kBlock] == 60 && t.ms[kBlock] == 61);

    // Another firmware's order: by name, not by number.
    auto turned = n;
    std::swap(turned[60], turned[3]);
    CHECK(!entries(table(turned), t) && t.times[kBlock] == 3);
    // A name missing, or only one that begins like it.
    auto less = n;
    less[60] = "ss3ent_01";
    CHECK(entries(table(less), t));
    less[60] = "ss3entry_0";
    CHECK(entries(table(less), t));
    CHECK(!entries(text, t));

    // Addresses outside the two areas, over their end, crooked, or an odd number of counters.
    CHECK(theirs(0x81f00000, 0x100000) && !theirs(0x81f00000, 0x100008) && !theirs(0x82000000, 8) && !theirs(0x81ffff80, 0x100) && !theirs(0x81f00004, 8));
    CHECK(theirs(0x1d83b800, 48) && theirs(0x1d83fff8, 8) && !theirs(0x1d83fff8, 16) && !theirs(0x1d837ff8, 8) && !theirs(0x1d840000, 8));     // where it is here
    CHECK(theirs(0x81200000, 48) && theirs(0x813fffc0, 48) && !theirs(0x81400000, 48) && !theirs(0x80000000, 48) && !theirs(~0ull - 7, 48));
    Bytes bad = head;
    bad.put<uint64_t>(40, 0xa0000000);
    CHECK(header(bad, t));
    bad = head, bad.put<uint32_t>(28, 0);
    CHECK(header(bad, t));
    bad.put<uint32_t>(28, 100000);
    CHECK(header(bad, t));
    CHECK(!header(head, t));

    Bytes values(n.size() * kValueBytes);
    values.put<uint64_t>(60 * 8, 236), values.put<uint64_t>(61 * 8, 2756), values.put<uint64_t>(52 * 8, 287), values.put<uint64_t>(33 * 8, 0x100000002ull);
    values.put<int64_t>(46 * 8, -1), values.put<int64_t>(47 * 8, -1);  // a core that this chip has not
    Rest r[kPlaces];
    CHECK(read(head, values, t, r));
    CHECK(r[kBlock].times == 236 && r[kBlock].ms == 2756 && r[8].times == 287 && r[0].ms == 0x100000002ull && r[7].times == 0 && r[7].ms == 0);

    // While the processor writes: an odd count, then a new one in the middle of a reading. Never a mixture.
    static unsigned looks;
    looks = 0;
    head.on = [](Bytes &h, uint32_t at) { if (at == 8) h.put<uint64_t>(8, looks < 5 ? 5 : looks < 7 ? 6 + 2 * (looks - 5) : 10), ++looks; };
    CHECK(read(head, values, t, r) && looks >= 8);
    head.on = [](Bytes &h, uint32_t at) { if (at == 8) h.put<uint64_t>(8, 7); };
    CHECK(!read(head, values, t, r));                                   // stands still while it writes: given up, no endless loop

    // A sleep that never got down: the same count as before. Nothing is claimed where the firmware counts nothing, and a count that begins anew is a new one.
    CHECK(stayedUp(true, {10, 71468}, {10, 71468}) && !stayedUp(true, {8, 55397}, {10, 71468}) && !stayedUp(true, {10, 71468}, {11, 71468}));
    CHECK(!stayedUp(false, {0, 0}, {0, 0}) && stayedUp(true, {0, 0}, {0, 0}) && !stayedUp(true, {~0u, 5}, {0, 6}));
    std::printf("chip depth: all good\n");
}
