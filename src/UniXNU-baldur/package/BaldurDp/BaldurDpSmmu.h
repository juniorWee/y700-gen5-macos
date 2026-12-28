// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The display controller's stream (0x800) in the apps SMMU, for baldur-dp-direct: a context bank of its own gets our table (BaldurDpDirect.h) and
// translation on. The boot loader routes the stream to a bank that passes addresses unchanged, and on this tablet the touch, Wi-Fi and audio drivers
// route their own streams to that very bank, as the one that passes everything (log 162: "entry 0 shares the display's bank 2"; their memory lies above
// 4 GiB, which our table does not reach). So the stream is moved: an idle bank is set up completely and verified, then the stream's route is pointed at
// it, and the bank it came from stays as found for the others. The panel scans through the stream the whole time: its memory translates to itself in
// the new bank, so either route gives the same addresses. Refused unless exactly one match covers the stream (its mask at most the controller's second
// stream, 0x802) and routes it to a stage-1 bank with translation off and no fault pending, a bank is idle and every write reads back: anything else is
// somebody's and not understood. The reason of a refusal is kept (why) for the log. Once the route is written, the bank is never switched off again:
// should the route or the SMMU's answer be in doubt, the bank stays on with our table and direct scan-out is refused.
// Method: mzakamin-hub/UniXNU-iceland hakios_iceland_dpu.c (the same chip and stream, P123-88B) and package/BaldurUsb/BaldurUsbSmmu.h (a bank of
// its own: the idle one from the top, never bank 0 nor the last two, which firmware uses); the registers: Arm SMMU-500 TRM and Linux arm-smmu.h
// (facts); controls before table registers, as Linux's arm_smmu_write_context_bank; the TLB words are written all ones, never zero, as Linux does on
// Qualcomm chips (a hypervisor there drops a store of the zero register to them; our video driver writes all ones too).
#include "BaldurDpBoard.h"
#include "BaldurDpIo.h"

namespace {

struct Translation {
    static constexpr uint64_t kSmmuPa = 0x15000000;
    static constexpr uint32_t kSmmuBytes = 0x100000, kStream = 0x800;
    enum : uint32_t {
        TlbiAllNsnh = 0x68, TlbGSync = 0x70, TlbGStatus = 0x74, Smr = 0x800, S2cr = 0xc00, Cba2r = 0x800,   // global pages 0 and 1
        Sctlr = 0x00, Tcr2 = 0x10, Ttbr0 = 0x20, Ttbr0High = 0x24, Ttbr1 = 0x28, Ttbr1High = 0x2c, Tcr = 0x30, ContextId = 0x34, Mair0 = 0x38, Mair1 = 0x3c,
        Fsr = 0x58, Far = 0x60, FarHigh = 0x64, Fsynr0 = 0x68, TlbiAsid = 0x610, TlbSync = 0x7f0, TlbStatus = 0x7f4,   // context bank
    };
    static constexpr uint32_t kValid = 1u << 31, kFaults = 0xc00001fe, kStage1 = 1, kDummy = 0xffffffffu, GlobalFault = 0x48;
    // Input 32 bits (T0SZ 32), walks cached and inner shareable, 4 KiB granule, TTBR1 off; 40-bit outputs; attribute 0 Normal, not cached.
    static constexpr uint32_t kTcr = 32u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23, kTcr2 = 2u | 7u << 15, kMair0 = 0x44;
    // On, remapped attributes, access flag, faults reported and ended (not stalled), later accesses go on after one (HUPCF), and bit 12 (ASIDPNE) as
    // Linux writes it. This SMMU does not keep bit 12 (the USB driver's bank reads 0x27 for the 0x1027 it writes, ours read 0x127, log 166), so only
    // the first four bits are required back, and bit 7 (CFCFG, stalling on a fault) must stay clear; the word read is in the log.
    static constexpr uint32_t kControl = 1u | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 8 | 1u << 12, kControlKept = 1u | 1u << 1 | 1u << 2 | 1u << 5, kStall = 1u << 7;

