// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: UniXNU-xiaomipad8pro commit 3365412ecd7b by way of onepluspad-2pro-macos v0.14.1, drivers/soc/bluetooth/GeniUart.h (UPSTREAM).
// The Bluetooth UART's own part of the GENI serial engine over GeniSerial.h: the look-only survey (loads only, behind its gates) and the
// engine's clock source plan, as pure functions that the host tests check.
//
// The survey's rules:
//   always       GCC (the vote word, the five branches, the RCG and its DFS table) and TLMM: always-on blocks
//   SE clocked   (the five branches running) the wrapper's version word and the engine's registers, except the FIFO windows: a load of the
//                RX FIFO pops a word, so 0x700..0x7ff is never loaded by anything in this file
// A load from an unclocked block stops the machine: every gated load happens after its gate read true in the same pass.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "BtHw.h"
#include "GeniSerial.h"

namespace baldurbt {

using namespace geni;

// An RCG's output from CFG, M and the N register (~(N - M)), for parent map 0 (BtHw.h): 0 when the source is unknown or M/N is
// degenerate (clk-rcg2's calc_rate: rate * 2 / (hid + 1), then * M / N in M/N mode).
inline uint32_t rcgRate(uint32_t cfg, uint32_t m, uint32_t nRegister)
{
  uint64_t hz = kRcgParentHz[(cfg >> 8) & 7u];
  const uint32_t hid = cfg & 0x1fu, mode = (cfg >> 12) & 3u;
  if (!hz) return 0;
  if (hid) hz = hz * 2 / (hid + 1);
  if (mode) {
    const uint32_t mm = m & 0xffffu, n = ((~nRegister) & 0xffffu) + mm;
    if (!mm || !n || mm > n) return 0;
    hz = hz * mm / n;
  }
  return uint32_t(hz);
}

// ----------------------------------------------------------------------------------------------------------- the survey
struct Clocks {
  uint32_t vote = 0;
  uint32_t cbcr[kBranchCount] = {};
  bool on[kBranchCount] = {};
  uint32_t rcgCmd = 0, rcgCfg = 0, rcgM = 0, rcgN = 0, rcgD = 0, rcgHz = 0;
  uint32_t dfsCmd = 0, dfsHz[kRcgDfsLevels] = {};
  bool dfs = false;
  bool seOn = false;   // all five branches running: the engine's and the wrapper's registers may be loaded
};
// A branch runs when its CLK_OFF bit is clear; with `hwcg`, an AHB branch under hardware gating (HW_CTL) whose vote bit is set counts as
// running too (it wakes on access).
inline bool branchRuns(const Branch &b, uint32_t cbcr, uint32_t vote, bool hwcg)
{
  if (!(cbcr & kCbcrClkOff)) return true;
  return hwcg && b.hwcg && (cbcr & kCbcrHwCtl) && (vote & b.vote);
}
template <class Load> Clocks surveyClocks(Load &&load, bool hwcg)
{
  Clocks c;
  c.vote = load(kGcc + kGccVote);
  c.seOn = true;
  for (unsigned i = 0; i < kBranchCount; ++i) {
    c.cbcr[i] = load(kGcc + kBranches[i].cbcr);
    c.on[i] = branchRuns(kBranches[i], c.cbcr[i], c.vote, hwcg);
    c.seOn = c.seOn && c.on[i];
  }
  const uint64_t r = kGcc + kGccRcg;
  c.rcgCmd = load(r);
  c.rcgCfg = load(r + kRcgCfg);
  c.rcgM = load(r + kRcgM);
  c.rcgN = load(r + kRcgN);
  c.rcgD = load(r + kRcgD);
  c.rcgHz = rcgRate(c.rcgCfg, c.rcgM, c.rcgN);
  c.dfsCmd = load(r + kRcgDfsCmd);
  c.dfs = (c.dfsCmd & 1u) != 0;
  if (c.dfs)
    for (unsigned l = 0; l < kRcgDfsLevels; ++l)
      c.dfsHz[l] = rcgRate(load(r + kRcgDfsPerf + 4 * l), load(r + kRcgDfsM + 4 * l), load(r + kRcgDfsN + 4 * l));
  return c;
}

struct PinWords {
  uint32_t cfg = 0, io = 0;
};
struct PinDecode {
  unsigned pull, function, driveMa;
  bool outputEnable, in, out;
};
inline PinDecode decodePin(uint32_t cfg, uint32_t io)
{
  PinDecode d;
  d.pull = cfg & 3u;
  d.function = (cfg >> 2) & 0xfu;
  d.driveMa = (((cfg >> 6) & 7u) + 1) * 2;
  d.outputEnable = (cfg >> 9) & 1u;
  d.in = io & 1u;
  d.out = (io >> 1) & 1u;
  return d;
}
inline const char *pullName(unsigned pull) { return pull == 0 ? "none" : pull == 1 ? "down" : pull == 2 ? "keeper" : "up"; }
// What the DT's active state asks for (BtHw.h kPins): the function, and the pull it names.
inline bool pinAsDt(const Pin &p, const PinDecode &d)
{
  const unsigned pull = p.pull < 0 ? 1u : p.pull > 0 ? 3u : 0u;
  return d.function == p.function && d.pull == pull;
}
struct Pins {
  PinWords pin[kPinCount];
};
template <class Load> Pins surveyPins(Load &&load)
{
  Pins p;
  for (unsigned i = 0; i < kPinCount; ++i) p.pin[i] = {load(tlmmCfg(kPins[i].gpio)), load(tlmmIo(kPins[i].gpio))};
  return p;
}

// The engine and the wrapper's version: loaded only when Clocks::seOn. Never the FIFO windows.
struct Se {
  bool read = false;
  uint32_t qupVersion = 0;
  uint32_t status = 0, mClk = 0, ifDisable = 0, fwRevision = 0, clkSel = 0, txTrans = 0, manualRfr = 0, dmaMode = 0;
  uint32_t mIrqStatus = 0, sIrqStatus = 0, txFifoStatus = 0, rxFifoStatus = 0, ios = 0, seIrqEn = 0, hwParam0 = 0, hwParam1 = 0;
};
constexpr uint32_t kSeSurveyOffsets[] = {kGeniStatus, kSerMClkCfg, kIfDisable, kFwRevision, kClkSel, kUartTxTransCfg, kUartManualRfr,
                                         kDmaModeEn, kMIrqStatus, kSIrqStatus, kTxFifoStatus, kRxFifoStatus, kGeniIos, kSeIrqEn,
                                         kHwParam0, kHwParam1};
constexpr bool inFifoWindow(uint32_t off) { return off >= kTxFifo && off < kTxFifoStatus; }
template <class Load> Se surveySe(const Clocks &c, Load &&load)
{
  Se s;
  if (!c.seOn) return s;
  s.read = true;
  s.qupVersion = load(kQup + kQupHwVersion);
  const auto r = [&](uint32_t off) { return inFifoWindow(off) ? 0u : load(kSe + off); };
  s.status = r(kGeniStatus);
  s.mClk = r(kSerMClkCfg);
  s.ifDisable = r(kIfDisable);
  s.fwRevision = r(kFwRevision);
  s.clkSel = r(kClkSel);
  s.txTrans = r(kUartTxTransCfg);
  s.manualRfr = r(kUartManualRfr);
  s.dmaMode = r(kDmaModeEn);
  s.mIrqStatus = r(kMIrqStatus);
  s.sIrqStatus = r(kSIrqStatus);
  s.txFifoStatus = r(kTxFifoStatus);
  s.rxFifoStatus = r(kRxFifoStatus);
  s.ios = r(kGeniIos);
  s.seIrqEn = r(kSeIrqEn);
  s.hwParam0 = r(kHwParam0);
  s.hwParam1 = r(kHwParam1);
  return s;
}

// ------------------------------------------------------------------------------------------------- the clock source's plan (pure)
// The RCG's registers for one entry of its table (DFS off): CFG keeps the bits clk-rcg2 does not own; M, N and D are 16-bit fields (their
// upper bits kept); `mnd` false: the entry has no M/N and those three are not written. The writes go M, N, D, CFG, then CMD's update bit.
struct RcgPlan {
  bool ok = false, mnd = false;
  uint32_t cfg = 0, m = 0, n = 0, d = 0;
};
inline RcgPlan planRcg(uint32_t hz, uint32_t cfgNow, uint32_t mNow, uint32_t nNow, uint32_t dNow)
{
  RcgPlan p;
  for (const RcgEntry &e : kRcgTable) {
    if (e.hz != hz) continue;
    p.ok = true;
    p.mnd = e.n != 0;
    p.cfg = (cfgNow & ~kRcgCfgMask) | uint32_t(e.source) << 8 | e.halfDivider | (p.mnd && e.m != e.n ? 2u << 12 : 0u);
    if (p.mnd) {
      const uint32_t twoD = e.n < e.m ? e.m : e.n > 2u * (e.n - e.m) ? 2u * (e.n - e.m) : e.n;   // clamp(N, M, 2 (N - M))
      p.m = (mNow & ~0xffffu) | e.m;
      p.n = (nNow & ~0xffffu) | (~uint32_t(e.n - e.m) & 0xffffu);
      p.d = (dNow & ~0xffffu) | (~twoD & 0xffffu);
    }
    return p;
  }
  return p;
}

}  // namespace baldurbt
