// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno 840 (SM8850P, gen8_2_1) GPU recovery: what to write down when the core stops, the warm reset that brings it
// back, and the limits that stop a dying GPU from restarting for ever.
//
// Header only and free of IOKit, so the host tests (work/drivers/gpu-power/tests) drive exactly this code with a
// model of the GMU and injected failures. Every register access and every step that needs the rest of the driver
// goes through the injected tables; nothing here panics or waits without a bound.
//
// The reset is the one that another driver has actually run on this GPU: mzakamin-hub_UniXNU-iceland
// hakios_iceland_gpu.c restart_core / core_halt / core_again (BSD-2-Clause-Patent; its docs/test-results.md rst1o
// reports three restarts in ~21 ms on an Adreno 840 with no SoC reset). Facts from Linux a8xx_gpu.c a8xx_recover
// and a6xx_gpu.c (GPL, facts only). Nothing of this has been run on this tablet.
#ifndef BALDUR_GPU_RECOVER_H
#define BALDUR_GPU_RECOVER_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum bgr_mode {
    BGR_RECOVER_OFF = 0,     // the argument is absent or 0: the hang thread keeps its hands off
    BGR_RECOVER_DUMP = 1,    // write the registers down and give up: the desktop freezes as it does today
    BGR_RECOVER_WARM = 2,    // and the warm reset (SQE halt, bus halt, RBBM_SW_RESET_CMD, hw_init, CP init)
    BGR_RECOVER_GMU = 3      // and, when that fails, stop and start the GMU before trying once more
};
// The core's registers, taken before anything is reset. Pipe registers are read on BR; 0xffffffff means the read
// itself failed (the GX domain was gone), which is itself worth seeing.
struct bgr_dump {
    uint32_t rbbm_status, rbbm_status1, rbbm_gfx_status, rbbm_misc, rbbm_int0;
    uint32_t cp_global, cp_pipe, cp_hw_fault, cp_protect, cp_sqe_status, cp_sqe_cntl;
    uint32_t rptr, wptr, rb_base_lo, rb_base_hi, ib1_lo, ib1_hi, ib1_size, ib2_lo, ib2_hi, ib2_size;
    uint32_t gmu_pwr_clk, gmu_rpmh, gmu_fw_init, gmu_hfi, gmu_ao_status, gmu_cx_busy, gmu_cx_busy2;
    uint32_t gmu_fence_ctrl, gmu_fence_status;
    uint32_t gmu_tick0, gmu_tick1;         // the always-on counter twice: a GMU whose heartbeat stopped reads equal
    uint32_t smmu_gfsr, smmu_fsr, smmu_far_lo, smmu_far_hi, smmu_fsynr0, smmu_gmu_fsr;
    uint32_t fence_word, bv_fence_word, submitted;
    int gx_on;
};
// A8XX register dwords (Mesa a6xx.xml variants="A8XX-", MIT; MiaM1ku BaldurGen8Regs.h).
enum {
    BGR_RBBM_STATUS = 0x012, BGR_RBBM_STATUS1 = 0x013, BGR_RBBM_GFX_STATUS = 0x015, BGR_RBBM_MISC_STATUS = 0x01e,
    BGR_RBBM_INT_0_STATUS = 0x06a, BGR_RBBM_SW_RESET_CMD = 0x073,
    BGR_CP_RB_BASE = 0x800, BGR_CP_RB_RPTR = 0x806, BGR_CP_RB_WPTR = 0x807, BGR_CP_SQE_CNTL = 0x815,
    BGR_CP_IB1_BASE = 0x900, BGR_CP_IB1_REM_SIZE = 0x902, BGR_CP_IB2_BASE = 0x903, BGR_CP_IB2_REM_SIZE = 0x905,
    BGR_CP_PROTECT_STATUS_PIPE = 0x84f, BGR_CP_HW_FAULT_STATUS_PIPE = 0x8b3,
    BGR_CP_INTERRUPT_STATUS_GLOBAL = 0x8b5, BGR_CP_INTERRUPT_STATUS_PIPE = 0x8b7, BGR_CP_SQE_STATUS_PIPE = 0x8bb,
    BGR_RBBM_MISC_STALL = 1u << 0,      // the CP is stalled on a fence or a stream: not a hang by itself
    BGR_RBBM_INT_HANG = 1u << 23        // RBBM_INT_0 hang detect
};
struct bgr_io {
    void *cookie;
    int (*gpu_read32)(void *cookie, uint32_t dword, uint32_t *out);      // GX register, only with the vote held
    int (*gmu_read32)(void *cookie, uint32_t dword, uint32_t *out);      // always reachable while CX is on
    int (*smmu_read32)(void *cookie, uint32_t byte_offset, uint32_t *out);          // the SMMU's global space
    int (*smmu_ctx_read32)(void *cookie, unsigned bank, uint32_t byte_offset, uint32_t *out);
    void (*pipe)(void *cookie, unsigned pipe);                           // CP_APERTURE_CNTL_HOST, 0 = none
    uint32_t (*fence_word)(void *cookie, unsigned which);                // the ring's fence words from memory
};
// What the rest of the driver has to do for a restart; each returns 0 on success. None may take a lock the hang
// thread already holds (NativeAdrenoPublish holds its own while the hook runs).
struct bgr_ops {
    void *cookie;
    // 1: nobody else touches the GPU. 0: everyone back in, interrupts on again. 2: the GPU is lost, but the clock
    // thread goes back to work so the temperature is still watched; the GPU's interrupts stay masked.
    int (*quiesce)(void *cookie, int on);
    int (*gx_hold)(void *cookie);                  // take the GX vote and open the AHB fence; 0 = GX is on
    int (*halt)(void *cookie);                     // CP_SQE_CNTL 3, RBBM_GBIF_HALT and the GBIF halt dance
    int (*sw_reset)(void *cookie);                 // RBBM_SW_RESET_CMD 1, read back, 110 us, 0
    int (*hw_init)(void *cookie);                  // every hw_init register again
    int (*ring_restart)(void *cookie, uint32_t completed);
    int (*cp_init)(void *cookie);                  // SQE/AQE base, CP_SQE_CNTL 1, a fresh CP_ME_INIT, unfenced
    int (*secure)(void *cookie);                   // CP_SET_SECURE_MODE 0 (no second zap authentication)
    int (*post)(void *cookie);                     // GMEM protect, clock gating, interrupt clear and mask
    int (*gmu_restart)(void *cookie);              // the deeper way back: the GMU stopped and started again
};
struct bgr_limits {
    unsigned min_gap_ms;     // never two restarts closer than this
    unsigned per_minute;     // at most this many in any minute
    unsigned per_boot;       // and this many in the whole boot, then the GPU is given up
};
static const struct bgr_limits bgr_limits_default = {1000u, 5u, 32u};
struct bgr_state {
    unsigned mode;
    unsigned attempts, done, failed, refused;
    unsigned in_minute;
    uint64_t last_us, minute_us;
    unsigned last_step, last_path;     // 1 warm, 2 warm after a failed one, 3 the GMU way
    int given_up;
};
// May a restart be tried now? 0 no (and why is counted), 1 yes.
static inline int bgr_allowed(struct bgr_state *st, const struct bgr_limits *lim, uint64_t now_us) {
    if (st->given_up || st->mode < BGR_RECOVER_WARM) return 0;
    if (st->attempts >= lim->per_boot) {st->given_up = 1; ++st->refused; return 0;}
    if (st->last_us && now_us - st->last_us < (uint64_t)lim->min_gap_ms * 1000ull) {++st->refused; return 0;}
    if (!st->minute_us || now_us - st->minute_us >= 60ull * 1000ull * 1000ull) {
        st->minute_us = now_us;
        st->in_minute = 0;
    }
    if (st->in_minute >= lim->per_minute) {++st->refused; return 0;}
    return 1;
}
// Everything worth having before the reset writes over it. Pipe registers need the vote: with GX gone they are
// left at 0xffffffff, which says more than a made-up zero.
static inline void bgr_collect(const struct bgr_io *io, struct bgr_dump *d, int gx_on) {
    unsigned i;
    uint32_t v = 0;
    for (i = 0; i < sizeof *d; ++i) ((unsigned char *)d)[i] = 0;
    d->gx_on = gx_on;
    if (io->gmu_read32) {
        io->gmu_read32(io->cookie, 0x1f7e8, &d->gmu_pwr_clk);
        io->gmu_read32(io->cookie, 0x1f7e9, &d->gmu_rpmh);
        io->gmu_read32(io->cookie, 0x1f81c, &d->gmu_fw_init);
        io->gmu_read32(io->cookie, 0x1f980, &d->gmu_hfi);
        io->gmu_read32(io->cookie, 0x23b05, &d->gmu_ao_status);
        io->gmu_read32(io->cookie, 0x23b0c, &d->gmu_cx_busy);
        io->gmu_read32(io->cookie, 0x23b0d, &d->gmu_cx_busy2);
        io->gmu_read32(io->cookie, 0x23b10, &d->gmu_fence_ctrl);
        io->gmu_read32(io->cookie, 0x23b13, &d->gmu_fence_status);
        io->gmu_read32(io->cookie, 0x1f840, &d->gmu_tick0);
        io->gmu_read32(io->cookie, 0x1f840, &d->gmu_tick1);
    }
    if (io->fence_word) {
        d->fence_word = io->fence_word(io->cookie, 0);
        d->bv_fence_word = io->fence_word(io->cookie, 1);
        d->submitted = io->fence_word(io->cookie, 2);
    }
    if (io->smmu_read32) io->smmu_read32(io->cookie, 0x48, &d->smmu_gfsr);      // SMMU_GFSR, global space
    if (io->smmu_ctx_read32) {
        io->smmu_ctx_read32(io->cookie, 0, 0x58, &d->smmu_fsr);                 // the GPU's context bank
        io->smmu_ctx_read32(io->cookie, 0, 0x60, &d->smmu_far_lo);
        io->smmu_ctx_read32(io->cookie, 0, 0x64, &d->smmu_far_hi);
        io->smmu_ctx_read32(io->cookie, 0, 0x68, &d->smmu_fsynr0);
        io->smmu_ctx_read32(io->cookie, 1, 0x58, &d->smmu_gmu_fsr);             // the GMU's
    }
    if (!gx_on || !io->gpu_read32) return;
#define BGR_GX(field, reg) do {v = 0xffffffffu; if (!io->gpu_read32(io->cookie, (reg), &v)) d->field = v; \
    else d->field = 0xffffffffu;} while (0)
    BGR_GX(rbbm_status, BGR_RBBM_STATUS);
    BGR_GX(rbbm_status1, BGR_RBBM_STATUS1);
    BGR_GX(rbbm_gfx_status, BGR_RBBM_GFX_STATUS);
    BGR_GX(rbbm_misc, BGR_RBBM_MISC_STATUS);
    BGR_GX(rbbm_int0, BGR_RBBM_INT_0_STATUS);
    BGR_GX(cp_global, BGR_CP_INTERRUPT_STATUS_GLOBAL);
    BGR_GX(cp_sqe_cntl, BGR_CP_SQE_CNTL);
    BGR_GX(rptr, BGR_CP_RB_RPTR);
    BGR_GX(wptr, BGR_CP_RB_WPTR);
    BGR_GX(rb_base_lo, BGR_CP_RB_BASE);
    BGR_GX(rb_base_hi, BGR_CP_RB_BASE + 1);
    if (io->pipe) io->pipe(io->cookie, 1);                                      // BR
    BGR_GX(cp_pipe, BGR_CP_INTERRUPT_STATUS_PIPE);
    BGR_GX(cp_hw_fault, BGR_CP_HW_FAULT_STATUS_PIPE);
    BGR_GX(cp_protect, BGR_CP_PROTECT_STATUS_PIPE);
    BGR_GX(cp_sqe_status, BGR_CP_SQE_STATUS_PIPE);
    BGR_GX(ib1_lo, BGR_CP_IB1_BASE);
    BGR_GX(ib1_hi, BGR_CP_IB1_BASE + 1);
    BGR_GX(ib1_size, BGR_CP_IB1_REM_SIZE);
    BGR_GX(ib2_lo, BGR_CP_IB2_BASE);
    BGR_GX(ib2_hi, BGR_CP_IB2_BASE + 1);
    BGR_GX(ib2_size, BGR_CP_IB2_REM_SIZE);
    if (io->pipe) io->pipe(io->cookie, 0);
