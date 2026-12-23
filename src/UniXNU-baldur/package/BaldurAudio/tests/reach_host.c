/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Compares every packet with UniXNU-wuji's original builder (WujiAudioReach.c, device-verified). Built only when that source is there:
 * -DORIGINAL='"path/WujiAudioReach.h"', linked with path/WujiAudioReach.c. Prints the packets the driver sends. */
#include ORIGINAL
#define WarFormat BaFormat
#define WarI2s BaI2s
#define WarAnswer BaAnswer
#define WarUnknown BaUnknown
#define WarBasicResult BaBasicResult
#define WarMapped BaMapped
#define WarWriteDone BaWriteDone
#define WarReadDone BaReadDone
#define WarFrameworkState BaFrameworkState
#define WarPrmDone BaPrmDone
#define WarBad BaBad
#include "../BaldurAudioReach.h"
#undef WarFormat
#undef WarI2s
#undef WarAnswer
#undef WarUnknown
#undef WarBasicResult
#undef WarMapped
#undef WarWriteDone
#undef WarReadDone
#undef WarFrameworkState
#undef WarPrmDone
#undef WarBad
#include <stdio.h>
#include <string.h>

static int bad;
static void same(const char *what, const uint8_t *a, uint32_t n, const uint8_t *b, uint32_t m)
{
    const int ok = n && n == m && !memcmp(a, b, n);
    printf("%-22s %3u bytes %s\n", what, n, ok ? "same" : "DIFFERENT");
    if (!ok) bad = 1;
}
#define BOTH(name, ...) do {uint8_t a[512] = {0}, b[512] = {0}; const uint32_t n = baldur_audio_##name(a, sizeof a, __VA_ARGS__), m = wuji_##name(b, sizeof b, __VA_ARGS__); same(#name, a, n, b, m);} while (0)

int main(void)
{
    const BaFormat bs = {48000, 16, 2}, bd = {48000, 32, 2}; const BaI2s bi = {WAR_I2S_PRIMARY, WAR_I2S_SD1, WAR_WS_INTERNAL};
    const WarFormat ws = {48000, 16, 2}, wd = {48000, 32, 2}; const WarI2s wi = {0, 2, 1};
    BOTH(gpr_spf_query, 0x2001, 1);
    BOTH(ar_open_speaker_device, 0x2001, 2);
    {uint8_t a[512] = {0}, b[512] = {0}; same("ar_config_speaker_dev", a, baldur_audio_ar_config_speaker_device(a, 512, 0x2001, 3, &bd, &bi), b, wuji_ar_config_speaker_device(b, 512, 0x2001, 3, &wd, &wi));}
    BOTH(ar_open_playback_stream, 0x2001, 4);
    {uint8_t a[512] = {0}, b[512] = {0}; same("ar_config_playback_str", a, baldur_audio_ar_config_playback_stream(a, 512, 0x2001, 5, &bs, &bd), b, wuji_ar_config_playback_stream(b, 512, 0x2001, 5, &ws, &wd));}
    {uint8_t a[512] = {0}, b[512] = {0}; same("ar_config_playback_shm", a, baldur_audio_ar_config_playback_shmem(a, 512, 0x2001, 6, &bs), b, wuji_ar_config_playback_shmem(b, 512, 0x2001, 6, &ws));}
    const uint32_t ops[] = {WAR_OP_GRAPH_PREPARE, WAR_OP_GRAPH_START, WAR_OP_GRAPH_STOP, WAR_OP_GRAPH_CLOSE};
    for (unsigned i = 0; i < 4; ++i) {BOTH(ar_graph_command, 0x2001, 7 + i, ops[i], WAR_SG_SPEAKER); BOTH(ar_graph_command, 0x2001, 7 + i, ops[i], WAR_SG_PLAY);}
    BOTH(ar_map, 0x2001, 20, 0x1ac000000ull, 0x10000);
    BOTH(ar_write, 0x2001, 21, 0x1ac000780ull, 0x1234, 1920);
    BOTH(ar_prm_clock, WAR_PRM_IID, 22, WAR_CLK_PRI_MI2S_IBIT, 3072000, WAR_CLK_ATTR_COUPLE_NO);
    BOTH(ar_prm_clock, WAR_PRM_IID, 23, WAR_CLK_PRI_MI2S_IBIT, 0, 0);
    BOTH(ar_prm_vote, WAR_PRM_IID, 24, WAR_HW_MACRO, 1);
    BOTH(ar_prm_vote, WAR_PRM_IID, 25, WAR_HW_DCODEC, 0);
    /* The parser on noise: never reads outside, always the same answer. */
    uint32_t seed = 7;
    for (int i = 0; i < 2000000; ++i) {
        uint8_t p[64]; for (unsigned k = 0; k < sizeof p; ++k) p[k] = (uint8_t)((seed = seed * 1664525u + 1013904223u) >> 24);
        const uint32_t n = seed % 65;
        if (i & 1) {const uint32_t w = 6u << 4 | n << 8; memcpy(p, &w, 4); const uint32_t op[] = {WGPR_OP_BASIC_RESULT, WAR_OP_WRITE_DONE, WAR_OP_MEM_MAP_DONE, WGPR_OP_APM_SPF_STATE, WAR_OP_PRM_REQUEST_DONE}; memcpy(p + 20, &op[(seed >> 8) % 5], 4);}
        BaAnswer a; WarAnswer b;
        /* The original does not know the answer to a read (reach_mic_host.c compares it); everything else is the same. */
        const int ra = baldur_audio_ar_parse(p, n, &a), rb = wuji_ar_parse(p, n, &b);
        if (ra == BaReadDone || a.opcode == WAR_OP_READ_DONE) continue;
        if (ra != rb || a.opcode != b.opcode || a.token != b.token || a.src_port != b.src_port || a.dst_port != b.dst_port || a.result_opcode != b.result_opcode ||
            a.status != b.status || a.handle != b.handle || a.address != b.address || a.bytes) {printf("parser differs\n"); bad = 1; break;}
    }
    printf(bad ? "FAILED\n" : "ok\n");
    return bad;
}
