// SPDX-License-Identifier: BSD-2-Clause-Patent
// LinkRest.h against two configuration spaces with this tablet's values (read on 2026-12-28) that object to what the specification forbids.
#include "../LinkRest.h"
#include <cstdio>
#include <cstdlib>
#include <map>
using namespace baldur_link;

static unsigned checks, bad;
#define CHECK(what) (++checks, (what) ? (void)0 : (void)(++bad, printf("line %d: %s\n", __LINE__, #what)))

struct Spaces {
    std::map<uint32_t, uint32_t> words[2];
    Places places[2] = {{0x70, 0x1b0, 0}, {0x70, 0x1fc, 0x1f4}};
    unsigned writes = 0;
    Spaces()
    {
        words[Root] = {{0x7c, 0x0079ec24}, {0x80, 0xf0130048}, {0x98, 0x400}, {0x1b4, 0x461f}, {0x1b8, 0x4600}, {0x1bc, 0x28}};
        words[Point] = {{0x7c, 0x00434c23}, {0x80, 0x10130040}, {0x98, 0x400}, {0x200, 0x461f}, {0x204, 0}, {0x208, 0x28}, {0x1f8, 0}};
    }
    bool l1(End end) { return words[end][0x80] & 2; }
    uint32_t substates(End end) { return words[end][places[end].substates + kControl1] & 15; }
    uint32_t read(End end, uint32_t at) { return words[end].count(at) ? words[end][at] : (++bad, printf("read of %u+%#x\n", end, at), 0); }
    void write(End end, uint32_t at, uint32_t value)
    {
        ++writes;
        CHECK(words[end].count(at));
        if (at == 0x80) {
            CHECK(!(value >> 16));                                                      // status bits written back would be cleared
            CHECK((value & 0x48) == (words[end][0x80] & 0x48));                         // clock settings stay
            if (end == Point && (value & 2)) CHECK(l1(Root));                           // allowed at the port first
            if (end == Root && !(value & 3)) CHECK(!l1(Point));                         // forbidden at the end point first
            value |= words[end][0x80] & 0xffff0000;
        }
        if (at == places[end].substates + kControl1 || at == places[end].substates + kControl2) CHECK(!l1(Root) && !l1(Point));
        if (at == places[end].substates + kControl2) CHECK(!substates(Root) && !substates(Point));
        if (at == places[end].substates + kControl1 && end == Root && ((value ^ words[end][at]) & ~15u)) CHECK(!substates(Root) && !substates(Point));
        words[end][at] = value;
    }
};

int main()
{
    CHECK(thresholdField(86000) == (84u << 16 | 2u << 29));                             // what was tried by hand and worked
    CHECK(thresholdField(1023) == 1023u << 16 && thresholdField(1024) == (32u << 16 | 1u << 29));
    CHECK((thresholdField(~0ull) >> 29) == 5);
    CHECK(powerOnField(10) == 0x28 && powerOnField(62) == 31u << 3 && powerOnField(63) == (7u << 3 | 1) && powerOnField(9999) == (31u << 3 | 2));
    CHECK(powerOnTime(7u << 19 | 1u << 16) == 70 && restoreTime(0x461f) == 70);
    for (uint32_t us = 1; us <= 3100; ++us) {
        const uint32_t field = powerOnField(us);
        CHECK(microseconds(field >> 3, field & 3) >= us && (field >> 3) < 32);
    }
    for (uint64_t ns = 1; ns < 4000000000ull; ns = ns * 5 / 4 + 1) {
        const uint32_t field = thresholdField(ns);
        uint64_t unit = 1;
        for (uint32_t s = field >> 29; s; --s) unit *= 32;
        CHECK((field >> 16 & 1023) * unit >= ns);
    }

    Spaces s;
    LinkRest<Spaces> rest(s, s.places[Root], s.places[Point]);
    CHECK(rest.light() && rest.deep());
    CHECK(rest.allow(2) == 2);
    CHECK(s.l1(Root) && s.l1(Point) && s.substates(Root) == 15 && s.substates(Point) == 15);
    CHECK(s.words[Root][0x1b8] == 0x40df460f && s.words[Point][0x204] == 0x40df000f);   // word for word what Android has there on this tablet
    CHECK(s.words[Root][0x1bc] == 0x28 && s.words[Point][0x208] == 0x28 && s.words[Point][0x1f8] == 0x10031003);
    CHECK(rest.allow(2) == 2 && s.l1(Point));                                           // once more, from there
    CHECK(rest.allow(1) == 1 && s.l1(Root) && s.l1(Point) && !s.substates(Root) && !s.substates(Point));
    CHECK(rest.allow(0) == 0 && !s.l1(Root) && !s.l1(Point) && !s.substates(Root) && !s.substates(Point));

    { Spaces t; t.words[Point][0x98] = 0; LinkRest<Spaces> r(t, t.places[Root], t.places[Point]); CHECK(r.allow(2) == 1 && t.l1(Point) && !t.substates(Point)); }
    { Spaces t; t.words[Point][0x200] = 0x460f; LinkRest<Spaces> r(t, t.places[Root], t.places[Point]); CHECK(r.allow(2) == 1); }
    { Spaces t; t.words[Point][0x7c] = 0x00434423; LinkRest<Spaces> r(t, t.places[Root], t.places[Point]); CHECK(r.allow(2) == 0 && !t.l1(Root) && !t.l1(Point)); }
    { Spaces t; t.places[Point].substates = 0; LinkRest<Spaces> r(t, t.places[Root], t.places[Point]); CHECK(r.allow(2) == 1 && r.allow(0) == 0); }
    { Spaces t; t.places[Point].pcie = 0; LinkRest<Spaces> r(t, t.places[Root], t.places[Point]); CHECK(r.allow(2) == 0 && !t.writes); }

    {   // an end that names a longer time than Android's setting covers: the sum counts (6 + 70 + 200 us)
        Spaces t;
        t.words[Point][0x200] = (t.words[Point][0x200] & ~0xfb0000u) | 20u << 19 | 1u << 16;
        LinkRest<Spaces> r(t, t.places[Root], t.places[Point]);
        CHECK(r.allow(2) == 2);
        CHECK((t.words[Root][0x1b8] & 0xe3ff0000) == thresholdField(276000) && (t.words[Root][0x1b8] & 0xe3ff0000) != thresholdField(kLeastWait));
    }

    // The link's own word. 0xf013 is what the tablet's log shows all day; without its clock the port reads as all ones, "active" included.
    CHECK(standing(0xf013) && standing(0x2011) && !standing(0) && !standing(0xd013) && !standing(0xffff));
    CHECK(gone(0xffffffffu) && !gone(0x7d7fu) && !gone(0x7fffffffu));

    printf("link_rest: %u checks, %u bad\n", checks, bad);
    return bad != 0;
}
