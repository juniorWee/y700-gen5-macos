// SPDX-License-Identifier: BSD-2-Clause-Patent
// PanelSleep.h against a small model of the panel, its two links, the controller and their clocks. The model complains about what the real parts would
// not forgive: a register of the controller while its clock stands still (the bus hangs), a command without clocks or in the wrong format, sleep out sooner
// than 120 ms after sleep in, a link that is reset while pictures still come, a clock that stops under a running engine. And the transmitters: they forget
// everything while they are off, their clock generator has no registers without power, and a link's clock without a generator behind it never starts.
// The glass's own start: its reset makes it forget everything, it takes no command for 5 ms after it, and without Lenovo's commands it stays without a picture.
// The display's power domain: when it goes, the controller, the hosts, the port and the transmitters forget everything, and whoever touches them stops the bus.
// The touch half lives in the gaps between the pictures; a glass that slept gives it those only after such a start (that is what the logs show).
#include "../PanelSleep.h"
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
using namespace baldur_panel;

static int bad;
#define CHECK(what) do { if (!(what)) printf("FAILED line %d: %s\n", __LINE__, #what), ++bad; } while (0)

// One transmitter. What the boot loader left in it is made up, a different number everywhere, so that a register that is forgotten shows.
struct Sender {
    std::map<uint32_t, uint32_t> word, found;
    double asked = 0, begun = 0;                        // the reference, the generator
    bool anew = false;                                  // the digital half was reset with the clock there

    static bool measured(uint32_t at) { return at == 0x140 || at == 0x6b0 || at == 0x128; }
    void fill(uint32_t side)
    {
        for (uint32_t at = 0x10; at < 0x1cc; at += 4) word[at] = 0x40 + at / 4 + side * 7;
        for (uint32_t lane = 0; lane < 5; ++lane)
            for (uint32_t at = 0; at < 0x1c; at += 4) word[0x200 + 0x80 * lane + at] = 0x90 + 7 * lane + at / 4 + side * 3;
        for (const uint32_t at : {0xbc, 0xe0, 0xe4, 0xe8, 0xec, 0x158, 0x194, 0x250, 0x248, 0x258, 0x240, 0x18, 0x04, 0x10, 0x20, 0x24, 0x44, 0x68, 0x78, 0xa8, 0xb8, 0xc8, 0x160, 0x168,
                                  0x170, 0x178, 0x190, 0x90, 0x94, 0x260, 0x120, 0x124, 0x128, 0x12c, 0x130, 0x134, 0x150, 0x154}) word[0x500 + at] = 0x20 + at / 2 + side;
        word[0x14] = 0x20 | side, word[0x1c] = 1, word[0x24] = 0x7f, word[0x3c] = !side, word[0xa0] = 0x1f, word[0x128] = 0, word[0x140] = 1, word[0x1ac] = 1;
        word[0x528] = 0xc0, word[0x6b0] = !side;
        found = word;
        begun = !side;
        anew = true;
    }
    // What Linux writes when it switches one on; the rest nobody has ever set.
    static bool reads(uint32_t at)
    {
        if (at >= 0x200) return true;
        for (const uint32_t set : {0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40, 0x1ac, 0x1b0}) if (at == set) return true;
        return (at >= 0xa0 && at <= 0x114);
    }
    bool powered() { return (word[0x24] & 0x60) == 0x60; }
    bool referenced(double now) { return (word[0x1ac] & 1) && now - asked >= 0.4; }
};

// The display's two clock sources, the generators behind them and its supplies.
struct Origin {
    std::map<uint32_t, uint32_t> word{{0x8164, 0x80000000}, {0x8168, 0x100105}, {0x8378, 0}, {0x837c, 0x100605}, {0x0000, 0xe0000005}, {0x0004, 1}, {0x0018, 0x101},
                                      {0x1000, 0xe0000005}, {0x1004, 1}, {0x1018, 0x203}}, found = word;
    uint32_t taken[2] = {0x100105, 0x100605};           // the choices in force: those before the last update
    double run[2] = {1, 1};
    bool lit = true, own = true;
    int noAnswer = 0, noLock = 0;                       // so many times
    bool stuck = false;                                 // the bus's source does not switch

    static int behind(uint32_t choice) { const uint32_t from = choice >> 8 & 7; return !from ? 2 : from == 1 ? 0 : 1; }
    bool gives(int g) const { return g == 2 || ((word.at(0x1000 * g) >> 31) && (word.at(0x1000 * g) & 1) && (word.at(0x1000 * g + 0x18) & 7)); }
    bool high() const { return (word.at(4) & 1) || (word.at(0x1004) & 1); }         // a generator needs the level for pictures
};

