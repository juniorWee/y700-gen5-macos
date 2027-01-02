// SPDX-License-Identifier: BSD-2-Clause-Patent
// GpuKept.h against a model of the graphics block's address unit: nothing is read while its domain or its clock is off, what was lost comes back in an order
// in which no stream ever reaches an open bank with foreign tables, and what cannot come back is said.
#include "../GpuKept.h"
#include "../IcelandGpuBoard.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>
using namespace baldur_gpu_kept;
volatile uint32_t baldur_clock_votes_busy = 0;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

struct Chip {
    std::map<uint32_t, uint32_t> r;
    bool wakes = true, deaf = false, stuck = false, locks = true, held = false;             // HELD: somebody else keeps the domain on
    unsigned writes = 0, woken = 0, waited = 0;
    // The clock controller: what it holds, by window. IcelandGpuBoard.h's own steps work on it, as on the tablet.
    std::map<uint32_t, uint32_t> clocks, gcc = {{IG_GCC_GPU_CFG_AHB, IG_CBCR_ENABLE}};
    uint32_t votes = 0;
    bool locked() { return clocks[IG_CC_PLL0 + IG_PLL_MODE] & IG_PLL_LOCK_DET; }
    bool switchOff() { const ig_io io = {this, read, write, nullptr}; ig_result r; return ig_switch_off(&io, &r); }
    bool domain() const { return clocks.at(IG_CC_CX_GDS_HW_CTRL) >> 31; }
    void runs()
    {
        clocks = {{IG_CC_CX_GDSCR, 0}, {IG_CC_CX_GDS_HW_CTRL, IG_GDSC_PWR_ON}, {IG_CC_PLL0 + IG_PLL_OPMODE, IG_PLL_RUN}, {IG_CC_PLL0 + IG_PLL_MODE, IG_PLL_OUTCTRL | IG_PLL_LOCK_DET}};
        for (const uint32_t at : kBranches) clocks[at] = IG_CBCR_ENABLE;
        votes = IG_GPLL0_VOTES;
    }
    void off()                                                      // the supply went: nothing here is as it was
    {
        clocks = {{IG_CC_CX_GDSCR, IG_GDSC_SW_COLLAPSE}, {IG_CC_CX_GDS_HW_CTRL, 0}, {IG_CC_GMU_RCGR, IG_RCG_ROOT_OFF}, {IG_CC_HUB_RCGR, IG_RCG_ROOT_OFF}};
        for (const uint32_t at : kBranches) clocks[at] = IG_CBCR_CLK_OFF;
        gcc[IG_GCC_GPU_CFG_AHB] = IG_CBCR_CLK_OFF, votes = 0;
    }
    static constexpr uint32_t kBranches[] = {IG_CC_SMMU_VOTE_CLK, IG_CC_AHB_CLK, IG_CC_CX_GMU_CLK, IG_CC_CXO_CLK, IG_CC_HUB_CX_INT_CLK, IG_CC_HUB_AON_CLK,
                                             IG_CC_RSCC_XO_AON_CLK, IG_CC_CXO_AON_CLK, IG_CC_RSCC_HUB_AON_CLK};
    void ccWrite(uint32_t at, uint32_t value)
    {
        if (at == IG_CC_CX_GDSCR) {
            if (value & IG_GDSC_SW_COLLAPSE && !(clocks[at] & IG_GDSC_SW_COLLAPSE)) {       // the domain goes last: nothing of the block hangs on its PLL any more
                CHECK(!(clocks[IG_CC_PLL0 + IG_PLL_OPMODE] & IG_PLL_RUN) && !(clocks[IG_CC_PLL0 + IG_PLL_MODE] & IG_PLL_OUTCTRL));
                CHECK(clocks[IG_CC_SMMU_VOTE_CLK] & IG_CBCR_CLK_OFF && clocks[IG_CC_AHB_CLK] & IG_CBCR_CLK_OFF);
                if (!held) clocks[IG_CC_CX_GDS_HW_CTRL] = 0;
            }
            clocks[at] = value;
            if (!(value & IG_GDSC_SW_COLLAPSE) && wakes) clocks[IG_CC_CX_GDS_HW_CTRL] = IG_GDSC_PWR_ON;
            return;
        }
        CHECK(domain());                                            // no clock of the block runs without its domain
        if (at == IG_CC_PLL0 + IG_PLL_OPMODE && !(value & IG_PLL_RUN))                      // a source that still asks for the PLL would stop with it
            CHECK(!locked() || (!(clocks[IG_CC_GMU_RCGR + 4] & 0x700) && !(clocks[IG_CC_HUB_RCGR + 4] & 0x700)));
        if (at == IG_CC_GMU_RCGR || at == IG_CC_HUB_RCGR) value = (value & ~(IG_RCG_UPDATE | IG_RCG_ROOT_OFF)) | (value & IG_RCG_ROOT_EN ? 0 : IG_RCG_ROOT_OFF);
        for (const uint32_t branch : kBranches) if (at == branch) {
            const bool pll = at == IG_CC_CX_GMU_CLK || at == IG_CC_HUB_CX_INT_CLK || at == IG_CC_HUB_AON_CLK;     // these hang on the block's own PLL
            const bool runs = value & IG_CBCR_ENABLE && (!pll || (clocks[IG_CC_PLL0 + IG_PLL_MODE] & IG_PLL_OUTCTRL && (votes & IG_GPLL0_VOTES) == IG_GPLL0_VOTES));
            value = (value & ~IG_CBCR_CLK_OFF) | (runs ? 0 : IG_CBCR_CLK_OFF);
        }
        clocks[at] = value;
        if (at == IG_CC_PLL0 + IG_PLL_OPMODE && value & IG_PLL_RUN && locks) clocks[IG_CC_PLL0 + IG_PLL_MODE] |= IG_PLL_LOCK_DET;
        if (at == IG_CC_PLL0 + IG_PLL_OPMODE && !(value & IG_PLL_RUN)) clocks[IG_CC_PLL0 + IG_PLL_MODE] &= ~IG_PLL_LOCK_DET;
    }
    static int read(void *cookie, unsigned window, uint32_t at, uint32_t *out)
    {
        Chip &c = *static_cast<Chip *>(cookie);
        CHECK(window == IG_WIN_GCC_GPU || window == IG_WIN_GCC_VOTE || window == IG_WIN_GPUCC);
        if (window == IG_WIN_GPUCC) CHECK(!(c.gcc[IG_GCC_GPU_CFG_AHB] & IG_CBCR_CLK_OFF));     // a bus error, were it the tablet
        *out = window == IG_WIN_GCC_VOTE ? c.votes : window == IG_WIN_GCC_GPU ? c.gcc[at] : c.clocks[at];
        return 0;
    }
    static int write(void *cookie, unsigned window, uint32_t at, uint32_t value)
    {
        Chip &c = *static_cast<Chip *>(cookie);
        if (window == IG_WIN_GPUCC) {
            CHECK(!(c.gcc[IG_GCC_GPU_CFG_AHB] & IG_CBCR_CLK_OFF));
            c.ccWrite(at, value);
        } else if (window == IG_WIN_GCC_VOTE) c.votes = value;
        else c.gcc[at] = value & IG_CBCR_ENABLE ? value & ~IG_CBCR_CLK_OFF : value | IG_CBCR_CLK_OFF;
        return 0;
    }
    static constexpr uint32_t kPage = 0x1000, kFirst = 0x10000;     // ID1: 4 KiB pages, 2^(3+1) of them before the banks
    Chip() { reset(), runs(); }
    void reset()                                                    // as after the supply came back
    {
        r.clear();
        r[kId0] = 24, r[kId1] = 3u << 28;
        r[kGlobal] = 0x00200001, r[kSacr] = 0;
        for (unsigned n = 0; n < 24; ++n) r[kS2cr + 4 * n] = 0x10000;  // untranslated
    }
    void set()                                                      // as the driver leaves it
    {
        r[kGlobal] = 0x00200000, r[kSacr] = 0x04000000;
        const uint32_t stream[3] = {0, 1, 5}, bank[3] = {0, 0, 1};
        for (unsigned n = 0; n < 24; ++n) r[kS2cr + 4 * n] = 0x20000;
        for (unsigned n = 0; n < 3; ++n) r[kSmr + 4 * n] = 1u << 31 | stream[n], r[kS2cr + 4 * n] = bank[n];
        for (unsigned b = 0; b < 2; ++b) {
            r[kPage + kCbar + 4 * b] = 0x1f300 + b, r[kPage + kCba2r + 4 * b] = 1;
            for (uint32_t at : kBank) r[kFirst + b * kPage + at] = 0xa0000000u + b * 0x1000 + at;
            r[kFirst + b * kPage + kSctlr] = 0x1467;
        }
    }
    void there(uint32_t clock = IG_CC_SMMU_VOTE_CLK) const { if (!domain() || clocks.at(clock) >> 31) std::printf("a read without power\n"), std::exit(1); }
    uint32_t cc(uint32_t at) const { return gcc.at(IG_GCC_GPU_CFG_AHB) >> 31 ? at == kDomainState ? 0 : kStands : clocks.at(at); }
    uint32_t rd(uint32_t at) { there(); if (at == kTlbStatus) return stuck; return r.count(at) ? r[at] : 0; }
    void wr(uint32_t at, uint32_t value)
    {
        there(), ++writes;
        if (at == kTlbAll) emptied = true;
        if (at >= kFirst && !(at & 0xfff) && (value & 1)) {         // a bank opens: its settings are all there and the cache is empty
            CHECK(emptied);
            for (uint32_t s : kBank) CHECK(r[at + s] == 0xa0000000u + (at - kFirst) + s);
            CHECK(r[kPage + kCba2r + 4 * ((at - kFirst) / kPage)] == 1);
        }
        if (at >= kSmr && at < kSmr + 4 * 24 && value >> 31) CHECK(r[kS2cr + (at - kSmr)] < 2);    // a stream counts: it already leads to its bank
        if (at >= kFirst && (at & 0xfff)) CHECK(!(r[at & ~0xfffu] & 1));                            // no bank changes while it is open
        if (!deaf || at < kFirst) r[at] = value;
    }
    uint64_t counter = 5000000, own = 123;                          // the block's clock runs on its own
    uint64_t now() { counter += 3, own += 3; return counter; }
    uint64_t time() { there(IG_CC_AHB_CLK), there(IG_CC_CX_GMU_CLK); counter += 3, own += 3; return own; }
    void time(uint64_t value) { there(IG_CC_AHB_CLK), there(IG_CC_CX_GMU_CLK), own = value; }
    void us(unsigned) { ++waited; }
    bool wake()
    {
        const ig_io io = {this, read, write, nullptr};
        ig_result r;
        ig_gmu_clocks steps;
        ++woken;
        return ig_back_on(&io, &r, &steps);
    }
    bool emptied = false;
};

