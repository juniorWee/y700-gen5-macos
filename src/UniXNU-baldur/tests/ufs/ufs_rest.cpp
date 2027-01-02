// SPDX-License-Identifier: BSD-2-Clause-Patent
// The storage's rest in macOS's sleep (ShengUfs RootRest.h) against a model of the controller, its clocks and power domains, the link and the SMMU.
// The model ends the test where the tablet would stand still: a controller register touched without its clocks, a link command without the link's.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include "RootRest.h"

static const char *running = "";
#define check(what) ((what) ? (void)0 : (printf("%s: line %d: %s\n", running, __LINE__, #what), exit(1)))

struct Model {
    // What goes wrong, if anything.
    uint32_t stuckDoorbell = 0;             // reads until it clears; ~0: never
    bool enterFails = false, exitFails = false, linkDead = false, asleepDeaf = false, deadAfterEnter = false, timerStuck = false, forgets = false, smmuForgets = false, domainBusy = false;
    uint32_t deadClock = 0;
    // State.
    std::map<uint32_t, uint32_t> hc, cc, mmu;
    uint32_t bankOf[3] = {0x1175, 0x9abc0000, 0x80800000 | 28};
    int lane = 2;                           // 1: Hibern8
    bool crystal = true;                    // the PHY's reference clock
    uint64_t now = 0, idleSince = 0;
    unsigned exits = 0, enters = 0, linkCommands = 0;
    uint32_t held = 0x11111111;
    // The chip: its power mode, what it is told, and how it answers.
    bool asleep = false, background = true, chipMute = false, muteAfter = false;
    uint32_t refuses = 0, attention = 0, full = 0, late = 0;                            // sense bytes for SLEEP; how many times it says that it restarted, or that it is full
    unsigned sleeps_ = 0, wakes = 0;
    uint8_t type = 0, body[6] = {};

    Model()
    {
        for (const uint16_t at : ufs_rest::kHeld) hc[at] = held += 0x01010101;
        hc[0x34] = hc[0x60] = hc[0x80] = 1, hc[0x24] = 1, hc[0x30] = 0x10f, hc[0x18] = 10 | 3 << 10, hc[0x20] = hc[0x58] = hc[0x78] = 0;
        for (const auto &c : ufs_rest::kClocks) cc[c.at] = 1;
        cc[0x77028] = 0x80000003, cc[0x770f0] = 0x80000003;             // the hardware's own gating: "off" while idle although it is on
        for (const uint32_t source : ufs_rest::kSources) cc[source] = 0;
        cc[0x77004] = cc[0x9e000] = 0x80282000, cc[0x77008] = cc[0x9e004] = 1u << 16;
        mmu[0] = 0x200001, mmu[0x20] = 0x40000000 | 0xff;
        for (unsigned n = 0; n < 128; ++n) mmu[0x800 + 4 * n] = n < 9 ? 0x80000000 | (0x60 + n) : 0, mmu[0xc00 + 4 * n] = n;
    }
    bool clocked(uint32_t at) { return cc[at] & 1; }
    bool domains() { return !(cc[0x77004] & 1); }
    void timer() { if (hc[0x18] && !hc[0x58] && lane != 1 && now - idleSince > 10000) lane = 1; }