// What the boot loader set in the controller, its port to the memory and the first page: made up, a different number everywhere.
using Words = std::map<uint32_t, uint32_t>;
struct Settings {
    Words mdp, top, bus;
    static bool isState(uint32_t at)                    // of a pipe, a path or an engine: it moves by itself or is a trigger
    {
        const uint32_t in = at & 0xfff;
        if (at >= 0x1f000 && at < 0x25000) return in == 0x18 || in == 0x1c || in == 0x30 || in == 0xd0 || (in >= 0x100 && in < 0x12c) || in >= 0x138;
        if (at >= 0x18e000 && at < 0x190000) return !in || in == 0xac || in == 0xb0 || in == 0x26c;
        return at < 0x1000 && (at == 0x14 || at == 0x18 || at == 0x0c || at == 0x2c || at == 0x360 || at == 0x364);
    }
    void fill()
    {
        const auto block = [&](uint32_t from, uint32_t bytes) { for (uint32_t at = from; at < from + bytes; at += 4) if (!isState(at)) mdp[at] = 0x51000000 + at * 5; };
        for (const uint32_t at : {0x04, 0x2ac, 0x2f4, 0x2f8, 0x3f0, 0x414, 0x450, 0x460}) mdp[at] = 0x77000000 + at;
        for (const uint32_t pipe : {0x2b000, 0x34000, 0x97000}) {
            for (const uint32_t at : {0x00, 0x10, 0x14, 0x24, 0x28, 0x3c}) mdp[pipe + at] = 0x66000000 + pipe + at;
            for (const uint32_t record : {0x1000, 0x3000}) block(pipe + record, 0x64), block(pipe + record + 0x78, 0x20), block(pipe + record + 0xb4, 0x18), block(pipe + record + 0x150, 0x2c);
        }
        block(0x2c800, 0x48), block(0x2d004, 0x44);
        for (const uint32_t mixer : {0x103000, 0x10b000}) block(mixer, 0x30), block(mixer + 0x30, 0x60), block(mixer + 0x3700, 0x40), block(mixer + 0x50c0, 0x24);
        block(0x181000, 8);
        for (const uint32_t half : {0u, 1u}) mdp[0x181100 + 0x100 * half] = 0x31, block(0x181130 + 0x100 * half, 0x6c), block(0x181f00 + 0x80 * half, 0x10);
        block(0x163000, 8);
        for (const uint32_t engine : {0x18e000, 0x18f000}) {
            block(engine + 4, 0x68);
            for (const uint32_t at : {0x90, 0xa8, 0x170, 0x25c, 0x274, 0x27c}) mdp[engine + at] = 0x44000000 + engine + at;
        }
        mdp[0x20014] = 0x20, mdp[0x200e4] = 1, mdp[0x200e8] = 3, mdp[0x200f4] = 6, mdp[0x200fc] = 0x30000, mdp[0x2012c] = 0x30000, mdp[0x20130] = 3, mdp[0x20134] = 2;
        mdp[0x1067c0] = mdp[0x10e7c0] = 0x10;           // the curve: there, not on
        top = {{0x144, 0x11}, {0x150, 0x22}, {0x154, 0x33}};
        bus = {{0x04, 0x4000}, {0xb0, 0x18181818}, {0xc0, 0x20202020}, {0x160, 0x33333333}, {0x550, 0x65544443}, {0x5cc, 0x3}};
    }
};

struct Model {
    Sender sender[2];
    Settings set, was;                                  // now, and as the boot loader left it
    Words hostWas[2], branch{{0xa024, 0x80000000}, {0xa014, 0x80000000}, {0xa004, 0x80000000}, {0x8030, 1}, {0xa028, 0x80000000}, {0x80c0, 1}, {0x80c4, 1}},
          branchWas, main{{0x2701c, 0x08200001}, {0x27008, 0x08000001}}, mainWas = main;
    Words power{{0x9000, 0x80f22802}, {0xb000, 0x00f22001}};    // the display's domain on, the second half's off
    int offs = 0, ons = 0, holdsOn = 0, staysOff = 0;           // so many times it does not go off, does not come on
    bool portStuck = false, forgets = true;
    uint32_t locked = 0;                                // a setting that does not take its value
    std::vector<uint32_t> memoryRoom;
    int noRoom = 0;
    Origin origin;
    bool lostReference = false;                         // the second one's never comes
    int slowGenerators = 0;                             // so many starts do not lock
    int phyTouched = 0;
    std::map<uint32_t, uint32_t> clock{{0x8004, 1}, {0x8008, 1}, {0x8010, 1}, {0x8020, 1}, {0x8040, 1}, {0x8044, 1}, {0x8048, 1}, {0x804c, 1}, {0x8050, 1},
                                       {0x8054, 1}, {0x8058, 0x80000000}};    // the last one: not running when we come
    std::map<uint32_t, uint32_t> link[2];
    uint32_t engine[2] = {1, 1}, frames = 0;
    std::vector<uint8_t> memory;
    double now = 1000, sleptAt = -1e9, wokeAt = -1e9;
    bool shows[2] = {true, true}, sleeps[2] = {false, false};
    int errors = 0, restarts = 0, commands = 0;
    int deafFrom = 0, deafTo = 0;                       // commands with these numbers are never sent
    int muteFrom = 0, muteTo = 0;                       // these are heard, and nobody says so
    bool jams = false, jammed[2] = {false, false}, jamsOne = false;     // a link that did not send one sends none until its reset; only the second of them
    bool stuckOn = false, stuckOff = false;             // engines
    uint32_t stuckClock = 0;
    bool fromReset = false, lineIs = true, touch[2] = {true, true}, blank[2] = {false, false};      // blank: was reset and has not been set up
    int lineFails = 0, lineMoves = 0;
    double roseAt = -1e9, fellAt = -1e9;
    std::vector<std::vector<uint8_t>> setup[2];

    bool anew() { return fromReset; }
    bool line(bool high)
    {
        ++lineMoves;
        if (lineFails) return --lineFails, false;
        if (engine[0] || engine[1]) wrong("the glass is reset under a running engine");
        if (high && !lineIs && now - fellAt < 3) wrong("the reset was too short");
        if (high != lineIs) (high ? roseAt : fellAt) = now;
        lineIs = high;
        if (!high) for (int side = 0; side < 2; ++side) blank[side] = sleeps[side] = true, shows[side] = touch[side] = false, setup[side].clear(), sleptAt = -1e9;
        return true;
    }
    bool isSetUp(int side)
    {
        if (setup[side].size() != kSetupCount) return false;
        for (uint32_t i = 0; i < kSetupCount; ++i)
            if (setup[side][i].size() != kSetup[i].length || memcmp(setup[side][i].data(), kSetup[i].bytes, kSetup[i].length)) return false;
        return true;
    }

