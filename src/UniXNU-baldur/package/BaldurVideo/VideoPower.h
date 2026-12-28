// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
// Sm8750Video V1 (sm8750-video=2): the video core powered on and off in Linux's VPU 3.5 order, at the lowest operating point (PLL0
// 720 MHz, mvs0 / 3 = 240 MHz, MXC svs). Portable (host tests in tests/bringup_host.cpp against a register model that refuses an
// access to a block whose rail, GDSC or clock is off, and that can make every wait fail).
//
// The specification (GPL-2.0, read only; nothing copied): iris_vpu_common.c iris_vpu_power_on / iris_vpu_power_off /
// iris_vpu35_vpu4x_power_on_controller / _power_off_controller / iris_vpu_power_off_hw / iris_vpu_set_preset_registers,
// iris_vpu3x.c iris_vpu35_power_on_hw / iris_vpu35_power_off_hw / iris_vpu33_power_off_hardware, iris_resources.c; for what the
// clock framework does underneath: videocc-sm8750.c, gcc-sm8750.c, clk-alpha-pll.c (Taycan ELU = Lucid EVO ops), clk-rcg2.c
// (shared RCG), clk-branch.c, gdsc.c, common.c qcom_cc_really_probe, reset.c qcom_reset.
//
// On (each step only what is not on yet; a step that fails powers everything down again before it returns):
//   10 rails: MXC svs, MMCX max(low_svs, the display floor) (VideoRpmh.h)     11 bus: BCM MM1 on
//   12 GCC: gcc_video_ahb_clk and gcc_video_xo_clk on if they are not (Linux turns them on at probe and never off; so do we)
//   13 VIDEO_CC as its probe leaves it (once per boot): PLL0's configuration when the PLL is not running, the three critical
//      branches, the shifter/spare bits, both GDSCs' wait values (HW control and SW override off)
//   14 controller GDSC MVS0C: out of collapse, CFG POWER_UP_COMPLETE (2 ms), RETAIN_FF
//   15 controller clocks: GCC AXI1; PLL0 (calibration if PCAL_NOT_DONE, RESET_N, RUN, LOCK_DET (1.5 ms), outputs); mvs0_clk_src on
//      PLL0 / 1 (forced root, CFG, UPDATE (0.5 ms)); the mvs0 divider must give 240 MHz; MVS0C free-running, MVS0C (halt 0.2 ms)
//   16 codec GDSC MVS0, as 14                                                     17 codec clocks: GCC AXI0, MVS0 free-running
//      (memory enable + ack, then the branch), MVS0
//   18 WRAPPER_CORE_CLOCK_CONFIG = 0 (the core clock runs). The A2H/watchdog interrupt stays masked: V1-V3 poll.
// Off (Linux's order; each part only for what is on; a wait that fails is reported and the rest still runs, as Linux does):
//   20 codec: if CORE_POWER_STATUS says powered: clock config, the four pipes idle (20 ms), the MVP NoC low-power handshake (1000
//      tries), its ack (2 ms), the AHB bridge reset; then MVS0 out of hardware mode, MVS0 collapsed (2 ms), MVS0 off, MVS0 free-running
//      off (memory first), GCC AXI0 off
//   21 controller: X2RPMH masked, the CPU NoC low-power handshake (2 ms), the video-ctl NoC handshake (1000 tries) and its ack, the
//      debug bridge; then MVS0C off, MVS0C free-running off, the RCG parked on XO, PLL0 standby, GCC AXI1 off, MVS0C collapsed,
//      the four resets (GCC AXI0/AXI1 ARES, VIDEO_CC MVS0C/MVS0 free-running ARES: assert, 1 us, deassert; SM8850: all four together, 400 us)
//   22 both GDSCs read back collapsed (before the rails go: VIDEO_CC is not read without them)    23 MM1 off, then the rails
#pragma once
#include <stdint.h>
#include "VideoRpmh.h"
#include "VideoSurvey.h"

namespace sm8750video {

struct PowerState {
  SocProfile soc = SocProfile::Sm8750;
  bool pasUnloaded = false; // PAS shutdown revokes CPU_CS access on this board.
  bool ccConfigured = false;     // VIDEO_CC's probe-time set-up done (kept across cycles, as Linux does it once)
  bool gccAhbOn = false, gccXoOn = false;   // we turned them on (and leave them on)
  bool railsUp = false, busOn = false;
  bool ctrlGdsc = false, axi1 = false, pll = false, rcg = false, ctrlFreerun = false, ctrlClk = false;
  bool codecGdsc = false, axi0 = false, codecFreerun = false, codecClk = false, hwMode = false;
  // SM8850 Iris VPU 4.0 extra PLLs, RCGs, GDSCs, clocks, and EFUSE monitor snapshot.
  uint32_t efuse = 0;
  bool pll1 = false, pll2 = false, pll3 = false;
  bool rcgMvs0 = false, rcgMvs0b = false, rcgMvs0a = false;
  bool vpp0Gdsc = false, vpp1Gdsc = false, apvGdsc = false;
  bool bseClk = false, vpp0Clk = false, vpp1Clk = false, apvClk = false;
  bool hwModeVpp0 = false, hwModeVpp1 = false, hwModeApv = false;
  bool on = false;               // everything of 10-18 done
  unsigned oppIndex = 0;         // last confirmed PLL kVideoOpps index (0 = 240 MHz)
  unsigned railOppIndex = 0;     // last confirmed RPMh rail kVideoOpps index
  bool pllDirty = false;         // PLL MMIO L/ALPHA may diverge from oppIndex after a fault
  int failedStep = 0, error = kOk;
  uint32_t failedValue = 0;      // the register value the failed wait last read
  // Off-side events (Linux goes on past them; they are reported).
  uint32_t offWarnings = 0;
  const char *lastWarning = nullptr;
};

template <class O>
class Power {
 public:
  Power(O &ops, const rpmh::Resources &res, rpmh::Votes &votes, PowerState &st) : ops(ops), res(res), votes(votes), st(st) {}
  O &ops;
  const rpmh::Resources &res;
  rpmh::Votes &votes;
  PowerState &st;
  int stopAt = 0;   // sm8750-video-stop: power everything down after this step
  bool traceOff = false;   // V3 only: raw observations, no change to the V2 power contract

  bool isSm8850() const { return st.soc == SocProfile::Sm8850; }
  uint64_t iris() const { return irisBaseOf(st.soc); }
  uint64_t vcc() const { return videoCcBaseOf(st.soc); }
  bool vpp0Enabled() const { return !(st.efuse & sm8850::kEfuseDisableVpp0); }
  bool vpp1Enabled() const { return !(st.efuse & sm8850::kEfuseDisableVpp1); }
  bool apvEnabled() const { return !(st.efuse & sm8850::kEfuseDisableApv); }

  bool controllerReadable() const { return st.ctrlGdsc && st.axi1 && st.ctrlFreerun && st.ctrlClk; }
  // VIDEO_CC can be read (its rails voted, its probe-time set-up done: GCC's video AHB is on from step 12).
  bool ccReadable() const { return st.ccConfigured && st.railsUp; }
  // A GDSC out of collapse by software request, whoever made it so.
  bool requestedOn(uint32_t gdscr) { return ccReadable() && !(ops.rd(vcc() + gdscr) & kGdscCollapse); }
  bool codecReadable() const { return controllerReadable() && st.codecGdsc && st.axi0 && st.codecFreerun && st.codecClk; }

  // Power::on() unwinds immediately on an error.  Capture the registers while the rails and
  // clocks are still readable; the bring-up layer adds SMMU/firmware details for later stages.
  void failureRaw(int stepNo, int rc)
  {
    ops.hw.note("failure raw: stage %d rc %d", stepNo, rc);
    if (ccReadable()) {
      if (isSm8850())
        ops.hw.note("failure raw: gcc ahb %08x axi0 %08x axi1 %08x; videocc mvs0c-gdsc %08x mvs0-gdsc %08x vpp0-gdsc %08x vpp1-gdsc %08x "
                    "mvs0a-gdsc %08x mvs0c %08x mvs0 %08x mvs0b %08x",
                    ops.rd(kGcc + kGccVideoAhb), ops.rd(kGcc + kGccVideoAxi0), ops.rd(kGcc + sm8850::kGccVideoAxi1),
                    ops.rd(vcc() + sm8850::kCcMvs0cGdsc), ops.rd(vcc() + sm8850::kCcMvs0Gdsc),
                    ops.rd(vcc() + sm8850::kCcVpp0Gdsc), ops.rd(vcc() + sm8850::kCcVpp1Gdsc),
                    ops.rd(vcc() + sm8850::kCcMvs0aGdsc), ops.rd(vcc() + sm8850::kCcMvs0cClk),
                    ops.rd(vcc() + sm8850::kCcMvs0Clk), ops.rd(vcc() + sm8850::kCcMvs0bClk));
      else
        ops.hw.note("failure raw: gcc ahb %08x axi0 %08x axi1 %08x; videocc mvs0c-gdsc %08x mvs0-gdsc %08x mvs0c %08x mvs0c-fr %08x mvs0 %08x mvs0-fr %08x",
                    ops.rd(kGcc + kGccVideoAhb), ops.rd(kGcc + kGccVideoAxi0), ops.rd(kGcc + kGccVideoAxi1),
                    ops.rd(kVideoCc + kCcMvs0cGdsc), ops.rd(kVideoCc + kCcMvs0Gdsc), ops.rd(kVideoCc + kCcMvs0cClk),
                    ops.rd(kVideoCc + kCcMvs0cFreerun), ops.rd(kVideoCc + kCcMvs0Clk), ops.rd(kVideoCc + kCcMvs0Freerun));
    }
    if (controllerReadable())
      ops.hw.note("failure raw: iris ctrl-status %08x core-power %08x core-clock %08x cpu-lpi %08x video-lpi %08x",
                  ops.rd(iris() + kCtrlStatus), ops.rd(iris() + kCorePowerStatus), ops.rd(iris() + kCoreClockConfig),
                  ops.rd(iris() + kCpuNocLpiStatus), ops.rd(iris() + kAonVideoCtlNocLpiStatus));
    if (codecReadable()) {
      const unsigned pipes = vppPipesOf(st.soc);
      ops.hw.note("failure raw: iris codec-power %08x tz-cpu %08x idle0 %08x idle1 %08x idle2 %08x idle3 %08x",
                  ops.rd(iris() + kCorePowerStatus), ops.rd(iris() + kTzCpuStatus),
                  ops.rd(iris() + kVcodecIdleStatus), pipes > 1 ? ops.rd(iris() + kVcodecIdleStatus + 4) : 0u,
                  pipes > 2 ? ops.rd(iris() + kVcodecIdleStatus + 8) : 0u, pipes > 3 ? ops.rd(iris() + kVcodecIdleStatus + 12) : 0u);
    }
  }

