// The little of the kernel that BaldurScreen.cpp and MacDisplayPower.cpp use, for tests/screen.cpp.
#pragma once
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#define IOLog(...) printf(__VA_ARGS__)
typedef int IOReturn, wait_result_t;
#define kIOReturnSuccess 0
extern uint64_t testLater;                                  // ns: the test does not wait
static inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t + testLater;}
static inline int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *) {return 1;}
static inline void thread_set_thread_name(thread_t, const char *) {}
static inline void thread_deallocate(thread_t) {}
// Only for the memory window in BaldurPlatform.h, which these files do not use.
struct IOMemoryMap {uint64_t getVirtualAddress() {return 0;}};
struct IODeviceMemory {
    static IODeviceMemory *withRange(uint64_t, uint64_t) {return nullptr;}
    IOMemoryMap *map(int) {return nullptr;}
};
#define kIOMapAnywhere 0
#define kIOMapInhibitCache 0
#define OSSafeReleaseNULL(x) do {(x) = nullptr;} while (0)
static inline void IODelay(unsigned) {}
