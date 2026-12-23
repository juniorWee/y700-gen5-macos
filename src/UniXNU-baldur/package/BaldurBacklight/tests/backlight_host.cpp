// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of BitI2c.h, Aw99706.h and PanelCurve.h against a model of the chip on two open-drain wires.
//   c++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined -o backlight_host backlight_host.cpp && ./backlight_host
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <algorithm>
#include "../Aw99706.h"
#include "../BitI2c.h"
#include "../PanelCurve.h"

using namespace baldur_aw99706;
namespace panel = baldur_panel;

// The slave side of the bus. A line that nobody pulls down any more reads high only after "sdaRise" or "sclRise" microseconds.
struct Model {
    uint8_t reg[256] = {};
    uint8_t latched[3] = {0x08, 0x3c, 0x00};            // what UEFI leaves in 0x10, 0x12, 0x13
    bool masterSda = true, masterScl = true, slaveSda = true, lastSda = true, lastScl = true;
    unsigned stretch = 0, stretchEvery = 0, held = 0, clocks = 0, stuckClocks = 0, sdaRise = 0, sclRise = 0;
    unsigned long long now = 1000, sdaFree = 0, sclFree = 0;
    bool sdaPulled = false, sclPulled = false;
    enum {Idle, Address, Register, Data, Read, Ack, MasterAck, Ignore} state = Idle, next = Idle;
    unsigned bits = 0, shift = 0, pointer = 0, writes = 0, otherWrites = 0, refuseAfter = ~0u, bytes = 0;
    uint32_t lowest = 4095, highest = 0;

    Model()
    {
        const uint8_t uefi[] = {0x65, 0x39, 0x2e, 0x00, 0x07, 0xff, 0x99, 0x05, 0x01, 0, 0, 0, 0x48, 0xf8};
        std::copy(uefi, uefi + sizeof uefi, reg);
        reg[0x11] = 0x07;
    }
    uint32_t code() const {return uint32_t(reg[4] & 15) << 8 | reg[5];}
    bool wireSda() const {return !sdaPulled && now - sdaFree >= sdaRise;}
    bool wireScl() const {return !sclPulled && now - sclFree >= sclRise;}
    void track()
    {
        const bool sda = !masterSda || !slaveSda || stuckClocks, scl = !masterScl || held;
        if (sdaPulled && !sda) sdaFree = now;
        if (sclPulled && !scl) sclFree = now;
        sdaPulled = sda;
        sclPulled = scl;
    }
    uint8_t fetch(uint8_t r)
    {
        const int f = r == 0x10 ? 0 : r == 0x12 ? 1 : r == 0x13 ? 2 : -1;
        if (f < 0) return reg[r];
        const uint8_t v = latched[f];
        latched[f] = 0;
        return v;
    }
    void store(uint8_t r, uint8_t v)
    {
        reg[r] = v;
        ++writes;
        if (r != 4 && r != 5) ++otherWrites;
        lowest = std::min(lowest, code());
        highest = std::max(highest, code());
    }
    void edge()
    {
        track();
        const bool sda = wireSda(), scl = wireScl();
        if (scl && lastScl && sda != lastSda) {
            slaveSda = true;
            bits = shift = 0;
            state = sda ? Idle : Address;                               // stop : start
        } else if (scl && !lastScl) {
            ++clocks;
            if (state == Address || state == Register || state == Data) {
                shift = shift << 1 | sda;
                ++bits;
            } else if (state == MasterAck) {
                next = sda ? Ignore : Read;
            }
        } else if (!scl && lastScl) {
            if (stuckClocks) --stuckClocks;
            if (stretchEvery && clocks % stretchEvery == 0) held = stretch;
            if (state == Ack) {
                slaveSda = true;
                state = next;
                bits = shift = 0;
                if (state == Read) {shift = fetch(uint8_t(pointer++)); slaveSda = shift >> 7 & 1;}
            } else if (state == MasterAck) {
                state = next;
                bits = 0;
            } else if (state == Read) {
                if (++bits == 8) {slaveSda = true; state = MasterAck;}
                else slaveSda = shift >> (7 - bits) & 1;
            } else if (bits == 8 && (state == Address || state == Register || state == Data)) {
                const bool refuse = bytes++ >= refuseAfter;
                if (refuse || (state == Address && shift >> 1 != kAddress)) {state = Ignore; bits = 0;}
                else {
                    if (state == Address) next = shift & 1 ? Read : Register;
                    else if (state == Register) {pointer = shift; next = Data;}
                    else {store(uint8_t(pointer++), uint8_t(shift)); next = Data;}
                    slaveSda = false;
                    state = Ack;
                }
            }
        }
        track();
        lastSda = wireSda();
        lastScl = wireScl();
    }
    void tick()
    {
        ++now;
        if (held && masterScl) --held;
        if (sdaRise || sclRise || sdaPulled || sclPulled) edge();
    }
};
struct Lines {
    Model &m;
    unsigned long long us = 0;
    void sda(bool released) {m.masterSda = released; m.edge();}
    void scl(bool released) {m.masterScl = released; m.edge();}
    bool sda() {return m.wireSda();}
    bool scl() {return m.wireScl();}
    void wait(unsigned n)
    {
        us += n;
        while (n--) m.tick();
    }
};
struct Bus {
    Lines lines;
    baldur_i2c::Master<Lines> master;
    explicit Bus(Model &m, unsigned half = 5) : lines{m}, master(lines, half) {}
    int read(uint8_t reg, uint8_t *value) {return master.read(kAddress, reg, value);}
    int write(uint8_t reg, uint8_t value) {return master.write(kAddress, reg, value);}
};

