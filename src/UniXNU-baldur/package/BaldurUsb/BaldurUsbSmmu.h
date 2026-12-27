// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The controller's DMA stream in the apps SMMU: an own translation context that maps memory one to one as cached and shared. Apple's USB
// drivers never clean caches; the controller is coherent, but only for transfers that a translation marks as cached, so a context without
// translation is no way out. Method: UniXNU-iceland (smmuIdentity; mzakamin-hub's hakios_iceland_usbh_smmu.h), from UniXNU-sheng.
// Only one stream match entry and one context bank are written: ones that nobody uses. Taken from the top, other drivers search from 0.
#include "BaldurUsbBoard.h"
#include "BaldurUsbIo.h"

namespace {

constexpr uint32_t kStreamTableWords = 512;     // one 4 KiB level 1 table of 1 GiB blocks
constexpr uint32_t kStreamTablePages = 4;       // that one, and up to three below it

// The memory macOS owns, one to one: Normal write-back, inner shareable, read and write. Nothing else is mapped: a wrong address of the
// controller is then a fault in the log, while an access to the firmware's memory resets the machine (seen by the OnePlus Pad 2 Pro port).
// Bit 11, "not global", matters: the SMMU's TLB is shared, and a global entry of ours could answer for another device's stream.
struct MemoryRange {uint64_t begin, end;};

inline uint64_t streamTableEntry(uint64_t index, const MemoryRange *owned, unsigned count)
{
    const uint64_t begin = index << 30, end = begin + (1ull << 30);
    for (unsigned i = 0; index < 64 && i < count; ++i) {
        if (owned[i].begin < owned[i].end && owned[i].begin < end && owned[i].end > begin) {
            return begin | 1ull << 11 | 1ull << 10 | 3ull << 8 | 1ull << 6 | 1ull;
        }
    }
    return 0;
}

// Memory that shares its gigabyte with other owners (baldur-more-memory): mapped to the page, with tables of level 2 and 3 below the first.
struct StreamTables {
    uint64_t *word, pa;                         // `pages` pages in a row, zero from the second on; the first one is the level 1 table
    uint32_t pages, used;

    static constexpr uint64_t kPart = 1ull << 11 | 1ull << 10 | 3ull << 8 | 1ull << 6;                      // as in streamTableEntry()

    uint64_t *below(uint64_t *entry)            // the table an entry points to, a new one for an empty entry; none for a block
    {
        if (!*entry) {
            if (used == pages) return nullptr;
            *entry = (pa + 4096ull * used++) | 3;
        }
        return (*entry & 3) == 3 ? word + ((*entry & 0xfffffffff000ull) - pa) / 8 : nullptr;
    }
    bool add(MemoryRange r)
    {
        if (r.begin >= r.end || (r.begin | r.end) & 4095 || r.end > 64ull << 30) return false;
        for (uint64_t at = r.begin; at < r.end;) {
            uint64_t *two = below(&word[at >> 30]), *three;
            if (!two) return false;
            uint64_t *entry = &two[(at >> 21) & 511];
            if (!(at & 0x1fffff) && r.end - at >= 0x200000 && !*entry) {
                *entry = at | kPart | 1;
                at += 0x200000;
                continue;
            }
            if (!(three = below(entry))) return false;
            three[(at >> 12) & 511] = at | kPart | 3;
            at += 4096;
        }
        return true;
    }
};

class Stream {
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
    uint32_t match_ = 0, bank_ = 0, foundMatch_ = 0, foundRoute_ = 0, foundControl_ = 0;
    bool on_ = false;

    uint32_t smr(uint32_t i) const {return smmu_.get(Smr + 4 * i);}
    uint32_t route(uint32_t i) const {return smmu_.get(S2cr + 4 * i);}
    uint32_t attribute(uint32_t bank) const {return smmu_.get(page_ + 4 * bank);}        // CBAR
    uint32_t context(uint32_t bank, uint32_t reg) const {return (firstBank_ + bank) * page_ + reg;}

    static bool covers(uint32_t smr)
    {
        return (smr & kValid) && !((smr ^ kStream) & 0x7fffu & ~((smr >> 16) & 0x7fffu));
    }

