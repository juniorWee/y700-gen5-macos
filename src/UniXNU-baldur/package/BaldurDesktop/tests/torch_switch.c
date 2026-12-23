// SPDX-License-Identifier: BSD-2-Clause-Patent
// The menu's side of the torch against a kernel that has none, has one, or answers oddly: clang -I../menu -o /tmp/t torch_switch.c && /tmp/t
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
static int fake(const char *name, void *old, size_t *oldBytes, void *new, size_t newBytes);
#define sysctlbyname fake
#include "TorchSwitch.h"

static uint32_t at;
static int there, refuses, bad;
static size_t answers = 4;
static int fake(const char *name, void *old, size_t *oldBytes, void *new, size_t newBytes) {
    if (strcmp(name, "debug.baldur_torch") || !there) return errno = ENOENT, -1;
    if (old) memcpy(old, &at, *oldBytes < 4 ? *oldBytes : 4), *oldBytes = answers;
    if (!new) return 0;
    if (newBytes != 4 || refuses) return errno = refuses ? refuses : EINVAL, -1;
    memcpy(&at, new, 4);
    return 0;
}
static void is(const char *what, int got, int want) { if (got != want) { printf("BAD %s: %d instead of %d\n", what, got, want); ++bad; } }
int main(void) {
    is("no torch", torch_level(), -1);
    is("setting none", torch_set(1), ENOENT);
    there = 1;
    is("off", torch_level(), 0);
    for (int i = 0; i < kTorchLevels; ++i) is("set", torch_set(i), 0), is("read", torch_level(), i);
    refuses = EAGAIN;
    is("dark panel", torch_set(1), EAGAIN);
    is("stays", torch_level(), 3);
    at = 4;
    is("unknown level", torch_level(), -1);
    at = 0, answers = 8;
    is("another size", torch_level(), -1);
    puts(bad ? "FAILED" : "torch switch: all passed");
    return bad != 0;
}