    Model() { set.fill(), was = set, branchWas = branch; for (auto &l : link) { for (const uint32_t at : {0x10, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x40, 0x44, 0x84, 0xb0, 0xbc, 0xc4, 0xcc, 0x10c, 0x1b8, 0x1e8, 0x2a0, 0x390}) hostWas[&l - link][at] = 0x9000 + at + (&l - link); }
              hosts(); }
    void hosts() { for (int i = 0; i < 2; ++i) hostWas[i][0x1e8] = 1;
              for (auto &l : link) l = {{0x04, 0x1f7}, {0x11c, 0x23f}, {0x3c, 0x14000000}, {0xac, 0x10000000}, {0x110, 0x02000000}}; link[1][0x3c] = 0x10000000; sender[0].fill(0), sender[1].fill(1);
              for (int i = 0; i < 2; ++i) link[i].insert(hostWas[i].begin(), hostWas[i].end()); }
    // ---- the domain
    bool lives() { return power[0x9000] >> 31; }
    void touched(const char *what) { if (!lives() || !(branch[0x80c4] & 1)) { printf("%s: ", what); wrong("touched without power or bus clock"); } }
    uint32_t *room(uint32_t words) { if (noRoom) return --noRoom, nullptr; if (memoryRoom.size() < words) memoryRoom.resize(words); return memoryRoom.data(); }
    uint32_t gcc(uint32_t at) { return main.at(at); }
    void gcc(uint32_t at, uint32_t value)
    {
        if (!main.count(at)) return wrong("another clock of the chip");
        if (!(value & 1) && !(set.bus[0x20c] & 1)) wrong("the way's clock stops under a running port");
        main[at] = value;
    }
    uint32_t top(uint32_t at) { touched("the first page"); return set.top[at]; }
    void top(uint32_t at, uint32_t value) { touched("the first page"); set.top[at] = value; }
    uint32_t bus(uint32_t at) { touched("the port"); if (!(main[0x2701c] & 1) || !on(0x8010)) wrong("the port was read without its clocks"); return set.bus[at]; }
    void bus(uint32_t at, uint32_t value)
    {
        touched("the port");
        if (at == 0x208 && (value & 1) && (engine[0] || engine[1])) wrong("the port stops under pictures");
        if (at == 0x208 && (value & 1) && !(set.bus[0x04] & 1)) wrong("the port stops without its own clock");
        if (at == 0x208) set.bus[0x20c] = (value & 1) && !portStuck;
        set.bus[at] = value;
    }
    void switchPower(uint32_t at, uint32_t value)
    {
        const bool was = !(power[at] & 1), will = !(value & 1);
        const uint32_t on = power[at] & 0x80000000;
        if (will != was && ((value | power[at]) & 2)) wrong("the hardware's own switch is still in force");
        power[at] = (value & 0x7fffffff) | on;
        if (!will && was) {
            if (at != 0x9000) return wrong("a domain that was off is switched");
            if (!on) return;                            // it never came on
            for (const auto &[where, what] : branch) if ((what & 1) && where != 0x8030) wrong("a bus clock runs into a domain that goes off");
            for (const uint32_t where : {0x8010, 0x8020, 0x8040}) if (this->on(where)) wrong("the controller's clock runs into a domain that goes off");
            if (linkClock() || !(set.bus[0x20c] & 1) || (main[0x2701c] & 1)) wrong("the domain goes off under traffic");
            if (holdsOn) return void(--holdsOn);
            power[at] &= 0x7fffffff, ++offs;
            if (!forgets) return;
            set = {};
            for (int i = 0; i < 2; ++i) { link[i].clear(); for (auto &[where, what] : sender[i].word) what = 0; sender[i].anew = false, sender[i].begun = 0; }
        }
        if (will && !was) {
            if (staysOff) return void(--staysOff);
            power[at] |= 0x80000000, ++ons;
        }
    }
    bool settingsAre()
    {
        bool good = true;
        const auto same = [&](const char *what, Words &now, const Words &then) {
            for (const auto &[at, value] : then) if (now[at] != value) printf("%s %#x: %#x, not %#x\n", what, at, now[at], value), good = false;
        };
        same("controller", set.mdp, was.mdp), same("first page", set.top, was.top), same("port", set.bus, was.bus), same("bus clock", branch, branchWas), same("way", main, mainWas);
        for (int i = 0; i < 2; ++i) same("host", link[i], hostWas[i]);
        return good && !(set.bus[0x208] & 1) && lives();
    }
    bool announced()                                    // everything that waits for a picture's beginning
    {
        return set.mdp[0x20100] == 1 && set.mdp[0x20104] == 3 && set.mdp[0x20110] == 6 && set.mdp[0x2013c] == 0x10 && set.mdp[0x20140] == 0x10 &&
               (set.mdp[0x20018] & 0xa0c200c0) == 0xa0c200c0 && !(set.mdp[0x20018] & 0x08300700);
    }
    void wrong(const char *what) { printf("the model: %s\n", what), ++errors; }
    int lockless = 0;
    bool o_ready() { return origin.lit && origin.taken[0] == 0x100105 && origin.gives(0); }
    bool originIs(bool up)
    {
        if (up) return origin.lit && origin.word[0x8168] == 0x100105 && origin.word[0x837c] == 0x100605 && cc(0) >> 31 && cc(0x1000) >> 31 && o_ready() && origin.gives(1) &&
                       origin.word[0x18] == origin.found[0x18] && origin.word[0x1018] == origin.found[0x1018] && !(cc(0x8164) & 3) && !(cc(0x8378) & 3);
        return !origin.lit && !origin.word[0x8168] && !origin.word[0x837c] && !origin.high() && !(cc(0) & 1) && !(cc(0x1000) & 1);
    }
    bool on(uint32_t at) { return clock[at] & 1; }
    bool linkClock() { for (const uint32_t at : {0x8004, 0x8008, 0x8044, 0x8048, 0x804c, 0x8050}) if (on(at)) return true; return false; }
    bool generates() { return (sender[0].word[0x3c] & 1) && (sender[0].word[0x6b0] & 1) && sender[0].word[0x528] == 0xc0 && sender[0].powered(); }
    bool gives(int side) { return generates() && (sender[side].word[0x14] & 0x20) && (sender[side].word[0x24] & 0x7f) == 0x7f && (sender[side].word[0x1c] & 1) && sender[side].anew; }

