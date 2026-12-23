// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The camera's stream in the apps SMMU: an own translation context in which the camera sees the frame buffers and nothing else. A wrong
// address of the camera is then a fault in the log; without translation it would reach the firmware's memory and reset the machine.
// The choice of a free entry and context is package/BaldurUsb/BaldurUsbSmmu.h's, which works on this tablet; the page attributes are
// UniXNU-iceland's (package/camera/IcelandCameraStream.h).
#include "BaldurCameraBoard.h"
#include "BaldurCameraIo.h"

namespace {

// Where a piece of memory really is, 4 KiB at a time. 0: nowhere.
struct Place {
    void *context;
    uint64_t (*at)(void *context, uint32_t offset);
    uint64_t operator()(uint32_t offset) const {return at(context, offset);}
};

constexpr uint32_t kPage = 0x1000, kBlock = 0x200000;
constexpr uint32_t kFrameBytes = kBaldurCameraSlots * kSlotBytes;
constexpr uint32_t kTableBytes = (2 + (kFrameBytes + kBlock - 1) / kBlock) * kPage;  // level 1, level 2, then level 3
static_assert(!(kWindow % kBlock) && kFrameBytes <= 0x40000000 - kWindow % 0x40000000);

// Normal memory outside the caches (the camera does not look into them), read and write, not executable, "not global": the SMMU's TLB is
// shared, and a global entry of ours could answer for another device's stream.
inline uint64_t pageEntry(uint64_t pa) {return pa | 3ull << 53 | 1ull << 11 | 1ull << 10 | 2ull << 8 | 1ull << 6 | 3ull;}

inline bool buildWindow(uint64_t *tables, const Place &tableAt, const Place &frameAt)
{
    memset(tables, 0, kTableBytes);
    uint64_t *level2 = tables + kPage / 8, *level3 = level2 + kPage / 8;
    const uint64_t second = tableAt(kPage);
    if (!tableAt(0) || !second) return false;
    tables[kWindow >> 30] = second | 3;
    for (uint32_t i = 0; i < kTableBytes / kPage - 2; ++i) {
        const uint64_t third = tableAt((2 + i) * kPage);
        if (!third) return false;
        level2[((kWindow >> 21) & 511) + i] = third | 3;
    }
    for (uint32_t at = 0; at < kFrameBytes; at += kPage) {
        const uint64_t pa = frameAt(at);
        if (!pa || (pa & (kPage - 1))) return false;
        level3[at / kPage] = pageEntry(pa);
    }
    return true;
}

class Translation {
    enum : uint32_t {
        Smr = 0x800, S2cr = 0xc00, Cba2r = 0x800,                                       // global pages
        Sctlr = 0x00, Tcr2 = 0x10, Ttbr0 = 0x20, Ttbr0High = 0x24, Ttbr1 = 0x28, Ttbr1High = 0x2c, Tcr = 0x30, ContextId = 0x34,
        Mair0 = 0x38, Mair1 = 0x3c,
        Fsr = 0x58, Far = 0x60, FarHigh = 0x64, Fsynr0 = 0x68, TlbiAsid = 0x610, TlbSync = 0x7f0, TlbStatus = 0x7f4,   // context bank
    };
    static constexpr uint32_t kValid = 1u << 31, kStage1Only = 1u << 16 | 3u << 8 | 0xfu << 12, kFaults = 0xc00001fe;
    static constexpr uint32_t kBankMissing = 0xffffffff, kRouteBits = 0x300ff;           // S2CR: kind of route and bank

    Window smmu_ = {};
    uint32_t matches_ = 0, banks_ = 0, page_ = 0, firstBank_ = 0;
    uint32_t match_ = 0, bank_ = 0, asid_ = 0, foundMatch_ = 0, foundRoute_ = 0;
    bool on_ = false;

    uint32_t smr(uint32_t i) const {return smmu_.get(Smr + 4 * i);}
    uint32_t route(uint32_t i) const {return smmu_.get(S2cr + 4 * i);}
    uint32_t attribute(uint32_t bank) const {return smmu_.get(page_ + 4 * bank);}        // CBAR
    uint32_t context(uint32_t bank, uint32_t reg) const {return (firstBank_ + bank) * page_ + reg;}
    static bool covers(uint32_t smr) {return (smr & kValid) && !((smr ^ kStream) & 0x7fffu & ~((smr >> 16) & 0x7fffu));}

