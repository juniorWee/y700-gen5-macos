/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What BaldurBluetooth.cpp, BtUartIrq.h, BtDaemons.c and BtTty.c take from the kernel, for driver_host.cpp. run.sh makes one-line headers with the kernel's
 * names that include this file, so the driver's sources are compiled as they are. The host's own headers come first, KERNEL after them. */
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <time.h>
#ifdef __cplusplus
#include <map>
#include <new>
#include <string>
#include <vector>
extern "C" {
#endif
#ifndef KERNEL
#define KERNEL 1
#endif

typedef int fk_kern_return_t;
#define kern_return_t fk_kern_return_t
#define boolean_t int
#define IOReturn int
#define wait_result_t int
#define event_t void *
typedef struct fk_thread *fk_thread_t;
#define thread_t fk_thread_t
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#define KERN_SUCCESS 0
#define kIOReturnSuccess 0
#define kIOReturnNotReady 0x2d8
#define THREAD_NULL NULL
#define THREAD_UNINT 0
#define THREAD_WAITING (-1)
#define THREAD_AWAKENED 0
#define THREAD_TIMED_OUT 1
#define THREAD_CONTINUE_NULL NULL
#ifndef NSEC_PER_MSEC
#define NSEC_PER_MSEC 1000000ull
#endif

/* ---- time, memory, log ---- */
uint64_t fk_now_ns(void);
#define mach_absolute_time fk_now_ns
#define absolutetime_to_nanoseconds(a, r) (*(r) = (a))
#define nanoseconds_to_absolutetime(a, r) (*(r) = (a))
void IOLog(const char *, ...) __attribute__((format(printf, 1, 2)));
void IODelay(unsigned us);
void IOSleep(unsigned ms);
#define IOMallocZero(n) calloc(1, (n))
#define IOMallocZeroData(n) calloc(1, (n))
#define IOMallocData(n) malloc(n)
#define IOFreeData(p, n) ((void)(n), free(p))
boolean_t PE_parse_boot_argn(const char *, void *, int);
boolean_t PE_parse_boot_arg_str(const char *, char *, int);

/* ---- threads and waits ---- */
kern_return_t kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *);
void thread_deallocate(thread_t);
kern_return_t thread_terminate(thread_t);
thread_t current_thread(void);
void thread_set_thread_name(thread_t, const char *);
int assert_wait_timeout(event_t, int, unsigned, unsigned long long);
int thread_block(void *);
int clear_wait(thread_t, int);
void thread_wakeup_prim(event_t, int, int);

/* ---- IOLocks ---- */
typedef struct fk_lock IOLock;
IOLock *IOLockAlloc(void);
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
int IOLockSleep(IOLock *, void *, int);
int IOLockSleepDeadline(IOLock *, void *, uint64_t, int);
typedef struct fk_lock IOSimpleLock;
typedef int IOInterruptState;
IOSimpleLock *IOSimpleLockAlloc(void);
void IOSimpleLockLock(IOSimpleLock *);
void IOSimpleLockUnlock(IOSimpleLock *);
IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *);
void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *, IOInterruptState);

/* ---- BSD: locks, sleeps ---- */
typedef struct fk_group lck_grp_t;
typedef struct { pthread_mutex_t m; } lck_mtx_t;
#define LCK_GRP_ATTR_NULL NULL
#define LCK_ATTR_NULL NULL
lck_grp_t *lck_grp_alloc_init(const char *, void *);
void lck_grp_free(lck_grp_t *);
void lck_mtx_init(lck_mtx_t *, lck_grp_t *, void *);
void lck_mtx_lock(lck_mtx_t *);
void lck_mtx_unlock(lck_mtx_t *);
#define PZERO 22
#define PCATCH 0x100
int msleep(void *, lck_mtx_t *, int, const char *, struct timespec *);
void wakeup(void *);
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

