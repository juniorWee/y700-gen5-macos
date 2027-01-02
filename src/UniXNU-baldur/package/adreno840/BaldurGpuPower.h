// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno 840 (SM8850P, gen8_2_1) GPU idle power: the GMU's out-of-band GX vote, IFPC (inter-frame power collapse),
// the AHB fence that guards GX registers while GX is down, and a CX-keeping slumber on a dark panel.
//
// Header only and free of IOKit, so the same code runs in the kernel and in the host tests
// (work/drivers/gpu-power/tests): every register access, every wait and every step that needs the rest of the driver
// goes through the injected bgp_io / bgp_ops tables. Nothing here panics, every wait has a bound, and a step that
// fails leaves the GPU in the state it is safe in (the vote held, GX on) and turns the feature off for the boot.
//
// Registers are dword indices of the GMU/AO window, as IcelandGmu.h uses them, verified against
// MiaM1ku_Y700-5th-Gen-macOS BaldurGen8Regs.h (BSD-2-Clause-Patent, this tablet) and Mesa's a6xx_gmu.xml
// variants="A8XX-" (MIT). Sequences follow, as facts: Linux a6xx_gmu.c / a8xx_gpu.c (GPL, facts only),
// mzakamin-hub_UniXNU-iceland hakios_iceland_gpu.c (BSD-2-Clause-Patent, same Adreno 840: core_oob_get/put,
// ifpc_wake, gmu_shutdown, rpmh_stop, a6xx_rpmh_start) and lenzhang_UniXNU-xiaomipad8pro A830PowerState
// (MIT, the phases and the reader gate).
#ifndef BALDUR_GPU_POWER_H
#define BALDUR_GPU_POWER_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- GMU / AO / RSCC registers (dword indices) -------------------------------------------------------------------
enum {
    BGP_GMU_PWR_COL_KEEPALIVE = 0x1f7e4,
    BGP_GMU_PWR_CLK_STATUS = 0x1f7e8,        // bits 0..1 clear: GX is on (a6xx_gmu_set_oob's wait)
    BGP_GMU_RPMH_POWER_STATE = 0x1f7e9,
    BGP_GMU_CX_FAL_INTF = 0x1f7ec,
    BGP_GMU_CX_FALNEXT_INTF = 0x1f7ed,
    BGP_GMU_CM3_SYSRESET = 0x1f800,
    BGP_GMU_HFI_CTRL_STATUS = 0x1f980,
    BGP_GMU_GMU2HOST_INTR_CLR = 0x1f991,
    BGP_GMU_GMU2HOST_INTR_INFO = 0x1f992,
    BGP_GMU_GMU2HOST_INTR_MASK = 0x1f993,
    BGP_GMU_HOST2GMU_INTR_SET = 0x1f994,
    BGP_GMU_POWER_COUNTER_ENABLE = 0x1fc10,
    BGP_GMU_AO_HOST_INTERRUPT_CLR = 0x23b04,
    BGP_GMU_AO_HOST_INTERRUPT_STATUS = 0x23b05,
    BGP_GMU_AO_HOST_INTERRUPT_MASK = 0x23b06,
    BGP_GMU_RSCC_CONTROL_REQ = 0x23b07,
    BGP_GMU_RSCC_CONTROL_ACK = 0x23b08,
    BGP_GMU_AO_GPU_CX_BUSY_STATUS = 0x23b0c,
    BGP_GMU_AO_GPU_CX_BUSY_STATUS2 = 0x23b0d,
    BGP_GMU_AO_AHB_FENCE_CTRL = 0x23b10,
    BGP_GMU_AHB_FENCE_STATUS = 0x23b13,
    BGP_GMU_AHB_FENCE_STATUS_CLR = 0x23b14,
    BGP_RSCC_STATUS0 = 0x004,                // RSCC window
    BGP_RSCC_SEQ_BUSY = 0x101
};
enum {
    BGP_OOB_GPU_SET = 1u << 30,              // HOST2GMU: take the GX vote (non-legacy request bit)
    BGP_OOB_GPU_ACK = 1u << 31,              // GMU2HOST: granted
    BGP_OOB_GPU_CLEAR = 1u << 31,            // HOST2GMU: give it back
    BGP_GX_OFF_MASK = 3u,                    // PWR_CLK_STATUS: both bits set while GX is collapsed
    BGP_CX_BUSY_GPU = 1u << 23,              // AO_GPU_CX_BUSY_STATUS: GPUBUSYIGNAHB
    BGP_CX_BUSY_CXGXCPU = 1u << 30,          // CXGXCPUBUSYIGNAHB
    BGP_RSCC_ASLEEP = 1u << 30,
    BGP_RSCC_WAKE = 1u << 1,
    BGP_FENCE_DROPPED = 1u                   // AHB_FENCE_STATUS bit 0: the last GX write was swallowed
};
// HFI id 33 (a6xx_gmu_notify_slumber's PREPARE_SLUMBER), three zero words.
enum { BGP_HFI_PREPARE_SLUMBER = 33 };

