// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: scripts/run-host-tests.sh llcc_slices. The register arithmetic against Linux's numbers, and the order of accesses against a model of four
// banks that is read as here: every read is the OR of all banks, every write goes to all.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>
#include "../BaldurLlcc.h"
using namespace baldur_llcc;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

struct Model {
    std::map<uint32_t, uint32_t> bank[4];
    uint32_t readyAt[4] = {1, 3, 7, 20}, time = 0;              // microseconds until each bank is done
    std::map<uint32_t, uint32_t> begun;                         // slice, when it was switched on
    std::vector<std::pair<uint32_t, uint32_t>> writes;
    bool deaf = false;                                          // writes have no effect
    bool dead = false;                                          // no bank ever finishes
    uint32_t oneReg = 0;                                        // this register alone does not take its value

    static bool isStatus(uint32_t at) { return at < 0x40000 && at % 0x1000 == 4; }
    uint32_t inBank(unsigned b, uint32_t at)
    {
        if (isStatus(at)) {
            const uint32_t id = at / 0x1000;
            const auto it = begun.find(id);
            if (it != begun.end() && !dead && time - it->second >= readyAt[b]) {
                bank[b][at] = (bank[b][at] & ~kOff) | kOn;
                if (!bank[b].count(0x90000 + id)) bank[b][at] |= kDone, bank[b][0x90000 + id] = 1;
            }
        }
        const auto it = bank[b].find(at);
        return it == bank[b].end() ? 0 : it->second;
    }
    uint32_t read(uint32_t at)
    {
        CHECK(at % 4 == 0 && at < kViewBytes);
        uint32_t v = 0;
        for (unsigned b = 0; b < 4; ++b) v |= inBank(b, at);
        return v;
    }
    void write(uint32_t at, uint32_t v)
    {
        CHECK(at % 4 == 0 && at < kViewBytes);
        writes.push_back({at, v});
        if (deaf || at == oneReg) return;
        for (unsigned b = 0; b < 4; ++b) bank[b][at] = v;
        if (at < 0x40000 && at % 0x1000 == 0 && (v & kTrigger)) {
            CHECK(v == (kActivate | kTrigger));                 // never the opposite, 4
            begun[at / 0x1000] = time;
            for (unsigned b = 0; b < 4; ++b) bank[b].erase(0x90000 + at / 0x1000);
        }
        if (at < 0x40000 && at % 0x1000 == 8 && (v & 1))
            for (unsigned b = 0; b < 4; ++b) {
                CHECK(inBank(b, at - 4) & kDone);               // taken away only after every bank has shown it
                bank[b][at - 4] &= ~kDone;
            }
    }
    void wait(uint32_t us) { time += us; }
};

static const Slice &slice(uint32_t id)
{
    for (const Slice &s : kSlices) if (s.id == id) return s;
    std::exit(1);
}

