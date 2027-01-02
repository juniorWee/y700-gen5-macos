/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The few pieces of IOKit and Mach that the driver uses, for stream_host.cpp and pas_host.cpp: virtual time, no hardware. run.sh makes
 * IOKit headers that only lead here. */
#ifndef MOCK_KERNEL_H
#define MOCK_KERNEL_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef uint64_t AbsoluteTime;
typedef uint32_t UInt32;
typedef uint32_t IOOptionBits;
typedef int IOReturn, kern_return_t, wait_result_t;
typedef size_t vm_size_t;
typedef struct SimThread *thread_t;
struct kmod_info_t {char name[64];};
struct mach_timebase_info_data_t {uint32_t numer, denom;};
struct IOLock;
class IOService;
struct IONotifier;

#define KERN_SUCCESS 0
#define kIOReturnUnsupported static_cast<IOReturn>(0xe00002c7)
#define kIOReturnSuccess 0
#define PAGE_SIZE 16384u
#define round_page(x) (((x) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))
enum {THREAD_UNINT = 0, kMillisecondScale = 1000000};
enum {kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10, kIOMemoryKernelUserShared = 0x10000};
enum {kIOMapAnywhere = 1, kIOMapInhibitCache = 0x100, kIOMapWriteCombineCache = 0x400, kIOMemoryMapperNone = 0x800};
enum {kIOMessageSystemWillPowerOff = 0x250, kIOMessageSystemWillSleep = 0x280, kIOMessageSystemWillNotSleep = 0x290, kIOMessageSystemHasPoweredOn = 0x300,
      kIOMessageSystemWillRestart = 0x310};
struct SimTask;
extern SimTask *const kernel_task;

// A switch of the running system (BaldurPlatform/BaldurSwitch.h).
#include <errno.h>
#define kIOClientPrivilegeAdministrator "root"
#define kIOClientPrivilegeConsoleUser "console"
#define SYSCTL_HANDLER_ARGS (sysctl_oid *oidp, void *arg1, int arg2, sysctl_req *req)
inline void *current_task() {return nullptr;}
struct IOUserClient {static IOReturn clientHasPrivilege(void *, const char *) {return 0;}};
struct sysctl_req {bool newptr; long long value; long long out;};
struct sysctl_oid_list {int unused;};
struct sysctl_oid {
    sysctl_oid_list *oid_parent;
    int oid_number, oid_kind;
    const char *oid_name;
    int (*oid_handler)(sysctl_oid *, void *, int, sysctl_req *);
    const char *oid_fmt, *oid_descr;
    int oid_version;
};
extern sysctl_oid_list sysctl__debug_children;
enum {OID_AUTO = -1, CTLTYPE_INT = 2, CTLTYPE_STRING = 3, CTLFLAG_RD = 0x80000000, CTLFLAG_RW = 0x30000, CTLFLAG_ANYBODY = 0x10000000, CTLFLAG_LOCKED = 0x800000,
      CTLFLAG_OID2 = 0x400000, SYSCTL_OID_VERSION = 1};
void sysctl_register_oid(sysctl_oid *oid);
int sysctl_io_number(sysctl_req *request, long long now, size_t bytes, void *value, int *changed);

uint64_t mach_absolute_time(void);
void absolutetime_to_nanoseconds(uint64_t ticks, uint64_t *ns);
void clock_interval_to_deadline(uint32_t interval, uint32_t scale, uint64_t *deadline);
void clock_timebase_info(mach_timebase_info_data_t *info);
IOLock *IOLockAlloc(void);
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockWakeup(IOLock *, void *event, bool one);
int IOLockSleepDeadline(IOLock *, void *event, AbsoluteTime deadline, UInt32 how);
void *IOMallocZero(size_t bytes);
void *IOMallocZeroData(size_t bytes);
void *IOMallocData(size_t bytes);
void IOFreeData(void *, size_t);
void IOFree(void *, size_t);
bool PE_parse_boot_argn(const char *name, void *value, int bytes);
typedef void (*thread_continue_t)(void *, wait_result_t);
kern_return_t kernel_thread_start(thread_continue_t, void *, thread_t *);
inline void thread_deallocate(thread_t) {}
inline thread_t current_thread(void) {return nullptr;}
inline void thread_set_thread_name(thread_t, const char *) {}
IONotifier *registerPrioritySleepWakeInterest(IOReturn (*)(void *, void *, UInt32, IOService *, void *, vm_size_t), void *, void * = nullptr);

/* Physical memory: what the test keeps at that address, or nothing. */
void *sim_physical(uint64_t address, uint64_t bytes);
extern long sim_objects, sim_maps;              /* descriptors and maps alive */
class IOMemoryMap {
public:
    void *at;
    uintptr_t getVirtualAddress() {return reinterpret_cast<uintptr_t>(at);}
    void unmap() {if (at) --sim_maps; at = nullptr;}
    void release() {unmap(); --sim_objects; delete this;}
};
class IODeviceMemory {
    uint64_t address_, bytes_;
public:
    static IODeviceMemory *withRange(uint64_t address, uint64_t bytes)
    {
        IODeviceMemory *m = new IODeviceMemory;
        m->address_ = address; m->bytes_ = bytes;
        ++sim_objects;
        return m;
    }
    IOMemoryMap *map(IOOptionBits)
    {
        void *at = sim_physical(address_, bytes_);
        if (!at) return nullptr;
        ++sim_maps; ++sim_objects;
        return new IOMemoryMap{at};
    }
    void release() {--sim_objects; delete this;}
};

class IOBufferMemoryDescriptor {
    void *bytes_;
    size_t size_;
public:
    int references = 1;
    static IOBufferMemoryDescriptor *inTaskWithOptions(SimTask *, IOOptionBits, size_t bytes, size_t)
    {
        IOBufferMemoryDescriptor *m = new IOBufferMemoryDescriptor;
        m->bytes_ = calloc(1, bytes);
        m->size_ = bytes;
        return m;
    }
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(SimTask *t, IOOptionBits o, size_t bytes, uint64_t) {return inTaskWithOptions(t, o, bytes, 0);}
    IOReturn prepare() {return kIOReturnSuccess;}
    void complete() {}
    uint64_t getPhysicalSegment(size_t, void *, int) {return reinterpret_cast<uint64_t>(bytes_);}
    void *getBytesNoCopy() {return bytes_;}
    size_t getCapacity() {return size_;}
    void retain() {++references;}
    void release() {--references;}
};
struct OSMetaClass {
    static void *preModLoad(const char *name) {return const_cast<char *>(name);}
    static IOReturn postModLoad(void *) {return 0;}
};
#endif
