/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The words that the drivers' requests to the power controller share: whose turn it is (RpmhTurn.h), and what each of them needs of the multimedia supplies
 * (Sm8750MmVotes.h). One place for them, linked into every kernel, whichever of the drivers are. */
#include "RpmhTurn.h"
#include "Sm8750MmVotes.h"

volatile uint32_t sm8750_rpmh_drv2_owner = 0, sm8750_mm_votes_owner = 0, sm8750_mm_votes[SM8750_MM_WORDS] = {0};