int main()
{
    // Linux: LLCC_V6_TRP_ATTRn_CFG 0x41000, 08, 10, 14 + 64 * slice, act_ctrl 4096 * slice, status + 4, clear + 8
    CHECK(fieldAt(12, 0) == 0x41300 && fieldAt(12, 1) == 0x41308 && fieldAt(12, 2) == 0x41310 && fieldAt(12, 3) == 0x41314);  // as iceland's ISLAND1 look
    CHECK(controlAt(12) == 0xc000 && statusAt(12) == 0xc004 && doneAt(12) == 0xc008);
    CHECK(fieldAt(9, 0) == 0x41240 && fieldAt(31, 3) == 0x417d4);
    // max_cap in bytes, shared among the banks, in lines of 64
    CHECK(fieldOf(slice(1), 3, 4) == 0x5000 && fieldOf(slice(9), 3, 4) == 0x5800 && fieldOf(slice(11), 3, 4) == 0x800 && fieldOf(slice(18), 3, 4) == 0xc00 &&
          fieldOf(slice(31), 3, 4) == 0x800);
    CHECK(fieldOf(slice(1), 2, 4) == 0x1000 && fieldOf(slice(9), 2, 4) == 0x1100 && fieldOf(slice(18), 2, 4) == 0x1100);
    CHECK(fieldOf(slice(1), 0, 4) == 0 && fieldOf(slice(1), 1, 4) == 0xffffffff);
    // ISLAND1 of Linux's kaanapali_data: bonus ways 0x7fffffff, none reserved, 7936 KiB, priority 7, fixed
    CHECK(fieldOf(slice(12), 0, 4) == 0 && fieldOf(slice(12), 1, 4) == 0x7fffffff && fieldOf(slice(12), 2, 4) == 0x7100 && fieldOf(slice(12), 3, 4) == 0x7c00);
    // Linux's others that are on from its start: CPUSSMPAM, MDM_PNG_FIXED, LCPDARE and CPUSS_OPP, which has no room at all and stands in the second word of the switches
    CHECK(fieldOf(slice(17), 1, 4) == ~0u && fieldOf(slice(17), 2, 4) == 0x1100 && fieldOf(slice(17), 3, 4) == 0x2000);
    CHECK(fieldOf(slice(26), 1, 4) == 0xff000000 && fieldOf(slice(26), 2, 4) == 0x5100 && fieldOf(slice(26), 3, 4) == 0x400);
    CHECK(fieldOf(slice(30), 1, 4) == ~0u && fieldOf(slice(30), 2, 4) == 0x5100 && fieldOf(slice(30), 3, 4) == 0x200);
    CHECK(fieldOf(slice(32), 1, 4) == 0 && fieldOf(slice(32), 2, 4) == 0x100 && fieldOf(slice(32), 3, 4) == 0 && fieldAt(32, 0) == 0x41800 && controlAt(32) == 0x20000);
    CHECK(switchAt(0, 31) == 0x42080 && switchAt(0, 32) == 0x42084 && switchAt(9, 32) == 0x42044 && withBit(0, 32, true) == 1);
    for (uint32_t level = 0; level < 5; ++level)
        for (const Slice &s : kSlices) {
            CHECK(isWanted(s, level, false) == (s.levels >> level & 1));                // alone by its own word, and that brings no other
            CHECK(isWanted(s, level, true) == (s.id == 12 || (s.levels >> level & 1)));
        }
    // the GPU's tags are those of NativeAdreno's A830Regs.h (SCID 9), checked there against the reference driver
    CHECK(gpuTag1(9) == 0x09249249 && gpuTag0(9) == 0x02492500);
    CHECK(banksFrom(0x40000000) == 4 && banksFrom(0x4abcdef0) == 4 && banksFrom(0) == 4 && banksFrom(0x20000000) == 0 && banksFrom(~0u) == 0);
    CHECK(isOn(1) && isOn(0x11) && !isOn(0) && !isOn(2) && !isOn(3) && !isOn(0x10));
    CHECK(withBit(0, 31, true) == 0x80000000 && withBit(~0u, 9, false) == 0xfffffdff);

    uint32_t whole = 0;
    for (const Slice &s : kSlices) {
        const bool gpu = s.id == 9 || s.id == 11, first = s.id == 1 || s.id == 18 || s.id == 31, four = s.id == 17 || s.id == 26 || s.id == 30 || s.id == 32;
        CHECK(isWanted(s, 2, false) == first && isWanted(s, 3, false) == (first || gpu) && isWanted(s, 4, false) == (first || four) && !isWanted(s, 1, false));
        if (isWanted(s, 3, false)) whole += s.kib;
    }
    CHECK(whole == 12544);

    // all, one after another; sound's is only set up, from a chip nobody has set up, with other slices' switches already there
    Model m;
    for (auto &b : m.bank) b[0x42080] = 0x00002000, b[0x42018] = 0x00002000, b[statusAt(1)] = kOff, b[0x42028] = 1u << 9;
    for (const Slice &s : kSlices) {
        const size_t first = m.writes.size();
        const Result r = activate(m, s, 4);
        if (s.id == 12) {
            CHECK(r.outcome == Outcome::setUp && !m.read(statusAt(12)) && m.read(fieldAt(12, 1)) == 0x7fffffff && m.read(fieldAt(12, 3)) == 0x7c00);
            for (size_t i = first; i < m.writes.size(); ++i) CHECK(m.writes[i].first != controlAt(12));      // never switched from here
            continue;
        }
        CHECK(r.outcome == Outcome::on && isOn(r.after) && !(r.after & kDone));
        CHECK(r.polls == (s.id == 1 ? 20 : 1));                 // slice 1 said "off" before: then even this view shows when the last bank is done
        size_t trigger = 0;
        for (size_t i = first; i < m.writes.size(); ++i) {
            const uint32_t at = m.writes[i].first;
            CHECK(at / 0x1000 == s.id || at / 0x1000 == 0x41 || at / 0x1000 == 0x42);           // nobody else's
            if (at / 0x1000 == 0x41) CHECK(at >= fieldAt(s.id, 0) && at <= fieldAt(s.id, 3) && !trigger);
            if (at / 0x1000 == 0x42) CHECK(!trigger);
            if (at == controlAt(s.id) && !trigger) trigger = i;
        }
        CHECK(trigger && m.writes[trigger].second == 3 && m.writes[trigger + 1] == std::make_pair(controlAt(s.id), 2u));
        for (unsigned b = 0; b < 4; ++b) CHECK(isOn(m.inBank(b, statusAt(s.id))) && !(m.inBank(b, statusAt(s.id)) & kDone));   // the slow bank as well
    }
    CHECK(m.read(0x42080) == (0x2000 | 1u << 1 | 1u << 17 | 1u << 26) && m.read(0x42088) == 1u << 9 && m.read(0x42008) == (1u << 1 | 1u << 17));
    const uint32_t most = 1u << 1 | 1u << 9 | 1u << 11 | 1u << 12 | 1u << 17 | 1u << 18 | 1u << 26 | 1u << 30 | 1u << 31;
    CHECK(m.read(0x42018) == (0x2000 | most) && m.read(0x42040) == most);
    CHECK(m.read(0x42084) == 1 && m.read(0x4201c) == 1 && m.read(0x42044) == 1 && !m.read(0x4208c) && !m.read(0x4200c) && !m.read(0x4202c));        // slice 32's
    CHECK(m.read(0x42010) == 0 && m.read(0x42020) == 0 && m.read(0x42028) == 1u << 30 && m.read(0x42030) == 0 && m.read(0x42038) == 0);

    // a second time: they are on and right, so nothing is written; set up differently they are done again, as Linux does after its boot loader
    size_t before = m.writes.size();
    for (const Slice &s : kSlices) if (s.id != 12) CHECK(activate(m, s, 4).outcome == Outcome::wasOn);
    CHECK(m.writes.size() == before);
    for (auto &b : m.bank) b[fieldAt(1, 3)] = 0x100;
    CHECK(activate(m, slice(1), 4).outcome == Outcome::on && m.read(fieldAt(1, 3)) == 0x5000);

    // sound's slice while its owner has it on: nothing is written, not even what is wrong there
    Model busy;
    for (auto &b : busy.bank) b[statusAt(12)] = kOn, b[fieldAt(12, 3)] = 1;
    CHECK(activate(busy, slice(12), 4).outcome == Outcome::inUse && busy.writes.empty());

    // writes without effect: found before anything is switched
    Model deaf;
    deaf.deaf = true;
    Result r = activate(deaf, slice(1), 4);
    CHECK(r.outcome == Outcome::notTaken && r.at == fieldAt(1, 1) && r.want == ~0u && r.got == 0);
    for (const auto &w : deaf.writes) CHECK(w.first >= 0x41000);
    Model partly;
    partly.oneReg = 0x42040;
    r = activate(partly, slice(9), 4);
    CHECK(r.outcome == Outcome::notTaken && r.at == 0x42040 && r.want == 1u << 9);

    // no answer: given up after 100 us, the mark is left alone
    Model dead;
    dead.dead = true;
    r = activate(dead, slice(18), 4);
    CHECK(r.outcome == Outcome::noAnswer && r.polls == 100 && dead.time == 100 && dead.writes.back().first == controlAt(18));

    // a bank that takes all the time Linux allows is still waited for
    Model slow;
    slow.readyAt[3] = 95;
    CHECK(activate(slow, slice(31), 4).outcome == Outcome::on && !(slow.read(statusAt(31)) & kDone));
    std::puts("llcc_slices: ok");
}
