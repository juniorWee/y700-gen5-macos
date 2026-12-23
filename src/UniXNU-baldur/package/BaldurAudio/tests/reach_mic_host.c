/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Compares the capture packets with UniXNU-sheng's builder (package/BaldurQcom/ShengAudioReach.c; UniXNU-iceland records on this SoC with
 * it). Only the numbers of the two graphs differ: iceland's instead of sheng's, put into sheng's packets here. */
#include "ShengAudioReach.h"
#include "../BaldurAudioReach.h"
#include <stdio.h>
#include <string.h>

static int bad;
static void same(const char *what, const uint8_t *a, uint32_t n, uint8_t *b, uint32_t m)
{
    for (uint32_t i = 0; i + 4 <= m; i += 4) {
        uint32_t w;
        memcpy(&w, b + i, 4);
        w = w == AR_SG_CAPTURE ? WAR_SG_CAPTURE : w == AR_SG_MIC ? WAR_SG_MIC : w;
        memcpy(b + i, &w, 4);
    }
    const int ok = n && n == m && !memcmp(a, b, n);
    printf("%-26s %3u bytes %s\n", what, n, ok ? "same" : "DIFFERENT");
    if (!ok) bad = 1;
}
#define BOTH(name, args_a, args_b) do {uint8_t a[512] = {0}, b[512] = {0}; const uint32_t n = baldur_audio_##name args_a, m = name args_b; same(#name, a, n, b, m);} while (0)

int main(void)
{
    const WarFormat ours = {48000, 16, 2};
    const ArFormat theirs = {48000, 16, 2};
    BOTH(ar_open_mic_device, (a, 512, 0x2002, 1), (b, 512, 0x2002, 1));
    BOTH(ar_open_capture_stream, (a, 512, 0x2002, 2), (b, 512, 0x2002, 2));
    BOTH(ar_config_mic_device, (a, 512, 0x2002, 3, &ours, 3), (b, 512, 0x2002, 3, &theirs, 3));
    BOTH(ar_config_capture_stream, (a, 512, 0x2002, 4, &ours), (b, 512, 0x2002, 4, &theirs));
    BOTH(ar_read, (a, 512, 0x2002, 5, 0x1ac010000ull + 7680, 0x1234, 7680), (b, 512, 0x2002, 5, 0x1ac010000ull + 7680, 0x1234, 7680));
    BOTH(ar_map, (a, 512, 0x2002, 6, 0x1ac010000ull, 0x10000), (b, 512, 0x2002, 6, 0x1ac010000ull, 0x10000));
    BOTH(ar_prm_clock, (a, 512, WAR_PRM_IID, 7, WAR_CLK_TX_CORE_MCLK, 19200000, WAR_CLK_ATTR_COUPLE_NO), (b, 512, AR_PRM_IID, 7, AR_CLK_TX_CORE_MCLK, 19200000));
    BOTH(ar_prm_clock, (a, 512, WAR_PRM_IID, 8, WAR_CLK_TX_CORE_MCLK, 0, 0), (b, 512, AR_PRM_IID, 8, AR_CLK_TX_CORE_MCLK, 0));
    static const uint32_t ops[4] = {WAR_OP_GRAPH_PREPARE, WAR_OP_GRAPH_START, WAR_OP_GRAPH_STOP, WAR_OP_GRAPH_CLOSE};
    for (unsigned i = 0; i < 4; ++i) {
        BOTH(ar_graph_command, (a, 512, 0x2002, 9, ops[i], WAR_SG_MIC), (b, 512, 0x2002, 9, ops[i], AR_SG_MIC));
        BOTH(ar_graph_command, (a, 512, 0x2002, 9, ops[i], WAR_SG_CAPTURE), (b, 512, 0x2002, 9, ops[i], AR_SG_CAPTURE));
    }
    /* A buffer that comes back, whole and cut anywhere, with any content. */
    uint32_t seed = 11;
    for (int i = 0; i < 500000; ++i) {
        uint8_t p[80];
        for (unsigned k = 0; k < sizeof p; ++k) p[k] = (uint8_t)((seed = seed * 1664525u + 1013904223u) >> 24);
        const uint32_t n = seed % 81, w = 6u << 4 | n << 8, op = WAR_OP_READ_DONE;
        memcpy(p, &w, 4);
        memcpy(p + 20, &op, 4);
        WarAnswer a;
        ArAnswer b;
        const int ra = baldur_audio_ar_parse(p, n, &a), rb = ar_parse(p, n, &b);
        if ((ra == WarReadDone) != (rb == ArReadDone) || (ra == WarBad) != (rb < 0) ||
            (ra == WarReadDone && (a.status != b.status || a.address != b.address || a.handle != b.handle || a.bytes != b.data_bytes || a.token != b.token || a.dst_port != b.dst_port))) {
            printf("parser differs (%u bytes: %d, %d)\n", n, ra, rb);
            bad = 1;
            break;
        }
    }
    printf(bad ? "FAILED\n" : "ok\n");
    return bad;
}