  // ----------------------------------------------------------------------------------------------------------------- on
  int on()
  {
    int rc = isSm8850() ? onStepsSm8850() : onSteps();
    if (rc) {
      failureRaw(st.failedStep, rc);
      ops.hw.note("power: %s at step %d (last value %08x): powering everything down", errorName(rc), st.failedStep, st.failedValue);
      off();
      st.error = rc;
      return rc;
    }
    st.on = true;
    st.error = kOk;
    return kOk;
  }

  // ---------------------------------------------------------------------------------------------------------------- off
  // Everything that is on goes off, in Linux's order. Returns kErrOffCheck if a GDSC still reads on, kErrRpmh if a vote failed.
  int off()
  {
    st.on = false;
    step(kStepCodecOff, isSm8850() ? "codec power-off (Linux iris_vpu4x_power_off_hardware)"
                                   : "codec power-off (Linux iris_vpu35_power_off_hw)");
    if (isSm8850()) codecOffSm8850();
    else codecOff();
    step(kStepCtrlOff, "controller power-off (Linux iris_vpu35_vpu4x_power_off_controller)");
    if (isSm8850()) controllerOffSm8850();
    else controllerOff();
    int rc = kOk;
    if (st.ccConfigured && st.railsUp && branchOn(ops.rd(kGcc + kGccVideoAhb))) {
      step(kStepOffCheck, isSm8850() ? "all video GDSCs collapsed" : "both GDSCs collapsed");
      if (isSm8850()) {
        const uint32_t c = ops.rd(vcc() + sm8850::kCcMvs0cGdsc), d = ops.rd(vcc() + sm8850::kCcMvs0Gdsc);
        const uint32_t v0 = ops.rd(vcc() + sm8850::kCcVpp0Gdsc), v1 = ops.rd(vcc() + sm8850::kCcVpp1Gdsc);
        const uint32_t apv = ops.rd(vcc() + sm8850::kCcMvs0aGdsc);
        const bool allOff = !gdscOn(c) && !gdscOn(d) && !gdscOn(v0) && !gdscOn(v1) && !gdscOn(apv);
        if (traceOff)
          ops.hw.note("V3 power-off GDSCs mvs0c %08x mvs0 %08x vpp0 %08x vpp1 %08x mvs0a %08x collapsed %u",
                      c, d, v0, v1, apv, unsigned(allOff));
        if (!allOff) {
          ops.hw.note("power: a GDSC is still on after power-off: mvs0c %08x mvs0 %08x vpp0 %08x vpp1 %08x mvs0a %08x",
                      c, d, v0, v1, apv);
          rc = kErrOffCheck;
        }
      } else {
        const uint32_t c = ops.rd(kVideoCc + kCcMvs0cGdsc), d = ops.rd(kVideoCc + kCcMvs0Gdsc);
        if (traceOff) ops.hw.note("V3 power-off GDSCs mvs0c %08x mvs0 %08x collapsed %u", c, d, unsigned(!gdscOn(c) && !gdscOn(d)));
        if (gdscOn(c) || gdscOn(d)) {
          ops.hw.note("power: a GDSC is still on after the power-off: mvs0c %08x mvs0 %08x", c, d);
          rc = kErrOffCheck;
        }
      }
    }
    step(kStepVotesOff, "MM1 off, then the rails");
    if (st.busOn && rpmh::bus(ops, res, votes, false) == kOk) st.busOn = false;
    if (st.railsUp) {
      if (rpmh::railsDown(ops, res, votes) == kOk) { st.railsUp = false; st.railOppIndex = 0; }
      else rc = rc ? rc : kErrRpmh;
    }
    if (st.busOn) rc = rc ? rc : kErrRpmh;
    return rc;
  }

  // ------------------------------------------------------------------------------------------------------------- pieces
  void step(int n, const char *what) { ops.hw.stage(n, what); }
  int fail(int stepNo, int error, uint32_t value)
  {
    st.failedStep = stepNo;
    st.failedValue = value;
    return error;
  }
  void warn(const char *what)
  {
    ++st.offWarnings;
    st.lastWarning = what;
    ops.hw.note("power-off: %s (going on, as Linux does)", what);
  }
  bool stopHere(int n) const { return stopAt && stopAt == n; }

  // clk_branch_wait's kinds: BRANCH_HALT_SKIP, BRANCH_HALT, BRANCH_HALT_VOTED; hwcg: the branch has hardware clock gating at bit 1
  // of its CBCR (then, with that bit set, its halt is not checked).
  enum Halt : uint8_t { kHaltSkip, kHalt, kHaltVoted };
  // A branch on: CLK_ENABLE, then (halt checked) CLK_OFF clear or the NoC FSM on, within 200 us.
  bool branchEnable(uint64_t pa, Halt halt, bool hwcg, const char *what, uint32_t *last)
  {
    const uint32_t before = ops.rd(pa);
    ops.hw.note("power: branch %s raw before %08x", what, before);
    ops.set(pa, kCbcrEnable, what);
    const uint32_t after = ops.rd(pa);
    if (halt == kHaltSkip || (hwcg && (after & kCbcrHwcg))) {
      if (last) *last = after;
      ops.hw.note("power: branch %s raw after %08x (halt check skipped)", what, after);
      return true;
    }
    const bool ok = ops.pollFor(pa, [](uint32_t v) { return !(v & kCbcrOff) || ((v >> kCbcrNocFsmShift) & 7u) == kCbcrNocFsmOn; },
                                kBranchHaltUs, 1, last);
    ops.hw.note("power: branch %s raw after %08x (%s)", what, last ? *last : ops.rd(pa), ok ? "running" : "halt timeout");
    return ok;
  }
  // A branch off: CLK_ENABLE cleared; a halt-checked branch must show CLK_OFF within 200 us, a voted one gets 10 us.
  void branchDisable(uint64_t pa, Halt halt, bool hwcg, const char *what)
  {
    ops.clear(pa, kCbcrEnable, what);
    if (halt == kHaltSkip || (hwcg && (ops.rd(pa) & kCbcrHwcg))) return;
    if (halt == kHaltVoted) {
      ops.hw.delayUs(kBranchVotedOffUs);
      return;
    }
    if (!ops.poll(pa, kCbcrOff, kCbcrOff, kBranchHaltUs, 1)) warn(what);
  }
  bool gdscEnable(uint32_t off, const char *name, uint32_t *last)
  {
    const uint64_t base = vcc();
    const uint32_t before = ops.rd(base + off);
    ops.hw.note("power: GDSC %s raw before %08x", name, before);
    ops.clear(base + off, kGdscCollapse, name);
    const bool ok = ops.poll(base + off + kGdscCfg, kGdscPowerUpComplete, kGdscPowerUpComplete, kGdscPollUs, 1, last);
    const uint32_t after = ops.rd(base + off);
    ops.hw.note("power: GDSC %s raw after %08x cfg %08x (%s)", name, after, last ? *last : ops.rd(base + off + kGdscCfg),
                ok ? "power-up complete" : "power-up timeout");
    if (!ok) return false;
    ops.hw.delayUs(1);
    ops.set(base + off, kGdscRetainFf, name);
    return true;
  }
  void gdscDisable(uint32_t off, const char *name)
  {
    const uint64_t base = vcc();
    ops.set(base + off, kGdscCollapse, name);
    if (!ops.poll(base + off + kGdscCfg, kGdscPowerDownComplete, kGdscPowerDownComplete, kGdscPollUs, 1)) warn(name);
  }
  void reset(uint64_t pa, const char *what)
  {
    ops.set(pa, kCbcrAres, what);
    ops.hw.delayUs(1);
    ops.clear(pa, kCbcrAres, what);
  }

  // Both ways to the memory and both free-running clocks (kaanapali_clk_reset_table: bus1, bus0, core_freerun_reset, vcodec0_core_freerun_reset): all four
  // held together, let go in the opposite order, as the manufacturer's driver does it.
  void resetWaysSm8850()
  {
    const struct {uint64_t pa; const char *what;} ways[] = {
        {kGcc + sm8850::kGccVideoAxi1, "gcc_video_axi1 ARES (bus1)"},
        {kGcc + sm8850::kGccVideoAxi0, "gcc_video_axi0 ARES (bus0)"},
        {sm8850::kVideoCc + sm8850::kCcMvs0cFreerun, "video_cc_mvs0c_freerun ARES (core)"},
        {sm8850::kVideoCc + sm8850::kCcMvs0Freerun, "video_cc_mvs0_freerun ARES (vcodec0_core)"}};
    constexpr unsigned count = sizeof ways / sizeof ways[0];
    for (unsigned i = 0; i < count; ++i) ops.set(ways[i].pa, kCbcrAres, ways[i].what);
    ops.hw.delayUs(sm8850::kResetHoldUs);
    for (unsigned i = count; i--;) ops.clear(ways[i].pa, kCbcrAres, ways[i].what);
  }

