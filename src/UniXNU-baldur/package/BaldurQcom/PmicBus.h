// SPDX-License-Identifier: BSD-2-Clause-Patent
// Commands to the power chips (PMICs), through their arbiter, arbiter@c400000, version 8. Every block of a chip has a channel of its own, which looks as if two
// drivers could never meet. They do: there is one engine behind all channels. A command that comes while another one is under way is dropped, and every channel
// shows the engine's last answer, so a read can end well and bring the value of another driver's register. Lenovo's driver (spmi-pmic-arb.ko, from this tablet's
// vendor_boot_b: pmic_arb_read_cmd, pmic_arb_write_cmd) and Linux's hold one lock with interrupts off, from the command until the answer has been fetched. So does
// this, and it is the only place that sends a command. Interrupts are off meanwhile, so whoever holds the lock is running: a transaction is a few microseconds.
#pragma once
#include <stdint.h>

extern "C" {
extern volatile uint32_t baldur_pmic_busy, baldur_pmic_waits;       // PmicBus.c: 1 while a command is under way; how often somebody had to wait for that
#ifdef KERNEL
int ml_set_interrupts_enabled(int enable);                          // tells what it was
#endif
}

namespace baldur_pmic {

enum : uint32_t {Command = 0x00, Status = 0x08, WriteData = 0x10, ReadData = 0x18};     // of a channel, an observer's or our own
enum : uint32_t {Done = 1u << 0, Failed = 1u << 1, Denied = 1u << 2, Dropped = 1u << 3, Errors = 0x7e, Busy = 1u << 31};    // Busy: ours, nothing was sent
constexpr uint32_t kPatienceUs = 1000;                              // for an answer, as Lenovo's driver
constexpr uint32_t kWaitUs = 20 * kPatienceUs;                      // for the others

constexpr uint32_t read(uint8_t reg, unsigned bytes = 1) {return 1u << 27 | uint32_t(reg) << 4 | (bytes - 1);}     // "extended long", 1 to 4 bytes
constexpr uint32_t write(uint8_t reg) {return uint32_t(reg) << 4;}                                                // one byte

struct Answer {
    uint32_t status, data;                                          // status 0: no answer
    bool ok() const {return (status & (Done | Errors | Busy)) == Done;}
};

#ifdef KERNEL
inline int quiet() {return ml_set_interrupts_enabled(0);}
inline void loud(int before) {(void)ml_set_interrupts_enabled(before);}
#else
inline int quiet() {return 0;}
inline void loud(int) {}
#endif

// Channel: get(register), put(register, value) and microsecond(), which must not sleep.
template <class Channel> Answer exchange(const Channel &channel, uint32_t command, uint32_t value = 0)
{
    int before = quiet();
    for (uint32_t waited = 0;; ++waited) {
        uint32_t nobody = 0;
        if (__atomic_compare_exchange_n(&baldur_pmic_busy, &nobody, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
        loud(before);
        if (!waited) (void)__atomic_fetch_add(&baldur_pmic_waits, 1u, __ATOMIC_RELAXED);
        if (waited == kWaitUs) return {Busy, 0};
        channel.microsecond();
        before = quiet();
    }
    if (!(command & 1u << 27)) channel.put(WriteData, value);
    channel.put(Command, command);
    Answer answer = {0, 0};
    for (uint32_t us = 0; us < kPatienceUs; ++us) {
        const uint32_t status = channel.get(Status);
        if (status & Done) {
            answer = {status, command & 1u << 27 ? channel.get(ReadData) : 0};
            break;
        }
        channel.microsecond();
    }
    __atomic_store_n(&baldur_pmic_busy, 0u, __ATOMIC_RELEASE);
    loud(before);
    return answer;
}

}  // namespace baldur_pmic