    bool idle(uint32_t bank) const                      // nobody needs it: not routed to, not translating, stage 1 only, no fault
    {
        for (uint32_t i = 0; i < matches_; ++i) {
            const uint32_t to = route(i);
            if ((smr(i) & kValid) && !((to >> 16) & 3u) && (to & 0xff) == bank) return false;
        }
        const uint32_t kind = attribute(bank);
        return !(smmu_.get(context(bank, Sctlr)) & 1u) && (kind == 0 || ((kind >> 16) & 3u) == 1) && !(smmu_.get(context(bank, Fsr)) & kFaults);
    }
    uint32_t freeBank(uint32_t after) const             // from the top, never bank 0 nor the last two, which firmware uses
    {
        for (uint32_t bank = after; bank-- > 1;) if (idle(bank)) return bank;
        return kBankMissing;
    }
    uint32_t freeAsid(uint32_t bank) const              // the number the TLB tells translations apart by
    {
        uint32_t taken[8] = {1};
        for (uint32_t b = 0; b < banks_; ++b) {
            if (b == bank || !(smmu_.get(context(b, Sctlr)) & 1u)) continue;
            const uint32_t used[] = {smmu_.get(context(b, Ttbr0High)) >> 16, smmu_.get(context(b, Ttbr1High)) >> 16, smmu_.get(context(b, ContextId))};
            for (const uint32_t asid : used) taken[(asid & 0xff) >> 5] |= 1u << (asid & 31);
        }
        for (uint32_t i = 1; i < 256; ++i) {
            const uint32_t asid = (bank + i) & 0xff;
            if (!((taken[asid >> 5] >> (asid & 31)) & 1u)) return asid;
        }
        return 0;
    }
    void flush() const
    {
        smmu_.put(context(bank_, TlbiAsid), asid_);
        smmu_.put(context(bank_, TlbSync), 0);
        if (!smmu_.wait(context(bank_, TlbStatus), 1, 0, 10000, 10)) camera_log("SMMU: bank %u does not finish its flush", bank_);
    }
    bool prepare(uint32_t bank, uint64_t table)
    {
        bank_ = bank;
        asid_ = freeAsid(bank);
        if (!asid_) return false;
        smmu_.put(page_ + Cba2r + 4 * bank, 1);         // 64-bit descriptors
        if (((attribute(bank) >> 16) & 3u) != 1) smmu_.put(page_ + 4 * bank, kStage1Only);
        if (smmu_.get(page_ + Cba2r + 4 * bank) != 1 || ((attribute(bank) >> 16) & 3u) != 1) {
            camera_log("SMMU: bank %u is not given to us (%08x %08x)", bank, attribute(bank), smmu_.get(page_ + Cba2r + 4 * bank));
            return false;
        }
        smmu_.put(context(bank, Tcr2), 2u | 7u << 15);  // 40-bit physical addresses
        smmu_.put(context(bank, Ttbr0), uint32_t(table));
        smmu_.put(context(bank, Ttbr0High), uint32_t(table >> 32) | asid_ << 16);
        smmu_.put(context(bank, Ttbr1), 0);
        smmu_.put(context(bank, Ttbr1High), 0);
        smmu_.put(context(bank, Tcr), 32u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23);   // 4 GiB, cached shared walks, 4 KiB, TTBR1 off
        smmu_.put(context(bank, Mair0), 0x44);
        smmu_.put(context(bank, Mair1), 0);
        flush();
        smmu_.put(context(bank, Fsr), smmu_.get(context(bank, Fsr)));
        smmu_.put(context(bank, Sctlr), 1u | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 12);    // on, remap, access flag, report faults
        if ((smmu_.get(context(bank, Sctlr)) & 1u) && smmu_.get(context(bank, Ttbr0)) == uint32_t(table)) return true;
        camera_log("SMMU: bank %u does not keep its setup (%08x %08x)", bank, smmu_.get(context(bank, Sctlr)), smmu_.get(context(bank, Ttbr0)));
        smmu_.put(context(bank, Sctlr), 0);
        return false;
    }
    void leave() const
    {
        if (smr(match_) != foundMatch_) smmu_.put(Smr + 4 * match_, foundMatch_);
        if (route(match_) != foundRoute_) smmu_.put(S2cr + 4 * match_, foundRoute_);
    }
    bool enter(uint32_t match)                          // the hypervisor checks what is written here, so it is read back
    {
        match_ = match;
        foundMatch_ = smr(match);
        foundRoute_ = route(match);
        smmu_.put(S2cr + 4 * match, bank_);
        smmu_.put(Smr + 4 * match, kValid | kStream);
        if ((route(match) & kRouteBits) == bank_ && smr(match) == (kValid | kStream)) return true;
        camera_log("SMMU: entry %u is not given to us: %08x -> %08x", match, smr(match), route(match));
        leave();
        return false;
    }

public:
    // Reads only.
    bool look()
    {
        if (!smmu_.open(kSmmuPa, kSmmuBytes)) return false;
        const uint32_t id0 = smmu_.get(0x20), id1 = smmu_.get(0x24);
        matches_ = id0 & 0xff;
        banks_ = id1 & 0xff;
        page_ = id1 >> 31 ? 0x10000 : 0x1000;
        firstBank_ = 1u << (((id1 >> 28) & 7u) + 1);
        if (matches_ == 0 || matches_ > 128 || banks_ < 4 || uint64_t(firstBank_ + banks_) * page_ > kSmmuBytes) {
            camera_log("SMMU: unexpected layout %08x %08x", id0, id1);
            return false;
        }
        return true;
    }

