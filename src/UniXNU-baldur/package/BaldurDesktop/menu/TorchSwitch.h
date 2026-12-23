// SPDX-License-Identifier: BSD-2-Clause-Patent
// The camera's LED as a torch (package/BaldurTorch): 0 off, 1 low, 2 middle, 3 high. The kernel has the switch only when it found the LED and may
// use it, and takes it from root and the user at the screen.
#pragma once
#include <errno.h>
#include <stdint.h>
#include <sys/sysctl.h>

enum { kTorchLevels = 4 };
// What it is at now (the kernel also switches it off by itself), or -1: no torch.
static inline int torch_level(void) {
    uint32_t now = 0;
    size_t bytes = sizeof now;
    return sysctlbyname("debug.baldur_torch", &now, &bytes, NULL, 0) || bytes != sizeof now || now >= kTorchLevels ? -1 : (int)now;
}
// 0, or why not: EAGAIN with a dark panel, EIO when the PMIC reports a fault.
static inline int torch_set(int level) {
    uint32_t wanted = (uint32_t)level;
    return sysctlbyname("debug.baldur_torch", NULL, NULL, &wanted, sizeof wanted) ? errno : 0;
}
