/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What all users of PmicBus.h share, linked into every kernel. */
#include <stdint.h>

extern volatile uint32_t baldur_pmic_busy, baldur_pmic_waits;
volatile uint32_t baldur_pmic_busy = 0, baldur_pmic_waits = 0;