    Window smmu;
    uint32_t matches, banks, stage2Banks, page, firstBank;
    uint32_t entry, home, bank, asid, sharer;                      // home: the bank the stream was routed to; bank: our own; sharer: an entry that shares home, or matches
    uint32_t foundMatch, foundRoute;                                // the entry's words as look() accepted them: they must still be there when the route is written
    const char *why;                                                // the last refusal, for the log; null until one
    bool on, doubt;                                                 // doubt: a route was written and not confirmed; nothing is tried again

    uint32_t smr(uint32_t i) const {return smmu.get(Smr + 4 * i);}
    uint32_t route(uint32_t i) const {return smmu.get(S2cr + 4 * i);}
    uint32_t attribute(uint32_t b) const {return smmu.get(page + 4 * b);}              // CBAR
    uint32_t context(uint32_t b, uint32_t reg) const {return (firstBank + b) * page + reg;}
    static bool covers(uint32_t match) {return (match & kValid) && !((match ^ kStream) & 0x7fffu & ~((match >> 16) & 0x7fffu));}
    bool active() const {return on;}
    bool refuse(const char *reason) {why = reason; return false;}
    bool reads(uint32_t at, uint32_t wrote) const {return (smmu.get(at) & wrote) == wrote;}    // the bits written are there (reserved ones may read otherwise)

    // The number the TLB tells translations apart by: one no translating bank has. As BaldurUsbSmmu.h.
    uint32_t freeAsid() const
    {
        uint32_t taken[8] = {1};
        for (uint32_t b = 0; b < banks; ++b) {
            if (b == bank || !(smmu.get(context(b, Sctlr)) & 1u)) continue;
            const uint32_t used[] = {smmu.get(context(b, Ttbr0High)) >> 16, smmu.get(context(b, Ttbr1High)) >> 16, smmu.get(context(b, ContextId))};
            for (const uint32_t a : used) taken[(a & 0xff) >> 5] |= 1u << (a & 31);
        }
        for (uint32_t i = 1; i < 256; ++i) {
            const uint32_t a = (bank + i) & 0xff;
            if (!((taken[a >> 5] >> (a & 31)) & 1u)) return a;
        }
        return 0;
    }

    // Some valid entry other than ours routes to bank b: its number, else matches.
    uint32_t routedTo(uint32_t b) const
    {
        for (uint32_t i = 0; i < matches; ++i)
            if (i != entry && (smr(i) & kValid) && !((route(i) >> 16) & 3u) && (route(i) & 0xff) == b) return i;
        return matches;
    }

    // Nobody's: no entry routes to it, translation off, stage 1 or never typed, no fault, not one of the stage-2 banks. As BaldurUsbSmmu.h.
    bool idle(uint32_t b) const
    {
        const uint32_t cbar = attribute(b);
        return b >= stage2Banks && routedTo(b) == matches && !(smmu.get(context(b, Sctlr)) & 1u) && (cbar == 0 || ((cbar >> 16) & 3u) == kStage1) &&
            !(smmu.get(context(b, Fsr)) & kFaults);
    }

    // An idle bank from the top, never bank 0 nor the last two (firmware's). banks: none.
    uint32_t freeBank() const
    {
        for (uint32_t i = 1; i + 2 < banks; ++i)
            if (idle(banks - 2 - i)) return banks - 2 - i;
        return banks;
    }