// ---- injected access ---------------------------------------------------------------------------------------------
struct bgp_io {
    void *cookie;
    int (*gmu_read32)(void *cookie, uint32_t dword, uint32_t *out);     // 0 on a completed access
    int (*gmu_write32)(void *cookie, uint32_t dword, uint32_t value);
    int (*rscc_read32)(void *cookie, uint32_t dword, uint32_t *out);
    void (*delay_us)(void *cookie, unsigned us);
    uint64_t (*now_us)(void *cookie);
};
// Everything the slumber needs from the rest of the driver. Each returns 0 on success; none may block for long.
struct bgp_ops {
    void *cookie;
    int (*hfi_prepare_slumber)(void *cookie);   // HFI 33 with three zero words
    int (*hfi_stop)(void *cookie);              // zero the HFI queue indices (a6xx_hfi_stop)
    int (*gmu_start)(void *cookie);             // igm_cold_start again on the same buffers
    int (*hfi_start)(void *cookie);             // tables, CORE_FW_START, START, the clock vote
    int (*core_init)(void *cookie);             // hw_init, ring, CP init, secure mode, interrupts
};

// ---- policy and measurement --------------------------------------------------------------------------------------
enum bgp_level {
    BGP_OFF = 0,        // the argument is absent or 0: nothing at all, not even a read
    BGP_MEASURE = 1,    // look only: busy share, idle gaps, time per clock, how long GX is actually off
    BGP_IFPC_DARK = 2,  // give the vote back only while the panel is dark
    BGP_IFPC = 3,       // give it back while the panel is lit too, with a hold when the wake is too slow or under load
    BGP_SLUMBER = 4     // and stop the GMU on a dark panel (CX, the SMMU contexts and the zap shader are kept)
};
struct bgp_policy {
    unsigned level;
    unsigned max_wake_us;      // a measured wake above this keeps the vote while the panel is lit (0: no limit)
    unsigned pause_busy_pct;   // at or above this busy share the vote is held: IFPC would only cost
    unsigned resume_ms;        // quiet time at the floor before the vote is given back again
    unsigned slumber_ms;       // dark and quiet this long before the GMU is stopped
};
static const struct bgp_policy bgp_policy_default = {BGP_OFF, 1500u, 25u, 200u, 2000u};

enum bgp_phase {
    BGP_PHASE_HELD = 0,     // the OOB vote is held: GX stays on, every GX register is reachable
    BGP_PHASE_FREE = 1,     // the vote is given back: the GMU may collapse GX between frames (IFPC)
    BGP_PHASE_DOWN = 2,     // the GMU is stopped (slumber); no GX and no GMU register means anything
    BGP_PHASE_LOST = 3      // a step failed: the vote is held again for the rest of the boot, the feature is off
};
enum bgp_gap {BGP_GAPS = 6};               // idle gap buckets: <1, <4, <16, <64, <256, >=256 ms
enum {BGP_LEVELS = 20};                    // residency per clock level (the table has 19 rows plus zero)
struct bgp_stats {
    uint64_t ticks, busy_ns, window_ns;
    uint64_t level_ns[BGP_LEVELS];
    uint64_t gap_ns[BGP_GAPS];
    uint32_t gaps[BGP_GAPS];
    uint64_t longest_gap_ns, gap_open_us;
    uint32_t gx_off_samples, gx_samples;    // PWR_CLK_STATUS sampled once a tick: how often GX was already down
    uint32_t ifpc_allows, ifpc_holds, wakes, wake_fails;
    uint32_t wake_us_max, wake_us_last;
    uint64_t wake_us_sum;
    uint32_t slumbers, slumber_fails, slumber_step, wake_step;
    uint32_t fence_dropped, fence_waits, fence_gave_up;
    uint32_t oob_slow;                      // votes that needed more than one poll
};
struct bgp_state {
    struct bgp_policy policy;
    enum bgp_phase phase;
    int held;                               // the vote is believed to be held
    unsigned holders;                       // explicit holds (recovery, register dumps, the test hang)
    uint64_t quiet_since_us, last_busy_us, last_change_us;
    struct bgp_stats s;
    unsigned fail_step;
    int lost_reason;
};

