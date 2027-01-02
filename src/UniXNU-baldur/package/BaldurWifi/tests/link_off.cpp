// SPDX-License-Identifier: BSD-2-Clause-Patent
// LinkOff.h against a machine that objects to what would stop the real one: a register behind a clock that is gone, a power domain that goes at all, a way
// to the memory that ends before its clocks, a PHY's clock that ends while it is still used, a memory side that never ends its work.
#include "../LinkOff.h"
#include <cstdio>
#include <map>
#include <string>
using namespace baldur_link;

static unsigned checks, bad;
#define CHECK(what) (++checks, (what) ? (void)0 : (void)(++bad, printf("line %d: %s\n", __LINE__, #what)))

constexpr uint32_t kOthersA = 1u << 3, kOthersB = 0x04000080u, kOthersC = 1u, kOtherDomain = 1u << 1;   // audio, haptics, the card reader, PCIe 1

struct Machine {
    std::map<uint32_t, uint32_t> words[9];
    bool path = true, reset = false, chip = true, linkAnswers = true, meddler = false, stubborn = false, deaf = false;
    uint32_t kept = 0;
    unsigned waited = 0;
    std::string did;
    Machine()
    {
        words[Votes] = {{kVotesA, kVotesABits | kOthersA}, {kVotesB, kVotesBBits | kPipeVote | kOthersB}, {kVotesC, kVotesCBits | kOthersC}, {kDomainVotes, kOtherDomain}};
        words[Gcc] = {{kCoreDomain, 0xfa22f800}, {kPhyDomain, 0xfa222800}, {kPipeSource, 0}};     // as the way up leaves them
        words[Tcsr] = {{kReferenceClock, 0x11}};
        words[Parf] = {{kParfLtssm, 1u << 8 | 0x11}, {kParfPhyCtrl, 0x100}, {kParfPmState, 0x40}};
        words[Phy] = {{kPhyStart, 3}, {kPhySoftReset, 0}, {kPhyPowerDown, 1}};        // the PHY's registers need its aux clock as well
        words[Dbi] = {{kElbiControl, 0}};
        words[Atu] = {{0x004, 1u << 31}, {0x204, 1u << 31}};
        words[Ways] = {{kMemorySide, 0x88100000}};
        words[Gcc][kCoreReset] = 0;
        words[Manager] = {{kManagerPower, 0}, {kManagerMask, 0}};      // as macOS found them
        settle();
    }
    bool clocks() { return (words[Votes][kVotesB] & kVotesBBits) == kVotesBBits && (words[Votes][kVotesA] & kMemoryClocks) == kMemoryClocks; }
    // What the chip does (tried by hand, 1 January 2027): with the PHY's pipe and aux clocks the core asks for the memory's side, and keeps asking until it is reset without them.
    void settle()
    {
        if (words[Votes][kVotesB] & kPipeVote && words[Votes][kVotesC] & kVotesCBits && clocks()) words[Ways][kMemorySide] = 0x08100000;
    }
    bool domain(uint32_t at) { return words[Gcc][at] >> 31; }
    void reachable(Area area)
    {
        if (area == Parf || area == Phy || area == Dbi || area == Atu) CHECK(clocks() && domain(kCoreDomain) && domain(kPhyDomain));
        if (area == Phy) CHECK(words[Votes][kVotesC] & kVotesCBits);
    }
    uint32_t read(Area area, uint32_t at)
    {
        reachable(area);
        CHECK(words[area].count(at));
        return words[area][at];
    }
    void write(Area area, uint32_t at, uint32_t value)
    {
        reachable(area);
        CHECK(words[area].count(at));
        const uint32_t before = words[area][at];
        words[area][at] = value;
        if (area == Manager) {
            CHECK(value == 1 && (at == kManagerPower || words[Manager][kManagerPower]));       // the vendor's order: what it says, then that it counts
            if (deaf) words[area][at] = before;
            did += "aside ";
        }
        if (area == Dbi && at == kElbiControl) {
            CHECK(!reset && chip && value == (before ? 0 : kElbiTurnOff));
            did += value ? "turn-off " : "order-back ";
            if (value && linkAnswers) words[Parf][kParfLtssm] = 1u << 8 | kStateL2;
        }
        if (area == Parf && at == kParfLtssm && !(value & 1u << 8)) did += "training-off ", settle();
        if (area == Phy && at == kPhyStart) CHECK(value == 0 && (words[Gcc][kPipeSource] & 3) == 2);
        if (area == Votes && at == kVotesA) CHECK((value & ~kVotesABits) == kOthersA && ((value & kVotesABits) == kMemoryClocks || bool(value & kMemoryClocks) == bool(kept & KeepMemoryClocks)));
        if (area == Votes && at == kVotesB) {
            CHECK((value & ~(kVotesBBits | kPipeVote)) == kOthersB);
            if (!(value & kVotesBBits)) {
                CHECK(!(words[Votes][kVotesC] & kVotesCBits) && !(words[Votes][kVotesA] & kVotesABits & ~(kept & KeepMemoryClocks ? kMemoryClocks : 0)));    // the link's own clocks last
                did += "clocks ";
                if (meddler) words[Votes][kVotesB] |= 1u << 5;  // a driver without a lock writes back what it had read before
            } else {
                CHECK(!(value & kPipeVote) && (value & kVotesBBits) == kVotesBBits && !words[Phy][kPhyStart]);
                did += "pipe ";
            }
        }
        if (area == Votes && at == kVotesC) {
            CHECK((value & ~kVotesCBits) == kOthersC && clocks());
        }
        CHECK(!(area == Gcc && at != kPipeSource && at != kCoreReset));
        if (area == Gcc && at == kCoreReset && value & 1u) {    // everything of the core is as after its first start, also what the link's rest had been told
            CHECK(clocks() && reset && !words[Phy][kPhyStart] && words[Parf][kParfPhyCtrl] == 0x100);
            words[Ways][kMemorySide] = 0x88100000;
            if (stubborn) words[Ways][kMemorySide] = 0x08100000;
            settle();
            did += "core-reset ";
        }
        if (area == Parf) CHECK(!(words[Gcc][kCoreReset] & 1u));
        if (area == Votes && at == kDomainVotes) {              // the domains: only when asked for, after everything that lives in them, and PCIe 1's vote stays
            CHECK(kept & DomainsToo && !clocks() && value == (kOtherDomain | kDomainVoteBits) && reset);
            for (const uint32_t domain : {kCoreDomain, kPhyDomain}) words[Gcc][domain] &= ~(1u << 31);
            did += "domains ";
        }
        if (area == Tcsr) CHECK(value == 0x10);
    }
    void line(Line line, bool high)
    {
        CHECK(!high);
        if (line == EndpointReset) reset = true, did += "reset ";
        else CHECK(reset), chip = false, did += "chip ";
    }
    void memoryPath(bool on)
    {
        CHECK(!on && !(words[Votes][kVotesB] & (kVotesBBits | kPipeVote)));
        path = on;
        did += "path ";
    }
    void wait(uint32_t microseconds) { waited += microseconds; }
};

