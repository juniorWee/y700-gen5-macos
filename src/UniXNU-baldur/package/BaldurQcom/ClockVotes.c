/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What all users of ClockVotes.h share, linked into every kernel. */
#include "ClockVotes.h"

volatile uint32_t baldur_clock_votes_busy = 0;
