/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* bluetoothd and BlueTool as processes (BaldurBluetooth.cpp, "the daemons"). */
#ifndef BALDUR_BT_DAEMONS_H
#define BALDUR_BT_DAEMONS_H
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The pids of the running processes with this name, at most `max`; returns how many. Does not wait. */
unsigned baldur_bluetooth_find(const char *name, int *pids, unsigned max);
/* SIGKILL to this process if it still has this name; false if it has gone. */
bool baldur_bluetooth_end(const char *name, int pid);
#ifdef __cplusplus
}
#endif
#endif
