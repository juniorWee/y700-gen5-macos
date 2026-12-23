/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What BaldurHaptics.cpp uses of the kernel, for haptics_host.cpp: one thread, a clock that only moves when somebody waits. */
#pragma once
#include <map>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>

typedef uint32_t UInt32;
typedef int IOReturn, kern_return_t, wait_result_t;
typedef void *thread_t;
typedef size_t vm_size_t;
enum {KERN_SUCCESS = 0, KERN_RESOURCE_SHORTAGE = 6, THREAD_UNINT = 0, kOSReturnSuccess = 0};
enum {kIOReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnNotReady = 2, kIOReturnUnsupported = 3};
enum {kIOMessageSystemWillPowerOff = 1, kIOMessageSystemWillRestart, kIOMessageSystemPagingOff};
extern uint64_t gNowUs;
void passed(uint64_t us);
inline uint64_t mach_absolute_time() {return gNowUs * 1000;}
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
inline void IOSleep(unsigned ms) {passed(ms * 1000);}
inline void IODelay(unsigned us) {passed(us);}
void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
bool PE_parse_boot_argn(const char *name, void *value, int bytes);

struct IOLock {int held;};
inline IOLock *IOLockAlloc() {static IOLock lock; return &lock;}
void IOLockLock(IOLock *l);
void IOLockUnlock(IOLock *l);
inline void IOLockWakeup(IOLock *, void *, bool) {}
int IOLockSleep(IOLock *l, void *event, int);          // the test's script: makes the next wish
typedef void (*thread_continue_t)(void *, wait_result_t);
kern_return_t kernel_thread_start(thread_continue_t f, void *p, thread_t *);
inline void thread_deallocate(thread_t) {}
inline thread_t current_thread() {return nullptr;}
inline kern_return_t thread_terminate(thread_t) {return 0;}

struct OSObject {virtual ~OSObject() {}};
struct OSNumber : OSObject {uint32_t v; explicit OSNumber(uint32_t n) : v(n) {} uint32_t unsigned32BitValue() {return v;}};
struct OSDictionary : OSObject {std::map<std::string, OSObject *> all; OSObject *getObject(const char *k) {return all.count(k) ? all[k] : nullptr;}};
#define OSDynamicCast(type, object) dynamic_cast<type *>(object)
#define OSTypeAlloc(type) new type
struct IOService : OSObject {
    std::map<std::string, uint32_t> shown;
    static IOService *getPlatform() {static IOService p; return &p;}
    static IOService *getPMRootDomain() {return getPlatform();}
    bool init() {return true;}
    bool attach(IOService *) {return true;}
    void detach(IOService *) {}
    bool start(IOService *) {return true;}
    void registerService() {}
    bool setProperty(const char *k, uint32_t v, unsigned) {shown[k] = v; return true;}
    virtual IOReturn setProperties(OSObject *) {return kIOReturnUnsupported;}
};
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, super)
struct OSMetaClass {static void *preModLoad(const char *) {return gNowUs ? &gNowUs : nullptr;} static int postModLoad(void *) {return 0;}};
struct kmod_info_t {char name[4];};
struct IONotifier {};
typedef IOReturn (*PowerHandler)(void *, void *, UInt32, IOService *, void *, vm_size_t);
IONotifier *registerPrioritySleepWakeInterest(PowerHandler handler, void *);