  bool pllRunningAt(uint32_t pllOff)
  {
    const uint64_t p = vcc() + pllOff;
    return (ops.rd(p + kPllOpmode) & kPllRun) && (ops.rd(p) & kPllOutctrl);
  }
  bool pllRunning() { return pllRunningAt(kCcPll0); }
  // alpha_pll_lucid_evo_enable (shared by SM8750 Taycan ELU and SM8850 Taycan EKO_T PLL0..3)
  bool pllEnableAt(uint32_t pllOff, const char *what, uint32_t *last)
  {
    const uint64_t p = vcc() + pllOff;
    if (ops.rd(p + kPllUserCtl) & kPllEnableVoteRun)   // FSM mode: the vote is the hardware's; wait for the lock
      return ops.poll(p, kPllLockDet, kPllLockDet, kPllLockUs, 1, last);
    if (pllRunningAt(pllOff)) return true;
    ops.set(p, kPllResetN, what);
    ops.wr(p + kPllOpmode, kPllRun, what);
    if (!ops.poll(p, kPllLockDet, kPllLockDet, kPllLockUs, 1, last)) return false;
    ops.set(p + kPllUserCtl, kPllOutMask, what);
    ops.set(p, kPllOutctrl, what);
    return true;
  }
  bool pllEnable(uint32_t *last) { return pllEnableAt(kCcPll0, "pll0 enable", last); }
  // _alpha_pll_lucid_evo_disable (no reset)
  void pllDisableAt(uint32_t pllOff, const char *what)
  {
    const uint64_t p = vcc() + pllOff;
    if (ops.rd(p + kPllUserCtl) & kPllEnableVoteRun) return;
    ops.clear(p, kPllOutctrl, what);
    ops.clear(p + kPllUserCtl, kPllOutMask, what);
    ops.wr(p + kPllOpmode, kPllStandby, what);
  }
  void pllDisable() { pllDisableAt(kCcPll0, "pll0 disable"); }
  // alpha_pll_lucid_5lpe_set_rate -> __alpha_pll_trion_set_rate (clk-alpha-pll.c:1811-1840):
  // live glitch-free Taycan ELU / EKO_T (Lucid EVO ops) rate change via LATCH_INPUT / ACK_LATCH.
  bool pllSetRateAt(uint32_t pllOff, uint32_t targetL, uint32_t targetAlpha, const char *what, uint32_t *last)
  {
    const uint64_t p = vcc() + pllOff;
    if (ops.rd(p + kPllUserCtl) & kPllEnableVoteRun) return false;
    ops.update(p + kPllL, kPllLValMask, targetL & kPllLValMask, what);
    ops.wr(p + kPllAlpha, targetAlpha & 0xffffu, what);
    ops.set(p, kPllLatchInput, what);
    ops.hw.delayUs(1); // clk-alpha-pll.c:1820: wait 2 ref cycles before checking ACK_LATCH
    const uint32_t mode = ops.rd(p);
    if (last) *last = mode;
    const bool acked = (mode & kPllAckLatch) != 0;
    ops.clear(p, kPllLatchInput, what);
    if (!acked) return false;
    if (pllRunningAt(pllOff)) {
      if (!ops.poll(p, kPllLockDet, kPllLockDet, kPllLockUs, 1, last)) return false;
    }
    ops.hw.delayUs(100); // clk-alpha-pll.c:1839: wait for PLL output to stabilize
    return true;
  }
  bool pllSetRate(uint32_t targetL, uint32_t targetAlpha, uint32_t *last)
  {
    return pllSetRateAt(kCcPll0, targetL, targetAlpha, "pll0 OPP", last);
  }
  // Scale VPU PLL OPP(s) with strict voltage-before-clock (up) and clock-before-voltage (down) order.
  // Tracks railOppIndex, oppIndex, and pllDirty independently so any RPMh or PLL latch/lock fault
  // stays visible to subsequent setOpp(0), controllerOff(), and power.on() recovery paths.
  int setOpp(unsigned target)
  {
    if (!st.on || !st.pll || !st.railsUp || !ccReadable()) return kErrArgument;
    if (isSm8850()) return setOppSm8850(target);
    if (target >= kVideoOppCount) target = kVideoOppCount - 1u;
    if (!st.pllDirty && target == st.oppIndex && target == st.railOppIndex) return kOk;
    const unsigned prevPll = st.oppIndex;
    const VideoOpp &curPll = kVideoOpps[prevPll];
    const VideoOpp &curRail = kVideoOpps[st.railOppIndex];
    const VideoOpp &dst = kVideoOpps[target];
    uint32_t last = 0;
    // 1. Raise rails before raising PLL clock (never lower rails before PLL is confirmed lowered).
    if (dst.mxcVlvl > curRail.mxcVlvl || dst.mmcxVlvl > curRail.mmcxVlvl) {
      if (rpmh::railsLevel(ops, res, votes, dst.mxcVlvl, dst.mmcxVlvl)) return kErrRpmh;
      st.railOppIndex = target;
    }
    // 2. Program and latch PLL0 whenever target differs or a prior fault left MMIO L/ALPHA dirty.
    if (st.pllDirty || target != st.oppIndex) {
      st.pllDirty = true;
      if (!pllSetRate(dst.pllL, dst.pllAlpha, &last)) {
        ops.hw.note("power: PLL0 OPP %u -> %u (%u MHz) latch/lock failed (mode %08x); railOpp=%u kept",
                    prevPll, target, dst.coreMHz, last, st.railOppIndex);
        return kErrPll;
      }
      st.oppIndex = target;
      st.pllDirty = false;
    }
    // 3. Lower rails only after PLL0 is confirmed at or below target.
    const VideoOpp &nowRail = kVideoOpps[st.railOppIndex];
    if (dst.mxcVlvl < nowRail.mxcVlvl || dst.mmcxVlvl < nowRail.mmcxVlvl) {
      if (rpmh::railsLevel(ops, res, votes, dst.mxcVlvl, dst.mmcxVlvl)) return kErrRpmh;
    }
    st.railOppIndex = target;
    ops.hw.note("power: OPP %u -> %u (%u -> %u MHz, PLL0 L %#x alpha %#x, MXC %#x MMCX %#x)",
                prevPll, target, curPll.coreMHz, dst.coreMHz, dst.pllL, dst.pllAlpha, dst.mxcVlvl, dst.mmcxVlvl);
    return kOk;
  }
  int setOppSm8850(unsigned target)
  {
    if (target >= sm8850::kVideoOppCount) target = sm8850::kVideoOppCount - 1u;
    if (!st.pllDirty && target == st.oppIndex && target == st.railOppIndex) return kOk;
    const unsigned prevPll = st.oppIndex;
    const sm8850::VideoOpp &curPll = sm8850::kVideoOpps[prevPll];
    const sm8850::VideoOpp &curRail = sm8850::kVideoOpps[st.railOppIndex];
    const sm8850::VideoOpp &dst = sm8850::kVideoOpps[target];
    uint32_t last = 0;
    if (dst.mxcVlvl > curRail.mxcVlvl || dst.mmcxVlvl > curRail.mmcxVlvl) {
      if (rpmh::railsLevel(ops, res, votes, dst.mxcVlvl, dst.mmcxVlvl)) return kErrRpmh;
      st.railOppIndex = target;
    }
    if (st.pllDirty || target != st.oppIndex) {
      st.pllDirty = true;
      bool ok = pllSetRateAt(sm8850::kCcPll0, dst.pll0L, dst.pll0Alpha, "pll0 (mvs0c) OPP", &last);
      if (ok && st.pll1) ok = pllSetRateAt(sm8850::kCcPll1, dst.pll123L, dst.pll123Alpha, "pll1 (mvs0) OPP", &last);
      if (ok && st.pll2) ok = pllSetRateAt(sm8850::kCcPll2, dst.pll123L, dst.pll123Alpha, "pll2 (mvs0b) OPP", &last);
      if (ok && st.pll3) ok = pllSetRateAt(sm8850::kCcPll3, dst.pll123L, dst.pll123Alpha, "pll3 (mvs0a) OPP", &last);
      if (!ok) {
        ops.hw.note("power: SM8850 PLL OPP %u -> %u (%u MHz) latch/lock failed (mode %08x); railOpp=%u kept",
                    prevPll, target, dst.coreMHz, last, st.railOppIndex);
        return kErrPll;
      }
      st.oppIndex = target;
      st.pllDirty = false;
    }
    const sm8850::VideoOpp &nowRail = sm8850::kVideoOpps[st.railOppIndex];
    if (dst.mxcVlvl < nowRail.mxcVlvl || dst.mmcxVlvl < nowRail.mmcxVlvl) {
      if (rpmh::railsLevel(ops, res, votes, dst.mxcVlvl, dst.mmcxVlvl)) return kErrRpmh;
    }
    st.railOppIndex = target;
    ops.hw.note("power: SM8850 OPP %u -> %u (%u -> %u MHz, PLL0 %#x/%#x PLL1..3 %#x/%#x, MXC %#x MMCX %#x)",
                prevPll, target, curPll.coreMHz, dst.coreMHz, dst.pll0L, dst.pll0Alpha, dst.pll123L, dst.pll123Alpha,
                dst.mxcVlvl, dst.mmcxVlvl);
    return kOk;
  }
  // clk_rcg2_shared_enable / clk_rcg2_shared_disable (parked on XO).
  bool rcgSetAt(uint32_t rcgOff, uint32_t cfg, const char *what, uint32_t *last)
  {
    const uint64_t r = vcc() + rcgOff;
    ops.set(r, kRcgRootEn, "rcg CMD: ROOT_EN (forced on)");
    bool ok = ops.poll(r, kRcgRootOff, 0, kRcgUpdateUs, 1, last);
    if (ok) {
      const uint32_t old = ops.rd(r + 4);
      ops.wr(r + 4, cfg == kRcgCfgXo ? kRcgCfgXo : (old & ~kRcgCfgMask) | cfg, what);
      ops.set(r, kRcgUpdate, "rcg CMD: UPDATE");
      ok = ops.poll(r, kRcgUpdate, 0, kRcgUpdateUs, 1, last);
    }
    ops.clear(r, kRcgRootEn, "rcg CMD: ROOT_EN released");
    return ok;
  }
  bool rcgSet(uint32_t cfg, const char *what, uint32_t *last) { return rcgSetAt(kCcMvs0Rcg, cfg, what, last); }