    uint32_t phy(uint32_t side, uint32_t at)
    {
        ++phyTouched;
        Sender &s = sender[side];
        touched("a transmitter");
        if (at >= 0x500 && !s.powered()) return wrong("the generator was read without power"), ~0u;
        if (at == 0x140) return s.referenced(now) && !(side && lostReference);
        if (at == 0x6b0) return s.word[at] = !side && (s.word[0x3c] & 1) && s.begun && now - s.begun >= 0.3;
        return s.word[at];
    }
    void phy(uint32_t side, uint32_t at, uint32_t value)
    {
        ++phyTouched;
        Sender &s = sender[side];
        touched("a transmitter");
        if (linkClock() && at != 0x1c) wrong("a transmitter was changed under a link's clock");
        if (at >= 0x500 && !s.powered()) return wrong("the generator was written without power");
        if (at == 0x140 || at == 0x6b0) return wrong("a measured value was written");
        const uint32_t before = s.word[at];
        if (at == 0x1ac && (value & 1) && !(before & 1)) s.asked = now;
        if (at == 0x24 && (value & ~before) && !s.referenced(now)) return wrong("power without the reference");
        if (at == 0x3c && (value & 1)) {
            if (side) return wrong("the second generator is not used here");
            if (s.word[0x528] != 0xc0 || !s.powered()) return wrong("the generator starts without its bias");
            for (const auto &[where, what] : s.found)
                if (where >= 0x500 && !Sender::measured(where) && s.word[where] != what) wrong("the generator starts with other numbers");
            s.begun = slowGenerators ? (--slowGenerators, 0) : now;
        }
        if (at == 0x3c && !(value & 1) && (before & 1) && ((sender[0].word[0x14] & 0x20))) wrong("the generator stops while its clock goes out");
        if (at == 0x14 && (value & 0x20) && !generates()) wrong("no clock to give out");
        if (at == 0x128 && !(value & 1) && (before & 1)) s.anew = generates();
        s.word[at] = value;
        if (at == 0x24 && !value) for (auto &[where, what] : s.word) if (where != 0x1ac) what = 0;             // it forgets
        if (at == 0x24 && !value) s.anew = false, s.begun = 0;
    }
    bool sendersAre(bool on)
    {
        for (Sender &s : sender)
            for (const auto &[where, what] : s.found) {
                if (Sender::measured(where)) continue;
                const uint32_t is = s.word[where];
                if (!on ? is && where != 0x10 : s.reads(where) && is != what) return printf("transmitter %d, %#x: %#x, not %#x\n", int(&s - sender), where, is, on ? what : 0), false;
            }
        return true;
    }
    bool sends(int side) { return side ? on(0x804c) && on(0x8050) && on(0x8008) : on(0x8044) && on(0x8048) && on(0x8004) && on(0x8054); }
    void pass(double ms) { now += ms; if (engine[0] && on(0x8010)) frames += ms >= 1; }
    bool video(int side) { return engine[side] && (link[side][0x04] & 3) == 3; }

