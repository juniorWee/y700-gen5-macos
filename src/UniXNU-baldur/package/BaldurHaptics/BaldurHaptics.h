// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// For other drivers. Returns at once, from any thread that may take a lock (not from an interrupt). 1: a key, 2: a long press.
// False: switched off, not there, or too much of it.
extern "C" bool baldur_haptics_click(uint32_t kind);
