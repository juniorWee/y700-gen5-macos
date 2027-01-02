// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of SleepLists.h against a controller that sends its lists when the last core goes and when it comes back.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
#include "SleepLists.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_lists;

// The tablet's own (its command database): MC0 0; SH0 SH1 SH5 1; SN0 to SN5 3; MM0 MM1 4; CN0 CN1 5; QUP0 QUP1 QUP2 8; LP0 10. The others stay unknown.
static Domains chip()
{
    Domains d;
    for (uint8_t &of : d.of) of = QCOM_RPMH_NO_DOMAIN;
    const auto is = [&](uint32_t address, uint8_t domain) { d.of[(address & 0xffff) / 4] = domain; };
    is(0x50000, 0), is(0x50004, 1), is(0x50008, 1), is(0x5000c, 1), is(0x50028, 4), is(0x5002c, 4), is(0x50030, 5), is(0x50034, 5);
    for (uint32_t sn = 0x50010; sn <= 0x50024; sn += 4) is(sn, 3);
    is(0x50040, 8), is(0x50044, 8), is(0x50048, 8), is(0x50050, 10);
    return d;
}
static const Domains kChip = chip();

struct Controller {
    mutable std::vector<uint32_t> w = std::vector<uint32_t>(0x1000);
    mutable std::map<uint32_t, uint32_t> supply;        // what each address was last told
    mutable uint32_t stuck = 0;                         // a register that does not take a value
    mutable bool naked = false;                         // the sleeping list was on without the waking one
    QcomRscLayout l;

    explicit Controller(uint32_t version = 0x00040000) : l(qcom_rsc_layout(version))
    {
        w[0] = version, w[3] = 16u << 27 | 8u << 12;
        for (uint32_t slot = 0; slot < kEnd; ++slot) w[at(slot, l.status)] = 1;
    }
    uint32_t at(uint32_t slot, uint32_t reg, uint32_t command = 0) const { return (kSlotsAt + l.tcs_stride * slot + l.cmd_stride * command + reg) / 4; }
    uint32_t rd(uint32_t o) const { CHECK(!(o & 3) && o / 4 < w.size()); return w[o / 4]; }
    void wr(uint32_t o, uint32_t v) const
    {
        CHECK(!(o & 3) && o / 4 < w.size());
        CHECK(o / 4 >= at(kSleeping, 0));               // the drivers' own slots are never written
        if (o != stuck) w[o / 4] = v;
        for (uint32_t n = 0; n < kEach; ++n)
            naked = naked || (w[at(kSleeping + n, l.cmd_enable)] && !w[at(kWaking + n, l.cmd_enable)] && o / 4 == at(kSleeping + n, l.cmd_enable));
    }
    // A bus's word counts when its domain is committed, which happens once in a list and in the slot of its words; it is kept with the commit bit.
    void send(uint32_t first) const { std::map<uint32_t, unsigned> commits; for (uint32_t n = 0; n < kEach; ++n) slot(first + n, commits); }
    void slot(uint32_t slot, std::map<uint32_t, unsigned> &commits) const
    {
        std::map<uint32_t, uint32_t> waits;
        for (uint32_t c = 0; c < 16; ++c)
            if (w[at(slot, l.cmd_enable)] >> c & 1) {
                const uint32_t address = w[at(slot, l.cmd_addr, c)], value = w[at(slot, l.cmd_data, c)], number = (address & 0xffff) / 4;
                if ((address >> 16 & 7) != kBus) supply[address] = value;
                else {
                    const uint32_t domain = number < QCOM_RPMH_BUSES && kChip.of[number] != QCOM_RPMH_NO_DOMAIN ? kChip.of[number] : address;
                    waits[address] = value | kCommit;
                    if (value & kCommit) {
                        CHECK(!commits[domain]++);
                        for (auto i = waits.begin(); i != waits.end();) {
                            const uint32_t n = (i->first & 0xffff) / 4;
                            const bool same = i->first == address || (n < QCOM_RPMH_BUSES && kChip.of[n] == domain);
                            if (same) supply[i->first] = i->second, i = waits.erase(i); else ++i;
                        }
                    }
                }
                w[at(slot, l.cmd_status, c)] = 1 | kIssued | (w[at(slot, l.cmd_msgid, c)] & kAnswer ? kCompleted : 0);
            }
        CHECK(waits.empty());
    }
};

