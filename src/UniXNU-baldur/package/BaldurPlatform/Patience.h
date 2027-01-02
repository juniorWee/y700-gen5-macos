// SPDX-License-Identifier: BSD-2-Clause-Patent
// For whatever may fail for a while: some tries in a row as fast as they come, then each after a pause that doubles up to a limit. Never given up:
// a driver that stops for good after a few failures turns a bad minute into "until the next start". No kernel headers: tests/patience.cpp runs this.
#pragma once
#include <stdint.h>

namespace baldur {

class Patience {
    uint32_t quick_, first_, most_, row_ = 0, pause_ = 0;
    uint64_t next_ = 0;

public:
    enum class News : uint8_t {None, Silent, Back};     // Silent: the tries in a row are used up; Back: it works again after that
    constexpr Patience(uint32_t quick, uint32_t firstMs, uint32_t mostMs) : quick_(quick), first_(firstMs), most_(mostMs) {}

    bool failing() const {return row_ != 0;}            // the last try failed
    bool ask(uint64_t now) const {return row_ < quick_ || now >= next_;}
    uint32_t left(uint64_t now) const {return ask(now) ? 0 : uint32_t(next_ - now);}        // ms until the next try
    News heard(bool good, uint64_t now)
    {
        const bool silent = row_ >= quick_;
        if (good) {
            row_ = 0;
            return silent ? News::Back : News::None;
        }
        if (!silent && ++row_ < quick_) return News::None;
        pause_ = !silent ? first_ : pause_ < most_ / 2 ? pause_ * 2 : most_;
        next_ = now + pause_;
        return silent ? News::None : News::Silent;
    }
};

}  // namespace baldur