    uint32_t mdp(uint32_t at)
    {
        if (!on(0x8010)) wrong("the controller was read without its clock");
        touched("the controller");
        const int side = at >= 0x18f000;
        if (at < 0x18e000 || at >= 0x190000) return set.mdp.count(at) ? set.mdp[at] : 0;
        switch (at & 0xfff) {
        case 0: return engine[side];
        case 0xac: return frames;
        case 0x26c: return engine[side];
        }
        return set.mdp.count(at) ? set.mdp[at] : 0;
    }
    void mdp(uint32_t at, uint32_t value)
    {
        if (!on(0x8010)) wrong("the controller was written without its clock");
        touched("the controller");
        if (at != 0x18e000 && at != 0x18f000) {
            if (engine[0] || engine[1]) wrong("settings under a running engine");
            if ((at >= 0x18e000 || at < 0x1f000 || at >= 0x25000) && Settings::isState(at)) wrong("a state or a trigger was written");
            if (at != locked) set.mdp[at] = value;
            return;
        }
        const int side = at >= 0x18f000;
        if (value && !sends(side)) wrong("an engine starts without the link's clocks");
        if (value && (link[side][0x04] & 3) != 3) wrong("an engine starts before its link takes video");
        if (value ? stuckOff : stuckOn) return;
        engine[side] = value;
    }
    uint32_t dsi(uint32_t side, uint32_t at)
    {
        touched("a host");
        if (at == 0x110 && video(side)) link[side][at] |= 1u << 16;
        return link[side][at];
    }
    void dsi(uint32_t side, uint32_t at, uint32_t value)
    {
        touched("a host");
        auto &l = link[side];
        if (at == 0x110) {l[at] = (value & 0x02220202) | (l[at] & ~value & ~0x02220202u); return;}
        if (at == 0x118 && value && engine[side]) wrong("reset under a running engine");
        if (at == 0x118 && value) jammed[side] = false;
        l[at] = value;
        if (at != 0x90 || !value) return;
        if (!side) ++commands;
        const int number = commands + (side ? 1 : 0);
        if (jammed[side]) return;
        if (number >= deafFrom && number < deafTo && (side || !jamsOne)) {
            jammed[side] = jams;
            return;
        }
        const uint32_t told = number >= muteFrom && number < muteTo ? 0 : 1;
        if (!sends(side)) return wrong("a command without clocks");
        if ((l[0x04] & 5) != 5 || (l[0x3c] >> 26 & 5) != 5 || l[0x3c] >> 31 || l[0x4c] != memory.size() || memory.size() % 4 || l[0x48] != 0xba900000) return wrong("a command in the wrong way");
        if (!lineIs || now - roseAt < 5) return wrong("a command to a glass in its reset");
        if (memory[2] == 0x39) {                                                // a long one: length, type, last and long, bytes, filled up
            const uint32_t count = memory[0] | memory[1] << 8;
            if (memory[3] != 0xc0 || memory.size() != ((4 + count + 3) & ~3u)) return wrong("a long command in the wrong format");
            for (size_t i = 4 + count; i < memory.size(); ++i) if (memory[i] != 0xff) wrong("a long command is not filled up");
            if (!sleeps[side]) wrong("setup of a glass that is awake");
            setup[side].emplace_back(memory.begin() + 4, memory.begin() + 4 + count);
            l[0x110] |= told;
            return;
        }
        if (memory.size() != 4 || memory[1] || memory[2] != 0x05 || memory[3] != 0x80) return wrong("a command in the wrong format");
        switch (memory[0]) {
        case 0x28: shows[side] = false; break;
        case 0x29: if (now - wokeAt < (blank[side] ? 105 : 120) - 0.001) wrong("display on too early"); shows[side] = !sleeps[side] && (!blank[side] || isSetUp(side)); break;
        case 0x10: if (shows[side]) wrong("sleep in with the display on"); sleeps[side] = true; touch[side] = false; sleptAt = now; break;
        case 0x11: if (now - sleptAt < 119.999) wrong("sleep out too early"); if (sleeps[side]) wokeAt = now; sleeps[side] = false; touch[side] = blank[side] && isSetUp(side); break;
        default: wrong("an unknown command");
        }
        l[0x110] |= told;
    }
    bool supplied() { return origin.own; }
    bool wide = true;
    int pathFails = 0, pathAsks = 0;
    bool path(bool lit)
    {
        ++pathAsks;
        if (!lit && (engine[0] || engine[1] || on(0x8010) || on(0x8020))) wrong("a narrow way while the controller runs");
        pass(0.3);
        if (pathFails) return --pathFails, false;
        wide = lit;
        return true;
    }
    bool supply(bool lit)
    {
        if (!lit && (origin.high() || on(0x8010) || on(0x8020))) wrong("less voltage than what runs needs");
        pass(0.3);
        if (origin.noAnswer) return --origin.noAnswer, false;
        origin.lit = lit;
        return true;
    }
    uint32_t cc(uint32_t at)
    {
        auto &o = origin;
        if (power.count(at)) return power[at];
        if (at == 0x9004 || at == 0xb004) return power[at - 4] >> 31 ? 1u << 16 : 1u << 15;
        if (branch.count(at)) return branch[at];
        if (at == 0 || at == 0x1000) {
            uint32_t &mode = o.word[at];
            const bool runs = (o.word[at + 4] & 1) && now - o.run[at >> 12] >= 0.05 && !(o.noLock && !(mode >> 31));
            return mode = (mode & 0x7fffffff) | uint32_t(runs) << 31;
        }
        if (at == 0x8164 || at == 0x8378) {
            const int i = at != 0x8164;
            const bool forced = o.word[at] & 2, turns = forced || (i ? true : on(0x8010) || on(0x8020));
            if (o.word[at] & 1 && turns && !(o.stuck && i)) {
                if (!o.gives(Origin::behind(o.taken[i])) || !o.gives(Origin::behind(o.word[at + 4]))) wrong("a source switches to or from a clock that does not run");
                else o.taken[i] = o.word[at + 4], o.word[at] &= ~1u;
            }
            return o.word[at] = (o.word[at] & 3) | (turns ? 0 : 0x80000000);
        }
        return o.word.count(at) ? o.word[at] : clock[at];
    }
    void cc(uint32_t at, uint32_t value)
    {
        if (power.count(at)) return switchPower(at, value);
        if (branch.count(at)) return void(branch[at] = (value & 1) | (value & 1 ? 0 : 0x80000000));
        if (auto &o = origin; o.word.count(at)) {
            if (at == 4 || at == 0x1004) {
                const int g = at >> 12;
                if ((value & 1) && !o.lit) wrong("a generator starts without the voltage");
                if (!(value & 1)) for (const uint32_t choice : o.taken) if (Origin::behind(choice) == g) wrong("a generator stops under a clock");
                if ((value & 1) && !(o.word[at] & 1)) o.run[g] = now, o.noLock -= o.noLock > 0 && ++lockless > 0;
            }
            o.word[at] = value;
            return;
        }
        if ((value & 1) && (at == 0x8010 || at == 0x8020) && (!o_ready())) return wrong("the controller's clock without its generator or voltage");
        if (at == stuckClock) return;
        if ((value & 1) && at >= 0x8044 && at <= 0x8050 && !gives(at >= 0x804c)) return wrong("a link's clock without its transmitter");
        if ((value & 1) && (at == 0x8004 || at == 0x8008) && !gives(at == 0x8008)) return wrong("a pixel clock without its transmitter");
        if (!(value & 1) && (engine[0] || engine[1])) wrong("a clock stops under a running engine");
        clock[at] = (value & 1) | (value & 1 ? 0 : 0x80000000);
    }
    uint32_t command(const uint8_t *bytes, uint32_t length) { memory.assign(bytes, bytes + length); return 0xba900000; }
    void restart() { ++restarts; if (!wide) wrong("pictures through the narrow way"); if (engine[0]) wrong("settings after the start"); if (!on(0x8010)) wrong("settings without the clock"); }
    void us(uint32_t n) { pass(n / 1000.0); }
    void ms(uint32_t n) { while (n--) pass(1); }

    bool awake() { return engine[0] && engine[1] && shows[0] && shows[1] && !sleeps[0] && !sleeps[1] && link[0][0x04] == 0x1f7 && link[1][0x04] == 0x1f7 &&
                          link[0][0x3c] == 0x14000000 && on(0x8010) && on(0x8020) && on(0x8040) && sends(0) && sends(1) && sendersAre(true) && originIs(true); }
    bool asleep() { return !engine[0] && !engine[1] && sleeps[0] && sleeps[1] && !(link[0][0x04] & 7) && !(link[1][0x04] & 7); }
};

