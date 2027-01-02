// SPDX-License-Identifier: BSD-2-Clause-Patent
// What BaldurUsb.cpp uses of the kernel and of its own hardware classes, for sleeps.cpp: the clock is the test's, and the controller, the SMMU and the supplies only
// note whether they are on. sleeps.sh puts this in the place of their headers.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Another thread can come in before every look at something shared, and wherever this one waits or logs.
void moment();
void advance(uint32_t ms);                          // the clock, and the moments within
void told(const char *format, ...) __attribute__((format(printf, 1, 2)));

struct World {
    uint64_t ms = 1000;
    bool powered = false, stream = false, host = false, supplies = true;    // on now
    bool plugged = false;
    unsigned starts = 0;
};
extern World world;

#define _Bool bool                                  // the kernel's headers say so too
typedef unsigned long vm_size_t;
typedef int wait_result_t, IOReturn;
typedef uint32_t UInt32;
typedef uint64_t IOOptionBits;
typedef void *thread_t;
struct IOService;
enum {kIOReturnSuccess, kIOReturnUnsupported, KERN_SUCCESS = 0};
enum {kIOMessageSystemWillSleep = 1, kIOMessageSystemWillNotSleep, kIOMessageSystemHasPoweredOn};
enum {kIODirectionInOut, kIOMemoryPhysicallyContiguous, kIOMemoryMapperNone};
#define kernel_task 0
struct IOPowerStateChangeNotification {void *powerRef; unsigned long returnValue;};
typedef IOReturn (*SleepHandler)(void *, void *, UInt32, IOService *, void *, vm_size_t);
static inline int registerSleepWakeInterest(SleepHandler, void *) {return 1;}
IOReturn acknowledgeSleepWakeNotification(void *);
static inline uint64_t mach_absolute_time() {return world.ms * 1000000;}
static inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
static inline void IOSleep(uint32_t ms) {advance(ms);}
static inline int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *) {return 1;}
static inline void thread_deallocate(thread_t) {}
static inline thread_t current_thread() {return nullptr;}
static inline int thread_terminate(thread_t) {return 0;}
bool PE_parse_boot_argn(const char *name, void *value, size_t bytes);

struct IOBufferMemoryDescriptor {
    alignas(64) uint64_t words[64];
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, uint64_t, uint64_t, uint64_t) {static IOBufferMemoryDescriptor one; return &one;}
    void *getBytesNoCopy() {return words;}
    uint64_t getPhysicalSegment(int, void *, int) {return 0x80004000;}
};

#include "BaldurUsbIo.h"
#include "BaldurUsbBoard.h"

namespace {

constexpr uint64_t kTestCore = 0x0a600000;
constexpr uint32_t kStreamTableWords = 64, kStreamTablePages = 1;
constexpr unsigned kSupplyCount = 3;
struct MemoryRange {uint64_t begin, end;};
inline uint64_t streamTableEntry(uint32_t, const MemoryRange *, unsigned) {return 0;}
struct StreamTables {
    uint64_t *word, pa;
    uint32_t pages, used;
    bool add(MemoryRange) {return true;}
};

struct Controller {
    Window core = {};
    uint32_t id = 0;
    bool clocks = true;                             // as the boot loader left them
    bool open() {return core.open(kTestCore, 0x10000);}
    void look(const char *) {moment();}
    bool powerUp() {world.powered = true, ++world.starts, advance(3); return true;}
    bool initialise() {advance(40); return true;}
    bool enterHost(bool) {advance(10); return true;}
    void shutDown(bool everything) {advance(2); world.powered = false; clocks = !everything;}
    const Window &registers() const {return core;}
};
struct Stream {
    bool look() {return true;}
    bool on(uint64_t) {moment(); return world.stream = true;}
    void off() {world.stream = false; moment();}
    bool fault(uint64_t *, uint32_t *, uint32_t *) {return false;}
};
struct PmicLook {
    void open() {}
    void look(const char *) {moment();}
    void releaseRepeater() {}
};
struct SupplyVotes {
    unsigned vote() {return kSupplyCount;}
    void leave() {world.supplies = false; moment();}
    void back() {world.supplies = true; moment();}
};

}  // namespace