static void curve()
{
    using namespace baldur_panel;
    static_assert(!isWarm(false, 399) && isWarm(false, 400) && isWarm(true, 390) && !isWarm(true, 384) && isWarm(false, -2000) && isWarm(false, 10000));
    static_assert(kMinCode >= kFloor, "the floor of the chip code");
    for (uint32_t c = kMinCode; c < kMaxCode; ++c) {
        assert(nitsForCode(c) < nitsForCode(c + 1));
        assert(codeForNits(nitsForCode(c)) == c);
    }
    for (const auto &p : kPoints) assert(nitsForCode(p.code) == int32_t(p.nits) << 16);
    assert(codeForNits(0) == kMinCode && codeForNits(-1) == kMinCode && codeForNits(INT32_MIN) == kMinCode);
    assert(codeForNits(INT32_MAX) == kMaxCode && codeForNits(nitsForCode(kMaxCode)) == kMaxCode && clampCode(0) == kMinCode && clampCode(4095) == kMaxCode);
    constexpr Table t = sliderTable();
    assert(t.nits[0] == nitsForCode(kMinCode) && t.nits[kSteps - 1] == nitsForCode(kMaxCode));
    for (unsigned i = 1; i < kSteps; ++i) assert(t.nits[i] > t.nits[i - 1]);
    printf("curve: code %u = %u, 100 nits = code %u, code %u = %u millinits; slider middle %u millinits\n", kMinCode, milliNits(nitsForCode(kMinCode)),
           codeForNits(100 << 16), kMaxCode, milliNits(nitsForCode(kMaxCode)), milliNits(t.nits[8]));
}