int main()
{
    for (uint32_t depth = kGlass; depth <= kDeepest; ++depth) {                 // down and up, twice, as deep as each of them
        Model m;
        PanelSleep<Model> p(m);
        for (int i = 0; i < 2; ++i) {
            CHECK(p.down(depth) && p.depth == depth && m.asleep());
            CHECK(m.on(0x8044) == (depth < kLinks) && m.on(0x8010) == (depth < kController) && m.on(0x8020) == (depth < kController));
            CHECK((depth >= kDomain || m.sendersAre(depth < kSenders)) && m.originIs(depth < kSupplies) && m.wide == (depth < kPath));
            CHECK(m.lives() == (depth < kDomain) && m.offs == (depth < kDomain ? 0 : i + 1));
            m.ms(5000);
            CHECK(p.up() && !p.depth && m.awake() && m.restarts == i + 1 && m.settingsAre());
            CHECK(depth < kDomain || (m.announced() && p.power().lost > 300 && !p.power().stubborn && !p.power().others && m.link[0][0x1e4] == 1 && m.link[1][0x1e4] == 1));
            CHECK(!m.on(0x8058));                                               // stays as it was
        }
        CHECK(!m.errors && !p.failures && p.sleeps == 2);
        CHECK(!m.phyTouched == (depth < kSenders));                             // as deep as it was tested: nothing new is touched
    }
    for (uint32_t depth = kGlass; depth <= kDeepest; ++depth) {                 // from its reset, with everything Lenovo's start has: then the touch half scans as well
        Model m;
        m.fromReset = true;
        PanelSleep<Model> p(m);
        for (int i = 0; i < 3; ++i) {
            CHECK(p.down(depth) && m.asleep() && !m.touch[0] && m.lineIs);
            m.ms(5000);
            CHECK(p.up() && m.awake() && m.lineIs && m.touch[0] && m.touch[1] && m.isSetUp(0) && m.isSetUp(1));
        }
        CHECK(!m.errors && !p.failures && m.lineMoves == 12);
    }
    {                                                                           // without it only the picture comes back, and nobody touches the line
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kGlass) && p.up() && m.awake() && !m.touch[0] && !m.touch[1] && !m.lineMoves && !m.errors);
    }
    {                                                                           // the line does not answer once: again from the beginning; never: asleep, and it says so
        Model m;
        m.fromReset = true;
        PanelSleep<Model> p(m);
        CHECK(p.down(kController));
        m.lineFails = 1;
        CHECK(p.up() && m.awake() && m.touch[0] && p.failures == 1 && !strcmp(p.failed, "reset line"));
        CHECK(p.down(kController));
        m.lineFails = 2;
        CHECK(!p.up() && p.depth == kGlass && p.up() && m.awake() && m.touch[1] && !m.errors);
    }
    {                                                                           // one of the setup commands is not sent: the whole start again
        Model m;
        m.fromReset = true;
        PanelSleep<Model> p(m);
        CHECK(p.down(kLinks));
        m.deafFrom = m.commands + 9, m.deafTo = m.commands + 10;
        CHECK(p.up() && m.awake() && m.touch[0] && m.touch[1] && p.failures == 1 && !strcmp(p.failed, "setup") && !m.errors);
    }
    {                                                                           // a word that nobody here knows, a setting that does not take its value: both are named
        Model m;
        m.set.mdp[0x18e200] = 7;
        PanelSleep<Model> p(m);
        CHECK(p.down(kDomain) && !m.lives());
        m.locked = 0x103004;
        CHECK(p.up() && m.awake() && p.power().others == 1 && p.power().stubborn == 1 && p.power().names == 2 && !m.errors);
        CHECK((p.power().named[0] & 0xfffffff) == 0x18e200 && (p.power().named[1] & 0xfffffff) == 0x103004 && m.set.mdp[0x18e200] == 0);
    }
    {                                                                           // a domain that keeps everything after all: nothing is written but the port's own clock and what announces it
        Model m;
        m.forgets = false;
        PanelSleep<Model> p(m);
        CHECK(p.down(kDomain) && !m.lives() && p.up() && m.awake() && m.settingsAre() && p.power().lost == 1 && p.power().settings > 4000 && !m.errors);
    }
    {                                                                           // for a monitor and back while the glass sleeps, twice: the hosts' settings are kept meanwhile
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kDomain) && !m.lives());
        for (int i = 0; i < 2; ++i) {
            CHECK(p.deeper(kLinks) && p.depth == kLinks && m.lives() && m.on(0x8010) && m.wide && !(m.set.bus[0x208] & 1) && !m.linkClock() && m.asleep());
            CHECK(p.deeper(kDomain) && p.depth == kDomain && !m.lives() && !m.wide);
        }
        CHECK(p.up() && m.awake() && m.settingsAre() && !m.errors && !p.failures);
    }
    for (uint32_t from = kGlass; from < kDomain; ++from) {                      // asked for while it sleeps less deep already
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(from) && p.deeper(kDomain) && p.depth == kDomain && !m.lives() && p.deeper(from) && p.depth == from && m.lives());
        CHECK(p.up() && m.awake() && m.settingsAre() && !m.errors && !p.failures);
    }
    {                                                                           // it does not come on: nothing behind it is touched, and it is asked again
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kDomain));
        m.staysOff = 2;
        CHECK(!p.up() && p.depth == kDomain && !p.deeper(kLinks) && p.depth == kDomain && !m.on(0x8010) && !m.linkClock() && !m.errors);
        CHECK(p.up() && m.awake() && m.settingsAre() && !m.errors && p.failures == 2);
    }
    {                                                                           // it does not go off: on again, the rest sleeps, and pictures come back
        Model m;
        m.holdsOn = 1;
        PanelSleep<Model> p(m);
        CHECK(p.down(kDomain) && p.depth == kPath && m.lives() && m.asleep() && p.failures == 1 && !m.offs);
        CHECK(p.deeper(kDomain) && p.depth == kDomain && !m.lives() && p.up() && m.awake() && m.settingsAre() && !m.errors);
    }
    {                                                                           // the port does not stop: it runs on, the rest sleeps; after three times nobody asks again
        Model m;
        m.portStuck = true;
        PanelSleep<Model> p(m);
        for (int i = 0; i < 5; ++i) CHECK(p.down(kDomain) && p.depth == kPath && m.lives() && m.asleep() && !(m.set.bus[0x208] & 1) && p.up() && m.awake() && m.settingsAre());
        CHECK(!m.errors && p.failures == 3 && !m.offs);
    }
    {                                                                           // no room to keep them, a colour table that cannot be kept, two paths for one panel: it stays on
        for (int why = 0; why < 3; ++why) {
            Model m;
            if (!why) m.noRoom = 1;
            if (why == 1) m.set.mdp[0x1067c0] |= 1;
            if (why == 2) m.set.mdp[0x210f4] = 2;
            PanelSleep<Model> p(m);
            CHECK(p.down(kDomain) && p.depth == kPath && m.lives() && m.asleep() && p.failures == 1 && p.up() && m.awake() && !m.errors);
        }
    }
    {                                                                           // a part of the rest stays on: then so does the domain
        Model m;
        m.stuckClock = 0x8044;
        PanelSleep<Model> p(m);
        CHECK(p.down(kDomain) && p.depth == kPath && m.lives() && p.up() && m.awake() && m.settingsAre() && !m.errors);
        Model n;
        n.origin.noAnswer = 1;
        PanelSleep<Model> q(n);
        CHECK(q.down(kDomain) && q.depth == kPath && n.lives() && q.up() && n.awake() && n.settingsAre() && !n.errors);
    }
    {                                                                           // the transmitters: deeper and back while the glass sleeps, for a monitor
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kController) && m.sendersAre(true));
        CHECK(p.deeper(kSenders) && p.depth == kSenders && m.sendersAre(false) && !m.on(0x8010));
        CHECK(p.deeper(kLinks) && p.depth == kLinks && m.on(0x8010) && !m.linkClock() && m.sendersAre(true));
        CHECK(p.up() && m.awake() && !m.errors && !p.failures);
    }
    {                                                                           // the clock generator does not lock twice: still asleep, and the third time it does it
        Model m;
        m.slowGenerators = 2;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSenders) && m.sendersAre(false));
        for (int i = 0; i < 2; ++i) CHECK(!p.up() && p.depth && !m.linkClock() && m.sendersAre(false) && m.asleep());
        CHECK(p.failures == 2 && p.up() && m.awake() && !m.errors);
    }
    {                                                                           // a reference that does not come: a monitor still gets the controller, the glass wakes up later
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSenders));
        m.lostReference = true;
        CHECK(!p.deeper(kLinks) && p.depth == kLinks && m.on(0x8010) && m.on(0x8040) && !m.linkClock() && m.asleep());
        CHECK(!p.up() && !p.up() && p.depth && !m.linkClock());
        m.lostReference = false;
        CHECK(p.up() && m.awake() && !m.errors);
    }
    {                                                                           // a link's clock that does not stop: its transmitter stays on
        Model m;
        m.stuckClock = 0x8044;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSenders) && m.sendersAre(true) && m.asleep() && p.up() && m.awake() && !m.errors);
    }
    {                                                                           // the supplies and generators: for a monitor and back
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSupplies) && m.originIs(false) && m.sendersAre(false));
        CHECK(p.deeper(kLinks) && m.originIs(true) && m.on(0x8010) && m.on(0x8020) && !m.linkClock());
        CHECK(p.deeper(kSupplies) && m.originIs(false) && p.up() && m.awake() && !m.errors && !p.failures);
    }
    {                                                                           // the power controller does not answer: no clock starts, asleep until it does
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSupplies));
        m.origin.noAnswer = 2;
        CHECK(!p.up() && p.depth == kSupplies && !m.on(0x8010) && !p.deeper(kLinks) && p.depth == kSupplies && !m.on(0x8010) && !m.linkClock() && !m.origin.high());
        CHECK(p.up() && m.awake() && !m.errors && p.failures == 2);
    }
    {                                                                           // no answer on the way down: everything of this step comes back, the rest sleeps
        Model m;
        m.origin.noAnswer = 1;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSupplies) && m.asleep() && m.originIs(true) && !m.sendersAre(true));
        CHECK(p.up() && m.awake() && !m.errors && p.failures == 1);
    }
    {                                                                           // the way to the memory: wide again before a monitor or a picture uses it
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kPath) && !m.wide && p.deeper(kLinks) && m.wide && m.on(0x8010) && p.deeper(kPath) && !m.wide && p.up() && m.wide && m.awake());
        CHECK(!m.errors && !p.failures && m.pathAsks == 4);
        CHECK(p.down(kPath));
        m.pathFails = 2;                                                        // no answer on the way up: nothing else starts, asked again
        CHECK(!p.up() && p.depth == kPath && !m.on(0x8010) && !m.origin.lit && !p.up() && p.up() && m.wide && m.awake() && !m.errors && p.failures == 2);
        m.pathFails = 1;                                                        // none on the way down: asleep all the same, and wide is asked for on the way up
        CHECK(p.down(kPath) && m.asleep() && p.failures == 3 && p.up() && m.wide && m.awake() && !m.errors);
    }
    {                                                                           // the supplies stay up: so does the way
        Model m;
        m.origin.own = false;
        PanelSleep<Model> p(m);
        CHECK(p.down(kPath) && m.asleep() && m.wide && !m.pathAsks && p.up() && m.awake() && !m.errors);
    }
    {                                                                           // a generator that does not lock once
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSupplies));
        m.origin.noLock = 1000;
        CHECK(!p.up() && p.depth == kSupplies && !m.on(0x8010));
        m.origin.noLock = 0;
        CHECK(p.up() && m.awake() && !m.errors);
    }
    {                                                                           // the bus's source does not go to the crystal: both stay, and so does the voltage
        Model m;
        m.origin.stuck = true;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSupplies) && m.asleep() && m.origin.lit && m.origin.word[0x8168] == 0x100105 && p.failures == 1);
        m.origin.stuck = false;
        CHECK(p.up() && m.awake() && !m.errors);
    }
    {                                                                           // supplies that the display has never asked for are not its own to lower
        Model m;
        m.origin.own = false;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSupplies) && m.asleep() && m.origin.lit && m.origin.word == m.origin.found && p.failures == 1 && p.up() && m.awake() && !m.errors);
    }
    {                                                                           // not as the boot loader leaves them: they stay on, the rest sleeps
        Model m;
        m.sender[1].word[0x24] = m.sender[1].found[0x24] = 0x1f;
        PanelSleep<Model> p(m);
        CHECK(p.down(kSenders) && m.asleep() && m.sendersAre(true) && p.failures == 1 && !m.on(0x8010));
    }
    {                                                                           // up at once after down: still 120 ms in between, or the glass ignores it
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kController) && p.up() && m.awake() && !m.errors);
        const double from = m.now;
        CHECK(p.down(kController));
        printf("down takes %.0f ms", m.now - from);
        m.ms(100);
        const double then = m.now;
        CHECK(p.up());
        printf(", up %.0f ms\n", m.now - then);
        CHECK(m.now - then < 200 && !m.errors);
    }
    {                                                                           // a monitor comes and goes while the glass sleeps
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kController) && !m.on(0x8010));
        p.deeper(kLinks);
        CHECK(m.on(0x8010) && m.on(0x8040) && !m.on(0x8044) && m.asleep());
        p.deeper(kController);
        CHECK(!m.on(0x8010) && m.asleep() && p.up() && m.awake() && !m.errors);
    }
    for (int from = 1; from <= 2; ++from) {                                     // display off or sleep in is never sent: awake as before
        Model m;
        m.deafFrom = from, m.deafTo = from + 1;
        PanelSleep<Model> p(m);
        CHECK(!p.down(kController) && !p.depth && p.failures == 1 && m.awake() && !m.errors);
        CHECK(p.down(kController) && m.asleep() && p.up() && m.awake() && !m.errors);
    }
    for (int from = 1; from <= 2; ++from) for (const bool one : {false, true}) for (const bool anew : {false, true}) {
        Model m;                                                                // the same, and the link sends nothing more: it cannot be woken, so it sleeps
        m.jams = true, m.jamsOne = one, m.fromReset = anew, m.deafFrom = from, m.deafTo = from + 1;
        PanelSleep<Model> p(m);
        CHECK(p.down(kController) && p.depth == kController && p.sleeps == 1 && p.failures == 1 && !m.engine[0] && !m.engine[1] && !m.on(0x8010) && !m.errors);
        CHECK(p.up() && !p.depth && m.awake() && !m.errors);
        CHECK(p.down(kController) && m.asleep() && p.up() && m.awake() && !m.errors);
    }
    for (int from = 1; from <= 2; ++from) {                                     // heard, but nobody says so: awake as before
        Model m;
        m.muteFrom = from, m.muteTo = from + 1;
        PanelSleep<Model> p(m);
        CHECK(!p.down(kController) && !p.depth && p.failures == 1 && m.awake() && !m.errors);
    }
    {                                                                           // it cannot be woken and its pictures do not stop either: nothing is reset under them
        Model m;
        m.jams = m.stuckOn = true, m.deafFrom = 2, m.deafTo = 3;
        PanelSleep<Model> p(m);
        CHECK(!p.down(kController) && !p.depth && !m.errors);
    }
    {                                                                           // the engines do not stop: awake as before
        Model m;
        m.stuckOn = true;
        PanelSleep<Model> p(m);
        CHECK(!p.down(kController) && p.failures == 1 && m.awake() && !m.errors);
    }
    {                                                                           // sleep out is lost once: the second one does it
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kLinks));
        m.deafFrom = m.commands + 1, m.deafTo = m.deafFrom + 1;
        CHECK(p.up() && p.failures == 1 && m.awake() && !m.errors);
    }
    {                                                                           // it is lost for longer: said so, and the next try does it
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kLinks));
        m.deafFrom = m.commands + 1, m.deafTo = m.deafFrom + 2;
        CHECK(!p.up() && p.depth && p.up() && !p.depth && m.awake() && !m.errors);
    }
    {                                                                           // the engines do not start at once
        Model m;
        PanelSleep<Model> p(m);
        CHECK(p.down(kController));
        m.stuckOff = true;
        CHECK(!p.up() && p.depth);
        m.stuckOff = false;
        CHECK(p.up() && m.awake() && !m.errors);
    }
    {                                                                           // a clock that does not stop costs power, no more
        Model m;
        m.stuckClock = 0x8004;
        PanelSleep<Model> p(m);
        CHECK(p.down(kController) && m.asleep() && p.failures == 1 && p.up() && m.awake() && !m.errors);
    }
    {                                                                           // not what the boot loader leaves: nothing is touched
        Model m;
        m.link[1][0x04] = 0x1f5;
        PanelSleep<Model> p(m);
        CHECK(!p.down(kController) && !m.commands && m.engine[0] && m.engine[1]);
    }
    printf(bad ? "%d failed\n" : "panel sleep: all good\n", bad);
    return bad != 0;
}