    uint32_t rd(uint32_t at)
    {
        check(clocked(0x77018) && clocked(0x77028) && clocked(0x770f0) && domains());
        timer();
        if (at == 0x58 && hc[at] && !type && stuckDoorbell != ~0u && !stuckDoorbell--) hc[at] = 0;
        return hc[at];
    }
    void wr(uint32_t at, uint32_t value)
    {
        check(clocked(0x77018) && clocked(0x77028) && clocked(0x770f0) && domains());
        check(at != 0x78);
        if (at == 0x58) {                   // only for the chip, one packet at a time, and the link's timer or the exit has it awake
            check(value == 1u << 30 && !hc[0x58] && type && (lane != 1 || hc[0x18]));
            lane = 2, hc[0x58] = value, late = 3;
            return;
        }
        if (at == 0x20) { hc[at] &= ~value; return; }
        if (at == 0x18 && value && timerStuck) return;
        hc[at] = value;
        if (at == 0x18 && value) idleSince = now;
        if (at != 0x90) return;
        ++linkCommands;
        check(clocked(0x7706c) && clocked(0x7702c) && clocked(0x77030) && !(cc[0x9e000] & 1) && crystal);
        if (linkDead || (asleepDeaf && lane == 1)) return;
        hc[0x20] |= 1u << 10, hc[0x98] = 0;
        if (value == 0x01) { check(hc[0x94] == 0x410000); hc[0x9c] = lane; }
        if (value == 0x17) { ++enters; if (enterFails) hc[0x98] = 3; else check(lane != 1), lane = 1, hc[0x20] |= 1u << 6; linkDead = linkDead || deadAfterEnter; }
        if (value == 0x18) { ++exits; if (exitFails) hc[0x98] = 9; else check(lane == 1), lane = 2, hc[0x20] |= 1u << 5; }
    }
    uint32_t clock(uint32_t at) { return cc[at]; }
    void clock(uint32_t at, uint32_t value)
    {
        for (const uint32_t source : ufs_rest::kSources) if (at == source) {
            check(!clocked(0x7702c) && !clocked(0x77030) && !clocked(0x770d8) && (value & 3) != 1 && domains());      // never under a running clock
            cc[at] = value;
            if ((value & 3) == 2) for (const uint32_t branch : {0x7702c, 0x77030, 0x770d8}) if (source == (branch == 0x7702c ? 0x77058u : branch == 0x77030 ? 0x77068u : 0x770ecu)) cc[branch] |= 1u << 31;
            return;
        }
        const bool phy = at == 0x9e000;
        if (at == 0x77004 || phy) {
            check(value & 1u << 11);        // never without its registers kept
            const bool down = value & 1;
            if (down) for (const auto &c : ufs_rest::kClocks) check(!clocked(c.at));
            if (down && !phy) check(cc[0x77018] >> 14 & 1 && cc[0x7707c] >> 14 & 1);        // the memory kept as well
            if (down && domainBusy) { cc[at] = value; return; }                             // somebody else holds it: it stays up
            cc[at] = value, cc[at + 4] = down ? 1u << 15 : 1u << 16;
            return;
        }
        check(!(value >> 27));              // status bits are not written
        const bool symbol = at == 0x7702c || at == 0x77030 || at == 0x770d8;
        if (symbol && !(value & 1) && lane == 1) { cc[at] = value; return; }                // its source is gone: it does not come to its end
        cc[at] = (value & 1) && at != deadClock ? value | (value & 2 ? 1u << 31 : 0) : value | 1u << 31;
    }
    uint32_t packet(uint8_t what, const uint8_t *bytes)
    {
        check(!hc[0x58] && !type);
        type = what, memcpy(body, bytes, what == ufs_rest::kScsi ? 6 : 2);
        return 1u << 30;
    }
    int answer(uint8_t what, uint32_t *value)
    {
        check(what == type && type);
        if (chipMute || (late && late--)) return ufs_rest::kNotYet;
        const bool query = type == ufs_rest::kQuery;
        type = 0, hc[0x58] = 0, idleSince = now;
        if (query) {
            check(!asleep && body[1] == 4 && body[0] >= 5 && body[0] <= 7);
            if (body[0] == 5) *value = background; else background = body[0] == 6;
            return 0;
        }
        check(body[0] == 0x1b && !body[1] && !body[2] && !body[3] && !body[5] && (body[4] == 0x10 || body[4] == 0x20));
        *value = 0;
        if (attention) { --attention, *value = 0x62900; return 2; }
        if (full) { --full; return 0x28; }
        if (body[4] == 0x10) { check(asleep), asleep = false, ++wakes; return 0; }
        check(!asleep && !background);      // as Linux: never with work of its own under way
        if (refuses) { *value = refuses; return 2; }
        asleep = true, ++sleeps_, chipMute = muteAfter;
        return 0;
    }
    bool reference() { return crystal; }
    void reference(bool on)                 // the PHY sleeps while it goes and comes: Hibern8, and no clock of the storage runs
    {
        check(lane == 1 && on != crystal);
        for (const auto &c : ufs_rest::kClocks) check(!clocked(c.at));
        crystal = on;
    }
    uint32_t smmu(uint32_t at) { return mmu[at]; }
    uint32_t bank(unsigned n) { return bankOf[n]; }
    void us(unsigned n) { now += n; }

    void sleeps() { if (forgets) hc[0x50] = 0; if (smmuForgets) mmu[0xc00 + 4 * 3] = 0x20000; }
    bool allOff() { for (const auto &c : ufs_rest::kClocks) if (cc[c.at] & 1) return false; return true; }
    bool allStand() { for (const auto &c : ufs_rest::kClocks) if (!(cc[c.at] >> 31)) return false; return true; }
    bool allOn() { for (const auto &c : ufs_rest::kClocks) if (!(cc[c.at] & 1)) return false; return true; }
};

