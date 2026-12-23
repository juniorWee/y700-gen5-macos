// SPDX-License-Identifier: BSD-2-Clause-Patent
// Two ends of a GLINK link on one pair of FIFOs: open, talk, say goodbye; afterwards neither end has the channel open and nothing reopens it.
//   clang -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -I../../BaldurQcom goodbye.c ../../BaldurQcom/QcomGlink.c -o /tmp/goodbye && /tmp/goodbye
#include "QcomGlink.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint32_t indices[4];
static uint8_t fifo[2][0x400] __attribute__((aligned(8))), store[2][4 * 256];
static int ups[2], downs[2], got[2];
static void state(void *who, QcomGlinkChannel *c, int up) { (void)c; ++(up ? ups : downs)[(size_t)who]; }
static void receive(void *who, QcomGlinkChannel *c, const uint8_t *data, uint32_t length) { (void)c; CHECK(length == 5 && !memcmp(data, "hello", 5)); ++got[(size_t)who]; }

int main(void)
{
    static const QcomGlinkClient client = {state, receive};
    QcomGlink g[2];
    QcomGlinkChannel *c[2];
    const QcomGlinkFifo a = {&indices[0], &indices[1], fifo[0], sizeof fifo[0]}, b = {&indices[2], &indices[3], fifo[1], sizeof fifo[1]};
    qcom_glink_init(&g[0], a, b, NULL, NULL);
    qcom_glink_init(&g[1], b, a, NULL, NULL);
    c[0] = qcom_glink_channel(&g[0], "TEST", 256, 4, store[0], &client, (void *)0, 0);
    c[1] = qcom_glink_channel(&g[1], "TEST", 256, 4, store[1], &client, (void *)1, 1);
#define ROUNDS(n) for (int i = 0; i < 2 * (n); ++i) CHECK(qcom_glink_poll(&g[i & 1]) >= 0)
    ROUNDS(10);
    CHECK(ups[0] == 1 && ups[1] == 1);
    for (int i = 0; i < 200; ++i) {
        CHECK(!qcom_glink_send(&g[i & 1], c[i & 1], "hello", 5));
        ROUNDS(2);
    }
    CHECK(got[0] == 100 && got[1] == 100);
    CHECK(!qcom_glink_send(&g[1], c[1], "hello", 5));       // one is on its way while we close
    CHECK(!qcom_glink_close(&g[0], c[0]) && !qcom_glink_closed(c[0]) && !c[0]->up);
    ROUNDS(10);                                             // the other one offers the channel again: nobody answers
    CHECK(qcom_glink_closed(c[0]) && !c[1]->up && !c[1]->remote_open && downs[0] == 1 && downs[1] == 1 && !g[0].broken && !g[1].broken);
    CHECK(!qcom_glink_close(&g[0], c[0]));
    puts("all passed");
}
