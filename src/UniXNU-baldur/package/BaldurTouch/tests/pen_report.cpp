// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic NT36536 blocks only. Diagnostics receive the category returned by feed().
#include "../PenReport.h"
#include <cassert>
#include <cstdio>

using namespace baldur_pen;

struct Packet {
    uint8_t bytes[kBlock] = {};
    Packet(uint8_t type, uint8_t pressure, uint8_t distance = 0, uint8_t buttons = 0)
    {
        bytes[0] = type;
        bytes[2] = 23;
        bytes[4] = 42;
        bytes[6] = pressure;
        bytes[10] = distance;
        bytes[11] = buttons;
        for (unsigned i = 0; i < kBlock - 1; ++i) bytes[kBlock - 1] -= bytes[i];
    }
};

int main()
{
    const Packet contact(1, 90), hover(2, 0, 5), away(0xff, 0), other(0xf0, 0);
    Packet bad = contact;
    bad.bytes[5] ^= 1;
    for (unsigned turn = 0; turn < 360; turn += 90) {
        Tracker pen{};
        Reports out{};
        auto read = [&](const Packet &p, uint64_t at, Kind expected, bool lit = true) {
            out = {};
            const Kind kind = pen.feed(p.bytes, at, turn, lit, out);
            assert(kind == expected && out.count <= 3);
            return out.count;
        };
        assert(read(away, 1, Kind::Away) == 0);
        assert(read(contact, 2, Kind::Data) == 2);
        assert(out.bytes[0][1] == kInRange && out.bytes[1][1] == (kInRange | kTip));
        assert(read(contact, 3, Kind::Data) == 0);
        assert(read(bad, 4, Kind::Broken) == 0 && pen.tip);
        assert(read(other, 4 + kLiftMs, Kind::Other) == 1 && !pen.tip && pen.here);
        assert(read(away, 5 + kLiftMs, Kind::Away) == 1 && !pen.here);
        assert(read(hover, 100, Kind::Data) == 1 && pen.here && !pen.tip);
        assert(read(hover, 100 + kStillMs, Kind::Data) == 1 && !pen.here);
        assert(read(contact, 2000, Kind::Data, false) == 0 && pen.pressed);
        assert(read(hover, 2001, Kind::Data) == 0 && !pen.here);
        assert(read(away, 2001 + kLiftMs, Kind::Away) == 0);
        assert(read(contact, 2100, Kind::Data) == 2 && pen.tip);
        assert(read(Packet(2, 90, 0, 2), 2101, Kind::Data) == 3);
        assert(out.bytes[2][1] == (kInRange | kTip | kInvert));
    }
    std::puts("ok");
}
