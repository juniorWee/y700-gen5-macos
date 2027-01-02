// SPDX-License-Identifier: BSD-2-Clause-Patent
// The graphics block over a sleep in which the chip's main supply goes. Its core is off and its controller stopped by then (BaldurGpuPower.h, slumber); what is
// left are its clock controller and its address unit, and both hang on that supply. The last core notes them, switches the block's clocks and its domain off
// (ig_switch_off, IcelandGpuBoard.h) and, back again, on (wake below) and looks whether they still know their settings. If not, it writes them again, before any thread can use the graphics block: a stream that nobody translates any more would let the block read
// and write physical memory at whatever address a program had asked for.
//
// Everything else is new at each start after a slumber anyway: the controller's program, the core's registers, the ring.
// Registers: IcelandGpuBoard.h for the clocks, Arm's SMMUv2 (IHI 0062) for the address unit. The order of the way back follows yzddmr6's port for the chip before
// this one (A830Smmu::restore, MIT), where it runs in every sleep: banks closed, their settings, the streams' ways, then the banks opened.
#pragma once
#include <stdint.h>

namespace baldur_gpu_kept {

constexpr uint32_t kGlobal = 0x0, kSacr = 0x10, kId0 = 0x20, kId1 = 0x24, kSmr = 0x800, kS2cr = 0xc00, kTlbAll = 0x68, kTlbSync = 0x70, kTlbStatus = 0x74;
constexpr uint32_t kCbar = 0x0, kCba2r = 0x800;                 // of the page behind the global space
constexpr uint32_t kSctlr = 0x0, kStreams = 32, kBanks = 2;     // the core's bank and its controller's: all this driver ever opens
// ACTLR, TCR2, TTBR0, TTBR1, TCR, CONTEXTIDR, MAIR0, MAIR1. SCTLR comes last on the way back and is not in the list.
constexpr uint32_t kBank[] = {0x04, 0x10, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c};
constexpr uint32_t kBankCount = sizeof kBank / sizeof kBank[0];
constexpr uint32_t kDomainState = 0x9094, kIsOn = 1u << 31, kStands = 1u << 31;
constexpr uint32_t kClocks[] = {0x7000, 0x90bc, 0x90d4};         // the address unit's, the way to the controller's registers, and the controller's own

struct Kept {
    bool known;
    uint32_t streams, page, banks;                              // how many entries, the size of a page, where the banks begin
    uint64_t ahead;                                             // of the block's clock over the processors'
    uint32_t global, sacr, smr[kStreams], s2cr[kStreams], cbar[kBanks], cba2r[kBanks], sctlr[kBanks], bank[kBanks][kBankCount];
};

// Port: cc(offset) reads the block's clock controller; rd(offset), wr(offset, value) its address unit; us(n) waits; wake() switches the domain and the clocks on
// as at the start, true: they run. now() and time() are the processors' counter and the block's, both 19.2 MHz; time(value) sets the latter.
template <class P> bool answers(P &p)
{
    if (!(p.cc(kDomainState) & kIsOn)) return false;
    for (const uint32_t clock : kClocks) if (p.cc(clock) & kStands) return false;
    return true;
}

template <class P> const char *keep(P &p, Kept &k)
{
    k = {};
    if (!answers(p)) return "its domain or one of its clocks is off";
    k.streams = p.rd(kId0) & 0xff;
    if (k.streams > kStreams) k.streams = kStreams;
    const uint32_t id1 = p.rd(kId1);
    k.page = id1 >> 31 ? 0x10000 : 0x1000;
    k.banks = k.page << ((id1 >> 28 & 7) + 1);
    k.global = p.rd(kGlobal), k.sacr = p.rd(kSacr);
    for (uint32_t n = 0; n < k.streams; ++n) k.smr[n] = p.rd(kSmr + 4 * n), k.s2cr[n] = p.rd(kS2cr + 4 * n);
    for (uint32_t b = 0; b < kBanks; ++b) {
        k.cbar[b] = p.rd(k.page + kCbar + 4 * b), k.cba2r[b] = p.rd(k.page + kCba2r + 4 * b);
        const uint32_t at = k.banks + b * k.page;
        k.sctlr[b] = p.rd(at + kSctlr);
        for (uint32_t n = 0; n < kBankCount; ++n) k.bank[b][n] = p.rd(at + kBank[n]);
    }
    k.ahead = p.time() - p.now();
    if (!(k.sctlr[0] & 1)) return "the core's bank is closed";  // nothing worth bringing back
    k.known = true;
    return nullptr;
}

// How many settings differ from what is kept. OPEN: the switches count as well, the unit's own and the banks'.
template <class P> unsigned lost(P &p, const Kept &k, bool open)
{
    unsigned wrong = (open && p.rd(kGlobal) != k.global) + (p.rd(kSacr) != k.sacr);
    for (uint32_t n = 0; n < k.streams; ++n) wrong += (p.rd(kSmr + 4 * n) != k.smr[n]) + (p.rd(kS2cr + 4 * n) != k.s2cr[n]);
    for (uint32_t b = 0; b < kBanks; ++b) {
        wrong += (p.rd(k.page + kCbar + 4 * b) != k.cbar[b]) + (p.rd(k.page + kCba2r + 4 * b) != k.cba2r[b]);
        const uint32_t at = k.banks + b * k.page;
        wrong += open && p.rd(at + kSctlr) != k.sctlr[b];
        for (uint32_t n = 0; n < kBankCount; ++n) wrong += p.rd(at + kBank[n]) != k.bank[b][n];
    }
    return wrong;
}

constexpr uint64_t kMillisecond = 19200;
struct Back { const char *wrong; unsigned lost; bool domain, clock; };  // WRONG: the block must not be used again in this run; DOMAIN: it had been switched off
                                                                        // as well; CLOCK: its time was gone

template <class P> Back back(P &p, const Kept &k)
{
    Back r = {};
    if (!k.known) return r.wrong = "nothing was kept", r;
    if (!answers(p)) {
        r.domain = true;
        if (!p.wake() || !answers(p)) return r.wrong = "its domain or its clocks do not come back", r;
    }
    // Programs time their pictures with the block's clock: it must not jump back.
    if (const uint64_t off = p.time() - (p.now() + k.ahead); off + kMillisecond > 2 * kMillisecond) r.clock = true, p.time(p.now() + k.ahead);
    r.lost = lost(p, k, true);
    if (!r.lost) return r;
    for (uint32_t b = 0; b < kBanks; ++b) p.wr(k.banks + b * k.page + kSctlr, 0);
    p.wr(kSacr, k.sacr);
    for (uint32_t b = 0; b < kBanks; ++b) {
        p.wr(k.page + kCba2r + 4 * b, k.cba2r[b]);              // the width of the bank's registers first
        p.wr(k.page + kCbar + 4 * b, k.cbar[b]);
        for (uint32_t n = 0; n < kBankCount; ++n) p.wr(k.banks + b * k.page + kBank[n], k.bank[b][n]);
    }
    p.wr(kTlbAll, 0), p.wr(kTlbSync, 0);
    unsigned n = 0;
    while (p.rd(kTlbStatus) & 1) if (++n > 1000) return r.wrong = "its address unit does not empty its cache", r; else p.us(1);
    for (uint32_t i = 0; i < k.streams; ++i) p.wr(kS2cr + 4 * i, k.s2cr[i]);
    for (uint32_t i = 0; i < k.streams; ++i) p.wr(kSmr + 4 * i, k.smr[i]);
    if (lost(p, k, false)) return r.wrong = "its address unit does not take its settings back", r;      // the banks stay closed
    for (uint32_t b = 0; b < kBanks; ++b) p.wr(k.banks + b * k.page + kSctlr, k.sctlr[b]);
    p.wr(kGlobal, k.global);
    if (lost(p, k, true)) r.wrong = "its address unit does not take its settings back";
    return r;
}

}  // namespace baldur_gpu_kept
