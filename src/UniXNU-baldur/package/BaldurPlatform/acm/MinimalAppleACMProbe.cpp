/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * MinimalAppleACMProbe.cpp — start of the software Apple Credential Manager on baldur.
 *
 * Boot argument acm (never set by baldur-platform):
 *   0 or absent : nothing, the classes are not registered
 *   1           : node name "MinimalAppleACM", for local tests
 *   2           : publish as "AppleCredentialManager", every command refused and counted
 *   3           : publish as "AppleCredentialManager" with the minimal command set
 *
 * Refuses while the stock AppleCredentialManager kext is part of the kernel (it is today, with acm_fastsim=1): its classes
 * have the same names. Rewritten from upstream's file of the same name.
 */
#include "BaldurPlatform.h"
#include "MinimalAppleACM.h"
#include "MinimalAppleACMRegistry.h"
#include <sys/random.h>

extern "C" void baldur_platform_acm_classes(void) __asm__("__GLOBAL__sub_I_MinimalAppleACM.cpp");

extern "C" {
volatile int32_t baldur_platform_acm_stats[8] = {};
}

extern "C" void baldur_platform_acmreg_random(uint8_t *out, size_t length)
{
    read_random(out, u_int(length));
}

void baldur_platform_acm(uint32_t mode)
{
    baldur_platform_acm_stats[1] = int32_t(mode);
    const char *const names[] = {"AppleCredentialManager", "AppleCredentialManagerUserClient"};
    if (baldur_platform_late_classes(names, 2, baldur_platform_acm_classes)) baldur_platform_acm_start(mode);
    else baldur_platform_acm_stats[0] = -16;
    BP_LOG("acm: mode %u, %s (%d)", mode, baldur_platform_acm_stats[0] == 1 ? "started" : "NOT started", baldur_platform_acm_stats[0]);
}
