// SPDX-License-Identifier: BSD-2-Clause-Patent
// Just enough of the kernel for tests/panel_lift_node.cpp to run PanelLiftNode.cpp on a Mac.
#pragma once
#include <errno.h>
#include <mutex>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
typedef unsigned long vm_size_t;
typedef int64_t user_ssize_t;
typedef int wait_result_t;
typedef void *thread_t;
enum {KERN_SUCCESS = 0, THREAD_ABORTSAFE = 2, THREAD_AWAKENED = 0, THREAD_INTERRUPTED = 2};
struct IOLock {std::mutex m;};
inline IOLock *IOLockAlloc() { return new IOLock; }
inline void IOLockLock(IOLock *l) { l->m.lock(); }
inline void IOLockUnlock(IOLock *l) { l->m.unlock(); }
extern int (*gAsleep)();                                            // what happens while somebody waits; returns why the wait ends
inline int IOLockSleep(IOLock *l, const void *, int) { l->m.unlock(); const int why = gAsleep(); l->m.lock(); return why; }
inline void IOLockWakeup(IOLock *, const void *, bool) {}
extern int gAlive, gFail;                                           // blocks of memory; the next allocations that fail
inline void *IOMallocAligned(vm_size_t n, vm_size_t) { if (gFail && gFail--) return nullptr; ++gAlive; return calloc(1, n); }
inline void IOFreeAligned(void *p, vm_size_t) { --gAlive; free(p); }
extern "C" int testLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
#define IOLog testLog
inline int kernel_thread_start(void (*f)(void *, wait_result_t), void *arg, thread_t *) { f(arg, 0); return KERN_SUCCESS; }
inline void thread_deallocate(thread_t) {}
inline int thread_terminate(thread_t) { return 0; }
inline thread_t current_thread() { return nullptr; }
extern "C" int PE_parse_boot_argn(const char *, void *, int);

enum {IO_NDELAY = 0x10};
struct uio {char *at; user_ssize_t left; user_ssize_t faultAt; bool reads;};       // faultAt: bytes that can be reached before the program's memory ends
inline user_ssize_t uio_resid(struct uio *u) { return u->left; }
inline int uiomove(char *mine, int n, struct uio *u)
{
    const user_ssize_t take = n < u->left ? n : u->left, can = take < u->faultAt ? take : u->faultAt;
    memcpy(u->reads ? u->at : mine, u->reads ? mine : u->at, size_t(can));
    u->at += can, u->left -= can, u->faultAt -= can;
    return can < take ? EFAULT : 0;
}

struct proc;
struct cdevsw {
    int (*d_open)(dev_t, int, int, struct proc *), (*d_close)(dev_t, int, int, struct proc *), (*d_read)(dev_t, struct uio *, int), (*d_write)(dev_t, struct uio *, int);
    void *d_ioctl, *d_stop, *d_reset, *d_ttys, *d_select, *d_mmap, *d_strategy, *d_reserved_1, *d_reserved_2;
    int d_type;
};
extern const cdevsw *gNode;
constexpr void *eno_ioctl = nullptr, *eno_stop = nullptr, *eno_reset = nullptr, *eno_select = nullptr, *eno_mmap = nullptr, *eno_strat = nullptr;
enum {DEVFS_CHAR, UID_ROOT = 0, GID_WHEEL = 0};
inline int cdevsw_add(int, const cdevsw *d) { gNode = d; return 40; }
inline void *devfs_make_node(dev_t, int, int, int, int mode, const char *name) { return mode == 0666 && !strcmp(name, "baldurlift") ? &gAlive : nullptr; }

struct sysctl_req {const void *newptr; void *out; size_t room;};
struct sysctl_oid {
    void *oid_parent;
    int oid_number, oid_kind, oid_version;
    const char *oid_name, *oid_fmt, *oid_descr;
    int (*oid_handler)(struct sysctl_oid *, void *, int, struct sysctl_req *);
};
extern sysctl_oid *gSysctl;
inline int sysctl__debug_children;
enum {OID_AUTO, CTLTYPE_OPAQUE = 0, CTLFLAG_RD = 0, CTLFLAG_ANYBODY = 0, CTLFLAG_LOCKED = 0, CTLFLAG_OID2 = 0, SYSCTL_OID_VERSION = 1};
inline void sysctl_register_oid(sysctl_oid *o) { gSysctl = o; }
#define SYSCTL_OUT(req, p, n) (memcpy((req)->out, p, (n) < (req)->room ? (n) : (req)->room), 0)
