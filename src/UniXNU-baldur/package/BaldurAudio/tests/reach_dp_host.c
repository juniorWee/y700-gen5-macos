/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Compares the DisplayPort packets with UniXNU-iceland's, word for word (dp_packets.inc). Only two words may differ: the port the answers come
 * back to, which is our own, and the token. */
#include "../BaldurAudioReach.h"
#include <stdio.h>
#include <string.h>

enum {Data = 100, Stop = 200, Close, DeviceStop, DeviceClose};
static const struct {uint32_t kind, words, word[138];} kTheirs[] = {
#include "dp_packets.inc"
};
#define PORT 0x2003u
#define TOKEN 77u

int main(void)
{
    static const char *const kNames[] = {"device open", "device log", "device log code", "device format", "device prepare", "device start", "stream open", "decoder",
                                         "converter", "channels", "stream log", "stream log code", "shared memory", "volume", "stream prepare", "stream start"};
    int bad = 0;
    unsigned steps = 0;
    for (unsigned i = 0; i < sizeof kTheirs / sizeof *kTheirs; ++i) {
        uint8_t ours[WGPR_MAX_LONG_PACKET], theirs[sizeof kTheirs[0].word];
        const uint32_t kind = kTheirs[i].kind, bytes = kTheirs[i].words * 4;
        uint32_t n, opcode = kTheirs[i].word[5], word;
        const char *name = "data";
        memcpy(theirs, kTheirs[i].word, sizeof theirs);
        if (kind < WarDpSteps) {
            n = baldur_audio_ar_dp_step(ours, sizeof ours, PORT, TOKEN, kind, &opcode);
            name = kNames[kind];
            bad |= kind != steps++;                                 /* the reference's order is the order of the numbers */
        } else if (kind < Stop) {
            n = baldur_audio_ar_dp_write(ours, sizeof ours, PORT, TOKEN, 0x1ac000000ull + (kind - Data) * 4096, 0x1234, 4096);
        } else {
            static const char *const kDown[] = {"stream stop", "stream close", "device stop", "device close"};
            name = kDown[kind - Stop];
            opcode = kind == Stop || kind == DeviceStop ? WAR_OP_GRAPH_STOP : WAR_OP_GRAPH_CLOSE;
            n = baldur_audio_ar_graph_command(ours, sizeof ours, PORT, TOKEN, opcode, kind < DeviceStop ? WAR_SG_DP : WAR_SG_DP_DEVICE);
        }
        memcpy(&word, ours + 8, 4), bad |= word != PORT;
        memcpy(&word, ours + 16, 4), bad |= word != TOKEN;
        memcpy(theirs + 8, ours + 8, 4), memcpy(theirs + 16, ours + 16, 4);
        const int ok = n == bytes && !memcmp(ours, theirs, n) && opcode == kTheirs[i].word[5];
        printf("dp %-16s %3u bytes %s\n", name, n, ok ? "same" : "DIFFERENT");
        if (!ok) bad = 1;
        for (uint32_t room = 0; room < n; room += 8) {              /* too little room: nothing, not a part */
            uint8_t small[WGPR_MAX_LONG_PACKET];
            uint32_t op;
            if (kind < WarDpSteps && baldur_audio_ar_dp_step(small, room, PORT, TOKEN, kind, &op)) bad = 1;
        }
    }
    uint8_t p[WGPR_MAX_LONG_PACKET];
    uint32_t op;
    if (steps != WarDpSteps || baldur_audio_ar_dp_step(p, sizeof p, PORT, TOKEN, WarDpSteps, &op)) bad = 1;
    printf(bad ? "FAILED\n" : "ok\n");
    return bad;
}