  int onSteps()
  {
    st.pasUnloaded = false;
    uint32_t last = 0;
    // 10, 11: the votes
    step(kStepRails, "rails: MXC svs, MMCX at the display floor (RPMh, DRV-2 lock)");
    if (!st.railsUp) {
      if (rpmh::railsUp(ops, res, votes)) return fail(kStepRails, kErrRpmh, votes.last.status);
      st.railsUp = true;
      st.railOppIndex = 0;
    }
    if (stopHere(kStepRails)) return fail(kStepRails, kErrStopped, 0);
    step(kStepBus, "bus: BCM MM1 on");
    if (!st.busOn) {
      if (rpmh::bus(ops, res, votes, true)) return fail(kStepBus, kErrRpmh, votes.last.status);
      st.busOn = true;
    }
    if (stopHere(kStepBus)) return fail(kStepBus, kErrStopped, 0);
    // 12: GCC's video AHB/XO (critical in Linux)
    step(kStepGcc, "GCC video AHB and XO branches");
    const uint32_t gccCritical[] = {kGccVideoAhb, kGccVideoXo};
    for (uint32_t o : gccCritical) {
      const uint32_t v = ops.rd(kGcc + o);
      if (branchOn(v) && (v & kCbcrEnable)) continue;
      if (!branchEnable(kGcc + o, kHaltSkip, false, o == kGccVideoAhb ? "gcc_video_ahb_clk: on" : "gcc_video_xo_clk: on", &last))
        return fail(kStepGcc, kErrGcc, last);
      (o == kGccVideoAhb ? st.gccAhbOn : st.gccXoOn) = true;
    }
    if (stopHere(kStepGcc)) return fail(kStepGcc, kErrStopped, 0);
    // 13: VIDEO_CC as its probe leaves it
    step(kStepCcInit, "VIDEO_CC set-up (PLL0 configuration, critical branches, GDSC wait values)");
    if (!st.ccConfigured) {
      const uint64_t p = kVideoCc + kCcPll0;
      if (!pllRunning()) {
        ops.wr(p + kPllL, kPllConfigL | kPllCalL, "pll0 L_VAL: 0x25 (720 MHz), CAL_L 0x44");
        ops.wr(p + kPllAlpha, kPllConfigAlpha, "pll0 ALPHA_VAL: 0x8000");
        ops.wr(p + kPllConfigCtl, kPll0ConfigCtl, "pll0 CONFIG_CTL");
        ops.wr(p + kPllConfigCtlU, kPll0ConfigCtlU, "pll0 CONFIG_CTL_U");
        ops.wr(p + kPllConfigCtlU1, kPll0ConfigCtlU1, "pll0 CONFIG_CTL_U1");
        ops.wr(p + kPllUserCtlU, kPll0UserCtlU, "pll0 USER_CTL_U");
        ops.clear(p, kPllOutctrl, "pll0 MODE: OUTCTRL off");
        ops.wr(p + kPllOpmode, kPllStandby, "pll0 OPMODE: standby");
        ops.set(p, kPllResetN, "pll0 MODE: RESET_N");
      } else {
        ops.hw.note("power: PLL0 already runs (L %#x): its configuration is left as found", ops.rd(p + kPllL) & 0xffffu);
      }
      const uint32_t critical[] = {kCcAhbClk, kCcSleepClk, kCcXoClk};
      for (uint32_t o : critical) ops.set(kVideoCc + o, kCbcrEnable, "critical branch: CLK_EN (Linux probe)");
      ops.set(kVideoCc + kCcShifterDoneMvs0, kCcShifterDoneBits, "mvs0 DLY_ACCU_RED_SHIFTER_DONE 0xf (Linux probe)");
      ops.set(kVideoCc + kCcShifterDoneMvs0c, kCcShifterDoneBits, "mvs0c DLY_ACCU_RED_SHIFTER_DONE 0xf (Linux probe)");
      ops.set(kVideoCc + kCcSpare9f24, 1, "0x9f24 bit 0 (Linux probe)");
      const uint32_t gdscs[] = {kCcMvs0cGdsc, kCcMvs0Gdsc};
      for (uint32_t g : gdscs) {
        ops.update(kVideoCc + g, kGdscHwControl | kGdscSwOverride | kGdscWaitMask, kGdscWaits, "GDSC: wait values, HW control off");
        if (gdscOn(ops.rd(kVideoCc + g))) ops.set(kVideoCc + g, kGdscRetainFf, "GDSC (found on): RETAIN_FF");
        // Out of hardware control, a GDSC whose SW_COLLAPSE is clear is requested on; the power-off (and any failure) collapses
        // every GDSC it finds requested on, ours or not (requestedOn below).
        if (!(ops.rd(kVideoCc + g) & kGdscCollapse))
          ops.hw.note("power: the %s GDSC was found requested on (SW_COLLAPSE clear): the power-off collapses it",
                      g == kCcMvs0cGdsc ? "controller" : "codec");
      }
      st.ccConfigured = true;
    }
    if (stopHere(kStepCcInit)) return fail(kStepCcInit, kErrStopped, 0);
    // 14: the controller's GDSC
    step(kStepCtrlGdsc, "controller GDSC MVS0C on");
    if (!st.ctrlGdsc) {
      st.ctrlGdsc = true;   // from the first write on: the off path collapses it again
      if (!gdscEnable(kCcMvs0cGdsc, "mvs0c GDSC: out of collapse", &last)) return fail(kStepCtrlGdsc, kErrGdsc, last);
    }
    if (stopHere(kStepCtrlGdsc)) return fail(kStepCtrlGdsc, kErrStopped, 0);
    // 15: the controller's clocks (iris_vpu35_vpu4x_power_on_controller: AXI1, CTRL_FREERUN, CTRL), the RCG and PLL0 under them
    step(kStepCtrlClocks, "controller clocks: GCC AXI1, PLL0 720 MHz, mvs0_clk_src, MVS0C free-running, MVS0C");
    if (!st.axi1) {
      branchEnable(kGcc + kGccVideoAxi1, kHaltSkip, true, "gcc_video_axi1_clk: on", &last);
      st.axi1 = true;
    }
    if (!st.pll) {
      st.pll = true;
      const uint64_t p = kVideoCc + kCcPll0;
      if (!pllRunning()) {
        // Always reprogram standby PLL0 to Linux's 720 MHz default before enabling under SVS rails,
        // recovering cleanly even if a prior OPP latch or controllerOff() restore failed.
        if ((ops.rd(p + kPllL) & kPllLValMask) != kPllConfigL ||
            (ops.rd(p + kPllAlpha) & 0xffffu) != kPllConfigAlpha || st.pllDirty) {
          ops.wr(p + kPllL, kPllConfigL | kPllCalL, "pll0 L_VAL: 0x25 (720 MHz), CAL_L 0x44");
          ops.wr(p + kPllAlpha, kPllConfigAlpha, "pll0 ALPHA_VAL: 0x8000");
        }
      }
      if (ops.rd(p) & kPllPcalNotDone) {   // _alpha_pll_lucid_evo_prepare: one enable/disable for the calibration
        if (!pllEnable(&last)) return fail(kStepCtrlClocks, kErrPll, last);
        pllDisable();
      }
      if (!pllEnable(&last)) return fail(kStepCtrlClocks, kErrPll, last);
      // A PLL0 found running keeps its configuration (as in Linux): it must be the 720 MHz one, or the core would run above the
      // rate the rails are voted for.
      const uint32_t l = ops.rd(p + kPllL) & 0xffffu, alpha = ops.rd(p + kPllAlpha) & 0xffffu;
      if (l != kPllConfigL || alpha != kPllConfigAlpha) {
        ops.hw.note("power: PLL0 runs at L %#x alpha %#x (%llu MHz), not Linux's 720 MHz configuration: refused", l, alpha,
                    (unsigned long long)(pllHz(l, alpha) / 1000000));
        return fail(kStepCtrlClocks, kErrPll, l);
      }
      st.oppIndex = 0;
      st.pllDirty = false;
    }
    if (!st.rcg) {
      st.rcg = true;
      if (!rcgSet(kMvs0Cfg720, "mvs0_clk_src CFG: PLL0 / 1 (720 MHz)", &last)) return fail(kStepCtrlClocks, kErrRcg, last);
    }
    const uint32_t div = ops.rd(kVideoCc + kCcMvs0Div) & 0xfu;
    if (div != kMvs0DivFor240) {
      ops.hw.note("power: mvs0 divider %u: the core would run at %u MHz, not the 240 MHz the rails are voted for", div + 1,
                  720 / (div + 1));
      return fail(kStepCtrlClocks, kErrDivider, div);
    }
    if (!st.ctrlFreerun) {
      st.ctrlFreerun = true;
      if (!branchEnable(kVideoCc + kCcMvs0cFreerun, kHalt, false, "video_cc_mvs0c_freerun_clk: on", &last))
        return fail(kStepCtrlClocks, kErrBranch, last);
    }
    if (!st.ctrlClk) {
      st.ctrlClk = true;
      if (!branchEnable(kVideoCc + kCcMvs0cClk, kHalt, false, "video_cc_mvs0c_clk: on", &last))
        return fail(kStepCtrlClocks, kErrBranch, last);
    }
    if (stopHere(kStepCtrlClocks)) return fail(kStepCtrlClocks, kErrStopped, 0);
    // 16: the codec's GDSC
    step(kStepCodecGdsc, "codec GDSC MVS0 on");
    if (!st.codecGdsc) {
      st.codecGdsc = true;
      if (!gdscEnable(kCcMvs0Gdsc, "mvs0 GDSC: out of collapse", &last)) return fail(kStepCodecGdsc, kErrGdsc, last);
    }
    if (stopHere(kStepCodecGdsc)) return fail(kStepCodecGdsc, kErrStopped, 0);
    // 17: the codec's clocks (iris_vpu35_power_on_hw: AXI (gcc axi0), HW_FREERUN, HW)
    step(kStepCodecClocks, "codec clocks: GCC AXI0, MVS0 free-running, MVS0 (240 MHz)");
    if (!st.axi0) {
      branchEnable(kGcc + kGccVideoAxi0, kHaltSkip, true, "gcc_video_axi0_clk: on", &last);
      st.axi0 = true;
    }
    if (!st.codecFreerun) {
      st.codecFreerun = true;
      ops.clear(kVideoCc + kCcMvs0FreerunMem, kMemEnable, "video_cc_mvs0_freerun_clk memory: enabled (bit 3 cleared)");
      if (!ops.pollFor(kVideoCc + kCcMvs0FreerunMem, [](uint32_t v) { return (v & kMemAck) != 0; }, kBranchHaltUs, 1, &last))
        return fail(kStepCodecClocks, kErrBranch, last);
      if (!branchEnable(kVideoCc + kCcMvs0Freerun, kHalt, false, "video_cc_mvs0_freerun_clk: on", &last))
        return fail(kStepCodecClocks, kErrBranch, last);
    }
    if (!st.codecClk) {
      st.codecClk = true;
      if (!branchEnable(kVideoCc + kCcMvs0Clk, kHaltVoted, true, "video_cc_mvs0_clk: on", &last))
        return fail(kStepCodecClocks, kErrBranch, last);
    }
    if (stopHere(kStepCodecClocks)) return fail(kStepCodecClocks, kErrStopped, 0);
    // 18: the core's own preset
    step(kStepPreset, "WRAPPER_CORE_CLOCK_CONFIG = 0 (the core clock runs)");
    ops.wr(kIris + kCoreClockConfig, 0, "WRAPPER_CORE_CLOCK_CONFIG: run");
    if (stopHere(kStepPreset)) return fail(kStepPreset, kErrStopped, 0);
    return kOk;
  }