    bool routed(uint32_t bank, uint32_t except) const   // another valid entry translates through this bank
    {
        for (uint32_t i = 0; i < matches_; ++i) {
            const uint32_t to = route(i);
            if (i != except && (smr(i) & kValid) && !((to >> 16) & 3u) && (to & 0xff) == bank) return true;
        }
        return false;
    }

    bool idle(uint32_t bank, uint32_t except) const     // nobody but the entry "except" needs it: not translating, stage 1 only, no fault
    {
        const uint32_t kind = attribute(bank);
        return !routed(bank, except) && !(smmu_.get(context(bank, Sctlr)) & 1u) && (kind == 0 || ((kind >> 16) & 3u) == 1) &&
            !(smmu_.get(context(bank, Fsr)) & kFaults);
    }

    uint32_t freeBank(bool fromTop) const               // never bank 0 nor the last two, which firmware uses
    {
        for (uint32_t i = 1; i + 2 < banks_; ++i) {
            const uint32_t bank = fromTop ? banks_ - 2 - i : i;
            if (idle(bank, matches_)) return bank;
        }
        return kBankMissing;
    }

    // The number the TLB tells translations apart by. A context has it in either table register or, in the oldest format, in its context ID.
    uint32_t freeAsid(uint32_t bank) const
    {
        uint32_t taken[8] = {1};                        // bit per number; 0 is not used
        for (uint32_t b = 0; b < banks_; ++b) {
            if (b == bank || !(smmu_.get(context(b, Sctlr)) & 1u)) continue;
            const uint32_t used[] = {smmu_.get(context(b, Ttbr0High)) >> 16, smmu_.get(context(b, Ttbr1High)) >> 16,
                                     smmu_.get(context(b, ContextId))};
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
        foundControl_ = smmu_.get(context(bank, Sctlr));
        smmu_.put(page_ + Cba2r + 4 * bank, 1);         // 64-bit descriptors
        if (((attribute(bank) >> 16) & 3u) != 1) smmu_.put(page_ + 4 * bank, kStage1Only);
        if (smmu_.get(page_ + Cba2r + 4 * bank) != 1 || ((attribute(bank) >> 16) & 3u) != 1) {
            usb_log("SMMU: bank %u is not given to us (%08x %08x)", bank, attribute(bank), smmu_.get(page_ + Cba2r + 4 * bank));
            return false;
        }
        smmu_.put(context(bank, Tcr2), 2u | 7u << 15);  // 40-bit physical addresses
        smmu_.put(context(bank, Ttbr0), uint32_t(tablePa));
        smmu_.put(context(bank, Ttbr0High), uint32_t(tablePa >> 32) | asid << 16);
        smmu_.put(context(bank, Ttbr1), 0);
        smmu_.put(context(bank, Ttbr1High), 0);
        smmu_.put(context(bank, Tcr), 28u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23);   // 64 GiB, cached shared walks, 4 KiB, TTBR1 off
        smmu_.put(context(bank, Mair0), 0xff);
        smmu_.put(context(bank, Mair1), 0);
        flush(bank, asid);
        smmu_.put(context(bank, Fsr), smmu_.get(context(bank, Fsr)));
        smmu_.put(context(bank, Sctlr), 1u | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 12);    // on, remap, access flag, report faults
        if ((smmu_.get(context(bank, Sctlr)) & 1u) && smmu_.get(context(bank, Ttbr0)) == uint32_t(tablePa)) return true;
        usb_log("SMMU: bank %u does not keep its setup (%08x %08x)", bank, smmu_.get(context(bank, Sctlr)),
                smmu_.get(context(bank, Ttbr0)));
        smmu_.put(context(bank, Sctlr), foundControl_);
        return false;
    }

    bool freeEntry(bool fromTop)
    {
        for (uint32_t i = 0; i < matches_; ++i) {
            match_ = fromTop ? matches_ - 1 - i : i;
            if (!(smr(match_) & kValid)) return true;
        }
        return false;
    }

    // The stream to our bank. The hypervisor checks what is written here, so only what changes is.
    bool enter(bool found)
    {
        const uint32_t wanted = found ? smr(match_) : kValid | kStream;
        foundMatch_ = smr(match_);
        foundRoute_ = route(match_);
        if (!found || (foundRoute_ & kRouteBits) != bank_) smmu_.put(S2cr + 4 * match_, bank_);
        if (!found) smmu_.put(Smr + 4 * match_, wanted);
        if ((route(match_) & kRouteBits) == bank_ && smr(match_) == wanted) return true;
        usb_log("SMMU: entry %u is not given to us: %08x -> %08x", match_, smr(match_), route(match_));
        leave();
        return false;
    }

    void leave() const
    {
        if (smr(match_) != foundMatch_) smmu_.put(Smr + 4 * match_, foundMatch_);
        if (route(match_) != foundRoute_) smmu_.put(S2cr + 4 * match_, foundRoute_);
    }

    void flush(uint32_t bank, uint32_t asid) const
    {
        smmu_.put(context(bank, TlbiAsid), asid);
        smmu_.put(context(bank, TlbSync), 0);
        (void)smmu_.wait(context(bank, TlbStatus), 1, 0, 10000, 10);
    }

public:
    bool active() const {return on_;}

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
            usb_log("SMMU: unexpected layout %08x %08x", id0, id1);
            return false;
        }
        for (match_ = 0; match_ < matches_ && !covers(smr(match_)); ++match_) {}
        if (match_ < matches_) {
            usb_log("SMMU: stream %#x is entry %u %08x -> %08x", kStream, match_, smr(match_), route(match_));
        } else {
            usb_log("SMMU: stream %#x has no entry (control %08x, %u entries, %u banks)", kStream, smmu_.get(0), matches_, banks_);
        }
        return true;
    }

