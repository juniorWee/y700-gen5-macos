/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What BaldurRing.cpp uses of the kernel, for ring_host.cpp: one thread, a clock that only moves when somebody waits. */
#pragma once
#include <map>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>

typedef uint32_t UInt32;
typedef int IOReturn, kern_return_t, wait_result_t;
typedef void *thread_t, *task_t;
typedef size_t vm_size_t;
enum {KERN_SUCCESS = 0, THREAD_UNINT = 0, THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, kOSReturnSuccess = 0};
enum {kIOReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnNotReady = 2, kIOReturnUnsupported = 3, kIOReturnNotPrivileged = 4};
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

struct OSObject {virtual ~OSObject() {}};
struct OSNumber : OSObject {
    uint64_t v;
    explicit OSNumber(uint64_t n) : v(n) {}
    uint64_t unsigned64BitValue() {return v;}
    uint32_t unsigned32BitValue() {return uint32_t(v);}
    uint8_t unsigned8BitValue() {return uint8_t(v);}
};
struct OSBoolean : OSObject {bool v; explicit OSBoolean(bool b) : v(b) {} bool isTrue() {return v;}};
struct OSString : OSObject {};
struct OSDictionary : OSObject {std::map<std::string, OSObject *> all; OSObject *getObject(const char *k) {return all.count(k) ? all[k] : nullptr;}};
#define OSDynamicCast(type, object) dynamic_cast<type *>(object)
#define OSTypeAlloc(type) new type
struct IOService : OSObject {
    std::map<std::string, uint64_t> shown;
    static IOService *getPlatform() {static IOService p; return &p;}
    static IOService *getPMRootDomain() {return getPlatform();}
    bool init() {return true;}
    bool attach(IOService *) {return true;}
    void detach(IOService *) {}
    bool start(IOService *) {return true;}
    void registerService() {}
    bool setProperty(const char *k, uint64_t v, unsigned) {shown[k] = v; return true;}
    bool setProperty(const char *k, bool v) {shown[k] = v; return true;}
    virtual IOReturn setProperties(OSObject *) {return kIOReturnUnsupported;}
};
struct IOUserClient {static IOReturn clientHasPrivilege(void *task, const char *name);};
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, super)
struct OSMetaClass {static void *preModLoad(const char *) {return &gNowUs;} static int postModLoad(void *) {return 0;}};
struct kmod_info_t {char name[4];};
struct IONotifier {};
typedef IOReturn (*PowerHandler)(void *, void *, UInt32, IOService *, void *, vm_size_t);
IONotifier *registerPrioritySleepWakeInterest(PowerHandler handler, void *);