    // Reads only: the stream's one entry and the bank it is routed to (home), as the rules above want them; whether another entry shares that bank.
    bool look()
    {
        if (!smmu.open(kSmmuPa, kSmmuBytes)) return refuse("the SMMU's registers are not mapped");
        const uint32_t id0 = smmu.get(0x20), id1 = smmu.get(0x24);
        matches = id0 & 0xff;
        banks = id1 & 0xff;
        stage2Banks = (id1 >> 16) & 0xff;
        page = id1 >> 31 ? 0x10000 : 0x1000;
        firstBank = 1u << (((id1 >> 28) & 7u) + 1);
        if (!matches || matches > 128 || banks < 4 || uint64_t(firstBank + banks) * page > kSmmuBytes) {
            dp_log("SMMU: unexpected layout %08x %08x", id0, id1);
            return refuse("the SMMU's layout is not understood");
        }
        unsigned found = 0;
        for (uint32_t i = 0; i < matches; ++i)
            if (covers(smr(i))) entry = i, ++found;
        if (found != 1) {
            dp_log("SMMU: %u entries cover the display's stream", found);
            return refuse(found ? "more than one entry covers the stream" : "no entry covers the stream");
        }
        if (((smr(entry) >> 16) & 0x7fffu) & ~2u) {                 // the route moves with the entry: it may cover the controller's second stream, no other
            dp_log("SMMU: entry %u covers more than the display's streams: %08x", entry, smr(entry));
            return refuse("the stream's entry covers other streams too");
        }
        const uint32_t to = route(entry), kind = (to >> 16) & 3u;
        home = to & 0xff;
        if (kind != 0 || home >= banks) {
            dp_log("SMMU: the display's stream is not routed to a bank (entry %u: %08x -> %08x)", entry, smr(entry), to);
            return refuse("the stream is not routed to a bank");
        }
        sharer = routedTo(home);
        foundMatch = smr(entry);
        foundRoute = to;
        const uint32_t cbar = attribute(home), control = smmu.get(context(home, Sctlr)), fsr = smmu.get(context(home, Fsr));
        if (((cbar >> 16) & 3u) != kStage1 || (!on && (control & 1u)) || (fsr & kFaults)) {
            dp_log("SMMU: bank %u is not as expected: attributes %08x, control %08x, fault %08x", home, cbar, control, fsr);
            return refuse("the stream's bank is not stage 1 with translation off and no fault");
        }
        return true;
    }