static void whole(ufs_rest::Depth depth, bool timed)
{
    const bool domains = depth >= ufs_rest::kDomains, chip = depth == ufs_rest::kChip;
    running = chip ? timed ? "with the chip, its link by its timer" : "with the chip" : depth == ufs_rest::kReference ? "with the reference clock" : domains ? timed ? "with the domains, by its timer" : "with the domains" : timed ? "clocks, by its timer" : "clocks";
    Model m;
    if (timed) m.lane = 1;
    const auto before = m.hc;
    const auto clocks = m.cc;
    ufs_rest::Kept k;
    check(!ufs_rest::down(m, k, depth));
    check(m.crystal == (depth < ufs_rest::kReference));
    const bool slept = timed && !chip;      // a command for the chip has woken the link
    check(k.resting && k.timed == slept && k.told == !slept && m.enters == !slept);
    check(m.asleep == chip && k.chip == chip && !k.refused && m.background == !chip);
    check(m.allOff() && m.allStand() && m.lane == 1);
    check((m.cc[0x77004] & 1) == domains && (m.cc[0x9e000] & 1) == domains);
    m.sleeps();
    check(!ufs_rest::up(m, k));
    check(m.crystal && !k.resting && m.allOn() && m.domains() && m.lane == 2 && m.exits == 1);
    check(!m.asleep && m.background && m.wakes == chip && m.sleeps_ == chip);
    for (const uint32_t at : {0x18, 0x24, 0x34, 0x50, 0x54, 0x58, 0x60, 0x70, 0x78, 0x80}) check(m.hc[at] == before.at(at));
    if (!domains) check(m.cc == clocks);
    check(m.now < (chip ? 2000u : 1000u));  // a sleep's end does not wait for it
    // And once more, with what the first time left.
    check(!ufs_rest::down(m, k, depth) && !ufs_rest::up(m, k) && m.crystal && m.lane == 2 && m.hc[0x18] == before.at(0x18));
}

static void refuses(const char *what, void (*wrong)(Model &), const char *why)
{
    running = what;
    Model m;
    wrong(m);
    const uint32_t timer = m.hc[0x18];
    ufs_rest::Kept k;
    const char *said = ufs_rest::down(m, k, ufs_rest::kReference);
    check(said && strstr(said, why));
    check(!k.resting && m.allOn() && m.domains() && m.hc[0x18] == timer);
    check(!ufs_rest::up(m, k));             // nothing to do, nothing done
}

static void stays(const char *what, void (*wrong)(Model &), const char *why, uint32_t code)
{
    running = what;
    Model m;
    ufs_rest::Kept k;
    check(!ufs_rest::down(m, k, ufs_rest::kReference));
    wrong(m);
    m.sleeps();
    const unsigned before = m.linkCommands;
    const char *said = ufs_rest::up(m, k);
    check(said && strstr(said, why) && k.code == code && k.resting);
    if (strstr(why, "forgotten") || strstr(why, "clock")) check(m.linkCommands == before);
}