  // iris_vpu35_power_off_hw: iris_vpu33_power_off_hardware, then HW_FREERUN and AXI0.
  void codecOff()
  {
    if (codecReadable() && (ops.rd(kIris + kCorePowerStatus) & kCorePowered)) {
      do {
        if (ops.rd(kIris + kCoreClockConfig)) ops.wr(kIris + kCoreClockConfig, 0, "WRAPPER_CORE_CLOCK_CONFIG: run");
        bool idle = true;
        for (unsigned i = 0; i < kVppPipes && idle; ++i)
          idle = ops.poll(kIris + kVcodecIdleStatus + 4 * i, kVcodecIdle, kVcodecIdle, kIdlePollUs, kIdleStepUs);
        if (!idle) {
          warn("a VPP pipe is not idle after 20 ms");
          break;
        }
        uint32_t v = 0;
        bool done = false, busy = false;
        for (unsigned n = 0; n < kLpiRetries; ++n) {
          ops.wr(kIris + kAonNocLpiCtl, kLpiReq, "AON MVP NoC LPI: power-down request");
          ops.hw.delayUs(kLpiRetryUsCodec);
          v = ops.rd(kIris + kAonNocLpiStatus);
          done = v & kLpiDone;
          busy = v & (kLpiDeny | kLpiActive);
          if (done || !busy) break;
          ops.wr(kIris + kAonNocLpiCtl, 0, "AON MVP NoC LPI: request withdrawn");
          ops.hw.delayUs(kLpiRetryUsCodec);
        }
        if (!done && busy) warn("the MVP NoC low-power handshake was denied 1000 times");
        if (!ops.poll(kIris + kAonNocLpiStatus, kLpiDone, kLpiDone, kLpiPollUs, kLpiStepUs)) {
          warn("the MVP NoC low-power ack did not come");
          break;
        }
        ops.wr(kIris + kAonNocLpiCtl, 0, "AON MVP NoC LPI: request withdrawn");
        if (!st.pasUnloaded) {
          ops.wr(kIris + kAhbBridgeSyncReset, kBridgeSwReset | kBridgeHwResetDisable, "AHB bridge: sw reset");
          ops.wr(kIris + kAhbBridgeSyncReset, kBridgeHwResetDisable, "AHB bridge: hw reset disabled");
          ops.wr(kIris + kAhbBridgeSyncReset, 0, "AHB bridge: released");
        }
      } while (false);
    }
    // disable_power: iris_vpu_power_off_hw
    if (st.hwMode) {
      ops.clear(kVideoCc + kCcMvs0Gdsc, kGdscHwControl, "mvs0 GDSC: software mode");
      ops.hw.delayUs(1);
      if (!ops.poll(kVideoCc + kCcMvs0Gdsc + kGdscCfg, kGdscPowerUpComplete, kGdscPowerUpComplete, kGdscPollUs, 1))
        warn("mvs0 GDSC did not report on after leaving hardware mode");
      st.hwMode = false;
    }
    if (st.codecGdsc || requestedOn(kCcMvs0Gdsc)) {
      gdscDisable(kCcMvs0Gdsc, "mvs0 GDSC: collapse");
      st.codecGdsc = false;
    }
    if (st.codecClk) {
      branchDisable(kVideoCc + kCcMvs0Clk, kHaltVoted, true, "video_cc_mvs0_clk: off");
      st.codecClk = false;
    }
    if (st.codecFreerun) {
      ops.set(kVideoCc + kCcMvs0FreerunMem, kMemEnable, "video_cc_mvs0_freerun_clk memory: disabled (bit 3 set)");
      branchDisable(kVideoCc + kCcMvs0Freerun, kHalt, false, "video_cc_mvs0_freerun_clk: off");
      st.codecFreerun = false;
    }
    if (st.axi0) {
      branchDisable(kGcc + kGccVideoAxi0, kHaltSkip, true, "gcc_video_axi0_clk: off");
      st.axi0 = false;
    }
  }

  // iris_vpu35_vpu4x_power_off_controller
  void controllerOff()
  {
    if (controllerReadable()) {
      do {
        ops.wr(kIris + kX2Rpmh, kX2RpmhMaskAll, "X2RPMH: both masked");
        ops.wr(kIris + kCpuNocLpiCtl, kLpiReq, "CPU NoC LPI: power-down request");
        if (!ops.poll(kIris + kCpuNocLpiStatus, kLpiDone, kLpiDone, kLpiPollUs, kLpiStepUs)) {
          warn("the CPU NoC low-power ack did not come");
          // The request register survives the controller GDSC collapse.  Linux's timeout path jumps straight to
          // disable_power, but leaving the request asserted poisons the next power-up after a firmware run: clear it
          // while the wrapper is still accessible before disabling the clocks and domain.
          ops.wr(kIris + kCpuNocLpiCtl, 0, "CPU NoC LPI: request withdrawn after timeout (cycle-safe)");
          ops.hw.note("power-off: CPU NoC request readback %08x after timeout (cycle-safe)", ops.rd(kIris + kCpuNocLpiCtl));
          break;
        }
        ops.wr(kIris + kCpuNocLpiCtl, 0, "CPU NoC LPI: request withdrawn");
        uint32_t v = 0;
        bool done = false, busy = false;
        for (unsigned n = 0; n < kLpiRetries; ++n) {
          ops.wr(kIris + kAonVideoCtlNocLpiCtl, kLpiReq, "video-ctl NoC LPI: power-down request");
          ops.hw.delayUs(kLpiRetryUsCtl);
          v = ops.rd(kIris + kAonVideoCtlNocLpiStatus);
          done = v & kLpiDone;
          busy = v & (kLpiDeny | kLpiActive);
          if (done || !busy) break;
          ops.wr(kIris + kAonVideoCtlNocLpiCtl, 0, "video-ctl NoC LPI: request withdrawn");
          ops.hw.delayUs(kLpiRetryUsCtl);
        }
        if (!done && busy) warn("the video-ctl NoC low-power handshake was denied 1000 times");
        if (!ops.poll(kIris + kAonVideoCtlNocLpiStatus, kLpiDone, kLpiDone, kLpiPollUs, kLpiStepUs)) {
          warn("the video-ctl NoC low-power ack did not come");
          break;
        }
        ops.wr(kIris + kAonVideoCtlNocLpiCtl, 0, "video-ctl NoC LPI: request withdrawn");
        ops.wr(kIris + kDebugBridgeLpiCtl, 0, "debug bridge LPI: none");
        ops.poll(kIris + kDebugBridgeLpiStatus, ~0u, 0, kLpiPollUs, kLpiStepUs);   // result ignored, as Linux does
      } while (false);
    }
    // disable_power
    if (traceOff && controllerReadable())
      ops.hw.note("V3 power-off NoC cpu request %08x status %08x video request %08x status %08x", ops.rd(kIris + kCpuNocLpiCtl),
                  ops.rd(kIris + kCpuNocLpiStatus), ops.rd(kIris + kAonVideoCtlNocLpiCtl), ops.rd(kIris + kAonVideoCtlNocLpiStatus));
    if (st.ctrlClk) {
      branchDisable(kVideoCc + kCcMvs0cClk, kHalt, false, "video_cc_mvs0c_clk: off");
      st.ctrlClk = false;
    }
    if (st.ctrlFreerun) {
      branchDisable(kVideoCc + kCcMvs0cFreerun, kHalt, false, "video_cc_mvs0c_freerun_clk: off");
      st.ctrlFreerun = false;
    }
    if (st.rcg) {   // its last child went off: the shared RCG parks on XO
      if (!rcgSet(kRcgCfgXo, "mvs0_clk_src CFG: XO (parked)", nullptr)) warn("mvs0_clk_src did not park on XO");
      st.rcg = false;
    }
    if (st.pll) {
      const uint64_t p = kVideoCc + kCcPll0;
      const bool needsReset = st.oppIndex != 0 || st.pllDirty ||
                              (ops.rd(p + kPllL) & kPllLValMask) != kPllConfigL ||
                              (ops.rd(p + kPllAlpha) & 0xffffu) != kPllConfigAlpha;
      if (needsReset) {
        if (pllSetRate(kPllConfigL, kPllConfigAlpha, nullptr)) {
          st.oppIndex = 0;
          st.pllDirty = false;
        } else {
          warn("pll0 did not return to 720 MHz before standby");
          st.pllDirty = true;
        }
      }
      pllDisable();
      st.pll = false;
    }
    if (st.axi1) {
      branchDisable(kGcc + kGccVideoAxi1, kHaltSkip, true, "gcc_video_axi1_clk: off");
      st.axi1 = false;
    }
    if (st.ctrlGdsc || requestedOn(kCcMvs0cGdsc)) {
      gdscDisable(kCcMvs0cGdsc, "mvs0c GDSC: collapse");
      st.ctrlGdsc = false;
      // reset_control_bulk_reset(bus0, bus1, core, vcodec0_core)
      reset(kGcc + kGccVideoAxi0, "gcc_video_axi0 ARES (bus0)");
      reset(kGcc + kGccVideoAxi1, "gcc_video_axi1 ARES (bus1)");
      reset(kVideoCc + kCcMvs0cFreerun, "video_cc_mvs0c_freerun ARES (core)");
      reset(kVideoCc + kCcMvs0Freerun, "video_cc_mvs0_freerun ARES (vcodec0_core)");
    }
  }

  // ----------------------------------------------------------------------------------------------- SM8850 (Iris VPU 4.0)
  void configurePllSm8850(uint32_t pllOff, uint32_t lVal, uint32_t alphaVal, const char *what)
  {
    const uint64_t p = sm8850::kVideoCc + pllOff;
    if (pllRunningAt(pllOff)) {
      ops.hw.note("power: %s already runs (L %#x): configuration left as found", what, ops.rd(p + kPllL) & 0xffffu);
      return;
    }
    ops.wr(p + kPllL, lVal | sm8850::kPllCalL, what);
    ops.wr(p + kPllAlpha, alphaVal, what);
    ops.wr(p + kPllConfigCtl, sm8850::kPllConfigCtl, what);
    ops.wr(p + kPllConfigCtlU, sm8850::kPllConfigCtlU, what);
    ops.wr(p + kPllConfigCtlU1, sm8850::kPllConfigCtlU1, what);
    ops.wr(p + kPllUserCtl, sm8850::kPllUserCtl, what);
    ops.wr(p + kPllUserCtlU, sm8850::kPllUserCtlU, what);
    ops.wr(p + kPllTestCtl, 0u, what);
    ops.wr(p + kPllTestCtlU, 0u, what);
    ops.clear(p, kPllOutctrl, what);
    ops.wr(p + kPllOpmode, kPllStandby, what);
    ops.set(p, kPllResetN, what);
  }
  bool startPllSm8850(uint32_t pllOff, uint32_t wantL, uint32_t wantAlpha, const char *what, uint32_t *last)
  {
    const uint64_t p = sm8850::kVideoCc + pllOff;
    if (!pllRunningAt(pllOff)) {
      if ((ops.rd(p + kPllL) & kPllLValMask) != wantL || (ops.rd(p + kPllAlpha) & 0xffffu) != wantAlpha || st.pllDirty) {
        ops.wr(p + kPllL, wantL | sm8850::kPllCalL, what);
        ops.wr(p + kPllAlpha, wantAlpha, what);
      }
    }
    if (ops.rd(p) & kPllPcalNotDone) {
      if (!pllEnableAt(pllOff, what, last)) return false;
      pllDisableAt(pllOff, what);
    }
    if (!pllEnableAt(pllOff, what, last)) return false;
    const uint32_t l = ops.rd(p + kPllL) & 0xffffu, a = ops.rd(p + kPllAlpha) & 0xffffu;
    if (l != wantL || a != wantAlpha) {
      ops.hw.note("power: %s runs at L %#x alpha %#x (want %#x/%#x): refused", what, l, a, wantL, wantAlpha);
      if (last) *last = l;
      return false;
    }
    return true;
  }
  void stopPllSm8850(uint32_t pllOff, uint32_t defL, uint32_t defAlpha, const char *what)
  {
    const uint64_t p = sm8850::kVideoCc + pllOff;
    const bool needsReset = st.oppIndex != 0 || st.pllDirty || (ops.rd(p + kPllL) & kPllLValMask) != defL ||
                            (ops.rd(p + kPllAlpha) & 0xffffu) != defAlpha;
    if (needsReset) {
      if (!pllSetRateAt(pllOff, defL, defAlpha, what, nullptr)) {
        warn(what);
        st.pllDirty = true;
      }
    }
    pllDisableAt(pllOff, what);
  }
  void bridgeSyncReset(uint32_t regOff, const char *what)
  {
    const uint64_t pa = sm8850::kIris + regOff;
    ops.wr(pa, kBridgeSwReset | kBridgeHwResetDisable, what);
    ops.wr(pa, kBridgeHwResetDisable, what);
    ops.wr(pa, 0, what);
  }
  bool mvpNocLpiHandshakeAndReset(uint32_t resetMask, const char *what)
  {
    bool done = false, busy = false;
    for (unsigned n = 0; n < kLpiRetries; ++n) {
      ops.wr(sm8850::kIris + kAonNocLpiCtl, kLpiReq, "AON MVP NoC LPI: power-down request");
      ops.hw.delayUs(kLpiRetryUsCtl);
      const uint32_t v = ops.rd(sm8850::kIris + kAonNocLpiStatus);
      done = (v & kLpiDone) != 0;
      busy = (v & (kLpiDeny | kLpiActive)) != 0;
      if (done || !busy) break;
      ops.wr(sm8850::kIris + kAonNocLpiCtl, 0, "AON MVP NoC LPI: request withdrawn");
      ops.hw.delayUs(kLpiRetryUsCtl);
    }
    if (!done && busy) warn("MVP NoC low-power handshake denied 1000 times");
    // TB-323FU patch 0088: release MVP NoC LPI request after handshake so next collapse/resume does not hang firmware.
    ops.wr(sm8850::kIris + kAonNocLpiCtl, 0, "AON MVP NoC LPI: request withdrawn (vpu4x)");
    ops.wr(sm8850::kIris + kAonNocResetReq, resetMask, what);
    if (!ops.pollFor(sm8850::kIris + kAonNocResetAck, [resetMask](uint32_t v) { return (v & resetMask) != 0; }, kLpiPollUs,
                     kLpiStepUs)) {
      warn(what);
      return false;
    }
    ops.wr(sm8850::kIris + sm8850::kAonNocResetSync, 0, "AON MVP NoC RESET_SYNCRST: 0");
    ops.wr(sm8850::kIris + kAonNocResetReq, 0, "AON MVP NoC RESET_REQ: clear");
    if (!ops.poll(sm8850::kIris + kAonNocResetAck, ~0u, 0, kLpiPollUs, kLpiStepUs)) {
      warn("AON MVP NoC reset ack did not clear");
      return false;
    }
    return true;
  }