static void aWitness()
{
    Lists l = {{{0x50010, 1}}, {{0x50010, 1}}, 1, 0};
    CHECK(!witness(0, 0x61000400, 0x6119e3b3, l) && l.count == 1);                              // the memory's driver does not lead it
    CHECK(witness(0x50000, 0x61000400, 0x6119e3b3, l) && l.count == 2);
    CHECK(l.asleep[1].address == 0x50000 && l.asleep[1].value == 0x61000400 && l.waking[1].address == 0x50000 && l.waking[1].value == 0x6119e3b3);
    CHECK(l.waking[0].value == 1 && l.asleep[0].value == 1);
    CHECK(witness(0x50010, 5, 6, l) && l.count == 2 && l.asleep[0].value == 5 && l.waking[0].value == 6 && l.waking[1].value == 0x6119e3b3);     // there already: never twice
    l.count = kMost;
    CHECK(!witness(0x50099, 1, 2, l) && l.count == kMost && witness(0x50000, 1, 2, l) && l.count == kMost);
    CHECK(said(547, 3187) == Said::Sent && said(2092, 3194) == Said::Sent && said(547, 547) == Said::Nothing && said(547, 2092) == Said::Nothing);
    CHECK(said(3187, 3187) == Said::Unclear && said(0, 3187) == Said::Unclear && said(547, 0) == Said::Unclear);
}