int main()
{
    {   // the controller beside the link: both registers, no matter how they were found, and nothing else of the link is touched
        Machine m;
        CHECK(managerAside(m) && m.did == "aside aside " && m.words[Manager][kManagerPower] == 1 && m.words[Manager][kManagerMask] == 1);
        CHECK(managerAside(m));                                 // the link comes up again
        m.deaf = true, m.words[Manager][kManagerMask] = 0;
        CHECK(!managerAside(m));
    }
    {
        Machine m;
        LinkOff<Machine> off(m);
        CHECK(off.run(true) && off.restedFirst && off.votesGone && off.memoryRests && m.domain(kCoreDomain) && m.domain(kPhyDomain) && !m.words[Gcc][kCoreReset]);
        CHECK(m.did == "turn-off order-back training-off reset chip pipe core-reset clocks path ");
        CHECK(!m.words[Dbi][kElbiControl]);                     // still there, the port sends it over the next link, and that sleeps before the first read
    }
    {   // an endpoint that does not answer is switched off all the same, after 10 ms
        Machine m;
        m.linkAnswers = false;
        LinkOff<Machine> off(m);
        CHECK(off.run(true) && !off.restedFirst && off.polls == 10 && off.state == kStateL0 && m.waited < 15000 && !m.words[Dbi][kElbiControl]);
        CHECK(off.before == kStateL0 && off.port == 0x40);
    }
    {   // for a test it gets as long as the vendor's driver gives it, and no longer
        Machine m;
        m.linkAnswers = false, m.kept = WaitLong;
        LinkOff<Machine> off(m);
        CHECK(off.run(true, WaitLong) && !off.restedFirst && off.polls == 100 && m.waited > 100000 && m.waited < 105000 && !m.words[Dbi][kElbiControl]);
    }
    {   // no link: nothing is sent over it
        Machine m;
        LinkOff<Machine> off(m);
        CHECK(off.run(false) && m.did == "training-off reset chip pipe core-reset clocks path ");
    }
    {   // a vote that is back: the way to the memory stays
        Machine m;
        m.meddler = true;
        LinkOff<Machine> off(m);
        CHECK(!off.run(true) && !off.votesGone && m.path);
    }
    {   // the memory side that works on all the same is said
        Machine m;
        m.stubborn = true;
        LinkOff<Machine> off(m);
        CHECK(off.run(true) && off.votesGone && !off.memoryRests);
    }
    for (uint32_t keep = 0; keep < 16; ++keep) {                 // the lab: exactly what is named stays
        Machine m;
        m.kept = keep;
        LinkOff<Machine> off(m);
        CHECK(off.run(true, keep) && m.path == bool(keep & KeepPath) && m.chip == bool(keep & KeepChip) && m.reset);
        CHECK((m.words[Votes][kVotesA] & kVotesABits) == (keep & KeepMemoryClocks ? kMemoryClocks : 0));
        CHECK(off.domainsGone == bool(keep & DomainsToo) && m.domain(kCoreDomain) == !(keep & DomainsToo) && m.domain(kPhyDomain) == !(keep & DomainsToo));
    }
    printf("link off: %u checks, %u bad\n", checks, bad);
    return bad != 0;
}
