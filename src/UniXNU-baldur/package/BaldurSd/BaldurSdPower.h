// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// What the slot needs around the controller: its two rails, a bus vote, clocks, pads and the switch that says whether a card is there.
// The rails feed nothing but the slot. The controller's registers may only be touched while Clocks::running().
#include "BaldurSdBoard.h"
#include "BaldurSdIo.h"
extern "C" {
#include "ClockVotes.h"
#include "QcomRpmh.h"
extern volatile uint32_t sm8750_rpmh_drv2_owner;        // 0: nobody uses the request slot, else the mark of who does
}

namespace {

// Requests to the power firmware, one at a time through one slot of the application processor's request block. The slot's interrupt stays
// masked: the line is shared and nobody would know this slot.
class Requests {
    Window block_ = {};
    QcomRscLayout layout_ = {};
    bool ready_ = false;

    uint32_t slot(uint32_t reg) const {return block_.get(kRscBlock + layout_.tcs_stride * kRequestSlot + reg);}
    void apply(const QcomRpmhWrite *writes, unsigned count) const
    {
        for (unsigned i = 0; i < count; ++i) block_.put(kRscBlock + writes[i].offset, writes[i].value);
    }

    static bool take()
    {
        constexpr uint32_t mark = 0x53444330;           // "SDC0"
        for (Patience patience(2000000);;) {
            uint32_t nobody = 0;
            if (__atomic_compare_exchange_n(&sm8750_rpmh_drv2_owner, &nobody, mark, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return true;
            if (patience.step()) continue;
            sd_log("the request slot stays taken by %08x", nobody);
            return false;
        }
    }
    static void give() {__atomic_store_n(&sm8750_rpmh_drv2_owner, 0u, __ATOMIC_RELEASE);}

public:
    uint32_t cardRail = 0, signalRail = 0, bus = 0;     // addresses
    uint32_t busUnit = 0, busWidth = 0;

    // copy: kDatabaseBytes of memory, needed only during the call
    bool open(uint8_t *copy)
    {
        if (ready_) return true;
        Window database = {};
        if (!block_.open(kRscPa, kRscBytes) || !database.open(kDatabasePa, kDatabaseBytes)) return false;
        if (database.get(4) != QCOM_CMD_DB_MAGIC) {
            sd_log("no resource database (%08x)", database.get(4));
            return false;
        }
        for (uint32_t at = 0; at < kDatabaseBytes; at += 4) {
            const uint32_t word = database.get(at);
            memcpy(copy + at, &word, 4);
        }
        layout_ = qcom_rsc_layout(block_.get(0));
        QcomRpmhResource card = {}, signal = {}, lane = {};
        if (qcom_cmd_db_find(copy, kDatabaseBytes, kCardRail, &card) || qcom_cmd_db_find(copy, kDatabaseBytes, kSignalRail, &signal)) {
            sd_log("the database does not know the slot's rails");
            return false;
        }
        cardRail = card.address;
        signalRail = signal.address;
        if (!qcom_cmd_db_find(copy, kDatabaseBytes, kBus, &lane)) bus = lane.address;
        if (lane.level_count >= 3) {
            busUnit = uint32_t(lane.levels[0]) | uint32_t(lane.levels[1]) << 16;
            busWidth = lane.levels[2];
        }
        return ready_ = true;
    }

    bool send(uint32_t address, uint32_t value) const
    {
        if (!ready_ || !address || !take()) return false;
        const bool ok = sendAlone(address, value);
        give();
        return ok;
    }

    bool sendAlone(uint32_t address, uint32_t value) const
    {
        constexpr uint32_t issuedAndDone = 1u << 8 | 1u << 16;
        for (unsigned i = 0; !(slot(layout_.status) & 1u); ++i) {
            if (i == 200) {                             // 10 ms: a request of somebody else that never ended; it must not be overwritten
                sd_log("request %08x=%x not sent: the slot is busy (%08x)", address, value, slot(layout_.status));
                return false;
            }
            sd_pause(50);
        }
        if (block_.get(kRscBlock) & 1u << kRequestSlot) block_.clear(kRscBlock, 1u << kRequestSlot);
        QcomRpmhWrite writes[16];
        const unsigned count = qcom_rpmh_active_request(&layout_, kRequestSlot, &address, &value, 1, writes, 16);
        if (!count) return false;
        apply(writes, count);
        for (unsigned i = 0; i < 1000; ++i) {           // 20 ms; a rail answers when it has settled
            sd_pause(20);
            const uint32_t command = slot(layout_.cmd_msgid + 12);
            if ((slot(layout_.status) & 1u) && command != 0xffffffffu && (command & issuedAndDone) == issuedAndDone) {
                apply(writes, qcom_rpmh_finish(&layout_, kRequestSlot, writes, 16));
                return true;
            }
        }
        sd_log("request %08x=%x got no answer (%08x)", address, value, slot(layout_.status));
        return false;
    }

    // A rail's registers: +0 millivolts, +4 on, +8 mode (7: high power). The voltage before the switch.
    bool rail(uint32_t address, uint32_t millivolts) const
    {
        if (!millivolts) return send(address + 4, 0);
        return send(address + 8, 7) && send(address, millivolts) && send(address + 4, 1);
    }

    // The path from the slot to memory (SN3, 16 bytes wide) for kiloBytes per second. Raised once, never lowered or dropped: other blocks
    // on the same bus live on whatever vote is there, and this processor has only one per bus.
    bool path(uint64_t kiloBytes) const
    {
        uint64_t vote = 0x400;                          // when the database does not say in which unit the bus counts
        if (busUnit && busWidth) vote = ((kiloBytes * busWidth + 15) / 16 * 1000 + busUnit - 1) / busUnit;
        if (!vote) vote = 1;
        if (vote > 0x3fff) vote = 0x3fff;
        return send(bus, 1u << 30 | 1u << 29 | uint32_t(vote) << 14 | uint32_t(vote));
    }
};

class Clocks {
    Window slot_ = {}, votes_ = {}, pll_ = {};
    static constexpr uint32_t kHalted = 1u << 31;
    bool on_ = false;

    bool branch(uint32_t at, const char *name) const
    {
        slot_.set(at, 1);
        if (slot_.wait(at, kHalted, 0, 10000, 10)) return true;
        sd_log("clock %s stays off (%08x)", name, slot_.get(at));
        return false;
    }

public:
    uint32_t hz = 0;

    bool running() const {return on_ && !((slot_.get(ClkBus) | slot_.get(ClkCard)) & kHalted);}

    bool open() {return slot_.open(kGccSlotPa, 0x1000) && votes_.open(kGccVotePa, 0x1000) && pll_.open(kGccPllPa, 0x1000);}
    void look() const
    {
        sd_log("as found: reset %08x, clocks card %08x bus %08x, source %08x %08x, PLL votes %08x", slot_.get(SlotReset), slot_.get(ClkCard),
               slot_.get(ClkBus), slot_.get(CardSource), slot_.get(CardSource + 4), votes_.get(PllVotes));
    }

    // Reset of the whole controller, then its clocks, the card's at 400 kHz.
    bool on()
    {
        slot_.set(SlotReset, 1);
        sd_pause(200);
        slot_.clear(SlotReset, 1);
        sd_pause(200);
        on_ = branch(ClkBus, "bus") && rate(0) && branch(ClkCard, "card");
        if (!on_) off();
        return on_;
    }

    void off()
    {
        slot_.clear(ClkCard, 1);
        slot_.clear(ClkBus, 1);
        on_ = false;
        hz = 0;
    }

    // Index into kRates. The caller has stopped the card's clock.
    bool rate(unsigned index)
    {
        const Rate &wanted = kRates[index];
        const uint32_t source = (wanted.config >> 8) & 7u;
        const uint32_t vote = source == 6 ? 1u << 0 : source == 2 ? 1u << 9 : 0;
        if (vote) {
            const BaldurClockVotes turn;
            votes_.set(PllVotes, vote);
        }
        if (source == 2 && !pll_.wait(0, 1u << 31, 1u << 31, 2000, 10)) {       // GPLL9's lock bit
            sd_log("the PLL for %u Hz does not lock (%08x)", wanted.hz, pll_.get(0));
            return false;
        }
        if (wanted.n) {                                 // counters of 8 bits, two of them inverted
            slot_.put(CardSource + 8, wanted.m);
            slot_.put(CardSource + 12, ~(wanted.n - wanted.m) & 0xffu);
            slot_.put(CardSource + 16, ~wanted.n & 0xffu);
        }
        slot_.change(CardSource + 4, 1u << 20 | 3u << 12 | 7u << 8 | 0x1fu, 1u << 20 | wanted.config);      // bit 20: gated by the hardware
        slot_.set(CardSource, 1);
        if (!slot_.wait(CardSource, 1, 0, 500, 5)) {    // the update bit clears itself
            sd_log("the clock source does not take %u Hz (%08x %08x)", wanted.hz, slot_.get(CardSource), slot_.get(CardSource + 4));
            return false;
        }
        hz = wanted.hz;
        return true;
    }
};

class Pins {
    Window detect_ = {}, pads_ = {};

public:
    bool open()
    {
        if (!detect_.open(kDetectPinPa, 0x1000) || !pads_.open(kPadsPa, 0x1000)) return false;
        const uint32_t found = detect_.get(0);
        if (found != kDetectPin) {
            detect_.put(0, kDetectPin);
            sd_pause(1000);
        }
        sd_log("card switch (GPIO 55) %08x -> %08x: %s; pads %08x", found, detect_.get(0), present() ? "a card" : "empty", pads_.get(0));
        return true;
    }
    bool present() const {return detect_.get(4) & 1u;}
    bool gone() const                                   // not one bounce of the contact
    {
        for (unsigned i = 0; i < 3; ++i) {
            if (present()) return false;
            sd_pause(100);
        }
        return true;
    }
    void pads(bool on) const {pads_.change(0, kPadBits, on ? kPadsOn : kPadsOff);}
};

}  // namespace