static void theLab()
{
    Tries t;
    CHECK(!parse("", t) && !t.count && !parse("  ", t) && !t.count);
    CHECK(!parse("SN0:0 xo.lvl:0:3  MC0:61000400", t) && t.count == 3);
    CHECK(std::string(t.all[0].name) == "SN0" && !t.all[0].asleep && !t.all[0].given);
    CHECK(std::string(t.all[1].name) == "xo.lvl" && t.all[1].given && t.all[1].awake == 3 && t.all[2].asleep == 0x61000400);
    for (const char *bad : {"SN0", "SN0:", ":0", "SN0:g", "SN0:0:", "SN0:0,MC0:0", "SN0:0:1:2", "SN0=", "=0", "SN0=0=1", "SN0:=0", "ninechars:0", "SN0:123456789", "SN0:0 MC0"}) CHECK(parse(bad, t) && !t.count);
    // For the last core itself.
    CHECK(!parse("cx.lvl=0:6 SN0:0 L1D_E0+4=0:1", t) && t.count == 3 && t.all[0].step && !t.all[1].step && t.all[2].step && t.all[2].at == 4 && t.all[0].awake == 6);
    CHECK(std::string(t.all[0].name) == "cx.lvl" && std::string(t.all[2].name) == "L1D_E0");
    // A supply's switch and its mode.
    CHECK(!parse("L1D_E0+4:0:1 L3D_E0+8:4:5 L1D_E0:0", t) && t.count == 3 && t.all[0].at == 4 && t.all[1].at == 8 && !t.all[2].at && t.all[1].awake == 5);
    CHECK(std::string(t.all[0].name) == "L1D_E0" && std::string(t.all[1].name) == "L3D_E0");
    for (const char *bad : {"+4:0", "L1D_E0+:0", "L1D_E0+0:0", "L1D_E0+c:0", "L1D_E0+4", "L1D_E0+4+4:0"}) CHECK(parse(bad, t) && !t.count);
    std::string many;
    for (unsigned i = 0; i < kTries; ++i) many += "SN0:0 ";
    CHECK(!parse(many.c_str(), t) && t.count == kTries && parse((many + "SN0:0").c_str(), t) && !t.count);

    // Our own bus is in the lists already, a supply of ours and one that nobody knows are not; the boot program's word comes with the try.
    const uint32_t kOurs = 0x50010, kSupply = 0x30080, kNobody = 0x50014, kBoot = 0x50018;
    QcomRpmhAsked asked[3] = {};
    asked[0].address = kOurs, asked[0].value = 0x60000001, asked[0].acknowledged = true;
    asked[1].address = kSupply, asked[1].value = 3, asked[1].acknowledged = true;
    asked[2].address = 0x30090, asked[2].value = 5;                                             // never answered
    const Found none[kGoing] = {};
    Lists l;
    baldur_steps::Steps steps;
    compose(asked, 3, none, 1, l, steps);
    CHECK(l.count == 1 && l.taken == 0 && !steps.count);
    CHECK(!parse("a:0 b:0 c:0 d:0 e:0 f:0", t));
    t.all[0].address = kOurs, t.all[1].address = kSupply, t.all[2].address = kNobody, t.all[3].address = kBoot, t.all[3].given = true, t.all[3].awake = 0x60488001;
    t.all[4].address = 0x30090;                                                                 // f: no such name
    CHECK(apply(t, asked, 3, l, steps) == 3 && l.count == 3 && l.taken == 3);
    CHECK(l.asleep[0].address == kOurs && l.asleep[0].value == kCommit && l.waking[0].value == 0x60000001);
    CHECK(l.asleep[1].address == kSupply && l.asleep[1].value == 0 && l.waking[1].value == 3);  // a supply has no commit bit
    CHECK(l.asleep[2].address == kBoot && l.asleep[2].value == kCommit && l.waking[2].value == 0x60488001);
    CHECK(!steps.count);
    // Into the steps instead: out of the lists, if it was there, in the words' order, and only with a known value awake.
    CHECK(!parse("b=0 a=1 c=0 d=20000001:20004001 e=0", t));
    t.all[0].address = kSupply, t.all[1].address = kOurs, t.all[2].address = kNobody, t.all[3].address = kBoot, t.all[4].address = 0x30090;
    CHECK(apply(t, asked, 3, l, steps) == 3 && steps.count == 3 && l.count == 0);
    CHECK(steps.all[0].address == kSupply && !steps.all[0].asleep && steps.all[0].awake == 3);
    CHECK(steps.all[1].address == kOurs && steps.all[1].asleep == (kCommit | 1) && steps.all[1].awake == 0x60000001);
    CHECK(steps.all[2].address == kBoot && steps.all[2].asleep == 0x60000001 && steps.all[2].awake == 0x60004001);
    compose(asked, 3, none, 1, l, steps);
    CHECK(!parse("d:0:20000001 b:0 a=0", t));                                                   // what is left of the lists keeps its place on both sides
    t.all[0].address = kBoot, t.all[1].address = kSupply, t.all[2].address = kOurs;
    CHECK(apply(t, asked, 3, l, steps) == 3 && steps.count == 1 && l.count == 2);
    for (unsigned i = 0; i < 2; ++i) CHECK(l.asleep[i].address == l.waking[i].address && l.waking[i].value == (l.waking[i].address == kSupply ? 3u : 0x60000001u));
    // Over steps that are there already: another value in the same place, or into the lists, and the rest keep their order.
    steps.count = 3, steps.all[0] = {kBoot, kCommit, 0x60488001}, steps.all[1] = {kSupply, 0, 3}, steps.all[2] = {kOurs, kCommit, 0x60000001};
    l.count = l.taken = 0;
    CHECK(!parse("b=1 d:0", t) && (t.all[0].address = kSupply, t.all[1].address = kBoot, apply(t, asked, 3, l, steps) == 2));
    CHECK(steps.count == 2 && steps.all[0].address == kSupply && steps.all[0].asleep == 1 && steps.all[0].awake == 3 && steps.all[1].address == kOurs);
    CHECK(l.count == 1 && l.asleep[0].address == kBoot && l.asleep[0].value == kCommit && l.waking[0].value == 0x60488001);
    l.count = kMost;
    CHECK(!parse("a:0:1", t) && (t.all[0].address = 0x50099, !apply(t, asked, 3, l, steps)) && l.count == kMost);
}