    // table: buildWindow()'s first page. The camera must not store anything yet.
    bool on(uint64_t table)
    {
        if (on_) return true;
        if (!look()) return false;
        for (uint32_t i = 0; i < matches_; ++i) {
            if (!covers(smr(i))) continue;
            camera_log("SMMU: stream %#x belongs to entry %u already (%08x -> %08x): left alone", kStream, i, smr(i), route(i));
            return false;
        }
        bool ready = false;
        uint32_t bank = banks_ - 2;
        for (unsigned attempt = 0; attempt < 3 && !ready; ++attempt) {
            bank = freeBank(bank);
            if (bank == kBankMissing) break;
            ready = prepare(bank, table);
        }
        if (!ready) {
            camera_log("SMMU: no context bank for the camera");
            return false;
        }
        unsigned attempts = 0;
        for (uint32_t i = matches_; i-- > 0 && attempts < 8 && !on_;) {
            if (smr(i) & kValid) continue;
            ++attempts;
            on_ = enter(i);
        }
        if (!on_) {
            camera_log("SMMU: no entry for the camera, %u tried", attempts);
            smmu_.put(context(bank_, Sctlr), 0);
            flush();
            return false;
        }
        camera_detail("SMMU: stream %#x sees the frame buffers only: entry %u -> bank %u, control %08x", kStream, match_, bank_, smmu_.get(context(bank_, Sctlr)));
        return true;
    }

    // While the camera's own clocks still run, and after it stores nothing more.
    void off()
    {
        if (!on_) return;
        leave();
        smmu_.put(context(bank_, Sctlr), 0);
        flush();
        smmu_.put(context(bank_, Fsr), smmu_.get(context(bank_, Fsr)));
        smmu_.put(context(bank_, Ttbr0), 0);
        smmu_.put(context(bank_, Ttbr0High), 0);
        on_ = false;
    }

    // A refused access of the camera since the last call; it is cleared.
    bool fault(const char *when) const
    {
        if (!on_) return false;
        const uint32_t status = smmu_.get(context(bank_, Fsr));
        if (!(status & kFaults)) return false;
        camera_log("SMMU: the camera was refused (%s): %08x at %x%08x, %08x", when, status, smmu_.get(context(bank_, FarHigh)), smmu_.get(context(bank_, Far)),
                   smmu_.get(context(bank_, Fsynr0)));
        smmu_.put(context(bank_, Fsr), status);
        return true;
    }
};

}  // namespace