static inline void bgp_init(struct bgp_state *st, const struct bgp_policy *p, uint64_t now_us) {
    unsigned i;
    for (i = 0; i < sizeof *st; ++i) ((unsigned char *)st)[i] = 0;
    st->policy = p ? *p : bgp_policy_default;
    st->phase = BGP_PHASE_HELD;
    st->held = 1;
    st->quiet_since_us = now_us;
    st->last_busy_us = now_us;
}

// ---- the raw protocol (each wait bounded, nothing retried for ever) -----------------------------------------------
static inline int bgp_rd(const struct bgp_io *io, uint32_t dword, uint32_t *out) {
    *out = 0;
    return io->gmu_read32(io->cookie, dword, out);
}
static inline int bgp_wr(const struct bgp_io *io, uint32_t dword, uint32_t value) {
    return io->gmu_write32(io->cookie, dword, value);
}
static inline void bgp_wait(const struct bgp_io *io, unsigned us) {if (io->delay_us) io->delay_us(io->cookie, us);}
static inline uint64_t bgp_now(const struct bgp_io *io) {return io->now_us ? io->now_us(io->cookie) : 0;}

// Take the GX vote (a6xx_gmu_set_oob(GMU_OOB_GPU_SET)): request bit 30, ack bit 31, then GX reported on.
// Returns 0 when GX is on. Whatever happens the caller may not touch a GX register unless this returned 0.
static inline int bgp_oob_take(const struct bgp_io *io, struct bgp_state *st) {
    uint32_t info = 0, pwr = 0;
    unsigned poll;
    const uint64_t began = bgp_now(io);
    if (st->held) return 0;
    if (bgp_wr(io, BGP_GMU_HOST2GMU_INTR_SET, BGP_OOB_GPU_SET)) return 1;
    for (poll = 0; poll < 2000; ++poll) {           // up to 20 ms; the GMU answers in microseconds when it is awake
        if (bgp_rd(io, BGP_GMU_GMU2HOST_INTR_INFO, &info)) return 1;
        if (info & BGP_OOB_GPU_ACK) break;
        bgp_wait(io, 10);
    }
    if (poll) ++st->s.oob_slow;
    if (!(info & BGP_OOB_GPU_ACK)) {++st->s.wake_fails; return 2;}
    if (bgp_wr(io, BGP_GMU_GMU2HOST_INTR_CLR, BGP_OOB_GPU_ACK)) return 1;
    for (poll = 0; poll < 2000; ++poll) {
        if (bgp_rd(io, BGP_GMU_PWR_CLK_STATUS, &pwr)) return 1;
        if (!(pwr & BGP_GX_OFF_MASK)) break;
        bgp_wait(io, 10);
    }
    if (pwr & BGP_GX_OFF_MASK) {++st->s.wake_fails; return 3;}
    st->held = 1;
    st->phase = BGP_PHASE_HELD;
    {
        const uint64_t us = bgp_now(io) - began;
        st->s.wake_us_last = (uint32_t)(us > 0xffffffffull ? 0xffffffffull : us);
        if (st->s.wake_us_last > st->s.wake_us_max) st->s.wake_us_max = st->s.wake_us_last;
        st->s.wake_us_sum += st->s.wake_us_last;
        ++st->s.wakes;
    }
    return 0;
}
// Give the vote back (a6xx_gmu_clear_oob): the clear bit carries no handshake, an ack is only cleared if one comes.
static inline int bgp_oob_drop(const struct bgp_io *io, struct bgp_state *st) {
    uint32_t info = 0;
    unsigned poll;
    if (!st->held) return 0;
    if (bgp_wr(io, BGP_GMU_HOST2GMU_INTR_SET, BGP_OOB_GPU_CLEAR)) return 1;
    for (poll = 0; poll < 100; ++poll) {
        if (bgp_rd(io, BGP_GMU_GMU2HOST_INTR_INFO, &info)) return 1;
        if (info & BGP_OOB_GPU_ACK) break;
        bgp_wait(io, 10);
    }
    if (info & BGP_OOB_GPU_ACK) (void)bgp_wr(io, BGP_GMU_GMU2HOST_INTR_CLR, BGP_OOB_GPU_ACK);
    st->held = 0;
    st->phase = BGP_PHASE_FREE;
    ++st->s.ifpc_allows;
    return 0;
}
// The AHB fence closes while GX is down: a write to a GX register is swallowed and a read returns rubbish.
static inline int bgp_fence_open(const struct bgp_io *io) {
    if (bgp_wr(io, BGP_GMU_AHB_FENCE_STATUS_CLR, 7)) return 1;
    return bgp_wr(io, BGP_GMU_AO_AHB_FENCE_CTRL, 0);
}
static inline int bgp_fence_status(const struct bgp_io *io, int clear, uint32_t *status) {
    if (bgp_rd(io, BGP_GMU_AHB_FENCE_STATUS, status)) return 1;
    if (clear && (*status & 7u)) return bgp_wr(io, BGP_GMU_AHB_FENCE_STATUS_CLR, *status & 7u);
    return 0;
}
// What the interrupt handler does before it reads a GX register, where it cannot sleep and cannot take the vote
// (hakios_iceland_gpu.c gpu_irq): ask the GMU to keep the power on, then give the fence up to 100 us to open.
// 1: GX may be read, and the caller must call bgp_irq_release afterwards. 0: leave the GX registers alone.
static inline int bgp_irq_gate(const struct bgp_io *io, struct bgp_state *st) {
    uint32_t ctrl = 0;
    unsigned poll;
    if (st->held) return 1;
    if (st->phase == BGP_PHASE_DOWN) return 0;
    if (bgp_wr(io, BGP_GMU_PWR_COL_KEEPALIVE, 1)) return 0;
    for (poll = 0; poll < 10; ++poll) {
        if (bgp_rd(io, BGP_GMU_AO_AHB_FENCE_CTRL, &ctrl)) {ctrl = 1; break;}
        if (!ctrl) return 1;
        bgp_wait(io, 10);
    }
    (void)bgp_wr(io, BGP_GMU_PWR_COL_KEEPALIVE, 0);
    return 0;
}
static inline void bgp_irq_release(const struct bgp_io *io, struct bgp_state *st) {
    if (!st->held) (void)bgp_wr(io, BGP_GMU_PWR_COL_KEEPALIVE, 0);
}
// A hold for a thread that is about to touch GX (the live loop, a register dump, the recovery). Nested; the vote
// is kept until the last holder lets go, and a failure turns the whole feature off rather than reading rubbish.
static inline int bgp_hold(const struct bgp_io *io, struct bgp_state *st) {
    if (st->phase == BGP_PHASE_LOST) return st->held ? 0 : 1;
    ++st->holders;
    if (st->held) return 0;
    if (st->phase == BGP_PHASE_DOWN) return 1;        // only bgp_wake brings the GMU back
    if (bgp_oob_take(io, st)) {
        st->phase = BGP_PHASE_LOST;
        st->lost_reason = 1;
        return 1;
    }
    (void)bgp_fence_open(io);
    return 0;
}
static inline void bgp_release(const struct bgp_io *io, struct bgp_state *st) {
    (void)io;
    if (st->holders) --st->holders;
}