static unsigned going(const char *name)
{
    for (unsigned g = 0; g < kGoing; ++g) if (std::string(kMayGo[g].name) == name) return g;
    std::exit(1);
}

// Everything goes that may, and comes back as it stood: our drivers' words, the boot program's, and the table's where nobody has asked.
static void theLastStage()
{
    CHECK(!last({true, true, true, true, true, true, true, true, true}));
    for (unsigned n = 0; n < 9; ++n) CHECK(last({n != 0, n != 1, n != 2, n != 3, n != 4, n != 5, n != 6, n != 7, n != 8}));      // one that does not rest is enough
    Found found[kGoing] = {};
    for (unsigned g = 0; g < kGoing; ++g) found[g].address = (kMayGo[g].part ? 0x40000 : std::string(kMayGo[g].name).find('.') == std::string::npos ? 0x50000 : 0x30000) + 4 * g;
    const auto at = [&](const char *name) { return found[going(name)].address; };
    found[going("SN0")].left = 0x60488001, found[going("MC0")].left = 0x60000001, found[going("MM0")].left = 0x626b109f;
    const QcomRpmhAsked ours[] = {{at("MC0"), 0x61000400, 1}, {at("SH0"), 0x61000400, 1}, {at("SN2"), 0x60004123, 1}, {at("mmcx.lvl"), 5, 1}, {0x30099, 8, 1}, {0x50099, 0x60000002, 1}};
    Lists l;
    baldur_steps::Steps steps;
    std::map<uint32_t, uint32_t> down, up;
    const auto look = [&](const QcomRpmhAsked *asked, unsigned count, uint32_t stage) {
        compose(asked, count, found, stage, l, steps);
        down.clear(), up.clear();
        for (unsigned n = 0; n < l.count; ++n) {
            down[l.asleep[n].address] = l.asleep[n].value, up[l.waking[n].address] = l.waking[n].value;
            CHECK(l.asleep[n].address == l.waking[n].address);
        }
        CHECK(down.size() == l.count);
    };
    look(ours, 6, 3);                                                   // not a stage too early: the picture's way is in the lists still, and the last core takes nothing back
    CHECK(l.count == 5 && l.taken == 1 && !steps.count && down[at("MM0")] == kCommit && down[at("MC0")] == 0x61000400 && down[at("SN2")] == 0x60004123 && down[0x50099] == 0x60000002);
    look(ours, 6, kLast);
    CHECK(down[at("MC0")] == kCommit && down[at("SH0")] == kCommit && down[at("SN0")] == kCommit && down[at("SH1")] == kCommit && down[at("QPC0")] == kCommit);
    CHECK(down.count(at("mmcx.lvl")) && down[at("mmcx.lvl")] == 0 && up[at("mmcx.lvl")] == 5 && down.count(at("mxc.lvl")) && down[at("mxc.lvl")] == 0 && up[at("mxc.lvl")] == 8);
    CHECK(up[at("MC0")] == 0x61000400 && up[at("SH0")] == 0x61000400 && up[at("SN0")] == 0x60488001 && up[at("SH1")] == (kCommit | 0x20000001));
    CHECK(down[0x50099] == 0x60000002 && up[0x50099] == 0x60000002 && !down.count(0x30099));      // a bus that is not named stays; a supply of somebody else's is none of ours
    CHECK(!down.count(at("CN0")) && !down.count(at("LP0")) && l.taken == 7 && l.count == 8);      // CN0 and LP0: nobody asked and the table does not know it
    // The last core's own: Android's order, the supplies last of all, the crystal behind them.
    std::string order;
    for (unsigned n = 0; n < steps.count; ++n) for (unsigned g = 0; g < kGoing; ++g) if (found[g].address == steps.all[n].address) {
        order += std::string(kMayGo[g].name) + " ";
        CHECK(!down.count(steps.all[n].address));                       // never in both
        const bool bus = steps.all[n].address >> 16 == 5;
        CHECK((steps.all[n].asleep & kCommit) == (bus ? kCommit : 0) && (steps.all[n].awake & ~kCommit));
    }
    CHECK(order == "MM0 SN2 SN3 lcx.lvl lmx.lvl cx.lvl mx.lvl xo.lvl ");
    CHECK(steps.all[1].asleep == kCommit && steps.all[1].awake == 0x60004123 && steps.all[2].awake == (kCommit | 0x2017812d));
    CHECK(steps.all[5].asleep == 0 && steps.all[5].awake == 6 && steps.all[6].asleep == 1 && steps.all[7].awake == 3);      // mx.lvl keeps the memories
    const QcomRpmhAsked crystal[] = {{at("xo.lvl"), 2, 1}, {at("cx.lvl"), 4, 0}, {at("SN3"), kCommit, 1}};
    look(crystal, 3, kLast);
    CHECK(steps.all[steps.count - 1].address == at("xo.lvl") && steps.all[steps.count - 1].awake == 2);                     // as we asked for it
    for (unsigned n = 0; n < steps.count; ++n) CHECK(steps.all[n].address != at("cx.lvl") && steps.all[n].address != at("SN3"));      // no answer yet; given back already
    // The storage's supplies: only when its chip sleeps, behind everything else, off and on again. One that its driver has switched off itself stays off.
    CHECK(reach(kSupplies, true) == kSupplies && reach(kSupplies, false) == kLast && reach(kLast, true) == kLast && reach(3, false) == 3);
    look(ours, 6, kSupplies);
    const unsigned before = steps.count - 3;
    CHECK(before == 8 && l.taken == 7 && steps.all[before - 1].address == at("xo.lvl"));
    for (unsigned n = 0; n < 3; ++n) CHECK(steps.all[before + n].address == at(n == 0 ? "C8A_E0" : n == 1 ? "L4G_E0" : "L3I_E0") && !steps.all[before + n].asleep && steps.all[before + n].awake == 1);
    const QcomRpmhAsked cameras[] = {{at("L3I_E0"), 0, 1}};
    look(cameras, 1, kSupplies);
    for (unsigned n = 0; n < steps.count; ++n) CHECK(steps.all[n].address != at("L3I_E0"));
}

