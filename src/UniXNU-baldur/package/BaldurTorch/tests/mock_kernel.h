/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What BaldurTorch.cpp uses of the kernel, for torch_host.cpp: one thread, a clock that only moves when somebody waits. */
#pragma once
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t UInt32;
typedef int IOReturn, kern_return_t, wait_result_t;
typedef void *thread_t, *task_t;
typedef size_t vm_size_t;
enum {KERN_SUCCESS = 0, THREAD_UNINT = 0};
enum {kIOReturnSuccess = 0, kIOReturnNotPrivileged = 1};
enum {kIOMessageSystemWillPowerOff = 0x250, kIOMessageSystemPagingOff = 0x255, kIOMessageSystemWillSleep = 0x280, kIOMessageSystemWillNotSleep = 0x290,
      kIOMessageSystemHasPoweredOn = 0x300, kIOMessageSystemWillRestart = 0x310};
enum {kIOMapAnywhere = 1, kIOMapInhibitCache = 0x100};
#define kIOClientPrivilegeAdministrator "root"
#define kIOClientPrivilegeConsoleUser "console"

extern uint64_t gNowUs;
void passed(uint64_t us);
inline uint64_t mach_absolute_time() {return gNowUs * 1000;}
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
inline void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *t) {*t = mach_absolute_time() + uint64_t(n) * scale;}
inline void IOSleep(unsigned ms) {passed(ms * 1000ull);}
inline void IODelay(unsigned us) {passed(us);}
void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
bool PE_parse_boot_argn(const char *name, void *value, int bytes);

struct IOLock {int held;};
IOLock *IOLockAlloc();
void IOLockLock(IOLock *l);
void IOLockUnlock(IOLock *l);
void IOLockWakeup(IOLock *l, void *event, bool one);
int IOLockSleep(IOLock *l, void *event, int);
int IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int);
typedef void (*thread_continue_t)(void *, wait_result_t);
kern_return_t kernel_thread_start(thread_continue_t f, void *p, thread_t *);
inline void thread_deallocate(thread_t) {}
inline thread_t current_thread() {return nullptr;}
inline task_t current_task() {return nullptr;}
inline kern_return_t thread_terminate(thread_t) {return 0;}

struct IOMemoryMap {uint64_t base; uint64_t getVirtualAddress() {return base;} void release();};
struct IODeviceMemory {
    uint64_t base;
    static IODeviceMemory *withRange(uint64_t base, uint64_t size);
    IOMemoryMap *map(unsigned);
    void release() {delete this;}
};
struct IOService {static IOService *getPMRootDomain() {static IOService p; return &p;}};
struct IOUserClient {static IOReturn clientHasPrivilege(void *task, const char *name);};
struct IONotifier {};
typedef IOReturn (*PowerHandler)(void *, void *, UInt32, IOService *, void *, vm_size_t);
IONotifier *registerPrioritySleepWakeInterest(PowerHandler handler, void *);

struct sysctl_req {bool newptr; long long value; long long out; char text[256];};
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
enum {OID_AUTO = -1, CTLTYPE_INT = 2, CTLTYPE_STRING = 3, CTLFLAG_RD = 0x10000, CTLFLAG_RW = 0x30000, CTLFLAG_ANYBODY = 0x10000000, CTLFLAG_LOCKED = 0x800000, CTLFLAG_OID2 = 0x400000, SYSCTL_OID_VERSION = 1};
void sysctl_register_oid(sysctl_oid *oid);
inline int SYSCTL_OUT(sysctl_req *request, const void *from, size_t bytes) {memcpy(request->text, from, bytes < sizeof request->text ? bytes : sizeof request->text); return 0;}
int sysctl_io_number(sysctl_req *request, long long now, size_t bytes, void *value, int *changed);
