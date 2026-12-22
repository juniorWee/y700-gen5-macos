// SPDX-License-Identifier: BSD-2-Clause-Patent
// The entry point of the platform power functions and what they share.
//
// Boot argument baldur-platform=<level> sets the level of every function: 0 or absent nothing at all, 1 look and log only, 2 work.
// Each function has its own argument that wins over it: baldur-poweroff, baldur-battery, baldur-buttons, baldur-syscfg,
// baldur-thermal. The software ACM never follows baldur-platform: only acm=1..3 starts it (see acm/ and the documentation).
#include "BaldurPlatform.h"
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>

extern kmod_info_t g_kernel_kmod_info;

namespace {

struct Function {
    const char *name;
    uint32_t most;
    void (*start)(uint32_t);
    uint32_t level;
};

Function gFunctions[] = {
    {"baldur-poweroff", 2, baldur_platform_poweroff, 0},   // first: a fault in a later one can then still be left by a restart
    {"baldur-syscfg", 2, baldur_platform_syscfg, 0},
    {"baldur-battery", 2, baldur_platform_battery, 0},
    {"baldur-buttons", 2, baldur_platform_buttons, 0},
    {"baldur-thermal", 2, baldur_platform_thermal, 0},
    {"acm", 3, baldur_platform_acm, 0},
};
uint32_t gStarted;

void startThread(void *, wait_result_t)
{
    BP_LOG("start: poweroff=%u syscfg=%u battery=%u buttons=%u thermal=%u acm=%u", gFunctions[0].level, gFunctions[1].level,
           gFunctions[2].level, gFunctions[3].level, gFunctions[4].level, gFunctions[5].level);
    for (const Function &f : gFunctions)
        if (f.level) f.start(f.level);
    (void)thread_terminate(current_thread());
}

}  // namespace

bool baldur_platform_late_classes(const char *const *names, unsigned count, void (*constructors)(void))
{
    for (unsigned n = 0; n < count; ++n) {
        const OSSymbol *name = OSSymbol::withCString(names[n]);
        const OSMetaClass *taken = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (taken) {
            BP_LOG("class %s exists already, left as it is", names[n]);
            return false;
        }
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        BP_LOG("class %s: preModLoad failed", names[0]);
        return false;
    }
    constructors();
    const OSReturn rc = OSMetaClass::postModLoad(handle);
    if (rc != kOSReturnSuccess) {
        BP_LOG("class %s: postModLoad %#x", names[0], rc);
        return false;
    }
    return true;
}

extern "C" void baldur_platform_start(void)
{
    uint32_t common = 0, any = 0;
    (void)PE_parse_boot_argn("baldur-platform", &common, sizeof common);
    for (Function &f : gFunctions) {
        uint32_t level = f.start == baldur_platform_acm ? 0 : common > 2 ? 2 : common;
        (void)PE_parse_boot_argn(f.name, &level, sizeof level);
        f.level = level > f.most ? f.most : level;
        any |= f.level;
    }
    if (!any || __atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
    (void)baldur_platform_thread(startThread, "baldur-platform");
}
