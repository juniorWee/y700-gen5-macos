// SPDX-License-Identifier: BSD-2-Clause-Patent
// The way of the DSP's file calls into our memory: an own translation context of the apps SMMU for the two stream groups of the DSP's
// FastRPC session, which maps one window of 32-bit addresses to the pages of our buffer and nothing else. Method and settings of BaldurUsb's
// context (proven on this tablet), the window as MiaM1ku's baldur port has it. Registers is anything with get(at) and put(at, value), so that
// tests/logic_host.cpp can put a model there.
//
// USB and Wi-Fi take context banks and entries from the top, audio and touch entries from the bottom, all without a common lock; this one
// begins in the middle, so that two drivers at the same moment do not want the same one. What was written is read back.
#pragma once
#include <stdint.h>

namespace baldur_sensors {

constexpr uint64_t kSmmuPa = 0x15000000;            // apps-smmu@15000000
constexpr uint32_t kSmmuBytes = 0x100000;
constexpr uint32_t kWindow = 0x10000000;            // what the DSP calls the first byte of the buffer
constexpr uint32_t kTableBytes = 0x6000;            // one page each for levels 1 and 2, four for level 3: 8 MiB

// Pages of the window: Normal write-back, inner shareable, read and write, never executable, not global (the TLB is shared).
inline void windowTable(uint64_t *table, uint64_t tablePa, uint32_t pages, uint64_t (*page)(uint32_t))
{
    for (uint32_t i = 0; i < kTableBytes / 8; ++i) table[i] = 0;
    table[kWindow >> 30] = (tablePa + 0x1000) | 3;
    for (uint32_t i = 0; i < 4; ++i) table[512 + ((kWindow >> 21) & 0x1ff) + i] = (tablePa + 0x2000 + i * 0x1000) | 3;
    for (uint32_t i = 0; i < pages && i < 2048; ++i)
        if (const uint64_t pa = page(i)) table[1024 + i] = pa | 3ull << 53 | 1ull << 11 | 1ull << 10 | 3ull << 8 | 1ull << 6 | 3;
}

template <typename Registers, typename Log> class Context {
    enum : uint32_t {
        Smr = 0x800, S2cr = 0xc00, Cba2r = 0x800,
        Sctlr = 0x00, Tcr2 = 0x10, Ttbr0 = 0x20, Ttbr0High = 0x24, Ttbr1 = 0x28, Ttbr1High = 0x2c, Tcr = 0x30, ContextId = 0x34, Mair0 = 0x38, Mair1 = 0x3c,
        Fsr = 0x58, Far = 0x60, FarHigh = 0x64, Fsynr0 = 0x68, TlbiAsid = 0x610, TlbSync = 0x7f0, TlbStatus = 0x7f4,
    };
    static constexpr uint32_t kValid = 1u << 31, kStage1Only = 1u << 16 | 3u << 8 | 0xfu << 12, kFaults = 0xc00001fe, kNone = ~0u;

    const Registers &r_;
    Log log_;
    uint32_t matches_ = 0, banks_ = 0, page_ = 0, firstBank_ = 0, bank_ = kNone;

    uint32_t smr(uint32_t i) const {return r_.get(Smr + 4 * i);}
    uint32_t route(uint32_t i) const {return r_.get(S2cr + 4 * i);}
    uint32_t attribute(uint32_t bank) const {return r_.get(page_ + 4 * bank);}
    uint32_t at(uint32_t bank, uint32_t reg) const {return (firstBank_ + bank) * page_ + reg;}

    uint32_t taking(uint32_t id) const                              // the entry that takes this stream, or kNone
    {
        for (uint32_t i = 0; i < matches_; ++i) {
            const uint32_t m = smr(i);
            if ((m & kValid) && !((m ^ id) & 0x7fffu & ~((m >> 16) & 0x7fffu))) return i;
        }
        return kNone;
    }
    bool idle(uint32_t bank) const
    {
        for (uint32_t i = 0; i < matches_; ++i)
            if ((smr(i) & kValid) && !((route(i) >> 16) & 3u) && (route(i) & 0xff) == bank) return false;
        const uint32_t kind = attribute(bank);
        return !(r_.get(at(bank, Sctlr)) & 1u) && (kind == 0 || ((kind >> 16) & 3u) == 1) && !(r_.get(at(bank, Fsr)) & kFaults);
    }
    uint32_t freeAsid(uint32_t bank) const
    {
        uint32_t taken[8] = {1};
        for (uint32_t b = 0; b < banks_; ++b) {
            if (b == bank || !(r_.get(at(b, Sctlr)) & 1u)) continue;
            const uint32_t used[] = {r_.get(at(b, Ttbr0High)) >> 16, r_.get(at(b, Ttbr1High)) >> 16, r_.get(at(b, ContextId))};
            for (const uint32_t asid : used) taken[(asid & 0xff) >> 5] |= 1u << (asid & 31);
        }
        for (uint32_t i = 1; i < 256; ++i) {
            const uint32_t asid = (bank + i) & 0xff;
            if (!((taken[asid >> 5] >> (asid & 31)) & 1u)) return asid;
        }
        return 0;
    }
    bool prepare(uint32_t bank, uint64_t tablePa)
    {
        const uint32_t asid = freeAsid(bank);
        if (!asid) return false;
        r_.put(page_ + Cba2r + 4 * bank, 1);                        // 64-bit descriptors
        if (((attribute(bank) >> 16) & 3u) != 1) r_.put(page_ + 4 * bank, kStage1Only);
        if (r_.get(page_ + Cba2r + 4 * bank) != 1 || ((attribute(bank) >> 16) & 3u) != 1) {
            log_("SMMU: context bank %u is not given to us (%08x)", bank, attribute(bank), 0u);
            return false;
        }
        r_.put(at(bank, Tcr2), 2u | 7u << 15);                      // 40-bit physical addresses
        r_.put(at(bank, Ttbr0), uint32_t(tablePa));
        r_.put(at(bank, Ttbr0High), uint32_t(tablePa >> 32) | asid << 16);
        r_.put(at(bank, Ttbr1), 0);
        r_.put(at(bank, Ttbr1High), 0);
        r_.put(at(bank, Tcr), 32u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23);      // 4 GiB, cached shared walks, 4 KiB pages, TTBR1 off
        r_.put(at(bank, Mair0), 0xff);
        r_.put(at(bank, Mair1), 0);
        r_.put(at(bank, TlbiAsid), asid);
        r_.put(at(bank, TlbSync), 0);
        for (unsigned i = 0; i < 1000 && (r_.get(at(bank, TlbStatus)) & 1u); ++i) r_.pause(10);
        r_.put(at(bank, Fsr), r_.get(at(bank, Fsr)));
        r_.put(at(bank, Sctlr), 1u | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 12);       // on, remap, access flag, report faults
        if ((r_.get(at(bank, Sctlr)) & 1u) && r_.get(at(bank, Ttbr0)) == uint32_t(tablePa)) return true;
        log_("SMMU: context bank %u does not keep its setup (%08x %08x)", bank, r_.get(at(bank, Sctlr)), r_.get(at(bank, Ttbr0)));
        r_.put(at(bank, Sctlr), 0);
        return false;
    }
    bool enter(uint32_t id, uint32_t mask)
    {
        const uint32_t wanted = kValid | mask << 16 | id;
        for (uint32_t n = 0; n < matches_; ++n) {
            const uint32_t i = (matches_ * 3 / 4 + matches_ - n) % matches_, before = smr(i), to = route(i);
            if (before & kValid) continue;
            r_.put(S2cr + 4 * i, bank_);
            r_.put(Smr + 4 * i, wanted);
            if (smr(i) == wanted && (route(i) & 0x300ff) == bank_) {
                log_("SMMU: streams %08x in entry %u to context bank %u", wanted, i, bank_);
                return true;
            }
            log_("SMMU: entry %u is not given to us (%08x %08x)", i, smr(i), route(i));
            r_.put(Smr + 4 * i, before);
            r_.put(S2cr + 4 * i, to);
        }
        return false;
    }

public:
    constexpr Context(const Registers &r, Log log) : r_(r), log_(log) {}

    // Reads only. 0, or why it cannot be done: -5 a layout nobody knows, -16 the streams go somewhere already.
    int look(const uint32_t group[2][2])
    {
        const uint32_t id0 = r_.get(0x20), id1 = r_.get(0x24);
        matches_ = id0 & 0xff;
        banks_ = id1 & 0xff;
        page_ = id1 >> 31 ? 0x10000 : 0x1000;
        firstBank_ = 1u << (((id1 >> 28) & 7u) + 1);
        if (!matches_ || matches_ > 128 || banks_ < 8 || uint64_t(firstBank_ + banks_) * page_ > kSmmuBytes) {
            log_("SMMU: unexpected layout %08x %08x", id0, id1, 0u);
            return -5;
        }
        for (unsigned g = 0; g < 2; ++g) {
            const uint32_t ids[] = {group[g][0], group[g][0] | group[g][1]};
            for (const uint32_t id : ids) {
                const uint32_t i = taking(id);
                if (i == kNone) continue;
                log_("SMMU: stream %#x is taken already: %08x -> %08x", id, smr(i), route(i));
                return -16;
            }
        }
        return 0;
    }

    int on(const uint32_t group[2][2], uint64_t tablePa)
    {
        if (bank_ != kNone) return 0;
        if (const int rc = look(group)) return rc;
        const uint32_t usable = banks_ - 3;                         // 1 to banks - 3: never bank 0 nor the last two, which firmware uses
        uint32_t bank = kNone;
        for (uint32_t n = 0; n < usable && bank == kNone; ++n) {
            const uint32_t b = 1 + (usable / 2 + n) % usable;
            if (idle(b) && prepare(b, tablePa)) bank = b;
        }
        if (bank == kNone) return -12;
        bank_ = bank;
        if (enter(group[0][0], group[0][1]) && enter(group[1][0], group[1][1])) return 0;
        for (uint32_t i = 0; i < matches_; ++i)                     // the first group may be in
            if ((smr(i) & kValid) && !((route(i) >> 16) & 3u) && (route(i) & 0xff) == bank_) r_.put(Smr + 4 * i, 0);
        r_.put(at(bank_, Sctlr), 0);
        bank_ = kNone;
        return -13;
    }

    // An access the SMMU refused since the last call.
    bool fault(uint64_t *address, uint32_t *status) const
    {
        if (bank_ == kNone) return false;
        *status = r_.get(at(bank_, Fsr));
        if (!(*status & kFaults)) return false;
        *address = uint64_t(r_.get(at(bank_, FarHigh))) << 32 | r_.get(at(bank_, Far));
        r_.put(at(bank_, Fsr), *status);
        return true;
    }
};

}  // namespace baldur_sensors
