// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno 840: when is a piece of GPU work that does not finish a hang?
//
//   baldur-gpuhang-mode=0  or absent: the rule of NativeAdrenoSubmit::hangCheck, unchanged. Every 500 ms it looks where the command
//                          processor stands. Standing still from one look to the next is a hang, and so is a third look with progress. A single
//                          compute dispatch, during which the command processor always stands still, gets 0.5 to 1.5 s.
//   baldur-gpuhang-mode=2  the rule below. While the status register says that something behind the command processor is at work, a job gets
//                          30 s; when nothing is, two looks in a row (0.5 s) are enough. After a restart the other queued jobs of the program
//                          that hung the GPU are thrown away too, so that each cannot hang it again; everybody else's run as before.
//   baldur-gpuhang-long=<s> how long a working job may take, 1 to 600 s; absent: 30. The cap is only there against a shader that never ends:
//                          a tablet capped by heat to 900 MHz makes 12 s of a 9.8 s job, and a film's export or a large blur takes longer.
//
// The rule is counhopig's (xiaomipad-8pro-macos-linux ffa618c, BSD-2-Clause-Patent, for the Adreno 830), written anew for this driver. Two things
// differ. It looks every 250 ms there and every 500 ms here, so "0.5 s without work" is counted from the first look that saw none, not from the last
// that saw some: one unlucky look never decides. And a program is not locked out after three hangs.
//
// Header only and free of IOKit: the host tests (work/drivers/gpuhang/tests) drive exactly this code.
#ifndef BALDUR_GPU_HANG_H
#define BALDUR_GPU_HANG_H
#include <stdint.h>

enum {
    BGH_MODE_OLD = 0,
    BGH_MODE_BUSY = 2,
    // RBBM_STATUS (dword 0x012 on A8xx) bit 22, GPU_BUSY_IGN_AHB_CP: busy, the register bus and the command processor left out. Mesa's a6xx.xml has
    // the bit at the same place in its separate A8XX description, although most bits around it moved.
    BGH_STATUS_WORKING = 1u << 22,
    BGH_CP_WORDS = 11,             // NativeAdrenoRing::progressState (6) and bvProgressState (5)
    BGH_PROGRESS_RETRIES = 3,      // as msm's DRM_MSM_HANGCHECK_PROGRESS_RETRIES
    BGH_WORKING_US = 30000000,     // no job may work longer than this without a finished fence (bgh_state.working_us, when it is set)
    BGH_IDLE_US = 400000,          // two looks in a row: the period is 500 ms, less the time a look can wait for the driver's lock
    BGH_PERIOD_US = 500000,
    BGH_ASK_US = 60000000          // how long waiters ask the kernel after jobs were thrown away (longer than the 30 s a program waits)
};
enum bgh_verdict { BGH_GO_ON = 0, BGH_HUNG_IDLE = 1, BGH_HUNG_WORKING = 2 };

struct bgh_state {
    int armed;                     // work is pending and was seen at least once
    int idle;                      // the last look saw nothing at work; idle_us is the first such look in a row
    uint32_t fence;                // the last finished fence at that time
    unsigned retries;              // looks that saw the command processor move, of BGH_PROGRESS_RETRIES
    uint32_t cp[BGH_CP_WORDS];
    uint64_t now_us, armed_us, progress_us, idle_us;
    uint64_t working_us;           // how long a working job may take; 0: BGH_WORKING_US. Set once, from baldur-gpuhang-long; no look changes it
    // For the log only.
    unsigned looks, working, old_retries;
    int old_rule;                  // today's rule would have restarted the GPU by now
    uint32_t status;               // the last status word
};

// Nothing is pending. The next job starts from the beginning, however long the GPU has rested.
static inline void bgh_rest(struct bgh_state *s) { s->armed = 0; }

// How long a working job may take: the word's figure, else the default. The one place that reads working_us.
static inline uint64_t bgh_working_us(const struct bgh_state *s) { return s->working_us ? s->working_us : BGH_WORKING_US; }

// One look while work is pending. now_us 0: there is no clock, and a look counts as one period.
static inline enum bgh_verdict bgh_look(struct bgh_state *s, uint64_t now_us, uint32_t fence, const uint32_t cp[BGH_CP_WORDS], uint32_t status) {
    const int working = (status & BGH_STATUS_WORKING) != 0;
    int moved = 0;
    unsigned i;
    if (!now_us) now_us = s->now_us + BGH_PERIOD_US;
    s->now_us = now_us;
    if (!s->armed || fence != s->fence) {
        s->armed = 1;
        s->fence = fence;
        s->retries = 0;
        s->armed_us = s->progress_us = now_us;
        s->looks = s->working = 0;
        s->old_retries = 0;
        s->old_rule = 0;
        s->idle = 0;
        moved = 1;                 // the words kept are another job's
    }
    for (i = 0; i < BGH_CP_WORDS; ++i) {
        if (cp[i] != s->cp[i]) moved = 1;
        s->cp[i] = cp[i];
    }
    s->status = status;
    ++s->looks;
    if (s->looks == 2) s->old_retries = 1;      // today's rule compares its second look with words of an earlier job: that counts as progress
    else if (s->looks > 2) {
        if (!moved || s->old_retries >= BGH_PROGRESS_RETRIES) s->old_rule = 1;
        else ++s->old_retries;
    }
    if (working) {
        ++s->working;
        s->idle = 0;
    } else if (!s->idle) {
        s->idle = 1;
        s->idle_us = now_us;
    }
    if (s->looks == 1) return BGH_GO_ON;
    if (moved && s->retries < BGH_PROGRESS_RETRIES) {
        ++s->retries;
        s->progress_us = now_us;
        if (s->idle) s->idle_us = now_us;
        return BGH_GO_ON;
    }
    if (s->idle && now_us - s->idle_us >= BGH_IDLE_US) return BGH_HUNG_IDLE;
    if (now_us - s->progress_us >= bgh_working_us(s)) return BGH_HUNG_WORKING;
    return BGH_GO_ON;
}
#endif
