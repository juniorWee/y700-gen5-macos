/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What BaldurWifiAwdl.cpp takes from the kernel, for awdl_host.cpp. run.sh makes one-line headers with the kernel's names that include
 * this file, so the driver's source is compiled as it is. */
#pragma once
#include <errno.h>
#include <net/ethernet.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>

typedef int IOReturn;
typedef uintptr_t vm_size_t;
typedef uint32_t IOOptionBits, UInt32;
typedef uint32_t fk_natural_t;
#define natural_t fk_natural_t
class IOService;
struct IOMemoryMap;
struct IONotifier;
struct IOLock;
#define kIOReturnSuccess 0
#define kIOMapInhibitCache 0u
#define kIOMessageSystemWillSleep 0xe0000280u
#define kIOMessageSystemWillNotSleep 0xe0000290u
#define kIOMessageSystemHasPoweredOn 0xe0000300u
#define KEV_VENDOR_APPLE 1
#define MBUF_DONTWAIT 1
#define DLT_EN10MB 1

struct FakeIfnet;
struct FakeMbuf;
struct FakeAddress;
typedef FakeIfnet *ifnet_t;
typedef FakeMbuf *mbuf_t;
typedef FakeAddress *ifaddr_t;
typedef struct fk_cred *fk_cred_t;
struct kev_d_vectors { u_int32_t data_length; void *data_ptr; };
struct kev_msg { u_int32_t vendor_code, kev_class, kev_subclass, event_code; struct kev_d_vectors dv[5]; };

IOLock *IOLockAlloc();
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
bool IOLockTryLock(IOLock *);
void IOSleep(unsigned ms);
void IOLog(const char *, ...) __attribute__((format(printf, 1, 2)));
void *IOMallocData(size_t);
void *IOMallocZeroData(size_t);
void IOFreeData(void *, size_t);
int PE_parse_boot_argn(const char *, void *, int);
typedef IOReturn (*IOServiceInterestHandler)(void *, void *, UInt32, IOService *, void *, vm_size_t);
IONotifier *registerSleepWakeInterest(IOServiceInterestHandler, void *, void *);
void proc_selfname(char *, int);
fk_cred_t kauth_cred_get();
int kauth_cred_issuser(fk_cred_t);
int copyin(user_addr_t, void *, size_t);
int copyout(const void *, user_addr_t, size_t);

errno_t ifnet_get_address_list_family(ifnet_t, ifaddr_t **, sa_family_t);
void ifnet_free_address_list(ifaddr_t *);
u_int32_t ifnet_index(ifnet_t);
errno_t ifnet_input(ifnet_t, mbuf_t, const void *);
errno_t ifnet_stat_increment_in(ifnet_t, u_int32_t, u_int32_t, u_int32_t);
errno_t ifnet_stat_increment_out(ifnet_t, u_int32_t, u_int32_t, u_int32_t);
extern "C" void bpf_tap_in(ifnet_t, u_int32_t, mbuf_t, void *, size_t);

errno_t mbuf_allocpacket(int, size_t, unsigned *, mbuf_t *);
mbuf_t mbuf_next(mbuf_t);
size_t mbuf_maxlen(mbuf_t);
size_t mbuf_leadingspace(mbuf_t);
void *mbuf_datastart(mbuf_t);
errno_t mbuf_setdata(mbuf_t, void *, size_t);
void mbuf_pkthdr_setlen(mbuf_t, size_t);
size_t mbuf_pkthdr_len(mbuf_t);
void mbuf_pkthdr_setrcvif(mbuf_t, ifnet_t);
void mbuf_pkthdr_setheader(mbuf_t, void *);
void mbuf_adj(mbuf_t, int);
void mbuf_freem(mbuf_t);
errno_t mbuf_copydata(mbuf_t, size_t, size_t, void *);
