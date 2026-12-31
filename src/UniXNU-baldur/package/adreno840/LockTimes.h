// SPDX-License-Identifier: BSD-2-Clause-Patent
// Who waits how long for the lock of an IOKit connection, and who holds it meanwhile (patches/xnu-12377/0136). A call to a driver holds it together with
// other calls; to map memory into a program takes it alone, and so waits for every call that is under way. With baldur-gpu-calls=1 LockTimes.cpp
// keeps the waits of 50 us and more and the holds of 100 us and more; sysctl debug.baldur_lock_times hands out those of a span of time. Times, numbers and
// names of threads only, no contents, no addresses.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// asked: mach_absolute_time; then wait_us until it had the lock, then held_us until it left it. client: which connection, a number made of its address. seq: 0 while
// it is written. first: the oldest thread of its program, which is the main one. thread, driver: the names' ends, where they are long; driver is the connection's class.
typedef struct {uint64_t asked; uint32_t wait_us, held_us, client, seq; int32_t pid; uint8_t method, alone, first, none; uint64_t tid; char thread[32], driver[24];} LockTime;
_Static_assert(sizeof(LockTime) == 96, "LockTime");
enum {LockTimesKept = 65536, LockTimesEnough = 64, LockWaitLeast = 50, LockHoldLeast = 100};
enum {LockMap = 253, LockUnmap = 254, LockShared = 255};        // methods beside the graphics driver's own (GpuCalls.h)

// The graphics driver's connection; another driver's methods have numbers of their own.
static inline bool lock_time_gpu(const char *driver) { return !strncmp(driver, "AGXDeviceUserClient", 24); }
// The graphics plug-in sends its calls through one that the sandbox admits: the real number is the second word.
static inline uint8_t lock_time_method(uint32_t what, bool gpu, const void *input, uint32_t bytes)
{
    uint32_t word[2];
    if (what >> 31) return (uint8_t)(LockMap - 1 + (what & 3));
    if (gpu && input && bytes >= sizeof word) {
        memcpy(word, input, sizeof word);
        if (word[0] == 0x4e544e4c) return word[1] < 200 ? (uint8_t)word[1] : 200;
    }
    return what < 200 ? (uint8_t)what : 200;
}
static inline void lock_time_name(char *to, size_t room, const char *name, size_t most)
{
    const size_t length = strnlen(name, most), from = length > room - 1 ? length - (room - 1) : 0;
    memset(to, 0, room);
    memcpy(to, name + from, length - from);
}
