// SPDX-License-Identifier: BSD-2-Clause-Patent
// When the controller needs its firmware again. A firmware that hangs is noticed by the controller's own watchdog, which then writes 0xfd or 0xfe into the
// report and announces it like a finger. Lenovo's driver (nvt_36xxx.ko of this tablet, nvt_ts_work_func) loads the firmware again after more than ten such
// announcements in a row, and never gives up. This driver reads without an announcement as well, every 4 ms until the interrupt pin's latch is believed
// (TouchLatch.h), so the same report can come many times: it used to count five readings, 20 ms, reloaded a firmware that had only just started, five times, and
// then gave up for good (logs 22 and 24: no touch after the second wake). No kernel headers: tests/touch_health.cpp runs this.
#pragma once
#include <stdint.h>

namespace baldur_touch {

enum class Report : uint8_t {Good, Gone, Error};    // Gone: the watchdog's pattern, or a controller that has started again and waits for its firmware

class Health {
    static constexpr uint32_t kAnnounced = 10;      // more than so many in a row
    static constexpr uint32_t kErrors = 50;         // readings that failed, in a row
    static constexpr uint64_t kStands = 3000;       // ms, for one that nobody announces
    static constexpr uint64_t kCalm = 5000;         // ms of good reports: whatever it was, it is over
    static constexpr uint64_t kFirst = 1000, kMost = 60000;     // ms between two reloads that did not help: twice as long each time

    uint32_t row_ = 0, errors_ = 0;
    uint64_t since_ = 0, calm_ = 0, notBefore_ = 0;             // moments + 1; 0: none

public:
    uint32_t reloads = 0;                           // in a row, without calm

    bool doubt() const {return since_ || errors_;}
    uint32_t announced() const {return row_;}
    uint64_t stands(uint64_t now) const {return since_ ? now + 1 - since_ : 0;}

    // One reading, and whether the controller had announced it. True: load the firmware again.
    bool see(Report report, bool announced, uint64_t now)
    {
        if (report == Report::Good) {
            row_ = errors_ = 0, since_ = 0;
            if (!calm_) calm_ = now + 1;
            if (now + 1 - calm_ >= kCalm) reloads = 0, notBefore_ = 0;
            return false;
        }
        calm_ = 0;
        if (report == Report::Error) {
            ++errors_;
        } else {
            errors_ = 0;
            if (!since_) since_ = now + 1;
            if (announced) ++row_;
        }
        return (row_ > kAnnounced || errors_ >= kErrors || stands(now) >= kStands) && now + 1 >= notBefore_;
    }

    // It was loaded again, or that failed.
    void loaded(uint64_t now)
    {
        row_ = errors_ = 0, since_ = calm_ = 0;
        const uint64_t wait = reloads < 6 ? kFirst << reloads : kMost;
        notBefore_ = now + 1 + (wait < kMost ? wait : kMost);
        ++reloads;
    }
};

}  // namespace baldur_touch
