/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Origin: UniXNU-xiaomipad8pro commit 3365412ecd7b by way of onepluspad-2pro-macos v0.14.1, drivers/soc/bluetooth/qbt_transport.h (UPSTREAM).
 * Between the worker that owns the UART (BaldurBluetooth.cpp) and the serial device /dev/cu.BLTH (BtTty.c). */
#ifndef BALDUR_BT_TRANSPORT_H
#define BALDUR_BT_TRANSPORT_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct baldur_bluetooth_tty_ops {
    void *context;
    void (*wake)(void *);
    /* Hands the request to the worker; its answer comes later through baldur_bluetooth_tty_power_result. */
    int (*power)(void *, bool);
};
#define BALDUR_BT_TTY_FIFO_BYTES 32768u
extern volatile uint32_t baldur_bluetooth_tty_activity[4];
extern volatile uint32_t baldur_bluetooth_tty_drain_waiters;
int baldur_bluetooth_tty_init(const struct baldur_bluetooth_tty_ops *);
void baldur_bluetooth_tty_unregister_sysctls(void);
void baldur_bluetooth_tty_boot_pending(void);
void baldur_bluetooth_tty_boot_result(int error, const char *firmware, uint32_t baud);
void baldur_bluetooth_tty_power_result(bool enabled, int error, const char *firmware, uint32_t baud);
void baldur_bluetooth_tty_finish_close(void);
bool baldur_bluetooth_tty_wire_idle(void);
/* Returns the bytes taken; none, and *flushed, once after the client emptied the queue (TIOCFLUSH) with something in it. */
uint32_t baldur_bluetooth_tty_receive(const uint8_t *, uint32_t, bool *flushed);
uint32_t baldur_bluetooth_tty_tx_pending(void);
uint32_t baldur_bluetooth_tty_tx_take(uint8_t *, uint32_t);
bool baldur_bluetooth_tty_active(void);
#ifdef __cplusplus
}
#endif
#endif