  int onStepsSm8850()
  {
    st.pasUnloaded = false;
    uint32_t last = 0;
    // 10, 11: RPMh rails (MXC LOW_SVS, MMCX max(LOW_SVS, display floor)) and BCM MM1.
    step(kStepRails, "rails: MXC low_svs, MMCX at the display floor (SM8850 RPMh)");
    if (!st.railsUp) {
      if (rpmh::railsUp(ops, res, votes, sm8850::kMxcNeed, sm8850::kMmcxNeed)) return fail(kStepRails, kErrRpmh, votes.last.status);
      st.railsUp = true;
      st.railOppIndex = 0;
    }
    if (stopHere(kStepRails)) return fail(kStepRails, kErrStopped, 0);
    step(kStepBus, "bus: BCM MM1 on");
    if (!st.busOn) {
      if (rpmh::bus(ops, res, votes, true)) return fail(kStepBus, kErrRpmh, votes.last.status);
      st.busOn = true;
    }
    if (stopHere(kStepBus)) return fail(kStepBus, kErrStopped, 0);
    // 12: GCC video AHB (0x32004) and XO (0x32040).
    step(kStepGcc, "GCC video AHB and XO branches (SM8850)");
    const uint32_t gccCritical[] = {sm8850::kGccVideoAhb, sm8850::kGccVideoXo};
    for (uint32_t o : gccCritical) {
      const uint32_t v = ops.rd(kGcc + o);
      if (branchOn(v) && (v & kCbcrEnable)) continue;
      if (!branchEnable(kGcc + o, kHaltSkip, false, o == sm8850::kGccVideoAhb ? "gcc_video_ahb_clk: on" : "gcc_video_xo_clk: on", &last))
        return fail(kStepGcc, kErrGcc, last);
      (o == sm8850::kGccVideoAhb ? st.gccAhbOn : st.gccXoOn) = true;
    }
    if (stopHere(kStepGcc)) return fail(kStepGcc, kErrStopped, 0);
    // 13: VIDEO_CC probe-time set-up (videocc-kaanapali.c: 4 PLLs, 4 critical CBCRs, 0x9f24, 5 GDSC CFG3 & waits).
    step(kStepCcInit, "VIDEO_CC set-up (SM8850: PLL0..3, critical branches, 5 GDSC CFG3/waits)");
    if (!st.ccConfigured) {
      configurePllSm8850(sm8850::kCcPll0, sm8850::kPll0DefaultL, sm8850::kPll0DefaultAlpha, "pll0 config (360 MHz)");
      configurePllSm8850(sm8850::kCcPll1, sm8850::kPll123DefaultL, sm8850::kPll123DefaultAlpha, "pll1 config (480 MHz)");
      configurePllSm8850(sm8850::kCcPll2, sm8850::kPll123DefaultL, sm8850::kPll123DefaultAlpha, "pll2 config (480 MHz)");
      configurePllSm8850(sm8850::kCcPll3, sm8850::kPll123DefaultL, sm8850::kPll123DefaultAlpha, "pll3 config (480 MHz)");
      const uint32_t critical[] = {sm8850::kCcAhbClk, sm8850::kCcSleepClk, sm8850::kCcTsXoClk, sm8850::kCcXoClk};
      for (uint32_t o : critical) ops.set(sm8850::kVideoCc + o, kCbcrEnable, "SM8850 critical branch: CLK_EN");
      ops.set(sm8850::kVideoCc + sm8850::kCcSpare9f24, 1u, "SM8850 VIDEO_CC_SPARE1 0x9f24 bit 0");
      const uint32_t cfg3s[] = {sm8850::kCcMvs0aCfg3, sm8850::kCcMvs0Cfg3, sm8850::kCcVpp1Cfg3, sm8850::kCcVpp0Cfg3,
                                sm8850::kCcMvs0cCfg3};
      for (uint32_t c3 : cfg3s) ops.set(sm8850::kVideoCc + c3, sm8850::kAccuCfgMask, "SM8850 GDSC CFG3 ACCU_CFG");
      const struct { uint32_t gdsc, waits; } gdscs[] = {
          {sm8850::kCcMvs0cGdsc, sm8850::kGdscWaitsCore}, {sm8850::kCcMvs0Gdsc, sm8850::kGdscWaitsCore},
          {sm8850::kCcVpp0Gdsc, sm8850::kGdscWaitsPipe},  {sm8850::kCcVpp1Gdsc, sm8850::kGdscWaitsPipe},
          {sm8850::kCcMvs0aGdsc, sm8850::kGdscWaitsPipe},
      };
      for (const auto &g : gdscs) {
        ops.update(sm8850::kVideoCc + g.gdsc, kGdscHwControl | kGdscSwOverride | kGdscWaitMask, g.waits,
                   "SM8850 GDSC: wait values, HW control off");
        if (gdscOn(ops.rd(sm8850::kVideoCc + g.gdsc))) ops.set(sm8850::kVideoCc + g.gdsc, kGdscRetainFf, "SM8850 GDSC: RETAIN_FF");
      }
      st.ccConfigured = true;
    }
    if (stopHere(kStepCcInit)) return fail(kStepCcInit, kErrStopped, 0);
    // 14: controller GDSC MVS0C (0x814c).
    step(kStepCtrlGdsc, "controller GDSC MVS0C on (SM8850)");
    if (!st.ctrlGdsc) {
      st.ctrlGdsc = true;
      if (!gdscEnable(sm8850::kCcMvs0cGdsc, "mvs0c GDSC: out of collapse", &last)) return fail(kStepCtrlGdsc, kErrGdsc, last);
    }
    if (stopHere(kStepCtrlGdsc)) return fail(kStepCtrlGdsc, kErrStopped, 0);
    // 15: controller clocks (GCC AXI1 0x3202c, PLL0 360 MHz, mvs0c_clk_src, mvs0c_freerun, mvs0c).
    step(kStepCtrlClocks, "controller clocks: GCC AXI1, PLL0 360 MHz, mvs0c_clk_src, MVS0C");
    if (!st.axi1) {
      branchEnable(kGcc + sm8850::kGccVideoAxi1, kHaltSkip, true, "gcc_video_axi1_clk: on", &last);
      st.axi1 = true;
    }
    if (!st.pll) {
      st.pll = true;
      if (!startPllSm8850(sm8850::kCcPll0, sm8850::kPll0DefaultL, sm8850::kPll0DefaultAlpha, "pll0 (mvs0c)", &last))
        return fail(kStepCtrlClocks, kErrPll, last);
    }
    if (!st.rcg) {
      st.rcg = true;
      if (!rcgSetAt(sm8850::kCcMvs0cRcg, sm8850::kMvs0cCfgRun, "mvs0c_clk_src CFG: PLL0 / 1 (360 MHz)", &last))
        return fail(kStepCtrlClocks, kErrRcg, last);
    }
    if (!st.ctrlFreerun) {
      st.ctrlFreerun = true;
      if (!branchEnable(sm8850::kVideoCc + sm8850::kCcMvs0cFreerun, kHalt, false, "video_cc_mvs0c_freerun_clk: on", &last))
        return fail(kStepCtrlClocks, kErrBranch, last);
    }
    if (!st.ctrlClk) {
      st.ctrlClk = true;
      if (!branchEnable(sm8850::kVideoCc + sm8850::kCcMvs0cClk, kHaltVoted, true, "video_cc_mvs0c_clk: on", &last))
        return fail(kStepCtrlClocks, kErrBranch, last);
    }
    if (stopHere(kStepCtrlClocks)) return fail(kStepCtrlClocks, kErrStopped, 0);
    // 16: EFUSE monitor + hardware GDSCs (MVS0, VPP0, VPP1 per iris_vpu4x_power_on_hardware).
    step(kStepCodecGdsc, "codec GDSCs MVS0/VPP0/VPP1 on (SM8850 EFUSE-gated)");
    st.efuse = ops.rd(sm8850::kIris + sm8850::kWrapperEfuseMonitor);
    ops.hw.note("power: SM8850 EFUSE %08x (vpp0 %u vpp1 %u apv %u)", st.efuse, unsigned(vpp0Enabled()), unsigned(vpp1Enabled()),
                unsigned(apvEnabled()));
    if (!st.codecGdsc) {
      st.codecGdsc = true;
      if (!gdscEnable(sm8850::kCcMvs0Gdsc, "mvs0 GDSC: out of collapse", &last)) return fail(kStepCodecGdsc, kErrGdsc, last);
    }
    if (vpp0Enabled() && !st.vpp0Gdsc) {
      st.vpp0Gdsc = true;
      if (!gdscEnable(sm8850::kCcVpp0Gdsc, "mvs0_vpp0 GDSC: out of collapse", &last)) return fail(kStepCodecGdsc, kErrGdsc, last);
    }
    if (vpp1Enabled() && !st.vpp1Gdsc) {
      st.vpp1Gdsc = true;
      if (!gdscEnable(sm8850::kCcVpp1Gdsc, "mvs0_vpp1 GDSC: out of collapse", &last)) return fail(kStepCodecGdsc, kErrGdsc, last);
    }
    if (stopHere(kStepCodecGdsc)) return fail(kStepCodecGdsc, kErrStopped, 0);
    // 17: hardware clocks (PLL1/PLL2 480 MHz -> mvs0/mvs0b 240 MHz, AXI0, mvs0_freerun+mem, mvs0, mvs0b, vpp0, vpp1, APV).
    step(kStepCodecClocks, "codec clocks: PLL1..3, GCC AXI0, MVS0/BSE/VPP0/VPP1/APV (240 MHz)");
    if (!st.pll1) {
      st.pll1 = true;
      if (!startPllSm8850(sm8850::kCcPll1, sm8850::kPll123DefaultL, sm8850::kPll123DefaultAlpha, "pll1 (mvs0)", &last))
        return fail(kStepCodecClocks, kErrPll, last);
    }
    if (!st.rcgMvs0) {
      st.rcgMvs0 = true;
      if (!rcgSetAt(sm8850::kCcMvs0Rcg, sm8850::kMvs0CfgRun, "mvs0_clk_src CFG: PLL1 / 2 (240 MHz)", &last))
        return fail(kStepCodecClocks, kErrRcg, last);
    }
    if (!st.pll2) {
      st.pll2 = true;
      if (!startPllSm8850(sm8850::kCcPll2, sm8850::kPll123DefaultL, sm8850::kPll123DefaultAlpha, "pll2 (mvs0b)", &last))
        return fail(kStepCodecClocks, kErrPll, last);
    }
    if (!st.rcgMvs0b) {
      st.rcgMvs0b = true;
      if (!rcgSetAt(sm8850::kCcMvs0bRcg, sm8850::kMvs0CfgRun, "mvs0b_clk_src CFG: PLL2 / 2 (240 MHz)", &last))
        return fail(kStepCodecClocks, kErrRcg, last);
    }
    if (!st.axi0) {
      branchEnable(kGcc + sm8850::kGccVideoAxi0, kHaltSkip, true, "gcc_video_axi0_clk: on", &last);
      st.axi0 = true;
    }
    if (!st.codecFreerun) {
      st.codecFreerun = true;
      ops.clear(sm8850::kVideoCc + sm8850::kCcMvs0FreerunMem, kMemEnable, "video_cc_mvs0_freerun_clk memory: enabled");
      if (!ops.pollFor(sm8850::kVideoCc + sm8850::kCcMvs0FreerunMem, [](uint32_t v) { return (v & kMemAck) != 0; }, kBranchHaltUs, 1, &last))
        return fail(kStepCodecClocks, kErrBranch, last);
      if (!branchEnable(sm8850::kVideoCc + sm8850::kCcMvs0Freerun, kHalt, false, "video_cc_mvs0_freerun_clk: on", &last))
        return fail(kStepCodecClocks, kErrBranch, last);
    }
    if (!st.codecClk) {
      st.codecClk = true;
      if (!branchEnable(sm8850::kVideoCc + sm8850::kCcMvs0Clk, kHaltVoted, true, "video_cc_mvs0_clk: on", &last))
        return fail(kStepCodecClocks, kErrBranch, last);
    }
    if (!st.bseClk) {
      st.bseClk = true;
      if (!branchEnable(sm8850::kVideoCc + sm8850::kCcMvs0bClk, kHaltVoted, true, "video_cc_mvs0b_clk: on", &last))
        return fail(kStepCodecClocks, kErrBranch, last);
    }
    if (vpp0Enabled() && !st.vpp0Clk) {
      st.vpp0Clk = true;
      if (!branchEnable(sm8850::kVideoCc + sm8850::kCcVpp0Clk, kHaltVoted, true, "video_cc_mvs0_vpp0_clk: on", &last))
        return fail(kStepCodecClocks, kErrBranch, last);
    }
    if (vpp1Enabled() && !st.vpp1Clk) {
      st.vpp1Clk = true;
      if (!branchEnable(sm8850::kVideoCc + sm8850::kCcVpp1Clk, kHaltVoted, true, "video_cc_mvs0_vpp1_clk: on", &last))
        return fail(kStepCodecClocks, kErrBranch, last);
    }
    if (apvEnabled()) {
      if (!st.apvGdsc) {
        st.apvGdsc = true;
        if (!gdscEnable(sm8850::kCcMvs0aGdsc, "mvs0a GDSC: out of collapse", &last)) return fail(kStepCodecClocks, kErrGdsc, last);
      }
      if (!st.pll3) {
        st.pll3 = true;
        if (!startPllSm8850(sm8850::kCcPll3, sm8850::kPll123DefaultL, sm8850::kPll123DefaultAlpha, "pll3 (mvs0a)", &last))
          return fail(kStepCodecClocks, kErrPll, last);
      }
      if (!st.rcgMvs0a) {
        st.rcgMvs0a = true;
        if (!rcgSetAt(sm8850::kCcMvs0aRcg, sm8850::kMvs0CfgRun, "mvs0a_clk_src CFG: PLL3 / 2 (240 MHz)", &last))
          return fail(kStepCodecClocks, kErrRcg, last);
      }
      if (!st.apvClk) {
        st.apvClk = true;
        if (!branchEnable(sm8850::kVideoCc + sm8850::kCcMvs0aClk, kHaltVoted, true, "video_cc_mvs0a_clk: on", &last))
          return fail(kStepCodecClocks, kErrBranch, last);
      }
    }
    st.oppIndex = 0;
    st.pllDirty = false;
    if (stopHere(kStepCodecClocks)) return fail(kStepCodecClocks, kErrStopped, 0);
    // 18: core preset.
    step(kStepPreset, "WRAPPER_CORE_CLOCK_CONFIG = 0 (SM8850 core clock runs)");
    ops.wr(sm8850::kIris + kCoreClockConfig, 0, "WRAPPER_CORE_CLOCK_CONFIG: run");
    if (stopHere(kStepPreset)) return fail(kStepPreset, kErrStopped, 0);
    return kOk;
  }

