// SPDX-License-Identifier: BSD-2-Clause-Patent
// "The next start is Android's": a word in RAM that macOS leaves for the start menu in front of both systems (stage0 in the boot partition,
// work/drivers/deploy/start/menu.c). The menu's default is macOS, so without the word a test nobody watches would never come back to Android. stage0 looks for
// it first, starts Android at once and removes it: the start after that is an ordinary one.
//
// The word lies 16 bytes behind the counter of unfinished starts (BaldurStartCounter.cpp), in the 256 MiB that our UEFI reports as reserved ("Kernel" in
// MemoryMapLib.c) and behind every start image: not macOS's memory. RAM keeps it over a restart, also over one by the watchdog, not without power.
// Where no stage0 is, nobody reads it.
//
// The word alone is not enough: on this tablet the supply can fail several times during one restart (docs/boot-menu.md, 30 December 2026), and RAM forgets.
// So the same request also stands in two spare bytes of a small memory in the power chip (the mark), next to the chip's own log of starts, which was seen
// to outlive such failures. stage0 only reads it and shows its menu with Android chosen: there is a way past it. Whichever system comes up takes it away
// (macOS here, Android by a script of ours), so a second failure in the middle of a start finds it again.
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

// The way back: the start after this one is an ordinary one again. Only our own word goes.
inline bool forget(volatile uint64_t *word)
{
    if (*word == kAndroid) *word = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    return *word != kAndroid;
}

// PMK8850 (PMIC address 0), sdam@b600: Linux uses byte 0x50 of it (usb_mode, live.dts). MARK in bootimage.py names the same place.
constexpr uint32_t kMarkBlock = 0x0b6;
constexpr uint8_t kMarkAt = 0xb0, kMark[2] = {0x44, 0xbb};

enum class Mark {Done, Taken, Failed};      // Taken: the bytes hold something that is neither ours nor empty, so they are somebody's and stay

// Bus: read(reg, &value) and write(reg, value). The second byte is written last and taken away first: half a mark is none.
template <class Bus> Mark setMark(Bus &bus, bool android)
{
    uint8_t now[2] = {};
    if (!bus.read(kMarkAt, &now[0]) || !bus.read(kMarkAt + 1, &now[1])) return Mark::Failed;
    for (unsigned i = 0; i < 2; ++i) if (now[i] && now[i] != kMark[i]) return Mark::Taken;
    const uint8_t want[2] = {uint8_t(android ? kMark[0] : 0), uint8_t(android ? kMark[1] : 0)};
    for (unsigned n = 0; n < 2; ++n) {
        const unsigned i = android ? n : 1 - n;
        if (now[i] != want[i] && !bus.write(uint8_t(kMarkAt + i), want[i])) return Mark::Failed;
    }
    for (unsigned i = 0; i < 2; ++i) if (!bus.read(uint8_t(kMarkAt + i), &now[i]) || now[i] != want[i]) return Mark::Failed;
    return Mark::Done;
}

}  // namespace baldur_next
