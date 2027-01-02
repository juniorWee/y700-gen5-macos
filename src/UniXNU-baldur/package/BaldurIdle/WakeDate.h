// SPDX-License-Identifier: BSD-2-Clause-Patent
// A time at which macOS wants to be awake: an alarm, or what `pmset schedule wake` says. macOS hands it over as a date in UTC (kIOPMSettingAutoWakeCalendarKey), and
// whoever can wake the machine has to do it; nobody did here, so an alarm came when the sleep's own limit happened to end it. macOS's wishes for its own upkeep have
// other keys and are not heard: a closed tablet stays asleep for them. Pure (tests/wake_date.cpp).
// yzddmr6/onepluspad-2pro-macos serves the same key and leaves the others alone (Sm8750Policy.cpp, BSD-2-Clause-Patent); written anew.
#pragma once
#include <stdint.h>

namespace baldur_idle {

struct Date {uint32_t year, month, day, hour, minute, second;};

// Seconds since 1970. 0: there is no such date; macOS takes a wish back with year 0.
constexpr int64_t secondsOf(const Date &d)
{
    if (d.year < 2020 || d.year > 2200 || d.month < 1 || d.month > 12 || d.day < 1 || d.day > 31 || d.hour > 23 || d.minute > 59 || d.second > 60) return 0;
    const int64_t y = int64_t(d.year) - (d.month <= 2), m = (d.month + 9) % 12;                     // a year from March on ends with the leap day
    const int64_t days = y * 365 + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + d.day - 1 - 719468;
    return days * 86400 + d.hour * 3600 + d.minute * 60 + d.second;
}

// How long the system may sleep for that date, in seconds; 0: as long as it likes. It has passed: then macOS is awake, or has missed it. Drivers and the radio need
// about two seconds to come back.
constexpr uint32_t kBack = 2;
constexpr uint32_t untilDate(int64_t wanted, int64_t now)
{
    if (!wanted || wanted <= now) return 0;
    const int64_t left = wanted - now;
    return left <= kBack ? 1 : left - kBack > INT32_MAX ? uint32_t(INT32_MAX) : uint32_t(left - kBack);
}

}  // namespace baldur_idle
