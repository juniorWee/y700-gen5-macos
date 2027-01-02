/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The application processor's clock votes, words in the main clock controller (GCC, 0x100000) from +0x52000 on. One word holds the votes of several drivers:
 *   +0x000 graphics 15 16, Wi-Fi's PCIe 12 19 22       +0x008 PCIe 0-6, the amplifiers' bus 18-21 26, the motors' bus 18-21 28
 *   +0x018 touch 22-26, Bluetooth 8-11 17, PCIe 31     +0x020 the SD card's PLLs 0 9     +0x14c PCIe's power domains 0 2
 * A vote is given by reading the word, changing it and writing it back. Two processors at it at once, and the second writes back what it read before the first
 * wrote: a driver has lost its clock and does not know, and the next register it touches never answers. That is the end of the whole machine. Until now each
 * driver looked whether its own vote had arrived, and gave it again; none could see that it had just taken somebody else's.
 * So whoever changes one of these words, or gives it back what it read, does it between take and give. Never sleeps, any context: interrupts stay off for the few
 * hundred nanoseconds, so whoever has it is running. */
#ifndef BALDUR_CLOCK_VOTES_H
#define BALDUR_CLOCK_VOTES_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

extern volatile uint32_t baldur_clock_votes_busy;       /* ClockVotes.c: 1 while somebody is at it */
#ifdef KERNEL
int ml_set_interrupts_enabled(int enable);              /* tells what it was */
#endif

/* What it returns is for give. */
static inline int baldur_clock_votes_take(void)
{
#ifdef KERNEL
    const int before = ml_set_interrupts_enabled(0);
#else
    const int before = 0;
#endif
    while (__atomic_exchange_n(&baldur_clock_votes_busy, 1u, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&baldur_clock_votes_busy, __ATOMIC_RELAXED)) {}
#if defined(__arm64__)
    __asm__ volatile("dsb sy" ::: "memory");            /* what the one before wrote to the registers is read here */
#endif
    return before;
}

static inline void baldur_clock_votes_give(int before)
{
#if defined(__arm64__)
    __asm__ volatile("dsb sy" ::: "memory");            /* the register has it before the next one reads it */
#endif
    __atomic_store_n(&baldur_clock_votes_busy, 0u, __ATOMIC_RELEASE);
#ifdef KERNEL
    (void)ml_set_interrupts_enabled(before);
#else
    (void)before;
#endif
}

#ifdef __cplusplus
}
/* For as long as it lives. */
class BaldurClockVotes {
    const int before_;

public:
    BaldurClockVotes() : before_(baldur_clock_votes_take()) {}
    ~BaldurClockVotes() { baldur_clock_votes_give(before_); }
    BaldurClockVotes(const BaldurClockVotes &) = delete;
    BaldurClockVotes &operator=(const BaldurClockVotes &) = delete;
};
#endif
#endif