    // tablePa: a page with streamTableEntry() and what StreamTables put below it, cleaned to memory. The controller must be stopped.
    bool on(uint64_t tablePa)
    {
        if (on_) return true;
        if (!look()) return false;
        const bool found = match_ < matches_;
        bool ready = false;
        if (found) {
            const uint32_t kind = (route(match_) >> 16) & 3u;
            if (kind > 1) {
                usb_log("SMMU: the stream is blocked on purpose (%08x)", route(match_));
                return false;
            }
            bank_ = route(match_) & 0xff;               // a context the boot loader left for this stream: taken if it is idle, else left alone
            ready = kind == 0 && bank_ < banks_ && idle(bank_, match_) && prepare(bank_, tablePa);
        }
        for (int attempt = 0; attempt < 2 && !ready; ++attempt) {
            bank_ = freeBank(attempt == 0);
            ready = bank_ != kBankMissing && prepare(bank_, tablePa);
        }
        if (!ready) {
            usb_log("SMMU: no context bank for the stream");
            return false;
        }
        on_ = found ? enter(true) : (freeEntry(true) && enter(false)) || (freeEntry(false) && enter(false));
        if (!on_) {
            usb_log("SMMU: no entry for the stream");
            smmu_.put(context(bank_, Sctlr), foundControl_);
            return false;
        }
        usb_log("SMMU: stream %#x translates one to one: entry %u %08x -> bank %u, control %08x, table %#llx", kStream, match_, smr(match_), bank_,
                smmu_.get(context(bank_, Sctlr)), static_cast<unsigned long long>(tablePa));
        return true;
    }

    void off()                                          // the controller has stopped: everything as it was found
    {
        if (!on_) return;
        leave();
        const uint32_t asid = smmu_.get(context(bank_, Ttbr0High)) >> 16;
        smmu_.put(context(bank_, Sctlr), foundControl_ & ~1u);
        flush(bank_, asid);
        on_ = false;
    }

    // A refused access of the controller since the last call: its address, and it is cleared.
    bool fault(uint64_t *address, uint32_t *status, uint32_t *detail) const
    {
        if (!on_) return false;
        *status = smmu_.get(context(bank_, Fsr));
        if (!(*status & kFaults)) return false;
        *address = uint64_t(smmu_.get(context(bank_, FarHigh))) << 32 | smmu_.get(context(bank_, Far));
        *detail = smmu_.get(context(bank_, Fsynr0));
        smmu_.put(context(bank_, Fsr), *status);
        return true;
    }
};

}  // namespace
