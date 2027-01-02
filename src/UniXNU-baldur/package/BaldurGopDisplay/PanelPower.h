// SPDX-License-Identifier: BSD-2-Clause-Patent
// The display controller's supply (mmcx) and the memories' above it (mxc), asked of the power controller (RPMh). The display is one of several that need them:
// each says what it needs, and the highest counts (Sm8750MmVotes.h). For pictures: the level for the highest clocks. In the dark: the lowest that logic still
// runs at from the crystal (Linux: 56 is LOW_SVS_D1), not off, because the registers have to stay.
// And its way to the memory, the bus MM0: the boot program asks for what follows below and never takes it back, so it stood in the dark too. Not taken back
// but made small then: a camera's pictures go the same way.
#pragma once
#include <IOKit/IOLib.h>
#include <stdint.h>
#include <string.h>
#include "QcomRpmh.h"
#include "RpmhTurn.h"
#include "Sm8750MmVotes.h"

extern "C" vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size);
extern "C" volatile uint32_t sm8750_mm_votes_owner, sm8750_mm_votes[SM8750_MM_WORDS];

namespace baldur_panel {

class Supplies {
    static constexpr uint32_t kDatabaseBytes = 0x20000, kSlot = 2, kLit = 384, kDark = 56,      // slot: also Wi-Fi's (BaldurWcnPower.cpp)
                              kWide = 0x626b109f, kNarrow = 3u << 29 | 0x400u << 14 | 0x400u;       // commit, valid, average, peak
    static constexpr uint32_t kIssuedAndDone = 1u << 8 | 1u << 16;
    volatile uint32_t *tcs_ = nullptr;
    QcomRscLayout layout_ = {};
    QcomRpmhResource path_ = {};
    QcomRpmhResource rail_[2] = {};                                                             // SM8750_MM_MXC, SM8750_MM_MMCX
    Sm8750MmVotes votes_ = {};
    bool own_ = false, lowers_ = false;

    uint32_t slot(uint32_t reg) const { return tcs_[(layout_.tcs_stride * kSlot + reg) / 4]; }
    void apply(const QcomRpmhWrite *writes, unsigned count) const
    {
        for (unsigned i = 0; i < count; ++i) {
            tcs_[writes[i].offset / 4] = writes[i].value;
            __asm__ volatile("dsb sy" ::: "memory");
        }
    }

