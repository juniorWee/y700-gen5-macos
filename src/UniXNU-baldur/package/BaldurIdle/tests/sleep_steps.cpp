// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of SleepSteps.h against a power controller that answers late, once, or never. It complains about what the real one would not forgive: a request
// written over one that has not ended, another slot than the one that is ours here, and more than one thing at a time.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>
#include "SleepSteps.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_steps;

struct Controller {
    mutable std::vector<uint32_t> w = std::vector<uint32_t>(0x1000);
    mutable std::map<uint32_t, uint32_t> told;
    mutable std::vector<Step> order;                    // address, value, 0
    mutable std::map<uint32_t, int> deaf;               // an address that so many requests are lost for: never answered, and the slot is free again
    mutable int late = 3, left = 0;                     // pauses until an answer
    mutable bool jams = false;                          // a lost one keeps the slot
    QcomRscLayout l;
    uint32_t slot;

    explicit Controller(uint32_t version = 0x00040000) : l(qcom_rsc_layout(version)), slot(kSlotsAt + l.tcs_stride * kSlot)
    {
        w[0] = version, w[kSlotsAt / 4] = 0xff;
        w[(slot + l.status) / 4] = 1;
    }
    uint32_t rd(uint32_t o) const { CHECK(!(o & 3) && o / 4 < w.size()); return w[o / 4]; }
    void wr(uint32_t o, uint32_t v) const
    {
        CHECK(!(o & 3) && o / 4 < w.size());
        CHECK((o >= slot && o < slot + l.tcs_stride) || o == kSlotsAt || o == kSlotsAt + l.irq_clear);
        if (o == kSlotsAt) CHECK(v == (0xffu & ~(1u << kSlot)));
        if (o >= slot) CHECK(w[(slot + l.status) / 4] & 1); // nothing is under way
        w[o / 4] = v;
        if (o != slot + l.control || !(v >> 24 & 1)) return;
        CHECK(w[(slot + l.cmd_enable) / 4] == 1 && w[(slot + l.cmd_msgid) / 4] == (8u | 1u << 8 | 1u << 16));
        w[(slot + l.cmd_status) / 4] = w[(slot + l.status) / 4] = 0;
        left = late;
    }
    void pause() const
    {
        if (!left || --left) return;
        const uint32_t address = w[(slot + l.cmd_addr) / 4], value = w[(slot + l.cmd_data) / 4];
        order.push_back({address, value, 0});
        if (deaf[address]) {
            --deaf[address];
            if (!jams) w[(slot + l.status) / 4] = 1;    // ended, and says that it was not done
            return;
        }
        told[address] = value;
        w[(slot + l.cmd_status) / 4] = 1 | kIssuedAndDone, w[(slot + l.status) / 4] = 1;
    }
};

static Steps some() { return {{{0x50018, 0x40000000, 0x60004001}, {0x30000, 0, 6}, {0x30010, 1, 6}}, 3, 0, 0}; }

int main()
{
    for (const uint32_t version : {0x00020000u, 0x00030000u, 0x00040000u}) {
        const Controller c(version);
        const auto pause = [&] { c.pause(); };
        Steps s = some();
        CHECK(down(c, s, pause) && s.down == 3 && c.told[0x50018] == 0x40000000 && c.told[0x30000] == 0 && c.told[0x30010] == 1);
        CHECK(up(c, s, pause) && !s.down && !s.silent && c.told[0x50018] == 0x60004001 && c.told[0x30000] == 6 && c.told[0x30010] == 6);
        const uint32_t as[] = {0x50018, 0x30000, 0x30010, 0x30010, 0x30000, 0x50018};           // the last one down is the first one up
        CHECK(c.order.size() == 6);
        for (unsigned i = 0; i < 6; ++i) CHECK(c.order[i].address == as[i]);
        CHECK(!c.w[(c.slot + c.l.cmd_enable) / 4] && !(c.w[(c.slot + c.l.control) / 4] >> 24 & 1));  // left empty
        QcomRpmhAsked asked[4];
        CHECK(!qcom_rpmh_asked(asked, 4));                                                      // nobody's request afterwards
        CHECK(up(c, s, pause) && c.order.size() == 6);                                          // nothing twice
    }
    {                                                                                           // the second is not answered: the first stands again, and so does it
        const Controller c;
        const auto pause = [&] { c.pause(); };
        c.deaf[0x30000] = 1;
        Steps s = some();
        CHECK(!down(c, s, pause) && !s.down && !s.silent && c.told[0x50018] == 0x60004001 && c.told[0x30000] == 6 && !c.told.count(0x30010));
    }
    {                                                                                           // on the way up one needs three tries; four are too many, and it says so
        for (const int lost : {2, 3}) {
            const Controller c;
            const auto pause = [&] { c.pause(); };
            Steps s = some();
            CHECK(down(c, s, pause));
            c.deaf[0x30000] = lost;
            CHECK(up(c, s, pause) == (lost == 2) && s.silent == (lost == 3) && !s.down && c.told[0x50018] == 0x60004001 && c.told[0x30010] == 6);
            CHECK(c.told[0x30000] == (lost == 2 ? 6u : 0u));
        }
    }
    {                                                                                           // one that never ends: nothing is written over it, and it does not take for ever
        const Controller c;
        unsigned pauses = 0;
        const auto pause = [&] { c.pause(); ++pauses; };
        c.jams = true, c.deaf[0x50018] = 9;
        Steps s = some();
        CHECK(!down(c, s, pause) && s.silent == 1 && !s.down && pauses <= kWaits + 1 && c.order.size() == 1);
    }
    {                                                                                           // no steps
        const Controller c;
        Steps s = {};
        CHECK(down(c, s, [] {}) && up(c, s, [] {}) && c.order.empty());
    }
    std::puts("sleep steps: all good");
}