int main()
{
    for (const auto depth : {ufs_rest::kLinkAndClocks, ufs_rest::kDomains, ufs_rest::kReference, ufs_rest::kChip}) for (const bool timed : {false, true}) whole(depth, timed);
    running = "a command under way ends first";
    {
        Model m;
        m.hc[0x58] = 0x80, m.stuckDoorbell = 40;
        ufs_rest::Kept k;
        check(!ufs_rest::down(m, k, ufs_rest::kLinkAndClocks) && k.resting && !ufs_rest::up(m, k));
    }
    running = "no timer before, none after";
    {
        Model m;
        m.hc[0x18] = 0;
        ufs_rest::Kept k;
        check(!ufs_rest::down(m, k, ufs_rest::kLinkAndClocks) && !ufs_rest::up(m, k) && !m.hc[0x18] && m.lane == 2);
    }
    running = "a domain that stays up";
    {
        Model m;
        m.domainBusy = true;
        ufs_rest::Kept k;
        check(!ufs_rest::down(m, k, ufs_rest::kReference) && k.resting && k.domains == 1);
        check(!ufs_rest::up(m, k) && m.allOn() && m.domains() && !(m.cc[0x9e000] & 1));
    }
    refuses("a command never ends", [](Model &m) { m.hc[0x58] = 1, m.stuckDoorbell = ~0u; }, "under way");
    refuses("an error stands", [](Model &m) { m.hc[0x20] = 1u << 16; }, "error");
    refuses("the controller is off", [](Model &m) { m.hc[0x34] = 0; }, "does not run");
    refuses("Hibern8 refused", [](Model &m) { m.enterFails = true; }, "does not go");
    refuses("a link that sleeps by its timer answers nobody", [](Model &m) { m.asleepDeaf = true, m.lane = 1; }, "does not answer");
    refuses("a link that does not answer at all", [](Model &m) { m.linkDead = true; }, "does not answer");
    running = "a link that we sent to sleep and that is silent then: nobody is told that it works";
    {
        Model m;
        m.deadAfterEnter = true;
        ufs_rest::Kept k;
        check(ufs_rest::down(m, k, ufs_rest::kReference) && k.resting && m.allOn());
    }
    running = "its timer does not come back: the same";
    {
        Model m;
        m.linkDead = m.timerStuck = true;
        ufs_rest::Kept k;
        check(ufs_rest::down(m, k, ufs_rest::kReference) && k.resting && m.allOn());
    }
    stays("a clock does not come back", [](Model &m) { m.deadClock = 0x77018; }, "clock", 0x77018);
    stays("the list is gone", [](Model &m) { m.forgets = true; }, "forgotten a register", 0x50);
    stays("the SMMU is empty", [](Model &m) { m.smmuForgets = true; }, "forgotten a stream", 3);
    stays("Hibern8 is not left", [](Model &m) { m.exitFails = true; }, "does not leave", 9);
    running = "a chip that would not sleep: the rest goes on without it, and it works in the background as before";
    {
        Model m;
        m.refuses = 0x52400;
        ufs_rest::Kept k;
        check(!ufs_rest::down(m, k, ufs_rest::kChip) && k.resting && !k.chip && k.refused == 0x52400 && m.background && !m.crystal);
        check(!ufs_rest::up(m, k) && !m.wakes && m.allOn());
    }
    running = "a chip that restarted says so first, and a full one is asked again";
    {
        Model m;
        m.attention = 1, m.full = 1;
        ufs_rest::Kept k;
        check(!ufs_rest::down(m, k, ufs_rest::kChip) && k.chip && m.asleep && !k.refused);
        m.attention = 2;
        check(!ufs_rest::up(m, k) && !m.asleep && m.background);
    }
    running = "a chip that may not work in the background is not told to afterwards";
    {
        Model m;
        m.background = false;
        ufs_rest::Kept k;
        check(!ufs_rest::down(m, k, ufs_rest::kChip) && m.asleep && !ufs_rest::up(m, k) && !m.asleep && !m.background);
    }
    running = "the link does not go: the chip is awake again before anybody goes on";
    {
        Model m;
        m.enterFails = true;
        ufs_rest::Kept k;
        check(ufs_rest::down(m, k, ufs_rest::kChip) && !k.resting && m.sleeps_ == 1 && !m.asleep && m.background && m.allOn());
    }
    running = "a chip that says nothing: nobody is told that it works";
    for (const bool after : {false, true}) {
        Model m;
        m.chipMute = !after, m.muteAfter = after;
        ufs_rest::Kept k;
        const char *said = ufs_rest::down(m, k, ufs_rest::kChip);
        if (!after) { check(said && k.resting && m.allOn()); continue; }
        check(!said && k.chip && (said = ufs_rest::up(m, k)) && strstr(said, "does not wake up") && k.resting);
    }
    running = "a crash while the chip sleeps: it is awake for the record";
    {
        Model m;
        ufs_rest::Kept k;
        check(!ufs_rest::down(m, k, ufs_rest::kChip) && ufs_rest::forCrash(m, k) && !m.asleep && m.allOn());
    }
    running = "a crash while it rests: it comes back for the record, and a crash while it works finds it as it is";
    {
        Model m;
        ufs_rest::Kept k = {};
        check(ufs_rest::forCrash(m, k) && m.allOn());
        check(!ufs_rest::down(m, k, ufs_rest::kReference) && !m.allOn());
        check(ufs_rest::forCrash(m, k) && !k.resting && m.allOn() && m.domains());
        check(!ufs_rest::down(m, k, ufs_rest::kReference) && ufs_rest::forCrash(m, k));             // and in the next sleep again
    }
    running = "a crash because it did not come back: it is not asked a second time";
    {
        Model m;
        ufs_rest::Kept k;
        check(!ufs_rest::down(m, k, ufs_rest::kReference));
        m.exitFails = true;
        check(ufs_rest::up(m, k) && k.resting);
        m.exitFails = false;
        check(!ufs_rest::forCrash(m, k) && k.resting);
    }
    printf("the storage's rest: good\n");
}