#undef BGR_GX
}
// True when the core is merely stalled and not hung: a CP waiting on a fence or a stream sets RBBM_MISC_STATUS
// bit 0, and acting on that alone resets a GPU that was going to finish (hakios_iceland_gpu.c's rule).
static inline int bgr_stalled_not_hung(const struct bgr_dump *d) {
    return d->gx_on && (d->rbbm_misc & BGR_RBBM_MISC_STALL) && d->rbbm_misc != 0xffffffffu;
}
// The restart itself. Returns 0 when the core runs again, else the step it stopped at:
//   1 quiesce  2 no GX  3 halt  4 reset  5 hw_init  6 ring  7 CP init  8 secure mode  9 post  10 GMU restart
// A failure leaves everybody else locked out (the caller poisons the submit side and falls back to software
// drawing); success lets them back in. Never loops: each ops call is tried once per path.
static inline unsigned bgr_restart(const struct bgr_ops *ops, struct bgr_state *st, uint32_t completed,
                                   uint64_t now_us) {
    unsigned step = 0;
    int second = 0;
    ++st->attempts;
    ++st->in_minute;
    st->last_us = now_us;
    if (!ops->quiesce || ops->quiesce(ops->cookie, 1)) {st->last_step = 1; ++st->failed; return 1;}
    for (;;) {
        step = 0;
        if (!ops->gx_hold || ops->gx_hold(ops->cookie)) step = 2;
        else if (!ops->halt || ops->halt(ops->cookie)) step = 3;
        else if (!ops->sw_reset || ops->sw_reset(ops->cookie)) step = 4;
        else if (!ops->hw_init || ops->hw_init(ops->cookie)) step = 5;
        else if (!ops->ring_restart || ops->ring_restart(ops->cookie, completed)) step = 6;
        else if (!ops->cp_init || ops->cp_init(ops->cookie)) step = 7;
        else if (!ops->secure || ops->secure(ops->cookie)) step = 8;
        else if (ops->post && ops->post(ops->cookie)) step = 9;
        st->last_path = second ? 3 : 1;
        if (!step) break;
        // The warm reset did not take. With baldur-gpurecover=3 the GMU is stopped and started once, which is the
        // only way back when the CP is beyond a register reset; then the same steps run again, exactly once.
        if (second || st->mode < BGR_RECOVER_GMU || !ops->gmu_restart) break;
        second = 1;
        if (ops->gmu_restart(ops->cookie)) {step = 10; break;}
    }
    st->last_step = step;
    if (step) {
        ++st->failed;
        if (st->failed >= 2) st->given_up = 1;     // two restarts that did not work: the GPU is not coming back
        (void)ops->quiesce(ops->cookie, 2);        // the GPU is lost; the clock thread still watches the heat
        return step;
    }
    ++st->done;
    if (ops->quiesce(ops->cookie, 0)) {st->last_step = 1; ++st->failed; return 1;}
    return 0;
}
#ifdef __cplusplus
}
#endif
#endif