  // iris_vpu4x_power_off_hardware (+ TB-323FU patch 0088 MVP NoC LPI release fix).
  void codecOffSm8850()
  {
    auto leaveHwMode = [&](bool &flag, uint32_t gdsc, const char *what) {
      if (!flag) return;
      ops.clear(sm8850::kVideoCc + gdsc, kGdscHwControl, what);
      ops.hw.delayUs(1);
      if (!ops.poll(sm8850::kVideoCc + gdsc + kGdscCfg, kGdscPowerUpComplete, kGdscPowerUpComplete, kGdscPollUs, 1)) warn(what);
      flag = false;
    };
    leaveHwMode(st.hwMode, sm8850::kCcMvs0Gdsc, "mvs0 GDSC: software mode");
    leaveHwMode(st.hwModeVpp0, sm8850::kCcVpp0Gdsc, "vpp0 GDSC: software mode");
    leaveHwMode(st.hwModeVpp1, sm8850::kCcVpp1Gdsc, "vpp1 GDSC: software mode");
    leaveHwMode(st.hwModeApv, sm8850::kCcMvs0aGdsc, "mvs0a GDSC: software mode");

    // APV power-off (iris_vpu4x_power_off_apv).
    if (st.apvGdsc || st.apvClk || st.rcgMvs0a || st.pll3 || requestedOn(sm8850::kCcMvs0aGdsc)) {
      if (codecReadable() && st.apvGdsc && st.apvClk) {
        if (ops.rd(sm8850::kIris + kCoreClockConfig) & sm8850::kApvClkHalt)
          ops.wr(sm8850::kIris + kCoreClockConfig, 0, "WRAPPER_CORE_CLOCK_CONFIG: clear APV halt");
        if (mvpNocLpiHandshakeAndReset(sm8850::kApvNocResetMask, "AON MVP NoC APV reset") && !st.pasUnloaded)
          bridgeSyncReset(sm8850::kApvBridgeSyncReset, "APV bridge sync reset");
      }
      if (st.apvClk) {
        branchDisable(sm8850::kVideoCc + sm8850::kCcMvs0aClk, kHaltVoted, true, "video_cc_mvs0a_clk: off");
        st.apvClk = false;
      }
      if (st.rcgMvs0a) {
        if (!rcgSetAt(sm8850::kCcMvs0aRcg, kRcgCfgXo, "mvs0a_clk_src CFG: XO (parked)", nullptr)) warn("mvs0a_clk_src park");
        st.rcgMvs0a = false;
      }
      if (st.pll3) {
        stopPllSm8850(sm8850::kCcPll3, sm8850::kPll123DefaultL, sm8850::kPll123DefaultAlpha, "pll3 standby");
        st.pll3 = false;
      }
      if (st.apvGdsc || requestedOn(sm8850::kCcMvs0aGdsc)) {
        gdscDisable(sm8850::kCcMvs0aGdsc, "mvs0a GDSC: collapse");
        st.apvGdsc = false;
      }
    }

    // Main codec power-off.
    if (codecReadable() && (ops.rd(sm8850::kIris + kCorePowerStatus) & kCorePowered)) {
      if (ops.rd(sm8850::kIris + kCoreClockConfig) & sm8850::kCoreClkHalt)
        ops.wr(sm8850::kIris + kCoreClockConfig, 0, "WRAPPER_CORE_CLOCK_CONFIG: run");
      if (!ops.pollFor(sm8850::kIris + kVcodecIdleStatus, [](uint32_t v) { return (v & sm8850::kVpu4IdleBits) != 0; },
                       kIdlePollUs, kIdleStepUs))
        warn("VPU 4.0 idle status did not assert within 20 ms");
      if (mvpNocLpiHandshakeAndReset(sm8850::kMvpNocResetMask, "AON MVP NoC main reset") && !st.pasUnloaded)
        bridgeSyncReset(kAhbBridgeSyncReset, "AHB bridge sync reset");
    }

    // Disable hardware clocks before collapsing GDSCs (iris_vpu4x_disable_hardware_clocks).
    if (st.vpp1Clk) {
      branchDisable(sm8850::kVideoCc + sm8850::kCcVpp1Clk, kHaltVoted, true, "video_cc_mvs0_vpp1_clk: off");
      st.vpp1Clk = false;
    }
    if (st.vpp0Clk) {
      branchDisable(sm8850::kVideoCc + sm8850::kCcVpp0Clk, kHaltVoted, true, "video_cc_mvs0_vpp0_clk: off");
      st.vpp0Clk = false;
    }
    if (st.bseClk) {
      branchDisable(sm8850::kVideoCc + sm8850::kCcMvs0bClk, kHaltVoted, true, "video_cc_mvs0b_clk: off");
      st.bseClk = false;
    }
    if (st.codecClk) {
      branchDisable(sm8850::kVideoCc + sm8850::kCcMvs0Clk, kHaltVoted, true, "video_cc_mvs0_clk: off");
      st.codecClk = false;
    }
    if (st.codecFreerun) {
      ops.set(sm8850::kVideoCc + sm8850::kCcMvs0FreerunMem, kMemEnable, "video_cc_mvs0_freerun_clk memory: disabled");
      branchDisable(sm8850::kVideoCc + sm8850::kCcMvs0Freerun, kHalt, false, "video_cc_mvs0_freerun_clk: off");
      st.codecFreerun = false;
    }
    if (st.axi0) {
      branchDisable(kGcc + sm8850::kGccVideoAxi0, kHaltSkip, true, "gcc_video_axi0_clk: off");
      st.axi0 = false;
    }
    if (st.rcgMvs0b) {
      if (!rcgSetAt(sm8850::kCcMvs0bRcg, kRcgCfgXo, "mvs0b_clk_src CFG: XO (parked)", nullptr)) warn("mvs0b_clk_src park");
      st.rcgMvs0b = false;
    }
    if (st.pll2) {
      stopPllSm8850(sm8850::kCcPll2, sm8850::kPll123DefaultL, sm8850::kPll123DefaultAlpha, "pll2 standby");
      st.pll2 = false;
    }
    if (st.rcgMvs0) {
      if (!rcgSetAt(sm8850::kCcMvs0Rcg, kRcgCfgXo, "mvs0_clk_src CFG: XO (parked)", nullptr)) warn("mvs0_clk_src park");
      st.rcgMvs0 = false;
    }
    if (st.pll1) {
      stopPllSm8850(sm8850::kCcPll1, sm8850::kPll123DefaultL, sm8850::kPll123DefaultAlpha, "pll1 standby");
      st.pll1 = false;
    }
    if (st.vpp1Gdsc || requestedOn(sm8850::kCcVpp1Gdsc)) {
      gdscDisable(sm8850::kCcVpp1Gdsc, "mvs0_vpp1 GDSC: collapse");
      st.vpp1Gdsc = false;
    }
    if (st.vpp0Gdsc || requestedOn(sm8850::kCcVpp0Gdsc)) {
      gdscDisable(sm8850::kCcVpp0Gdsc, "mvs0_vpp0 GDSC: collapse");
      st.vpp0Gdsc = false;
    }
    if (st.codecGdsc || requestedOn(sm8850::kCcMvs0Gdsc)) {
      gdscDisable(sm8850::kCcMvs0Gdsc, "mvs0 GDSC: collapse");
      st.codecGdsc = false;
    }
  }

