// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// What the connector says. The power firmware (on the SOCCP, over PMIC-GLINK, owner 32780) negotiates the alternate mode with whatever is plugged
// in and reports the pins, the orientation and the monitor's "I am here" line. Message layout: Linux pmic_glink_altmode.c (facts).
//
// The GLINK channel belongs to the battery driver (package/BaldurPlatform/BaldurBattery.cpp): it hands every message of this owner to
// receive() and asks next() for messages to send, both from its own thread. The driver's thread reads the reports with take().
#include "BaldurDpIo.h"

namespace {

constexpr uint32_t kPlugOwner = 32780, kPlugRequest = 1, kPlugWrite = 0x15, kPlugNotice = 0x16, kPlugEnable = 0x10, kPlugAcknowledge = 0x11;

struct PlugReport {
    uint8_t port, orientation, mux, pins;       // orientation: 0 normal, 1 reversed, 2 not known; pins: 0 none, 1 = A ... 6 = F
    bool display, hpd, irq;
    uint8_t lanes() const {return !display ? 0 : pins == 4 || pins == 6 ? 2 : 4;}
};

inline bool decodePlug(const uint8_t *m, uint32_t bytes, PlugReport &r)
{
    if (bytes < 21) return false;
    auto word = [m](unsigned at) {return uint32_t(m[at]) | uint32_t(m[at + 1]) << 8 | uint32_t(m[at + 2]) << 16 | uint32_t(m[at + 3]) << 24;};
    if (word(0) != kPlugOwner || (word(8) & 0xff) != kPlugNotice) return false;
    const uint32_t vendor = m[18] | uint32_t(m[19]) << 8, pins = m[20] & 0x3f;
    r = {m[12], m[13], m[14], uint8_t(pins <= 6 ? pins : 0), false, false, false};
    r.display = vendor == 0xff01 && (r.mux == 2 || r.mux == 3) && r.pins;
    r.hpd = r.display && (m[20] & 0x40);
    r.irq = r.display && (m[20] & 0x80);
    return true;
}

struct PlugLine {
    static constexpr uint32_t kReports = 32;
    PlugReport ring[kReports];
    uint32_t written, taken, lostReports;       // written: only by receive(); taken: only by take()
    uint32_t acknowledge[2];                    // how many each port is owed; link thread only
    bool enabled, enableSent, up;
    uint8_t sending;                            // 0 nothing, 1 enable, 2 + port

    void state(bool now)                        // the channel came up or went away
    {
        up = now;
        enableSent = false;
        acknowledge[0] = acknowledge[1] = 0;
    }
    void receive(const uint8_t *message, uint32_t bytes)
    {
        PlugReport r;
        if (!enabled || !decodePlug(message, bytes, r)) return;
        if (r.port < 2) ++acknowledge[r.port];
        const uint32_t at = __atomic_load_n(&written, __ATOMIC_RELAXED);
        if (at - __atomic_load_n(&taken, __ATOMIC_ACQUIRE) == kReports) {
            ++lostReports;
            return;
        }
        ring[at % kReports] = r;
        __atomic_store_n(&written, at + 1, __ATOMIC_RELEASE);
    }
    bool next(uint32_t message[6])
    {
        if (!enabled || !up) return false;
        sending = !enableSent ? 1 : acknowledge[0] ? 2 : acknowledge[1] ? 3 : 0;
        if (!sending) return false;
        const uint32_t m[6] = {kPlugOwner, kPlugRequest, kPlugWrite, sending == 1 ? kPlugEnable : kPlugAcknowledge, sending == 3 ? 1u : 0u, 0};
        memcpy(message, m, sizeof m);
        return true;
    }
    void sent(bool ok)                          // of the message next() gave; not ok: it is given again
    {
        if (ok && sending == 1) enableSent = true;
        if (ok && sending >= 2 && acknowledge[sending - 2]) --acknowledge[sending - 2];
        sending = 0;
    }
    bool take(PlugReport &r)
    {
        const uint32_t at = __atomic_load_n(&taken, __ATOMIC_RELAXED);
        if (at == __atomic_load_n(&written, __ATOMIC_ACQUIRE)) return false;
        r = ring[at % kReports];
        __atomic_store_n(&taken, at + 1, __ATOMIC_RELEASE);
        return true;
    }
};

}  // namespace
