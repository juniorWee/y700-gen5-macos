// SPDX-License-Identifier: BSD-2-Clause-Patent
// The display controller's rail (mmcx) and the memories' above it (mxc) at the level for the highest clocks, asked of the power controller (RPMh)
// through the application processor's request slot 2. The Wi-Fi driver uses the same slot much later (BaldurWcnPower.cpp).
#pragma once
#include <IOKit/IOLib.h>
#include <stdint.h>
#include <string.h>
#include "QcomRpmh.h"

extern "C" vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size);

namespace baldur_panel {

inline bool raiseDisplayRail()
{
    constexpr uint32_t kDatabaseBytes = 0x20000, kSlot = 2, kLevel = 384;                       // RPMH_REGULATOR_LEVEL_TURBO
    constexpr uint32_t kIssuedAndDone = 1u << 8 | 1u << 16;
    volatile uint32_t *rsc = reinterpret_cast<volatile uint32_t *>(ml_io_map(0x18920000, 0x10000));         // rsc@18900000, drv-2
    volatile uint32_t *database = reinterpret_cast<volatile uint32_t *>(ml_io_map(0x81c60000, kDatabaseBytes)); // cmd-db@81c60000
    if (!rsc || !database || database[1] != QCOM_CMD_DB_MAGIC) return false;
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kDatabaseBytes));
    if (!copy) return false;
    for (uint32_t at = 0; at < kDatabaseBytes; at += 4) {
        const uint32_t word = database[at / 4];
        memcpy(copy + at, &word, 4);
    }
    const QcomRscLayout layout = qcom_rsc_layout(rsc[0]);
    volatile uint32_t *tcs = rsc + 0xd00 / 4;                                                   // qcom,tcs-offset
    auto slot = [&](uint32_t reg) { return tcs[(layout.tcs_stride * kSlot + reg) / 4]; };
    auto apply = [&](const QcomRpmhWrite *writes, unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            tcs[writes[i].offset / 4] = writes[i].value;
            __asm__ volatile("dsb sy" ::: "memory");
        }
    };
    bool all = true;
    static const char *const kRails[] = {"mxc.lvl", "mmcx.lvl"};
    for (const char *name : kRails) {
        QcomRpmhResource resource = {};
        uint32_t index = 0;
        QcomRpmhWrite writes[16];
        bool done = false;
        uint32_t command = 0;
        if (qcom_cmd_db_find(copy, kDatabaseBytes, name, &resource) == QcomRpmhOk && qcom_rpmh_level_index(&resource, kLevel, &index) == QcomRpmhOk &&
            (slot(layout.status) & 1u)) {
            tcs[0] &= ~(1u << kSlot);                                                           // the slot's interrupt: polled instead
            apply(writes, qcom_rpmh_active_request(&layout, kSlot, &resource.address, &index, 1, writes, 16));
            for (unsigned i = 0; i < 1000 && !done; ++i) {                                      // 20 ms
                IODelay(20);
                command = slot(layout.cmd_msgid + 12);
                done = (slot(layout.status) & 1u) && command != 0xffffffffu && (command & kIssuedAndDone) == kIssuedAndDone;
            }
            if (done) apply(writes, qcom_rpmh_finish(&layout, kSlot, writes, 16));
        }
        IOLog("BALDUR Panel: rail %s (%#x) to level index %u: %s\n", name, resource.address, index, done ? "acknowledged" : "NO ANSWER");
        all = all && done;
    }
    IOFreeData(copy, kDatabaseBytes);
    return all;
}

}  // namespace baldur_panel
