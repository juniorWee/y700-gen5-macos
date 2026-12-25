// SPDX-License-Identifier: BSD-2-Clause-Patent
// "The next start is Android's": a word in RAM that macOS leaves for the start menu in front of both systems (stage0 in the boot partition,
// work/drivers/deploy/start/menu.c). The menu's default is macOS, so without the word a test nobody watches would never come back to Android. stage0 looks for
// it first, starts Android at once and removes it: the start after that is an ordinary one.
//
// The word lies 16 bytes behind the counter of unfinished starts (BaldurStartCounter.cpp), in the 256 MiB that our UEFI reports as reserved ("Kernel" in
// MemoryMapLib.c) and behind every start image: not macOS's memory. RAM keeps it over a restart, also over one by the watchdog, not without power.
// Where no stage0 is, nobody reads it.
#pragma once
#include <stdint.h>

namespace baldur_next {

constexpr uint64_t kPlace = 0xd1fff010ull;              // COUNTER in bootimage.py, + 16
constexpr uint64_t kAndroid = 0x44494f5244584e55ull;    // "UNXDROID"
constexpr uint64_t kPage = kPlace & ~0xfffull, kPageBytes = 0x1000, kInPage = kPlace & 0xfffull;

constexpr bool same(const char *a, const char *b)
{
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

// baldur-next=android: every restart of this macOS, also one by a panic, asks for Android. baldur-next=menu: none does, not even a test's (baldur-lab=<s>),
// for tests of the menu itself. Without the argument a test asks and an ordinary start does not.
constexpr bool wanted(uint32_t lab, const char *argument)
{
    if (same(argument, "android")) return true;
    return lab != 0 && !same(argument, "menu");
}

// One store of eight bytes: a restart in the middle leaves the whole word or none.
inline bool ask(volatile uint64_t *word)
{
    *word = kAndroid;
    __asm__ volatile("dsb sy" ::: "memory");
    return *word == kAndroid;
}

}  // namespace baldur_next
