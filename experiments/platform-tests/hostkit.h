// Just enough of the kernel for the platform driver's sources to run as a program on the Mac, in virtual time: only one "kernel thread"
// runs at a time, IOSleep hands over to the one that wakes next. Every run is exactly repeatable.
#pragma once
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define vm_size_t unsigned long

typedef uint32_t UInt32; typedef int32_t SInt32; typedef uint32_t IOOptionBits;
typedef int IOReturn; typedef int kern_ret_host; typedef int wait_result_t; typedef unsigned long vm_size_host; 
#define kIOReturnSuccess 0
#define kIOReturnError (-1)
#define KERN_SUCCESS 0
struct HostThread; typedef HostThread *thread_host_t;
#define thread_t thread_host_t
#define THREAD_NULL nullptr
int kernel_thread_start(void (*body)(void *, wait_result_t), void *arg, thread_t *out);
void thread_set_thread_name(thread_t, const char *);
inline void thread_deallocate(thread_t) {}
thread_t current_thread();
int thread_terminate(thread_t);
void IOSleep(unsigned ms);
void IODelay(unsigned us);
void IOLog(const char *f, ...) __attribute__((format(printf, 1, 2)));
uint64_t mach_absolute_time();
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
inline void *IOMallocZero(size_t n) { return calloc(1, n); }
inline void IOFree(void *p, size_t) { free(p); }
int PE_parse_boot_argn(const char *name, void *to, int size);
void host_boot_arg(const char *name, uint32_t value);

uint32_t host_rd(volatile uint8_t *at);                    // the test's hardware
void host_wr(volatile uint8_t *at, uint32_t value);
uint8_t *host_map(uint64_t base, uint64_t size);           // the test's memory at a physical address, or null
extern "C" const char *host_log();                         // everything logged so far
void host_begin(const char *name);                         // the main program becomes the first thread
#define CHECK(x) do { if (!(x)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
unsigned host_count(const char *text);                     // how often a text is in the log

#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
struct OSObject { int refs = 1; virtual ~OSObject() {} void retain() { ++refs; } void release() { if (!--refs) delete this; } };
#define OSDynamicCast(T, x) dynamic_cast<T *>(x)
struct IOMemoryMap : OSObject { uint8_t *p; uint64_t getVirtualAddress() { return (uint64_t)p; } };
enum { kIOMapAnywhere = 1, kIOMapInhibitCache = 0x100, kIODirectionOut = 2 };
struct IODeviceMemory : OSObject {
    uint64_t base, size;
    static IODeviceMemory *withRange(uint64_t b, uint64_t s) { auto *m = new IODeviceMemory; m->base = b; m->size = s; return m; }
    IOMemoryMap *map(IOOptionBits) { uint8_t *p = host_map(base, size); if (!p) return nullptr; auto *m = new IOMemoryMap; m->p = p; return m; }
};
struct OSMetaClass { static const OSMetaClass *getMetaClassWithName(const struct OSSymbol *); const char *getClassName() const { return "class"; } };
struct OSSymbol : OSObject { static const OSSymbol *withCString(const char *) { return new OSSymbol; } void release() const {} };
struct OSIterator : OSObject { virtual OSObject *getNextObject() { return nullptr; } };
struct IORegistryEntry : OSObject {};
struct IOService : IORegistryEntry {
    uint32_t busy = 0;
    uint32_t getBusyState() { return busy; }
    OSIterator *getClientIterator() { return nullptr; }
    const char *getName() { return "device"; }
    const OSMetaClass *getMetaClass() { static OSMetaClass c; return &c; }
    static IOService *getPlatform(); static IOService *getPMRootDomain() { return getPlatform(); }
};
typedef IOService IOPlatformExpert;
struct IORegistryIterator : OSObject { IORegistryEntry *getNextObject() { return nullptr; } static IORegistryIterator *iterateOver(const void *, unsigned) { return nullptr; } };
extern const void *gIOServicePlane; enum { kIORegistryIterateRecursively = 1 };
struct IOMemoryDescriptor : OSObject {};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
    uint8_t data[64] = {}; void *getBytesNoCopy() { return data; } void setLength(size_t) {}
    static IOBufferMemoryDescriptor *withCapacity(size_t, unsigned, bool) { return new IOBufferMemoryDescriptor; }
};

enum { kPEHaltCPU, kPERestartCPU, kPEHangCPU, kPEUPSDelayHaltCPU, kPEPanicRestartCPU, kPEPanicSync, kPEPagingOff, kPEPanicBegin, kPEPanicEnd, kPEPanicRestartCPUNoCallouts, kPEPanicDiagnosticsDone, kPEPanicDiagnosticsInProgress };
enum { kIOMessageSystemWillPowerOff = 0x250, kIOMessageSystemPagingOff = 0x255, kIOMessageSystemWillRestart = 0x310 };
extern "C" int (*PE_halt_restart)(unsigned int type);
extern "C" int IOPMRootDomainGetWillShutdown(void);
struct IONotifier;
IONotifier *registerPrioritySleepWakeInterest(IOReturn (*)(void *, void *, UInt32, IOService *, void *, unsigned long), void *, void * = nullptr);
inline int32_t OSIncrementAtomic(volatile int32_t *value) { return __atomic_fetch_add(value, 1, __ATOMIC_SEQ_CST); }
