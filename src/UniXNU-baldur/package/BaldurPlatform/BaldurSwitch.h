// SPDX-License-Identifier: BSD-2-Clause-Patent
// A switch of a running system: the sysctl debug.NAME, a number. Who may turn one and how it comes to the kernel is said here, once.
#pragma once
#include <IOKit/IOKitKeysPrivate.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

namespace baldur_switch {

enum class Who {Root, Screen};          // Screen: root, and the user whose desktop is on the screen (Y700.app, "Try Out")
typedef int (*Handler)(struct sysctl_oid *, void *, int, struct sysctl_req *);

static inline bool isRoot() { return IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) == kIOReturnSuccess; }
// From any of that user's programs, one started over the network too.
static inline bool mayTurn()
{
    return isRoot() ||
        IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeConsoleUser) == kIOReturnSuccess;
}

// The number asked for is told, and one of lowest .. highest taken. *changed: there is a new one in *wanted. The log then says when, so that watts before and
// after can be compared. gaps: bit N, N is no value although it lies between.
static inline int number(struct sysctl_oid *oid, struct sysctl_req *request, uint32_t now, uint32_t lowest, uint32_t highest, uint32_t *wanted, int *changed,
                  uint32_t gaps = 0)
{
    *changed = 0;
    *wanted = now;
    if (request->newptr && !mayTurn()) return EPERM;
    const int error = sysctl_io_number(request, now, sizeof *wanted, wanted, changed);
    if (error || !*changed) return error;
    if (*wanted < lowest || *wanted > highest || (*wanted < 32 && gaps >> *wanted & 1)) {
        *changed = 0;
        return EINVAL;
    }
    if (*wanted != now) IOLog("BALDUR Switch: %s %u, was %u\n", oid->oid_name, *wanted, now);
    return 0;
}

static inline void publish(struct sysctl_oid &oid, const char *name, Handler handler, const char *what, Who who)
{
    oid.oid_parent = &sysctl__debug_children;
    oid.oid_number = OID_AUTO;
    // Screen: number() decides. Without CTLFLAG_ANYBODY the kernel lets only root come that far.
    oid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2 | (who == Who::Screen ? CTLFLAG_ANYBODY : 0));
    oid.oid_name = name;
    oid.oid_handler = handler;
    oid.oid_fmt = "IU";
    oid.oid_descr = what;
    oid.oid_version = SYSCTL_OID_VERSION;                               // without it the kernel drops an OID2 entry: "unknown oid" (round 71)
    sysctl_register_oid(&oid);
}

// A text to read, for everybody. Screen: to write as well, and the handler asks mayTurn().
static inline void publishText(struct sysctl_oid &oid, const char *name, Handler handler, const char *what, Who who = Who::Root)
{
    oid.oid_parent = &sysctl__debug_children;
    oid.oid_number = OID_AUTO;
    oid.oid_kind = int(CTLTYPE_STRING | (who == Who::Screen ? CTLFLAG_RW | CTLFLAG_ANYBODY : CTLFLAG_RD) | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oid.oid_name = name;
    oid.oid_handler = handler;
    oid.oid_fmt = "A";
    oid.oid_descr = what;
    oid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oid);
}

}  // namespace baldur_switch