// ---- the policy: pure, so the host tests can walk it -------------------------------------------------------------
struct bgp_sample {
    uint64_t now_us;
    uint64_t window_ns, busy_ns;
    uint32_t level;          // the clock level voted for this window
    uint32_t pwr_clk;        // PWR_CLK_STATUS as read this tick (level >= 1 only)
    int pending;             // work in flight on the ring
    int submitted;           // a new submission since the last tick
    int lit;                 // the panel is on
    int input;               // a finger, a key or a pointer within the boost window
};
enum bgp_action {BGP_ACT_NONE = 0, BGP_ACT_HOLD, BGP_ACT_ALLOW, BGP_ACT_SLUMBER, BGP_ACT_WAKE};

static inline void bgp_measure(struct bgp_state *st, const struct bgp_sample *in) {
    const int busy = in->busy_ns * 100ull >= in->window_ns * 2ull || in->pending || in->submitted;
    ++st->s.ticks;
    st->s.busy_ns += in->busy_ns;
    st->s.window_ns += in->window_ns;
    st->s.level_ns[in->level < BGP_LEVELS ? in->level : BGP_LEVELS - 1] += in->window_ns;
    ++st->s.gx_samples;
    if ((in->pwr_clk & BGP_GX_OFF_MASK) == BGP_GX_OFF_MASK) ++st->s.gx_off_samples;
    if (busy) {
        if (st->s.gap_open_us) {
            const uint64_t ns = (in->now_us - st->s.gap_open_us) * 1000ull;
            unsigned b = 0;
            uint64_t edge = 1000ull * 1000ull;          // 1 ms
            while (b + 1 < BGP_GAPS && ns >= edge) {++b; edge *= 4;}
            ++st->s.gaps[b];
            st->s.gap_ns[b] += ns;
            if (ns > st->s.longest_gap_ns) st->s.longest_gap_ns = ns;
            st->s.gap_open_us = 0;
        }
        st->last_busy_us = in->now_us;
    } else if (!st->s.gap_open_us) {
        st->s.gap_open_us = in->now_us;
    }
}
// What to do this tick. Pure: no register is touched, no time is taken.
static inline enum bgp_action bgp_decide(struct bgp_state *st, const struct bgp_sample *in) {
    const struct bgp_policy *p = &st->policy;
    const uint32_t busy_pct = in->window_ns ? (uint32_t)((in->busy_ns * 100ull) / in->window_ns) : 0u;
    const int loaded = busy_pct >= p->pause_busy_pct || in->pending || in->submitted;
    int quiet_ms;
    if (p->level < BGP_IFPC_DARK || st->phase == BGP_PHASE_LOST) return BGP_ACT_NONE;
    if (loaded) st->quiet_since_us = in->now_us;
    quiet_ms = (int)((in->now_us - st->quiet_since_us) / 1000ull);
    // Nothing wakes the GPU from here. Waking restarts the GMU and the core and programs the ring again, which
    // may not happen beside a thread that is writing the ring: it is done by bgp_wake, which the driver calls
    // from the submission path (native_adreno_board_job) and from the recovery, both under the lock that keeps
    // every other ring user out.
    if (st->phase == BGP_PHASE_DOWN) return BGP_ACT_NONE;
    if (st->holders) return st->held ? BGP_ACT_NONE : BGP_ACT_HOLD;
    if (loaded) return st->held ? BGP_ACT_NONE : BGP_ACT_HOLD;
    if (in->lit) {
        // While the panel is lit a wake has to fit inside a 6 ms frame. Until one has been measured IFPC is
        // allowed and the first wakes are what measures it; once a wake is too slow the vote stays.
        if (p->level < BGP_IFPC) return st->held ? BGP_ACT_NONE : BGP_ACT_HOLD;
        if (p->max_wake_us && st->s.wake_us_max > p->max_wake_us) return st->held ? BGP_ACT_NONE : BGP_ACT_HOLD;
        if (in->input && st->held) return BGP_ACT_NONE;   // a finger on the glass: keep it on, a frame is coming
    }
    if (quiet_ms < (int)p->resume_ms) return BGP_ACT_NONE;
    if (!in->lit && p->level >= BGP_SLUMBER && quiet_ms >= (int)p->slumber_ms && !st->held) return BGP_ACT_SLUMBER;
    return st->held ? BGP_ACT_ALLOW : BGP_ACT_NONE;
}