// The buses in their domains' order, each domain committed once and by its last one, the supplies behind them, and both sides alike.
static void theOrder()
{
    Lists l = {};
    const uint32_t in[] = {0x50010, 0x300e0, 0x50004, 0x50018, 0x50068, 0x30000, 0x50000, 0x50008, 0x50020};
    for (const uint32_t address : in) l.asleep[l.count] = {address, address >> 16 == 5 ? kCommit : 0}, l.waking[l.count++] = {address, 0x60000001};
    l.asleep[8].value = 0x60001001;                                     // one that stays
    CHECK(!arrange(l, kChip, 16) && l.count == 9);
    const Request asleep[] = {{0x50000, kCommit}, {0x50004, 0}, {0x50008, kCommit}, {0x50010, 0}, {0x50018, 0}, {0x50020, 0x60001001}, {0x50068, kCommit}, {0x300e0, 0}, {0x30000, 0}};
    for (unsigned n = 0; n < 9; ++n) {
        CHECK(l.asleep[n].address == asleep[n].address && l.asleep[n].value == asleep[n].value && l.waking[n].address == asleep[n].address);
        CHECK(l.waking[n].value == (n >= 7 || asleep[n].value & kCommit ? 0x60000001u : 0x20000001u));
    }
    Lists many = {};
    for (unsigned n = 0; n < 17; ++n) many.asleep[n] = many.waking[n] = {0x50000 + 4 * n, 0x60000001};
    many.count = 17;
    Controller c;
    const char *said = fill(c, many, kChip);
    CHECK(said && std::string(said) == "more buses than a slot has room for" && !c.w[c.at(kSleeping, c.l.cmd_enable)] && !c.w[c.at(kWaking, c.l.cmd_enable)]);
}

