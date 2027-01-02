// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of what the drivers share towards the power controller: whose turn it is (RpmhTurn.h), and the highest of what each needs (Sm8750MmVotes.h).
// cc -std=c11 -Wall -Wextra -I.. shared_requests.c ../RpmhTurn.c -o /tmp/shared_requests && /tmp/shared_requests
#include "RpmhTurn.h"
#include "Sm8750MmVotes.h"
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

extern volatile uint32_t sm8750_mm_votes_owner, sm8750_mm_votes[SM8750_MM_WORDS];
static int failed;
#define CHECK(ok) do {if (!(ok)) {printf("FAILED line %d: %s\n", __LINE__, #ok); ++failed;}} while (0)

static uint32_t held[SM8750_MM_RESOURCES], sent, refuses;
static uint32_t address(void *c, unsigned r) { (void)c; return 0x30000 + 0x10 * r; }
static int level(void *c, unsigned r, uint32_t wanted, uint32_t *index)
{
    static const uint32_t levels[] = {0, 48, 52, 56, 64, 128, 192, 256, 320, 384};
    (void)c, (void)r;
    for (*index = 0; levels[*index] < wanted;) if (++*index == 10) return -1;
    return 0;
}
static int send(void *c, const Sm8750MmCmd *commands, unsigned count)
{
    (void)c;
    for (unsigned i = 0; i < count; ++i) {
        if (refuses && i == refuses - 1) return -1;                                             // so many went through, not this one
        held[(commands[i].addr - 0x30000) / 0x10] = commands[i].data;
        ++sent;
    }
    return 0;
}
static void pause_(void *c, uint32_t ms) { (void)c, (void)ms; }

static int ask(unsigned client, uint32_t mxc, uint32_t mmcx, uint32_t floor)
{
    const Sm8750MmVotesOps ops = {NULL, address, level, send, pause_, NULL};
    Sm8750MmVotes v = {0};
    v.words = sm8750_mm_votes, v.lock = &sm8750_mm_votes_owner, v.tag = 1 + client, v.client = client, v.ops = &ops;
    v.floor[SM8750_MM_MXC] = v.floor[SM8750_MM_MMCX] = floor;
    return sm8750_mm_votes_rails(&v, mxc, mmcx);
}
static int are(uint32_t mxc, uint32_t mmcx) { return held[SM8750_MM_MXC] == mxc && held[SM8750_MM_MMCX] == mmcx; }

static volatile int inside, together;
static void nap(void) { usleep(200); }
static void *sender(void *mark)
{
    for (int i = 0; i < 300; ++i) {
        if (baldur_turn_take((uint32_t)(uintptr_t)mark, nap)) return "never";
        if (__atomic_add_fetch(&inside, 1, __ATOMIC_ACQ_REL) != 1) together = 1;
        usleep(20);
        __atomic_sub_fetch(&inside, 1, __ATOMIC_ACQ_REL);
        baldur_turn_give((uint32_t)(uintptr_t)mark);
    }
    return NULL;
}
static void at_once(void) {}

int main(void)
{
    // A camera and the video core without a display that asks: the floor that they declare for it stays.
    CHECK(!ask(SM8750_MM_VIDEO, 128, 64, 384) && are(9, 9));
    CHECK(!ask(SM8750_MM_VIDEO, 0, 0, 384) && are(9, 9));
    // The display asks for itself: pictures, dark, pictures.
    CHECK(!ask(SM8750_MM_DISPLAY, 384, 384, 0) && are(9, 9));
    CHECK(!ask(SM8750_MM_DISPLAY, 56, 56, 0) && are(3, 3));
    // In the dark each of the others gets what it needs, and it is gone with it, whatever floor it declares.
    CHECK(!ask(SM8750_MM_VIDEO, 128, 64, 384) && are(5, 4));
    CHECK(!ask(SM8750_MM_CAMERA, 384, 384, 384) && are(9, 9));
    CHECK(!ask(SM8750_MM_VIDEO, 0, 0, 384) && are(9, 9));
    CHECK(!ask(SM8750_MM_CAMERA, 0, 0, 384) && are(3, 3));
    CHECK(!ask(SM8750_MM_DISPLAY, 384, 384, 0) && are(9, 9));
    // Only what changes is sent.
    const uint32_t before = sent;
    CHECK(!ask(SM8750_MM_DISPLAY, 384, 384, 0) && sent == before);
    // Half of a request goes through. Both have to be sent again, although one asks for what it asked for before.
    refuses = 2;
    CHECK(ask(SM8750_MM_DISPLAY, 56, 56, 0) && are(3, 9));
    refuses = 0;
    CHECK(sm8750_mm_votes[sm8750_mm_need_index(SM8750_MM_MXC, SM8750_MM_DISPLAY)] == 384);
    CHECK(!ask(SM8750_MM_DISPLAY, 384, 384, 0) && are(9, 9) && !sm8750_mm_votes_owner);

    // Three senders, one slot.
    pthread_t t[3];
    static const uint32_t marks[3] = {BALDUR_TURN_USB, BALDUR_TURN_RADIO, BALDUR_TURN_DISPLAY};
    for (int i = 0; i < 3; ++i) pthread_create(&t[i], NULL, sender, (void *)(uintptr_t)marks[i]);
    for (int i = 0; i < 3; ++i) {
        void *said;
        pthread_join(t[i], &said);
        CHECK(!said);
    }
    CHECK(!together && !sm8750_rpmh_drv2_owner);
    // Somebody who never gives it back: told who, and it is not taken from them.
    CHECK(!baldur_turn_take(BALDUR_TURN_USB, at_once) && baldur_turn_take(BALDUR_TURN_RADIO, at_once) == BALDUR_TURN_USB);
    baldur_turn_give(BALDUR_TURN_RADIO);
    CHECK(sm8750_rpmh_drv2_owner == BALDUR_TURN_USB);
    baldur_turn_give(BALDUR_TURN_USB);
    CHECK(!sm8750_rpmh_drv2_owner);
    puts(failed ? "FAILED" : "shared requests: all good");
    return failed != 0;
}