// ---- carrying an action out --------------------------------------------------------------------------------------
// The GMU is stopped the clean way (a6xx_gmu_shutdown; hakios_iceland_gpu.c gmu_shutdown): wait for the CX side to
// go idle, stop the busy counter, PREPARE_SLUMBER over HFI, open the fence, veto the next CX fall, wait for the
// slumber, stop HFI, mask the interrupts, hold the CM3 in reset and put the RSCC to sleep. CX, the SMMU contexts and
// the authenticated zap shader stay. 0 on success, else the step it stopped at (and the GPU is left with the vote
// held and the feature off, never half down).
static inline unsigned bgp_slumber_down(const struct bgp_io *io, struct bgp_state *st, const struct bgp_ops *ops) {
    uint32_t busy = 0, status = 0;
    unsigned poll;
    if (st->phase != BGP_PHASE_FREE || st->holders) return 1;
    for (poll = 0; poll < 1000; ++poll) {                       // 100 ms, as Linux waits
        if (bgp_rd(io, BGP_GMU_AO_GPU_CX_BUSY_STATUS, &busy)) return 2;
        if (!(busy & BGP_CX_BUSY_GPU)) break;
        bgp_wait(io, 100);
    }
    if (busy & BGP_CX_BUSY_GPU) return 2;
    if (bgp_wr(io, BGP_GMU_POWER_COUNTER_ENABLE, 0)) return 3;
    if (!ops->hfi_prepare_slumber || ops->hfi_prepare_slumber(ops->cookie)) {
        (void)bgp_wr(io, BGP_GMU_AO_AHB_FENCE_CTRL, 0);
        (void)bgp_wr(io, BGP_GMU_CX_FALNEXT_INTF, 1);
        (void)bgp_wr(io, BGP_GMU_POWER_COUNTER_ENABLE, 1);
        return 4;
    }
    if (bgp_wr(io, BGP_GMU_AO_AHB_FENCE_CTRL, 0) || bgp_wr(io, BGP_GMU_CX_FALNEXT_INTF, 1)) return 5;
    for (poll = 0; poll < 1000; ++poll) {
        if (bgp_rd(io, BGP_GMU_AO_GPU_CX_BUSY_STATUS, &busy)) return 6;
        if (!(busy & BGP_CX_BUSY_CXGXCPU)) break;
        bgp_wait(io, 100);
    }
    // Linux goes on even when this one does not clear, and so do we: the GMU is told, the CM3 is about to be reset.
    if (ops->hfi_stop) (void)ops->hfi_stop(ops->cookie);
    (void)bgp_wr(io, BGP_GMU_AO_HOST_INTERRUPT_MASK, 0xffffffffu);
    (void)bgp_wr(io, BGP_GMU_GMU2HOST_INTR_MASK, 0xffffffffu);
    if (bgp_wr(io, BGP_GMU_CM3_SYSRESET, 1)) return 7;
    if (bgp_wr(io, BGP_GMU_RSCC_CONTROL_REQ, 1)) return 8;
    for (poll = 0; poll < 1000; ++poll) {
        if (io->rscc_read32(io->cookie, BGP_RSCC_STATUS0, &status)) break;
        if (status & BGP_RSCC_ASLEEP) break;
        bgp_wait(io, 10);
    }
    (void)bgp_wr(io, BGP_GMU_RSCC_CONTROL_REQ, 0);
    st->phase = BGP_PHASE_DOWN;
    st->held = 0;
    ++st->s.slumbers;
    return 0;
}
// The slumber, now. 0: down. Else the step it stopped at, and back in a state that is certainly safe: the vote held, no more slumber this boot.
static inline unsigned bgp_slumber(const struct bgp_io *io, struct bgp_state *st, const struct bgp_ops *ops) {
    const unsigned step = bgp_slumber_down(io, st, ops);
    if (!step) return 0;
    ++st->s.slumber_fails;
    st->s.slumber_step = step;
    if (bgp_oob_take(io, st)) {st->phase = BGP_PHASE_LOST; st->lost_reason = 4;}
    else {(void)bgp_fence_open(io); st->phase = BGP_PHASE_HELD;}
    if (st->policy.level > BGP_IFPC) st->policy.level = BGP_IFPC;
    return step;
}
// Back up with CX never lost, or brought back before (GpuKept.h): wake the RSCC (a6xx_rpmh_start), start the GMU's firmware again, the HFI tables and
// the clock vote, take the GX vote, then the core's own registers, ring and CP. 0 on success, else the step.
static inline unsigned bgp_slumber_up(const struct bgp_io *io, struct bgp_state *st, const struct bgp_ops *ops) {
    uint32_t status = 0, ack = 0, busy = 0;
    unsigned poll;
    if (st->phase != BGP_PHASE_DOWN) return 1;
    (void)bgp_wr(io, BGP_GMU_AO_HOST_INTERRUPT_CLR, 0xffffffffu);
    (void)bgp_wr(io, BGP_GMU_GMU2HOST_INTR_CLR, 0xffffffffu);
    (void)bgp_wr(io, BGP_GMU_CX_FALNEXT_INTF, 1);
    (void)bgp_wr(io, BGP_GMU_CX_FAL_INTF, 1);
    if (io->rscc_read32(io->cookie, BGP_RSCC_STATUS0, &status)) return 2;
    if (status & BGP_RSCC_ASLEEP) {
        if (bgp_wr(io, BGP_GMU_RSCC_CONTROL_REQ, BGP_RSCC_WAKE)) return 2;
        for (poll = 0; poll < 1000; ++poll) {
            if (bgp_rd(io, BGP_GMU_RSCC_CONTROL_ACK, &ack)) return 2;
            if (ack & BGP_RSCC_WAKE) break;
            bgp_wait(io, 10);
        }
        for (poll = 0; poll < 1000 && (ack & BGP_RSCC_WAKE); ++poll) {
            if (io->rscc_read32(io->cookie, BGP_RSCC_SEQ_BUSY, &busy)) break;
            if (!busy) break;
            bgp_wait(io, 10);
        }
        (void)bgp_wr(io, BGP_GMU_RSCC_CONTROL_REQ, 0);
        if (!(ack & BGP_RSCC_WAKE)) return 2;
    }
    if (!ops->gmu_start || ops->gmu_start(ops->cookie)) return 3;
    st->held = 0;                                   // the cold start leaves no vote behind
    if (!ops->hfi_start || ops->hfi_start(ops->cookie)) return 4;
    st->phase = BGP_PHASE_FREE;
    if (bgp_oob_take(io, st)) return 5;
    (void)bgp_fence_open(io);
    if (!ops->core_init || ops->core_init(ops->cookie)) return 6;
    st->phase = BGP_PHASE_HELD;
    st->held = 1;
    return 0;
}
// The way back from a slumber, for the driver's own paths: the submission path before it writes the ring, and the
// recovery. 0 on success; on failure the phase is LOST and the step is kept for the log.
static inline unsigned bgp_wake(const struct bgp_io *io, struct bgp_state *st, const struct bgp_ops *ops) {
    unsigned step;
    if (st->phase != BGP_PHASE_DOWN) return 0;
    step = bgp_slumber_up(io, st, ops);
    if (step) {
        st->s.wake_step = step;
        st->phase = BGP_PHASE_LOST;
        st->lost_reason = 5;
    }
    return step;
}
// One tick of the loop: measure, decide, carry out. Returns the action taken (BGP_ACT_NONE when nothing was done).
static inline enum bgp_action bgp_tick(const struct bgp_io *io, struct bgp_state *st, const struct bgp_ops *ops,
                                       const struct bgp_sample *in) {
    enum bgp_action act;
    if (st->policy.level == BGP_OFF) return BGP_ACT_NONE;
    bgp_measure(st, in);
    act = bgp_decide(st, in);
    switch (act) {
    case BGP_ACT_HOLD:
        if (bgp_oob_take(io, st)) {st->phase = BGP_PHASE_LOST; st->lost_reason = 2; st->fail_step = 1; break;}
        (void)bgp_fence_open(io);
        ++st->s.ifpc_holds;
        break;
    case BGP_ACT_ALLOW:
        if (bgp_oob_drop(io, st)) {st->phase = BGP_PHASE_LOST; st->lost_reason = 3; st->fail_step = 2;}
        break;
    case BGP_ACT_SLUMBER:
        (void)bgp_slumber(io, st, ops);
        break;
    default:
        break;
    }
    if (act != BGP_ACT_NONE) st->last_change_us = in->now_us;
    return act;
}
#ifdef __cplusplus
}
#endif
#endif