// The command database: two kinds of requests, the buses with the tablet's own words behind them.
static void theDomains()
{
    std::vector<uint8_t> db(0x400);
    const auto put = [&](size_t at, uint32_t value, unsigned bytes) { while (bytes--) db[at++] = uint8_t(value), value >>= 8; };
    const auto entry = [&](size_t at, const char *name, uint32_t address, uint32_t length, uint32_t aux) {
        for (unsigned i = 0; i < 8 && name[i]; ++i) db[at + i] = uint8_t(name[i]);
        put(at + 16, address, 4), put(at + 20, length, 2), put(at + 22, aux, 2);
    };
    put(4, QCOM_CMD_DB_MAGIC, 4);
    put(8, 3, 2), put(10, 0, 2), put(12, 0x100, 2), put(14, 1, 2);                              // supplies
    put(24, 5, 2), put(26, 0x40, 2), put(28, 0x200, 2), put(30, 4, 2);                          // buses
    entry(144, "cx.lvl", 0x30000, 8, 0);
    entry(144 + 0x40, "SH0", 0x50004, 8, 0), entry(144 + 0x40 + 24, "SN2", 0x50018, 8, 8), entry(144 + 0x40 + 48, "ACV", 0x50068, 8, 16), entry(144 + 0x40 + 72, "odd", 0x50020, 4, 24);
    const uint8_t aux[] = {0x20, 0xdf, 0x50, 0, 0x40, 0, 1, 0, 0x50, 0x16, 8, 0, 0x10, 0, 3, 0, 1, 0, 0, 0, 0, 0, 0xd, 0, 9, 9, 9, 9};
    for (unsigned i = 0; i < sizeof aux; ++i) db[144 + 0x200 + i] = aux[i];
    Domains d;
    CHECK(qcom_cmd_db_bus_domains(db.data(), db.size(), d.of) == QcomRpmhOk);
    for (uint32_t n = 0; n < QCOM_RPMH_BUSES; ++n) CHECK(d.of[n] == (n == 1 ? 1 : n == 6 ? 3 : n == 26 ? 13 : QCOM_RPMH_NO_DOMAIN));     // a short one says nothing
    CHECK(qcom_cmd_db_bus_domains(db.data(), 144 + 0x200 + 10, d.of) == QcomRpmhCorrupt);
    put(4, 0, 4);
    CHECK(qcom_cmd_db_bus_domains(db.data(), db.size(), d.of) == QcomRpmhNoDb && d.of[1] == QCOM_RPMH_NO_DOMAIN);
}

