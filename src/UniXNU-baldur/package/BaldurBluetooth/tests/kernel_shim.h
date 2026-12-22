/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What BtFirmware.c takes from the kernel, for the host test. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define IOLog(...) printf(__VA_ARGS__)
#define IOMallocType(t) ((t *)calloc(1, sizeof(t)))
#define IOFreeType(p, t) free((t *)(p))
#define IOMallocData(n) malloc(n)
#define IOFreeData(p, n) ((void)(n), free(p))