int main()
{
    // Fades: they end, never turn back, and take 11 to 25 steps over the whole range.
    for (uint32_t high : {panel::kMinCode + 1, 200u, 1000u, panel::kWarmCode, panel::kMaxCode}) {
        unsigned down = 0, up = 0;
        for (uint32_t c = high, n; c != panel::kMinCode; c = n, ++down) n = panel::fadeStep(c, panel::kMinCode), assert(n < c && n >= panel::kMinCode);
        for (uint32_t c = panel::kMinCode, n; c != high; c = n, ++up) n = panel::fadeStep(c, high), assert(n > c && n <= high);
        assert(high < panel::kWarmCode || (down >= 11 && down <= 25 && up >= 11 && up <= 25));
    }
    curve();
    {
        Model m;
        Bus bus(m);
        Look l = {};
        assert(look(bus, &l) == kDone && m.writes == 0);
        assert(l.id == 7 && l.code() == 0x7ff && l.lit() && l.familiar() && l.first[0] == 0x08 && l.first[1] == 0x3c && !l.faulty());
        assert(m.wireSda() && m.wireScl());
        printf("look: %llu us\n", bus.lines.us);
    }
    {
        Model m;
        Bus bus(m);
        uint32_t seen = 0;
        const unsigned long long begin = bus.lines.us;
        assert(setCode(bus, 1000, &seen) == kDone && seen == 1000 && m.code() == 1000 && !m.otherWrites);
        printf("one change: %llu us\n", bus.lines.us - begin);
        assert(setCode(bus, 0, &seen) == kRefused && setCode(bus, 34, &seen) == kRefused && setCode(bus, 4096, &seen) == kRefused && m.code() == 1000);
        const unsigned writes = m.writes;
        assert(setCode(bus, 1000, &seen) == kDone && m.writes == writes);
        m.reg[0x0d] = 0x78;                                             // somebody switched it off
        assert(setCode(bus, 500, &seen) == kSwitchedOff && m.writes == writes && m.reg[0x0d] == 0x78);
        m.reg[0x0d] = 0xf8;
        assert(setCode(bus, 500, &seen) == kDone && m.code() == 500);
        m.reg[0x11] = 0x01;
        Look l = {};
        const unsigned before = m.writes;
        assert(setCode(bus, 700, &seen) == kWrongChip && look(bus, &l) == kWrongChip && m.writes == before);
    }
    {   // every step stays between the two codes' limits: never darker than the darker one, never above the ceiling
        Model m;
        Bus bus(m);
        srand(7);
        for (unsigned i = 0; i < 8000; ++i) {
            const uint32_t old = m.code(), code = baldur_panel::kMinCode + rand() % (baldur_panel::kMaxCode - baldur_panel::kMinCode + 1);
            uint32_t seen = 0;
            m.lowest = 4095;
            m.highest = 0;
            assert(setCode(bus, code, &seen) == kDone && m.code() == code);
            assert(old == code || m.lowest >= std::min(old, code));
            assert(m.highest <= baldur_panel::kMaxCode);
        }
        assert(!m.otherWrites);
    }
    {   // answers that stop at any point: an error, nothing written elsewhere, never dark
        Model m;
        Bus bus(m);
        unsigned failed = 0;
        for (unsigned i = 0; i < 8000; ++i) {
            uint32_t seen = 0;
            m.lowest = 4095;
            m.bytes = 0;
            m.refuseAfter = i % 3 ? unsigned(rand() % 40) : ~0u;
            failed += setCode(bus, baldur_panel::kMinCode + rand() % 2768, &seen) != kDone;
            assert(m.lowest >= baldur_panel::kMinCode && m.code() >= baldur_panel::kMinCode && !m.otherWrites && m.wireSda() && m.wireScl());
        }
        printf("8000 changes with %u broken transfers: never below code %u\n", failed, baldur_panel::kMinCode);
        assert(failed > 1000);
    }
    {   // weak pull-ups: a slow line may cost the transfer, but never writes another register or a darker code; a slower clock gets through
        for (const bool slowClock : {true, false}) {
            for (unsigned rise : {0u, 1u, 3u, 8u, 15u, 30u, 45u, 70u}) {
                unsigned done[4] = {};
                for (unsigned speed = 0; speed < 4; ++speed) {
                    Model m;
                    m.sdaRise = rise;
                    m.sclRise = slowClock ? rise : 0;
                    Bus bus(m, 5u << speed);
                    for (unsigned i = 0; i < 300; ++i) {
                        const uint32_t old = m.code(), code = baldur_panel::kMinCode + rand() % 2768;
                        uint32_t seen = 0;
                        m.lowest = 4095;
                        m.highest = 0;
                        const int result = setCode(bus, code, &seen);
                        done[speed] += result == kDone;
                        assert(result != kDone || (m.code() == code && seen == code));
                        assert(result != kSwitchedOff);                 // the power bit is never misread
                        assert(!m.otherWrites && (m.lowest == 4095 || m.lowest >= std::min(old, code)) && m.highest <= baldur_panel::kMaxCode);
                    }
                }
                printf("data%s rising in %2u us: %3u, %3u, %3u, %3u of 300 changes at 100, 50, 25, 12 kHz\n", slowClock ? " and clock" : "", rise, done[0], done[1],
                       done[2], done[3]);
                for (unsigned speed = 0; speed < 4; ++speed) assert(rise > (5u << speed) || done[speed] == 300);
            }
        }
    }
    {   // off and on: one bit, the brightness stays, nothing is written twice
        Model m;
        Bus bus(m);
        uint32_t seen = 0;
        const uint32_t code = m.code();
        assert(setLit(bus, true) == kDone && !m.writes);
        assert(setLit(bus, false) == kDone && m.reg[0x0d] == 0x78 && m.code() == code && m.writes == 1);
        assert(setCode(bus, 500, &seen) == kSwitchedOff && setLit(bus, false) == kDone && m.writes == 1);
        assert(setLit(bus, true) == kDone && m.reg[0x0d] == 0xf8 && m.code() == code && m.writes == 2);
        m.reg[0x11] = 0x08;
        assert(setLit(bus, false) == kWrongChip && m.writes == 2);
    }
    {   // a slave that holds the data line for some clocks, one that stretches the clock, and one that never lets go
        for (unsigned stuck = 1; stuck <= 9; ++stuck) {
            Model m;
            m.stuckClocks = stuck;
            m.lastSda = false;
            Bus bus(m);
            uint8_t id = 0;
            assert(bus.read(kRegId, &id) == 0 && id == 7);
        }
        Model m;
        m.stuckClocks = 1000000;
        m.lastSda = false;
        Bus bus(m);
        uint8_t id = 0;
        assert(bus.read(kRegId, &id) != 0 && !m.writes);
        Model slow;
        slow.stretch = 100;
        slow.stretchEvery = 9;
        Bus slowBus(slow);
        uint32_t seen = 0;
        assert(setCode(slowBus, 300, &seen) == kDone && slow.code() == 300);
        Model dead;
        dead.stretch = 1u << 30;
        dead.stretchEvery = 5;
        Bus deadBus(dead);
        assert(setCode(deadBus, 300, &seen) == baldur_i2c::kClockHeld && !dead.writes && deadBus.lines.us < 20000);
    }
    puts("backlight_host: ok");
    return 0;
}