    // Our table at tablePa (BaldurDpDirect.h, cleaned to memory), translation on in an idle bank of our own, complete and verified before the stream's
    // route is moved to it, last of all. The panel's pipes read through the bank as well: the table maps their memory one to one, so they go on.
    // false: nothing is routed to the bank and it is off again (its table words may stay changed, which an off bank nobody routes to does not mind), or
    // (the route written and in doubt) the bank stays on and unused and nothing is tried again; why says what.
    bool enable(uint64_t tablePa)
    {
        if (on) return true;
        if (doubt) return refuse("the stream's route is in doubt from an earlier try");
        why = nullptr;
        if (!tablePa || (tablePa & 0xfff) || (tablePa >> 40)) return refuse("no table within 40 bits");
        if (!look()) return false;
        bank = freeBank();
        if (bank >= banks) {
            dp_log("SMMU: no bank is idle for the display's stream (bank %u is %s)", home, sharer < matches ? "shared" : "the boot loader's");
            return refuse("no bank is idle");
        }
        if (sharer < matches) dp_log("SMMU: entry %u shares the display's bank %u: the stream gets bank %u of its own", sharer, home, bank);
        asid = freeAsid();
        if (!asid) return refuse("no ASID is free");
        const uint32_t foundControl = smmu.get(context(bank, Sctlr)), high = uint32_t(tablePa >> 32) | asid << 16;
        smmu.put(page + 4 * bank, attribute(home));                    // the same kind of bank as home: stage 1, stage 2 bypassed, the same VMID
        if (smmu.get(page + Cba2r + 4 * bank) != 1) smmu.put(page + Cba2r + 4 * bank, 1);   // 64-bit descriptors
        smmu.put(context(bank, Tcr2), kTcr2);                          // controls first, then the table they give a meaning to
        smmu.put(context(bank, Tcr), kTcr);
        smmu.put(context(bank, Ttbr0), uint32_t(tablePa));
        smmu.put(context(bank, Ttbr0High), high);
        smmu.put(context(bank, Ttbr1), 0);
        smmu.put(context(bank, Ttbr1High), 0);
        smmu.put(context(bank, Mair0), kMair0);
        smmu.put(context(bank, Mair1), 0);
        if (!invalidate()) {
            dp_log("SMMU: bank %u does not finish a TLB invalidation", bank);
            return refuse("the bank does not finish a TLB invalidation");
        }
        smmu.put(context(bank, Fsr), smmu.get(context(bank, Fsr)));
        smmu.put(context(bank, Sctlr), kControl);
        const bool kept = attribute(bank) == attribute(home) && smmu.get(page + Cba2r + 4 * bank) == 1 && (smmu.get(context(bank, Tcr2)) & (7u | 7u << 15)) == kTcr2 &&
            smmu.get(context(bank, Tcr)) == kTcr && smmu.get(context(bank, Ttbr0)) == uint32_t(tablePa) && smmu.get(context(bank, Ttbr0High)) == high &&
            smmu.get(context(bank, Ttbr1)) == 0 && smmu.get(context(bank, Ttbr1High)) == 0 && (smmu.get(context(bank, Mair0)) & 0xffu) == kMair0 &&
            (smmu.get(context(bank, Sctlr)) & (kControlKept | kStall)) == kControlKept && !(smmu.get(context(bank, Fsr)) & kFaults);   // the fault word's bit 10 (FORMAT) is read-only and set
        if (!kept) {                                                    // nothing is routed here yet: switched off again, as found
            dp_log("SMMU: bank %u does not keep its setup (attributes %08x, 64-bit %08x, control %08x, table %08x %08x, TCR %08x %08x, MAIR %08x, fault %08x)", bank,
                   attribute(bank), smmu.get(page + Cba2r + 4 * bank), smmu.get(context(bank, Sctlr)), smmu.get(context(bank, Ttbr0High)), smmu.get(context(bank, Ttbr0)),
                   smmu.get(context(bank, Tcr2)), smmu.get(context(bank, Tcr)), smmu.get(context(bank, Mair0)), smmu.get(context(bank, Fsr)));
            smmu.put(context(bank, Sctlr), foundControl);
            (void)invalidate();
            return refuse("the bank does not keep its setup");
        }
        if (smr(entry) != foundMatch || route(entry) != foundRoute) {   // somebody wrote the entry meanwhile: not ours to move
            dp_log("SMMU: entry %u changed under us (%08x -> %08x, was %08x -> %08x)", entry, smr(entry), route(entry), foundMatch, foundRoute);
            smmu.put(context(bank, Sctlr), foundControl);
            (void)invalidate();
            return refuse("the stream's entry changed meanwhile");
        }
        const uint32_t was = foundRoute, to = (was & ~0xffu) | bank;
        doubt = true;                                                   // from here on the bank is never switched off: the stream may be reading through it
        smmu.put(S2cr + 4 * entry, to);
        const bool routed = route(entry) == to, dropped = invalidateAll();   // what the SMMU cached of the old route is gone
        if (!routed || !dropped) {
            dp_log("SMMU: the display's stream is in doubt: entry %u reads %08x (wanted %08x, was %08x), the SMMU %s the invalidation (global fault %08x); bank %u stays on with our table",
                   entry, route(entry), to, was, dropped ? "finished" : "did not finish", smmu.get(GlobalFault), bank);
            return refuse(routed ? "the SMMU did not finish dropping the old route" : route(entry) == was ? "the stream's route write was ignored" : "the stream's route changed unexpectedly");
        }
        doubt = false;
        on = true;
        dp_log("SMMU: the display's stream translates: entry %u %08x -> bank %u (its own; bank %u %s and stays as found), control %08x, table %#llx, ASID %u",
               entry, smr(entry), bank, home, sharer < matches ? "is shared with others" : "was the boot loader's", smmu.get(context(bank, Sctlr)),
               static_cast<unsigned long long>(tablePa), asid);
        return true;
    }

    // After the table changed: what the TLB holds of our entries is dropped. Returns when the SMMU says so; false: it did not within 10 ms.
    bool invalidate() const
    {
        smmu.put(context(bank, TlbiAsid), asid);
        smmu.put(context(bank, TlbSync), kDummy);
        return smmu.wait(context(bank, TlbStatus), 1, 0, 10000, 10);
    }

    // After a route changed: everything the SMMU cached for the non-secure world is dropped, the other banks' translations too (they fill again).
    bool invalidateAll() const
    {
        smmu.put(TlbiAllNsnh, kDummy);
        smmu.put(TlbGSync, kDummy);
        return smmu.wait(TlbGStatus, 1, 0, 10000, 10);
    }

    // A refused access since the last call: its address and the SMMU's words on it; cleared.
    bool fault(uint64_t *address, uint32_t *status, uint32_t *detail) const
    {
        if (!on) return false;
        *status = smmu.get(context(bank, Fsr));
        if (!(*status & kFaults)) return false;
        *address = uint64_t(smmu.get(context(bank, FarHigh))) << 32 | smmu.get(context(bank, Far));
        *detail = smmu.get(context(bank, Fsynr0));
        smmu.put(context(bank, Fsr), *status);
        return true;
    }
};

}  // namespace