int main()
{
    Chip c;
    c.set();
    const auto before = c.r;
    Kept k;
    CHECK(!keep(c, k) && k.known && k.streams == 24 && k.banks == Chip::kFirst);
    // Nothing lost: nothing written.
    Back b = back(c, k);
    CHECK(!b.wrong && !b.lost && !b.domain && !b.clock && !c.writes);
    // The unit forgot everything, its domain stayed on.
    c.reset(), b = back(c, k);
    CHECK(!b.wrong && b.lost > 30 && !b.domain && !c.woken);
    for (const auto &[at, value] : before) CHECK(c.r[at] == value);
    // The domain went as well.
    c.reset(), c.off(), c.emptied = false, c.counter += 19200000, c.own = 0, b = back(c, k);     // a second later, and its clock began anew
    CHECK(!b.wrong && b.domain && b.lost && c.woken == 1 && b.clock);
    CHECK(c.own - (c.counter + k.ahead) + 100 < 200);
    for (const auto &[at, value] : before) CHECK(c.r[at] == value);
    // One setting only.
    c.writes = 0, c.emptied = false, c.r[Chip::kFirst + 0x20] ^= 0x1000, b = back(c, k);
    CHECK(!b.wrong && b.lost == 1 && c.r[Chip::kFirst + 0x20] == before.at(Chip::kFirst + 0x20));
    // What cannot come back is said.
    c.reset(), c.deaf = true, b = back(c, k); CHECK(b.wrong && !(c.r[Chip::kFirst] & 1)); c.deaf = false;
    c.reset(), c.stuck = true, b = back(c, k); CHECK(b.wrong && c.waited == 1000); c.stuck = false;
    c.reset(), c.off(), c.wakes = false, b = back(c, k); CHECK(b.wrong && b.domain); c.wakes = true;
    c.reset(), c.off(), c.locks = false, b = back(c, k); CHECK(b.wrong && b.domain); c.locks = true;     // its PLL does not run
    // One of its clocks stands, the domain is on: it is switched on again before anything behind it is read.
    for (const uint32_t clock : {0x7000u, 0x90bcu, 0x90d4u}) {
        c.reset(), c.runs(), c.clocks[clock] = kStands, c.emptied = false, b = back(c, k);
        CHECK(!b.wrong && b.domain && !(c.clocks[clock] & kStands));
        c.clocks[clock] = kStands;
        Kept none;
        CHECK(keep(c, none) && !none.known);
    }
    // Switched off by ourselves before the supply goes: the PLL, its two sources and the domain, in that order, and all of it comes back. What Linux leaves on stays.
    c.reset(), c.runs(), c.set(), c.emptied = false;
    c.clocks[IG_CC_GMU_RCGR + 4] = IG_GMU_CFG, c.clocks[IG_CC_HUB_RCGR + 4] = IG_HUB_CFG;
    CHECK(!keep(c, k) && c.switchOff() && !c.domain() && c.votes == IG_GPLL0_VOTES);
    for (const uint32_t stays : {IG_CC_CX_GMU_CLK, IG_CC_CXO_CLK, IG_CC_HUB_CX_INT_CLK, IG_CC_HUB_AON_CLK, IG_CC_RSCC_XO_AON_CLK, IG_CC_CXO_AON_CLK, IG_CC_RSCC_HUB_AON_CLK})
        CHECK(c.clocks[stays] & IG_CBCR_ENABLE);
    c.reset(), c.woken = 0, b = back(c, k);
    CHECK(!b.wrong && b.domain && c.woken == 1 && c.domain() && c.clocks[IG_CC_PLL0 + IG_PLL_OPMODE] & IG_PLL_RUN);
    CHECK((c.clocks[IG_CC_GMU_RCGR + 4] & 0x700) == 0x200 && (c.clocks[IG_CC_HUB_RCGR + 4] & 0x700) == 0x600);
    for (const auto &[at, value] : before) CHECK(c.r[at] == value);
    // The same with somebody else's hand on the domain: it says so, and comes back as well.
    c.held = true, c.emptied = false;
    CHECK(!keep(c, k) && !c.switchOff() && c.domain());
    b = back(c, k);
    CHECK(!b.wrong && !(c.clocks[IG_CC_SMMU_VOTE_CLK] & kStands));
    c.held = false;
    // And with the way to its registers gone: nothing is touched.
    c.gcc[IG_GCC_GPU_CFG_AHB] = IG_CBCR_CLK_OFF;
    CHECK(!c.switchOff());
    c.gcc[IG_GCC_GPU_CFG_AHB] = IG_CBCR_ENABLE;
    c.off();
    CHECK(keep(c, k) && !k.known && back(c, k).wrong);          // off: not read at all, and nothing to bring back
    c.runs(), c.reset();
    CHECK(keep(c, k) && !k.known);                                  // on, but nobody has opened the core's bank
    std::printf("the graphics block's address unit: good\n");
}
