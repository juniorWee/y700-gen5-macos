// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Between the disk macOS sees (BaldurSdDisk.cpp) and the slot (BaldurSd.cpp).
#include <IOKit/IOReturn.h>
#include <stdint.h>

class IOMemoryDescriptor;
struct IOStorageCompletion;

constexpr uint32_t kSdPoolBytes = 1u << 20;             // the most one request may carry

bool baldur_sd_disk_publish(void);                      // an empty removable drive
void baldur_sd_disk_tell(bool present);

bool baldur_sd_medium(uint64_t *sectors, bool *readOnly, char name[8]);         // false: no card
IOReturn baldur_sd_submit(bool write, uint64_t lba, uint64_t blocks, IOMemoryDescriptor *buffer, const IOStorageCompletion *completion);
IOReturn baldur_sd_flush(void);
IOReturn baldur_sd_eject(void);