int main()
{
    aWitness();
    theLab();
    theOrder();
    theDomains();
    for (const Going &g : kMayGo) {                                                             // never Wi-Fi's way; a supply's level only in the last stage
        const std::string name = g.name;
        CHECK(name != "SN4" && g.stage >= 2 && g.stage <= kStages && (name.find(".lvl") == std::string::npos || g.stage == kLast));
        if (name == "SN0" || name == "SH0" || name == "MC0" || name == "ACV" || name == "xo.lvl" || name.substr(0, 3) == "QUP") CHECK(g.stage == kLast);
        CHECK(g.awake || name.find(".lvl") == std::string::npos);                                // a level can always be given back
        CHECK((name.find("_E0") != std::string::npos) == (g.stage == kSupplies) && (g.stage == kSupplies ? g.part == kSwitch && g.byCore && g.awake == 1 : !g.part));
        CHECK(!g.asleep || name == "mx.lvl");
    }
    theLastStage();
    const QcomRpmhAsked asked[] = {
        {0x50010, 0x63a10e84, 1}, {0x30080, 8, 1}, {0x50020, 0x60003fff, 1},    // a bus, a supply, a bus
        {0x50030, 0x60000001, 0}, {0x50034, 0x40000000, 1},                     // not acknowledged; taken back
    };
    const unsigned lp0 = going("LP0"), mm0 = going("MM0"), cn0 = going("CN0");
    Found found[kGoing] = {};
    found[lp0] = {0x50020, 0x20001111}, found[mm0] = {0x50040, 0x226b109f}, found[cn0] = {0x50034, 0x60000001};
    Lists l;
    baldur_steps::Steps steps;
    compose(asked, 5, found, 1, l, steps);                                             // stage 1: what we asked for, the same in both
    CHECK(l.count == 2 && !l.taken && l.asleep[0].address == 0x50010 && l.asleep[0].value == 0x63a10e84 && l.waking[1].address == 0x50020);
    CHECK(l.asleep[1].value == 0x60003fff && l.waking[1].value == 0x60003fff);
    compose(asked, 5, found, 2, l, steps);                                             // stage 2: the sound block's goes, and comes back as WE asked for it
    CHECK(l.count == 2 && l.taken == 1 && l.asleep[0].value == 0x63a10e84 && l.asleep[1].value == kCommit && l.waking[1].value == 0x60003fff);
    compose(asked, 5, found, 3, l, steps);                                             // stage 3: the boot program's too; not the one that we have asked for since
    CHECK(l.count == 3 && l.taken == 2 && l.asleep[2].address == 0x50040 && l.asleep[2].value == kCommit && l.waking[2].value == (0x226b109f | kCommit));
    found[mm0].left = 0x40000000;                                               // nothing stands there: nothing to take, and nothing to give
    compose(asked, 5, found, 3, l, steps);
    CHECK(l.count == 2);
    compose(asked, 0, found, 1, l, steps);
    CHECK(!l.count);
    const Found nowhere[kGoing] = {};
    compose(asked, 5, nowhere, 3, l, steps);                                           // what is not found takes nothing away
    CHECK(l.count == 2 && !l.taken);
    QcomRpmhAsked many[40];
    for (uint32_t i = 0; i < 40; ++i) many[i] = {0x50000 + 4 * i, 0x60000001, 1};
    found[mm0].left = 0x226b109f, found[mm0].address = 0x5f000;
    compose(many, 40, found, 3, l, steps);
    CHECK(l.count == kMost);
    for (const unsigned count : {16u, 17u, 32u}) {                              // a list that needs its second slot, or just not
        Controller c;
        Lists full = l;
        full.count = count;
        for (unsigned n = 0; n < count; ++n) {
            if (n >= 15) full.asleep[n].address = full.waking[n].address = 0x30000 + 16 * n;    // supplies: a slot takes no more buses than that
            full.asleep[n].value = kCommit, full.waking[n].value = 0x60000100 + n;
        }
        const Lists plain = full;
        CHECK(!fill(c, full, kChip) && !c.naked);
        CHECK((c.w[c.at(kSleeping + 1, c.l.cmd_enable)] != 0) == (count > 16) && (c.w[c.at(kWaking + 1, c.l.cmd_enable)] != 0) == (count > 16));
        c.send(kSleeping);
        for (unsigned n = 0; n < count; ++n) CHECK(c.supply[plain.asleep[n].address] == kCommit);
        c.send(kWaking);
        for (unsigned n = 0; n < count; ++n) CHECK(c.supply[plain.waking[n].address] == 0x60000100 + n);
        const uint32_t all = count == 32 ? ~0u : (1u << count) - 1;
        CHECK(marked(c, kSleeping, count, kIssued) == all && !marked(c, kSleeping, count, kCompleted) && marked(c, kWaking, count, kCompleted) == all);
        CHECK(clear(c, c.l));
        c.supply.clear(), c.send(kSleeping), c.send(kWaking);
        CHECK(c.supply.empty());
        c.stuck = c.at(count > 16 ? kWaking + 1 : kWaking, c.l.cmd_enable) * 4;  // half a list is none
        const char *said = fill(c, full, kChip);
        CHECK(said && std::string(said) == "they do not read back as written" && !c.naked);
        for (uint32_t s = kSleeping; s < kEnd; ++s) CHECK(!c.w[c.at(s, c.l.cmd_enable)]);
    }

    Lists r;
    compose(asked, 5, found, 1, r, steps);
    {   // the chip goes down and comes back, twice: both lists are sent each time, and the marks say so
        Controller c;
        c.supply = {{0x50010, 0x63a10e84}, {0x50020, 0x60003fff}};
        const auto before = c.supply;
        CHECK(!fill(c, r, kChip) && !c.naked);
        CHECK(!marked(c, kSleeping, 2, kIssued) && !marked(c, kWaking, 2, kCompleted));     // nothing before the chip has slept
        for (unsigned n = 0; n < 2; ++n) {
            c.send(kSleeping);
            CHECK(c.supply == before);
            c.send(kWaking);
            CHECK(c.supply == before);
        }
        CHECK(marked(c, kSleeping, 2, kIssued) == 3 && marked(c, kSleeping, 2, kCompleted) == 0);
        CHECK(marked(c, kWaking, 2, kIssued) == 3 && marked(c, kWaking, 2, kCompleted) == 3);
        CHECK(clear(c, c.l));
        c.supply.clear(), c.send(kSleeping), c.send(kWaking);
        CHECK(c.supply.empty());                                                // nothing of it stays for the next sleep
    }
    {   // different values: away while the chip sleeps, back before a core runs
        Controller c;
        Lists away = r;
        for (Request &a : away.asleep) a.value = kCommit;
        CHECK(!fill(c, away, kChip));
        c.send(kSleeping);
        CHECK(c.supply[0x50010] == 0x40000000 && c.supply[0x50020] == 0x40000000);
        c.send(kWaking);
        CHECK(c.supply[0x50010] == 0x63a10e84 && c.supply[0x50020] == 0x60003fff);
    }
    const auto refused = [&](const char *why, auto change, unsigned count = 2) {
        Controller c;
        Lists some = r;
        some.count = count;
        change(c);
        const auto was = c.w;
        const char *said = fill(c, some, kChip);
        CHECK(said && std::string(said) == why);
        return c.w == was;
    };
    CHECK(refused("a request is still under way", [](Controller &c) { c.w[c.at(1, c.l.cmd_enable)] = 1; }));
    CHECK(refused("a request is still under way", [](Controller &c) { c.w[c.at(2, c.l.status)] = 0; }));
    CHECK(refused("somebody else's requests are in them", [](Controller &c) { c.w[c.at(6, c.l.cmd_enable)] = 4; }));
    CHECK(refused("the controller has not the slots we know", [](Controller &c) { c.w[3] = 0xffffffff; }));
    CHECK(refused("the controller has not the slots we know", [](Controller &c) { c.w[3] = 16u << 27 | 6u << 12; }));
    for (const uint32_t version : {0x00020700u, 0x00030000u, 0x00040000u, 0x00040500u, 0x00050000u}) {     // the tablet's is not 3: log 105. Each with its own layout
        Controller c(version);
        CHECK(!fill(c, r, kChip));
        c.send(kSleeping), c.send(kWaking);
        CHECK(marked(c, kSleeping, 2, kIssued) == 3 && marked(c, kWaking, 2, kCompleted) == 3 && c.supply[0x50010] == 0x63a10e84);
    }
    CHECK(refused("the controller has not the slots we know", [](Controller &c) { c.w[3] = 8u << 12; }));
    CHECK(refused("more requests than a list has room for", [](Controller &c) { c.w[3] = 1u << 27 | 8u << 12; }, 3));
    CHECK(refused("no request of ours to put there", [](Controller &) {}, 0));
    // a register that does not take its value: neither list stays on
    for (const auto &[slot, reg] : {std::pair{kWaking, 0x38u}, {kSleeping, 0x3cu}, {kWaking, 0x2cu}, {kSleeping, 0x2cu}}) {
        Controller c;
        c.stuck = c.at(slot, reg) * 4;
        const char *said = fill(c, r, kChip);
        CHECK(said && std::string(said) == "they do not read back as written" && !c.naked);
        CHECK(!c.w[c.at(kSleeping, c.l.cmd_enable)] && !c.w[c.at(kWaking, c.l.cmd_enable)]);
    }
    std::puts("sleep lists: all right");
}