/* ---- BSD: the device switch, uio, select, sysctl ---- */
typedef char proc_name_t[33];
struct proc {
    int pid;
    proc_name_t name;
    int references;
};
typedef struct proc *proc_t;
#define PROC_NULL NULL
#define PROC_RETURNED 0
#define PROC_ALLPROCLIST 1u
#define PROC_NOWAITTRANS 4u
static inline int proc_pid(struct proc *p) { return p ? p->pid : 0; }
static inline const char *proc_best_name(proc_t p) { return p->name; }
void proc_iterate(unsigned, int (*)(proc_t, void *), void *, int (*)(proc_t, void *), void *);
proc_t proc_find(int);
int proc_rele(proc_t);
#define psignal fk_psignal   /* the host has another one */
void psignal(proc_t, int);
#define user_ssize_t long long
struct uio {
    uint8_t *at;
    user_ssize_t left;
    int to_kernel;
};
static inline user_ssize_t uio_resid(struct uio *u) { return u->left; }
int uiomove(const char *, int, struct uio *);
#define IO_NDELAY 0x10
struct selinfo { int unused; };
void selrecord(struct proc *, struct selinfo *, void *);
void selwakeup(struct selinfo *);
struct cdevsw {
    int (*d_open)(dev_t, int, int, struct proc *);
    int (*d_close)(dev_t, int, int, struct proc *);
    int (*d_read)(dev_t, struct uio *, int);
    int (*d_write)(dev_t, struct uio *, int);
    int (*d_ioctl)(dev_t, u_long, caddr_t, int, struct proc *);
    void *d_stop, *d_reset, *d_ttys;
    int (*d_select)(dev_t, int, void *, struct proc *);
    void *d_mmap, *d_strategy, *d_reserved_1, *d_reserved_2;
    int d_type;
};
#define eno_stop NULL
#define eno_reset NULL
#define eno_mmap NULL
#define eno_strat NULL
#define eno_getc NULL
#define eno_putc NULL
int cdevsw_add(int, const struct cdevsw *);
int cdevsw_setkqueueok(int, const struct cdevsw *, int);
#define DEVFS_CHAR 0
#define UID_ROOT 0
#define GID_WHEEL 0
void *devfs_make_node(dev_t, int, uid_t, gid_t, int, const char *, ...);
struct sysctl_req {
    void *oldptr, *newptr;
    size_t oldlen;
};
struct sysctl_oid;
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
typedef int (*sysctl_handler_t)SYSCTL_HANDLER_ARGS;
struct sysctl_oid {
    void *oid_parent;
    int oid_number, oid_kind, oid_arg2, oid_version;
    void *oid_arg1;
    const char *oid_name;
    sysctl_handler_t oid_handler;
    const char *oid_fmt, *oid_descr;
};
#define SYSCTL_DECL(name) extern int sysctl_##name##_children
extern int sysctl__kern_children;
#define OID_AUTO (-1)
#define CTLFLAG_RD 1
#define CTLFLAG_LOCKED 2
#define CTLFLAG_OID2 4
#define CTLTYPE_INT 16
#define CTLTYPE_STRING 32
#define SYSCTL_OID_VERSION 1
extern int sysctl__debug_children;
#define CTLFLAG_WR 8
#define CTLFLAG_RW (CTLFLAG_RD | CTLFLAG_WR)
#define CTLFLAG_ANYBODY 64
int sysctl_io_number(struct sysctl_req *, long long, size_t, void *, int *);
void sysctl_register_oid(struct sysctl_oid *);
void sysctl_unregister_oid(struct sysctl_oid *);
int sysctl_handle_string SYSCTL_HANDLER_ARGS;
int fk_sysctl_out(struct sysctl_req *, const void *, size_t);
#define SYSCTL_OUT(r, p, l) fk_sysctl_out(r, p, l)

#ifdef __cplusplus
}
/* ---- IOKit ---- */
enum { kIOMapAnywhere = 1, kIOMapInhibitCache = 2 };
struct IORegistryPlane {};
extern const IORegistryPlane *gIODTPlane;
struct OSMetaClass {
  const char *getClassName() const { return "IOService"; }
};
struct OSObject {
  virtual ~OSObject() {}
  void release() {}   // nothing here is ever freed
};
struct OSData : OSObject {
  std::vector<uint8_t> bytes;
  const void *getBytesNoCopy() const { return bytes.data(); }
  unsigned getLength() const { return unsigned(bytes.size()); }
};
struct OSDictionary : OSObject {
  std::string name;
};
struct IORegistryEntry : OSObject {
  std::string name;
  std::map<std::string, OSData> properties;
  static IORegistryEntry *fromPath(const char *path, const IORegistryPlane *);
  OSObject *getProperty(const char *key)
  {
    const auto it = properties.find(key);
    return it == properties.end() ? nullptr : &it->second;
  }
  bool setProperty(const char *key, void *p, unsigned n)
  {
    properties[key].bytes.assign(static_cast<uint8_t *>(p), static_cast<uint8_t *>(p) + n);
    return true;
  }
  bool setProperty(const char *key, const char *text)
  {
    properties[key].bytes.assign(text, text + strlen(text));
    return true;
  }
  void setName(const char *text) { name = text; }
};
#define kIOClientPrivilegeAdministrator "root"
#define kIOClientPrivilegeConsoleUser "console"
struct IOUserClient {
  static IOReturn clientHasPrivilege(void *, const char *) { return kIOReturnSuccess; }
};
inline void *current_task() { return nullptr; }
struct IOPlatformExpert;
struct IOService : IORegistryEntry {
  bool registered = false, attached = false;
  bool init() { return true; }
  bool attach(IOPlatformExpert *) { return attached = true; }
  void registerService();
  const OSMetaClass *getMetaClass() const
  {
    static OSMetaClass m;
    return &m;
  }
  static IOPlatformExpert *getPlatform() { return nullptr; }
  static OSDictionary *nameMatching(const char *text)
  {
    OSDictionary *d = new OSDictionary;
    d->name = text;
    return d;
  }
  static IOService *copyMatchingService(OSDictionary *);
};
#define OSDynamicCast(type, object) dynamic_cast<type *>(object)
struct IOMemoryMap {
  uintptr_t at;
  uintptr_t getVirtualAddress() const { return at; }
};
struct IODeviceMemory : OSObject {
  uint64_t base, bytes;
  static IODeviceMemory *withRange(uint64_t base, uint64_t bytes);
  IOMemoryMap *map(int options);
};
#endif
