// SPDX-License-Identifier: BSD-2-Clause-Patent
// Arm's SCMI messages through shared memory and a doorbell, polled: how the tablet's two control processors are asked (live device tree: qcom,pdp-scmi for the
// cores' clocks, qcom,cpucp-scmi for the counters of their rest). One owner per channel; it does not lock.
#pragma once
#include <stdint.h>

namespace baldur_scmi {

constexpr int kNoAnswer = -110, kFault = -5, kOdd = -22;                        // else 0 or the firmware's own status, also negative
constexpr uint32_t kStatus = 0x04, kFlags = 0x10, kLength = 0x14, kHeader = 0x18, kPayload = 0x1c;
constexpr uint32_t kFree = 1u << 0, kFailed = 1u << 1;                          // of kStatus
constexpr uint32_t kMostBytes = 0x64;                                           // what the smaller of the two areas holds behind its length

// AREA: rd(offset), wr(offset, value) from the begin of the request area, ring(), pause(microseconds).
template <typename Area> struct Channel {
    Area area;
    uint32_t token = 1;

    bool isFree()                                                               // 50 ms at most
    {
        for (unsigned n = 0; n < 500; ++n) {
            if (area.rd(kStatus) & kFree) return true;
            area.pause(100);
        }
        return false;
    }
    // One message; the reply's words after its status go to OUT, those that did not come are 0.
    int message(uint32_t protocol, uint32_t id, const uint32_t *args, unsigned count, uint32_t *out, unsigned outMax)
    {
        for (unsigned i = 0; i < outMax; ++i) out[i] = 0;
        if (4 + 4 * count > kMostBytes) return kOdd;
        if (!isFree()) return kNoAnswer;
        area.wr(kFlags, 0);                                                     // polled
        area.wr(kLength, 4 + 4 * count);
        area.wr(kHeader, (token++ & 0x3ffu) << 18 | protocol << 10 | id);
        for (unsigned i = 0; i < count; ++i) area.wr(kPayload + 4 * i, args[i]);
        area.wr(kStatus, 0);
        area.ring();
        if (!isFree()) return kNoAnswer;
        if (area.rd(kStatus) & kFailed) return kFault;
        const uint32_t length = area.rd(kLength);
        if (length < 8 || length > kMostBytes) return kOdd;
        const int status = int(area.rd(kPayload));
        for (unsigned i = 0; i < outMax && 8 + 4 * i < length; ++i) out[i] = area.rd(kPayload + 4 + 4 * i);
        return status;
    }
};

#if defined(KERNEL)
}  // namespace baldur_scmi
#include <IOKit/IOLib.h>
namespace baldur_scmi {
// Both mapped as device memory. REQUEST: the request area; BELL: the mailbox channel's command word.
struct Mapped {
    volatile uint32_t *request, *bell;
    uint32_t rd(uint32_t at) const
    {
        const uint32_t v = request[at / 4];
        __asm__ volatile("dsb ld" ::: "memory");
        return v;
    }
    void wr(uint32_t at, uint32_t v) const
    {
        request[at / 4] = v;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    void ring() const
    {
        *bell = 1;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    static void pause(unsigned us) {IODelay(us);}
};
#endif

}  // namespace baldur_scmi