    bool open()
    {
        if (tcs_) return true;
        volatile uint32_t *rsc = reinterpret_cast<volatile uint32_t *>(ml_io_map(0x18920000, 0x10000));                         // rsc@18900000, drv-2
        volatile uint32_t *database = reinterpret_cast<volatile uint32_t *>(ml_io_map(0x81c60000, kDatabaseBytes));             // cmd-db@81c60000
        if (!rsc || !database || database[1] != QCOM_CMD_DB_MAGIC) return false;
        uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kDatabaseBytes));
        if (!copy) return false;
        for (uint32_t at = 0; at < kDatabaseBytes; at += 4) {
            const uint32_t word = database[at / 4];
            memcpy(copy + at, &word, 4);
        }
        const bool found = qcom_cmd_db_find(copy, kDatabaseBytes, "mxc.lvl", &rail_[SM8750_MM_MXC]) == QcomRpmhOk &&
                           qcom_cmd_db_find(copy, kDatabaseBytes, "mmcx.lvl", &rail_[SM8750_MM_MMCX]) == QcomRpmhOk;
        if (qcom_cmd_db_find(copy, kDatabaseBytes, "MM0", &path_) != QcomRpmhOk) path_ = {};
        IOFreeData(copy, kDatabaseBytes);
        if (!found) return false;
        layout_ = qcom_rsc_layout(rsc[0]);
        tcs_ = rsc + 0xd00 / 4;                                                                 // qcom,tcs-offset
        return true;
    }

    // One command, acknowledged when the supply has settled.
    bool one(uint32_t address, uint32_t value) const
    {
        if (!(slot(layout_.status) & 1u)) return false;                                         // somebody's that never ended: it must not be written over
        QcomRpmhWrite writes[16];
        tcs_[0] &= ~(1u << kSlot);                                                              // the slot's interrupt: polled instead
        const unsigned count = qcom_rpmh_active_request(&layout_, kSlot, &address, &value, 1, writes, 16);
        if (!count) return false;
        apply(writes, count);
        for (unsigned i = 0; i < 1000; ++i) {                                                   // 20 ms
            IODelay(20);
            const uint32_t command = slot(layout_.cmd_msgid + 12);
            if ((slot(layout_.status) & 1u) && command != 0xffffffffu && (command & kIssuedAndDone) == kIssuedAndDone) {
                apply(writes, qcom_rpmh_finish(&layout_, kSlot, writes, 16));
                return true;
            }
        }
        return false;
    }

    static uint32_t address(void *me, unsigned rail) { return rail < 2 ? static_cast<Supplies *>(me)->rail_[rail].address : 0; }
    static int level(void *me, unsigned rail, uint32_t wanted, uint32_t *index)
    {
        return rail < 2 && qcom_rpmh_level_index(&static_cast<Supplies *>(me)->rail_[rail], wanted, index) == QcomRpmhOk ? 0 : -1;
    }
    // The memories' supply is never below the logic's: up it goes first, down last.
    static int send(void *me, const Sm8750MmCmd *commands, unsigned count)
    {
        const Supplies &s = *static_cast<Supplies *>(me);
        if (const uint32_t other = baldur_turn_take(BALDUR_TURN_DISPLAY, [] { IOSleep(1); })) {
            IOLog("BALDUR Panel: the power controller's request slot stays taken by %08x\n", other);
            return -1;
        }
        bool all = true;
        for (unsigned i = 0; i < count && all; ++i) {
            const Sm8750MmCmd &c = commands[s.lowers_ ? count - 1 - i : i];
            all = s.one(c.addr, c.data);
        }
        baldur_turn_give(BALDUR_TURN_DISPLAY);
        return all ? 0 : -1;
    }
    static void pause(void *, uint32_t ms) { IOSleep(ms); }

public:
    bool own() const { return own_; }

    // true once it is acknowledged, or when this chip has no such bus: then nothing was asked for either way.
    bool path(bool lit)
    {
        if (!open()) return false;
        if (!path_.address) return true;
        if (baldur_turn_take(BALDUR_TURN_DISPLAY, [] { IOSleep(1); })) return false;
        const bool good = one(path_.address, lit ? kWide : kNarrow);
        baldur_turn_give(BALDUR_TURN_DISPLAY);
        static uint32_t told;
        if (!good || ++told <= 4)
            IOLog("BALDUR Panel: the way to the memory, MM0 %08x: %08x, %s\n", path_.address, lit ? kWide : kNarrow, good ? "acknowledged" : "NOT ACKNOWLEDGED");
        return good;
    }

    // Returns once both are there. false: they are not, or nobody knows.
    bool ask(bool lit)
    {
        if (!open()) return false;
        const Sm8750MmVotesOps ops = {this, address, level, send, pause, nullptr};
        votes_.words = sm8750_mm_votes;
        votes_.lock = &sm8750_mm_votes_owner;
        votes_.tag = BALDUR_TURN_DISPLAY;
        votes_.client = SM8750_MM_DISPLAY;
        votes_.ops = &ops;
        lowers_ = !lit;
        const uint32_t need = lit ? kLit : kDark;
        const int error = sm8750_mm_votes_rails(&votes_, need, need);
        votes_.ops = nullptr;
        if (error || !own_)
            IOLog("BALDUR Panel: supplies mxc %u, mmcx %u asked for: level index %u and %u, %s\n", need, need, votes_.level[SM8750_MM_MXC], votes_.level[SM8750_MM_MMCX],
                  error ? "NOT ACKNOWLEDGED" : "acknowledged");
        if (!error) own_ = true;
        return !error;
    }
};

}  // namespace baldur_panel