  // iris_vpu35_vpu4x_power_off_controller on SM8850.
  void controllerOffSm8850()
  {
    if (controllerReadable()) {
      do {
        ops.wr(sm8850::kIris + kX2Rpmh, kX2RpmhMaskAll, "X2RPMH: both masked");
        ops.wr(sm8850::kIris + kCpuNocLpiCtl, kLpiReq, "CPU NoC LPI: power-down request");
        if (!ops.poll(sm8850::kIris + kCpuNocLpiStatus, kLpiDone, kLpiDone, kLpiPollUs, kLpiStepUs)) {
          warn("the CPU NoC low-power ack did not come");
          ops.wr(sm8850::kIris + kCpuNocLpiCtl, 0, "CPU NoC LPI: request withdrawn after timeout (cycle-safe)");
          break;
        }
        ops.wr(sm8850::kIris + kCpuNocLpiCtl, 0, "CPU NoC LPI: request withdrawn");
        bool done = false, busy = false;
        for (unsigned n = 0; n < kLpiRetries; ++n) {
          ops.wr(sm8850::kIris + kAonVideoCtlNocLpiCtl, kLpiReq, "video-ctl NoC LPI: power-down request");
          ops.hw.delayUs(kLpiRetryUsCtl);
          const uint32_t v = ops.rd(sm8850::kIris + kAonVideoCtlNocLpiStatus);
          done = (v & kLpiDone) != 0;
          busy = (v & (kLpiDeny | kLpiActive)) != 0;
          if (done || !busy) break;
          ops.wr(sm8850::kIris + kAonVideoCtlNocLpiCtl, 0, "video-ctl NoC LPI: request withdrawn");
          ops.hw.delayUs(kLpiRetryUsCtl);
        }
        if (!done && busy) warn("the video-ctl NoC low-power handshake was denied 1000 times");
        if (!ops.poll(sm8850::kIris + kAonVideoCtlNocLpiStatus, kLpiDone, kLpiDone, kLpiPollUs, kLpiStepUs)) {
          warn("the video-ctl NoC low-power ack did not come");
          ops.wr(sm8850::kIris + kAonVideoCtlNocLpiCtl, 0, "video-ctl NoC LPI: request withdrawn after timeout");
          break;
        }
        ops.wr(sm8850::kIris + kAonVideoCtlNocLpiCtl, 0, "video-ctl NoC LPI: request withdrawn");
        ops.wr(sm8850::kIris + kDebugBridgeLpiCtl, 0, "debug bridge LPI: none");
        ops.poll(sm8850::kIris + kDebugBridgeLpiStatus, ~0u, 0, kLpiPollUs, kLpiStepUs);
      } while (false);
    }
    if (traceOff && controllerReadable())
      ops.hw.note("V3 power-off NoC cpu request %08x status %08x video request %08x status %08x",
                  ops.rd(sm8850::kIris + kCpuNocLpiCtl), ops.rd(sm8850::kIris + kCpuNocLpiStatus),
                  ops.rd(sm8850::kIris + kAonVideoCtlNocLpiCtl), ops.rd(sm8850::kIris + kAonVideoCtlNocLpiStatus));
    if (st.ctrlClk) {
      branchDisable(sm8850::kVideoCc + sm8850::kCcMvs0cClk, kHaltVoted, true, "video_cc_mvs0c_clk: off");
      st.ctrlClk = false;
    }
    if (st.ctrlFreerun) {
      branchDisable(sm8850::kVideoCc + sm8850::kCcMvs0cFreerun, kHalt, false, "video_cc_mvs0c_freerun_clk: off");
      st.ctrlFreerun = false;
    }
    if (st.rcg) {
      if (!rcgSetAt(sm8850::kCcMvs0cRcg, kRcgCfgXo, "mvs0c_clk_src CFG: XO (parked)", nullptr)) warn("mvs0c_clk_src park");
      st.rcg = false;
    }
    if (st.pll) {
      stopPllSm8850(sm8850::kCcPll0, sm8850::kPll0DefaultL, sm8850::kPll0DefaultAlpha, "pll0 standby");
      st.oppIndex = 0;
      st.pll = false;
    }
    if (st.axi1) {
      branchDisable(kGcc + sm8850::kGccVideoAxi1, kHaltSkip, true, "gcc_video_axi1_clk: off");
      st.axi1 = false;
    }
    if (st.ctrlGdsc || requestedOn(sm8850::kCcMvs0cGdsc)) {
      gdscDisable(sm8850::kCcMvs0cGdsc, "mvs0c GDSC: collapse");
      st.ctrlGdsc = false;
      resetWaysSm8850();
    }
  }

  // MVS0 (and VPP0/VPP1/APV on SM8850) to hardware control after firmware boots (iris_vpu4x_set_hwmode / iris_vpu_set_hwmode).
  void hardwareMode()
  {
    if (isSm8850()) {
      if (apvEnabled() && !st.pasUnloaded) bridgeSyncReset(sm8850::kApvBridgeSyncReset, "APV bridge sync reset (hwmode)");
      if (!st.pasUnloaded) bridgeSyncReset(kAhbBridgeSyncReset, "AHB bridge sync reset (hwmode)");
      ops.set(sm8850::kVideoCc + sm8850::kCcMvs0Gdsc, kGdscHwControl, "mvs0 GDSC: hardware mode");
      ops.hw.delayUs(1);
      st.hwMode = true;
      if (st.vpp0Gdsc) {
        ops.set(sm8850::kVideoCc + sm8850::kCcVpp0Gdsc, kGdscHwControl, "vpp0 GDSC: hardware mode");
        ops.hw.delayUs(1);
        st.hwModeVpp0 = true;
      }
      if (st.vpp1Gdsc) {
        ops.set(sm8850::kVideoCc + sm8850::kCcVpp1Gdsc, kGdscHwControl, "vpp1 GDSC: hardware mode");
        ops.hw.delayUs(1);
        st.hwModeVpp1 = true;
      }
      if (st.apvGdsc) {
        ops.set(sm8850::kVideoCc + sm8850::kCcMvs0aGdsc, kGdscHwControl, "mvs0a GDSC: hardware mode");
        ops.hw.delayUs(1);
        st.hwModeApv = true;
      }
      return;
    }
    ops.set(kVideoCc + kCcMvs0Gdsc, kGdscHwControl, "mvs0 GDSC: hardware mode");
    ops.hw.delayUs(1);
    st.hwMode = true;
  }
};

// V1's check of a powered core (the level 1 survey's readout with the gate open): both domains read, the codec powered, words that
// are not all ones (a bus error's pattern), no firmware (CTRL_STATUS 0), PLL(s) locked and the core clock at the 240 MHz OPP.
inline const char *poweredVerdict(const Clocks &c, const Core &r)
{
  if (!c.controller || !r.controllerRead) return "the controller's gate is closed after the power-on";
  if (!c.codec || !r.codecRead) return "the codec's gate is closed after the power-on";
  if (!(r.powerStatus & kCorePowered)) return "CORE_POWER_STATUS does not report the codec powered";
  if (r.hwVersion == 0xffffffffu || r.powerStatus == 0xffffffffu || r.intrMask == 0xffffffffu)
    return "the core's words read all ones (a bus error?)";
  if (r.ctrlStatus) return "CTRL_STATUS is not 0 (a firmware runs?)";
  if (c.soc == SocProfile::Sm8850) {
    if (!pllLocked(c.pllMode) || !pllLocked(c.pll1Mode) || oppIndex(mvs0Hz(c), SocProfile::Sm8850) != 0)
      return "PLL0/PLL1 is not locked or the core clock is not 240 MHz";
    return nullptr;
  }
  if (!pllLocked(c.pllMode) || oppIndex(mvs0Hz(c)) != 0) return "PLL0 is not locked or the core clock is not 240 MHz";
  return nullptr;
}

}  // namespace sm8750video
