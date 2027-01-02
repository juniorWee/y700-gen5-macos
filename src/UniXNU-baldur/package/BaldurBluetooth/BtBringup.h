// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: UniXNU-xiaomipad8pro commit 3365412ecd7b by way of onepluspad-2pro-macos v0.14.1, drivers/soc/bluetooth/BtBringup.h, with the
// in-band wake handling of legion-y700-gen4-macos (UPSTREAM). Reworked for this tablet: the power side is the Wi-Fi port's, every in-band
// wake of the chip is answered wherever this file waits, one byte a FIFO word on the receiving side, and four routes tried in turn.
//
// From "nothing" to "the controller answers HCI" as portable sequences: what is written, in which order, with which read-backs, waits and
// timeouts, and the polled GENI UART that carries it all, also later for macOS. Every hardware access goes through the Hw callbacks (a
// window and an offset, the power function), so the host tests run the whole ladder against register models wired to a simulated
// controller and can make any step fail. Nothing here maps memory or reaches an address outside the windows the owner mapped.
//
// Power, steps 201, 202: the four UART pins parked as the device tree's default state has them; then the rails, the RF clock and BT_EN's
// pulse, all in package/BaldurWifi/BaldurWcnPower.cpp.
// UART, steps 301 to 305: the five QUPv3 wrapper 3 votes and their branches running; the engine's protocol, FIFO interface and depths; its
// clock source (a DFS level when the boot chain enabled DFS, else the RCG set by hand for 115200 x 16); what an earlier owner left in the
// engine cancelled and flushed; 115200 8N1 with hardware flow control, FIFO mode, polled; the pins; the line state.
// Controller, steps 401 to 413: QcaCodec.h's qcaSetup over this UART.
//
// The rules every step keeps:
//   - nothing is read or written in the engine or the wrapper before the five branches run: an unclocked access stops the machine;
//   - the vote word is shared: bits are only ever set in it, never cleared, not even on failure;
//   - every poll is bounded and its timeout an error; a failure stops there and leaves the hardware safe (safeOff: the engine stopped, the
//     pins parked, BT_EN low);
//   - an in-band wake (0xfd) from the chip is answered (0xfc) at every point where this file waits, also between the segments of a
//     download that is not acknowledged: the chip stops listening otherwise (seen on the Y700 Gen 4 during the download and while TME-L
//     starts).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "BtHw.h"
#include "GeniUart.h"
#include "HciH4.h"
#include "QcaCodec.h"

namespace baldurbt {

// The windows the owner maps.
enum Win : unsigned { kWinGcc, kWinTlmm, kWinSe, kWinQup, kWinCount };
constexpr uint64_t kWinBase[kWinCount] = {kGcc, kTlmm, kSe, kQup};
constexpr uint64_t kWinBytes[kWinCount] = {kGccBytes, kTlmmBytes, kSeBytes, kQupBytes};

enum BringupStep : int {
  kStepPark = 201, kStepPower = 202,
  kStepClocks = 301, kStepSeCheck = 302, kStepSource = 303, kStepSeInit = 304, kStepPins = 305,
};
enum BringupError : int {
  kBtOk = 0, kBtArgument = -2, kBtPower = -3, kBtVote = -4, kBtPins = -5, kBtBranch = -8, kBtProtocol = -9, kBtFifo = -10, kBtRcg = -11,
  kBtClock = -12, kBtEngine = -13, kBtCancelled = -14, kBtTx = -15, kBtSetup = -16,
};
inline const char *bringupErrorName(int e)
{
  switch (e) {
  case kBtOk: return "none";
  case kBtArgument: return "bad arguments";
  case kBtPower: return "the chip's power (BaldurWcnPower) failed";
  case kBtVote: return "the QUP votes did not stay set";
  case kBtPins: return "a UART pin did not take its configuration";
  case kBtBranch: return "a QUPv3 wrapper 3 branch clock did not start";
  case kBtProtocol: return "the engine does not carry the UART protocol";
  case kBtFifo: return "the engine's FIFO interface is off or its FIFOs are implausible";
  case kBtRcg: return "the engine's clock source did not take its configuration";
  case kBtClock: return "no serial clock for the baud rate";
  case kBtEngine: return "a command left in the engine did not stop";
  case kBtCancelled: return "stopped on request";
  case kBtTx: return "the UART did not send (CTS never asserted?)";
  case kBtSetup: return "the controller set-up failed";
  default: return "?";
  }
}

struct Hw {
  void *ctx = nullptr;
  uint32_t (*read)(void *ctx, unsigned win, uint32_t off) = nullptr;
  // Writes and completes with a barrier; `what` names it for the log (the owner logs a kind once and counts repeats).
  void (*write)(void *ctx, unsigned win, uint32_t off, uint32_t value, const char *what) = nullptr;
  // Sets bits in a word that other drivers write too, and makes sure that they stay set. Returns the word as it stands then.
  uint32_t (*setBits)(void *ctx, unsigned win, uint32_t off, uint32_t bits, const char *what) = nullptr;
  uint32_t (*clearBits)(void *ctx, unsigned win, uint32_t off, uint32_t bits, const char *what) = nullptr;   // the same, taken back
  void (*udelay)(void *ctx, unsigned us) = nullptr;
  void (*msleep)(void *ctx, unsigned ms) = nullptr;
  uint64_t (*nowUs)(void *ctx) = nullptr;
  // on: the rails, the RF clock and a BT_EN pulse, back when the chip had its start-up time; off: BT_EN low. 0, or negative.
  int (*power)(void *ctx, bool on) = nullptr;
  bool (*cancelled)(void *ctx) = nullptr;                          // optional
  void (*step)(void *ctx, int step, const char *what) = nullptr;   // optional: one line before each step
};

// The firmware files: the owner reads them from the tablet's own partitions.
struct FwIo {
  void *ctx = nullptr;
  int (*size)(void *ctx, const char *name, uint32_t *bytes) = nullptr;
  int (*read)(void *ctx, const char *name, uint32_t offset, uint8_t *to, uint32_t n) = nullptr;
};

struct Options {
  int32_t maxClockErrorPpm = 25000;    // a serial clock further than 2.5 % from the baud rate is refused
  bool ignoreCts = false;              // send without waiting for the chip's CTS (set by the ladder after a TX that never left)
  unsigned ctsWaitMs = 300;            // how long CTS may take to assert after the pins are connected
  SetupOptions setup;
};

struct UartState {
  uint32_t voteBefore = 0, voteAfter = 0;
  uint32_t cbcr[kBranchCount] = {};
  unsigned branchPolls = 0;
  bool voted = false, clocked = false, engineUp = false, pinsMuxed = false;
  uint32_t qupVersion = 0, fwRevision = 0, ifDisable = 0, hwParam0 = 0, hwParam1 = 0;
  uint32_t statusBefore = 0, dmaBefore = 0, txFifoBefore = 0;   // what an earlier owner left in the engine
  Fifo tx{}, rx{};
  bool dfs = false;
  uint32_t dfsCmd = 0, rcgCfgBefore = 0, rcgCfgAfter = 0, rcgHzBefore = 0, rcgHz = 0;
  unsigned rcgPolls = 0;
  bool rcgProgrammed = false;
  ClockPlan clock{};
  unsigned planWrites = 0;
  uint32_t ios = 0;
  unsigned ctsMs = 0;
  uint32_t pinCfg[4] = {}, pinIo[4] = {};
  unsigned drained = 0;
  // A sleep in which the engine may lose its clocks and its supply (uartRest, uartBack).
  bool resting = false;
  unsigned sleptMs = 0;                                         // how long the chip took to say that it sleeps, before the line was held
  uint32_t kept[6] = {};
  unsigned forgotten = 0;                                       // of them: not as they were when the clocks were back
};

// ------------------------------------------------------------------------------------------------------------ small helpers
// The TLMM control word of a pin state: pull (-1 down, 0 none, 1 up), function, drive in mA (2..16), output enable. Bits 9:0.
constexpr uint32_t kPinCfgMask = 0x3ffu;
inline uint32_t pinConfig(int pull, unsigned function, unsigned driveMa, bool output)
{
  const uint32_t pullBits = pull < 0 ? 1u : pull > 0 ? 3u : 0u;
  const uint32_t drive = driveMa >= 2 && driveMa <= 16 ? driveMa / 2 - 1 : 0u;
  return pullBits | (function & 0xfu) << 2 | (drive & 7u) << 6 | (output ? 1u << 9 : 0u);
}
inline bool hwUsable(const Hw &hw) { return hw.read && hw.write && hw.setBits && hw.clearBits && hw.udelay && hw.msleep && hw.nowUs && hw.power; }
inline bool cancelled(const Hw &hw) { return hw.cancelled && hw.cancelled(hw.ctx); }
inline void announce(const Hw &hw, int step, const char *what)
{
  if (hw.step) hw.step(hw.ctx, step, what);
}
inline void pinWrite(const Hw &hw, const Pin &pin, int pull, unsigned function, const char *what)
{
  const uint32_t off = pin.gpio * kTlmmStride;
  hw.write(hw.ctx, kWinTlmm, off, (hw.read(hw.ctx, kWinTlmm, off) & ~kPinCfgMask) | pinConfig(pull, function, kUartDriveMa, false), what);
}
inline void parkPins(const Hw &hw)
{
  for (unsigned i = kPinCts; i <= kPinRx; ++i) pinWrite(hw, kPins[i], kPins[i].parked, 0, "UART pin parked: GPIO input, the DT's default pulls");
}

// ================================================================================================== the polled GENI UART
// FIFO mode, interrupts off at SE_IRQ_EN (the status bits latch and are polled; BtUartIrq.h turns the receive interrupt on while its
// worker sleeps). TX: TX_TRANS_LEN, the START_TX command, the FIFO filled as it has room, four bytes a word, then M_CMD_DONE. RX: the
// START_READ command keeps the secondary sequencer receiving; one byte a FIFO word (as UniXNU-iceland does on this SoC: a word that went
// out half full can then never be mistaken for a full one), so the word count is the byte count. The engine drops RFR by itself when half
// its RX FIFO is full, so a slow poll loses nothing.
constexpr uint32_t kRxPackOneByte = 0xf;   // one vector: 8 bits, least significant first, the last of its word
constexpr uint32_t kSRxErrorBits = 1u << 9 | 1u << 10 | 1u << 24 | 1u << 25;   // S_IRQ_STATUS: parity, framing, FIFO under-/overrun
constexpr uint32_t kSRxBreakBits = 1u << 11 | 1u << 12;                        // break start and end
constexpr uint32_t kDmaDebug = 0xe40, kDmaTxFsmReset = 0xc58, kDmaRxFsmReset = 0xd58;   // DMA debug: bit 0 TX, bit 1 RX running

struct Port {
  const Hw *hw = nullptr;
  uint32_t qupVersion = 0, txDepth = 0, rxDepth = 0;
  bool dfs = false;
  uint32_t levels[20] = {};
  unsigned levelCount = 0;
  uint32_t rcgHz = 0;                  // DFS off: what the RCG gives now
  uint32_t baud = 0;
  bool flow = true, rxOn = false, ignoreCts = false;
  int32_t maxErrorPpm = 25000;
  uint64_t txBytes = 0, rxBytes = 0;
  unsigned txTimeouts = 0, cancels = 0, aborts = 0, flushedWords = 0, droppedPackets = 0, rxErrors = 0, rxBreaks = 0;
  // In-band sleep. pendingWakeAck: the chip said 0xfd and waits for 0xfc; chipSleeping: it said 0xfe since; wakeAcked: it answered ours.
  bool pendingWakeAck = false, chipSleeping = false, wakeAcked = false;
  unsigned ibs = 0, ibsAcks = 0, wakeTimeouts = 0;
  // The host's half of it, from the moment the controller is up with its sleep on (SetupOptions::sleep). hostAsleep: we said 0xfe, so the chip may sleep as
  // soon as it has nothing to say either, and is woken before the next packet.
  bool sleeps = false, hostAsleep = false;
  uint64_t lastTxUs = 0;
  unsigned chipSleeps = 0, hostSleeps = 0, hostWakes = 0, wakesAgain = 0;
  H4Decoder dec;
  static constexpr unsigned kQueue = 8;
  uint8_t ev[kQueue][3 + 255] = {};
  uint16_t evLen[kQueue] = {};
  uint8_t evType[kQueue] = {};
  unsigned evHead = 0, evCount = 0;
  // Once macOS is connected: whole packets, unchanged, into the owner's buffer instead of the queue. Peripheral-side packets and in-band
  // sleep bytes are taken out for as long as the port lives, not only during the set-up.
  uint8_t *raw = nullptr;
  size_t rawCap = 0, rawHave = 0;
  H4Boundary boundary;
  uint64_t backpressurePolls = 0;
};
static_assert(sizeof(Port::levels) / sizeof(uint32_t) >= kRcgTableCount, "the port's level table is too small");

// Forgets everything received so far that nobody took (at another speed, or before the controller was reset).
inline void portForget(Port &p)
{
  p.dec.reset();
  p.boundary.reset();
  p.evHead = p.evCount = 0;
  p.pendingWakeAck = p.chipSleeping = p.wakeAcked = false;
}

namespace detail {
inline uint32_t seRd(const Port &p, uint32_t off) { return p.hw->read(p.hw->ctx, kWinSe, off); }
inline void seWr(const Port &p, uint32_t off, uint32_t v, const char *what) { p.hw->write(p.hw->ctx, kWinSe, off, v, what); }
inline uint32_t gccRd(const Hw &hw, uint32_t off) { return hw.read(hw.ctx, kWinGcc, off); }
// Polls `off` for `mask` set (or clear) every 1 us, at most `polls` times.
inline bool sePoll(const Port &p, uint32_t off, uint32_t mask, bool set, unsigned polls)
{
  for (unsigned i = 0; i < polls; ++i) {
    if (((seRd(p, off) & mask) != 0) == set) return true;
    p.hw->udelay(p.hw->ctx, 1);
  }
  return ((seRd(p, off) & mask) != 0) == set;
}
// A pause in a wait that began at `since`: short at first, then the CPU is given back.
inline void pause(const Hw &hw, uint64_t since)
{
  if (hw.nowUs(hw.ctx) - since < 2000) hw.udelay(hw.ctx, 20);
  else hw.msleep(hw.ctx, 1);
}
}  // namespace detail

inline void portSleepByte(Port &p, uint8_t b)
{
  ++p.ibs;
  if (b == kIbsWakeInd) {
    p.chipSleeping = false;
    p.pendingWakeAck = true;
  } else if (b == kIbsSleepInd) {
    p.chipSleeping = true;
    ++p.chipSleeps;
  } else {
    p.chipSleeping = false;
    p.wakeAcked = true;
  }
}

// One received byte: to the owner's buffer (macOS connected) or through the decoder to the queue (oldest dropped when full).
inline void portFeed(Port &p, uint8_t byte)
{
  const auto sleep = [&p](uint8_t b) { portSleepByte(p, b); };
  if (p.raw) {
    p.boundary.feed(byte, [&p](const uint8_t *b, size_t n) {
      for (size_t i = 0; i < n && p.rawHave < p.rawCap; ++i) p.raw[p.rawHave++] = b[i];
    }, sleep);
    return;
  }
  p.dec.feed(&byte, 1, [&](uint8_t type, const uint8_t *pkt, size_t len) {
    if (!pkt) {
      sleep(type);
      return;
    }
    if ((type != kH4Event && type != kH4PeriEvent) || len > sizeof p.ev[0]) {
      ++p.droppedPackets;
      return;
    }
    if (p.evCount == Port::kQueue) {
      p.evHead = (p.evHead + 1) % Port::kQueue;
      --p.evCount;
      ++p.droppedPackets;
    }
    const unsigned at = (p.evHead + p.evCount) % Port::kQueue;
    for (size_t i = 0; i < len; ++i) p.ev[at][i] = pkt[i];
    p.evLen[at] = uint16_t(len);
    p.evType[at] = type;
    ++p.evCount;
  });
}

// Pops what the RX FIFO holds. Returns the bytes taken.
inline size_t portPoll(Port &p)
{
  using namespace detail;
  uint32_t words = seRd(p, kRxFifoStatus) & kRxWordsMask;
  if (!words) return 0;
  if (p.raw) {
    // The owner's buffer must have room before a word is popped; the engine's RFR holds the chip meanwhile. A held header may add to
    // the bytes that arrive.
    const size_t room = p.rawHave < p.rawCap ? p.rawCap - p.rawHave : 0;
    if (room <= H4Boundary::kMaxHeld) {
      ++p.backpressurePolls;
      return 0;
    }
    if (words > room - H4Boundary::kMaxHeld) words = uint32_t(room - H4Boundary::kMaxHeld);
  }
  // The status first, the FIFO after: what arrives in between sets its bit again.
  const uint32_t st = seRd(p, kSIrqStatus) & (kSRxFifoWatermark | kSRxFifoLast | kSRxErrorBits | kSRxBreakBits);
  if (st) seWr(p, kSIrqClear, st, "clear the receiver's status bits");
  if (st & kSRxErrorBits) ++p.rxErrors;
  if (st & kSRxBreakBits) ++p.rxBreaks;
  for (uint32_t w = 0; w < words; ++w) portFeed(p, uint8_t(seRd(p, kRxFifo)));
  p.rxBytes += words;
  return words;
}

inline void portStartRx(Port &p)
{
  using namespace detail;
  seWr(p, kSIrqClear, 0xffffffffu, "clear the secondary sequencer's status");
  seWr(p, kSCmd0, kUartStartRead << kOpcodeShift, "secondary sequencer: START_READ");
  p.rxOn = true;
}

// Cancel, else abort, the receiver (qcom_geni_serial's stop_rx order); what the FIFO still held goes to the decoder first.
inline bool portStopRx(Port &p)
{
  using namespace detail;
  (void)portPoll(p);
  bool stopped = true;
  if (seRd(p, kGeniStatus) & kSCmdActive) {
    seWr(p, kSCmdCtrl, kCmdCancel, "secondary sequencer: cancel");
    ++p.cancels;
    const bool cancelledOk = sePoll(p, kSIrqStatus, kIrqCmdCancel, true, 1000);
    (void)portPoll(p);
    seWr(p, kSIrqClear, seRd(p, kSIrqStatus), "clear the secondary sequencer's status");
    if (!cancelledOk || (seRd(p, kGeniStatus) & kSCmdActive)) {
      seWr(p, kSCmdCtrl, kCmdAbort, "secondary sequencer: abort");
      ++p.aborts;
      (void)sePoll(p, kSCmdCtrl, kCmdAbort, false, 1000);
      stopped = sePoll(p, kGeniStatus, kSCmdActive, false, 1000);
      seWr(p, kSIrqClear, 0xffffffffu, "clear the secondary sequencer's status");
      seWr(p, kForceDefault, 1, "force the IO defaults");
    }
  }
  p.rxOn = false;
  return stopped;
}

// Cancel, else abort, a TX command still running (cancel_tx_cmd's order).
inline bool portStopTx(Port &p)
{
  using namespace detail;
  if (!(seRd(p, kGeniStatus) & kMCmdActive)) return true;
  seWr(p, kMCmdCtrl, kCmdCancel, "main sequencer: cancel");
  ++p.cancels;
  if (!sePoll(p, kMIrqStatus, kIrqCmdCancel, true, 1000)) {
    seWr(p, kMCmdCtrl, kCmdAbort, "main sequencer: abort");
    ++p.aborts;
    (void)sePoll(p, kMIrqStatus, kIrqCmdAbort, true, 1000);
    seWr(p, kMIrqClear, kIrqCmdAbort, "clear the main sequencer's abort");
  }
  seWr(p, kMIrqClear, kIrqCmdCancel | kMCmdDone, "clear the main sequencer's cancel");
  return sePoll(p, kGeniStatus, kMCmdActive, false, 1000);
}

// Words that a stopped TX command left in the TX FIFO would go out in front of the next packet (UniXNU-wuji saw that on this SoC): they are
// clocked out with the TX pin parked (its pull-up keeps the line idle) and CTS ignored. Then the pin and CTS are as before.
inline bool portFlushTx(Port &p)
{
  using namespace detail;
  uint32_t words = seRd(p, kTxFifoStatus) & kTxWordsMask;
  if (!words) return true;
  const Hw &hw = *p.hw;
  const Pin &tx = kPins[kPinTx];
  const bool muxed = decodePin(hw.read(hw.ctx, kWinTlmm, tx.gpio * kTlmmStride), 0).function == tx.function;
  if (muxed) pinWrite(hw, tx, tx.parked, 0, "TX pin parked while the TX FIFO is emptied");
  const uint32_t cfg = seRd(p, kUartTxTransCfg);
  seWr(p, kUartTxTransCfg, cfg | kUartCtsMask, "TX: CTS ignored while the TX FIFO is emptied");
  for (unsigned round = 0; round < 4 && words; ++round) {
    p.flushedWords += words;
    seWr(p, kMIrqClear, kMCmdDone | kMTxFifoWatermark, "clear the main sequencer's done");
    seWr(p, kUartTxTransLen, words * 4, "UART TX length (emptying the FIFO)");
    seWr(p, kMCmd0, kUartStartTx << kOpcodeShift, "main sequencer: START_TX (emptying the FIFO)");
    const uint64_t t0 = hw.nowUs(hw.ctx);
    while (!(seRd(p, kMIrqStatus) & kMCmdDone) && hw.nowUs(hw.ctx) - t0 < 60000) pause(hw, t0);
    (void)portStopTx(p);
    words = seRd(p, kTxFifoStatus) & kTxWordsMask;
  }
  seWr(p, kMIrqClear, kMCmdDone | kMTxFifoWatermark, "clear the main sequencer's done");
  seWr(p, kUartTxTransCfg, cfg, "TX: CTS as before");
  if (muxed) pinWrite(hw, tx, tx.pull, tx.function, "TX pin to the engine again");
  return !words;
}

// Sends n bytes as one TX command. 0, kBtTx (the deadline passed: the command cancelled, the FIFO emptied) or kBtCancelled.
inline int portTransmit(Port &p, const uint8_t *b, size_t n, unsigned timeoutMs)
{
  using namespace detail;
  if (!n) return kBtOk;
  if (!b || n > 0xffffff) return kBtArgument;
  const Hw &hw = *p.hw;
  const auto giveUp = [&](int rc) {
    (void)portStopTx(p);
    (void)portFlushTx(p);
    return rc;
  };
  if (cancelled(hw)) return kBtCancelled;   // before every command too: an ELF download waits only at its end
  if (seRd(p, kGeniStatus) & kMCmdActive) (void)giveUp(0);
  seWr(p, kMIrqClear, kMCmdDone | kMTxFifoWatermark, "clear the main sequencer's done");
  seWr(p, kUartTxTransLen, uint32_t(n), "UART TX length");
  seWr(p, kMCmd0, kUartStartTx << kOpcodeShift, "main sequencer: START_TX");
  const uint64_t deadline = hw.nowUs(hw.ctx) + uint64_t(timeoutMs) * 1000;
  size_t i = 0;
  for (;;) {
    if (i < n) {
      if ((seRd(p, kTxFifoStatus) & kTxWordsMask) < p.txDepth) {
        const size_t take = n - i < 4 ? n - i : 4;
        seWr(p, kTxFifo, packWord(b + i, take), "TX FIFO word");
        i += take;
        continue;
      }
    } else if (seRd(p, kMIrqStatus) & kMCmdDone) {
      break;
    }
    if (cancelled(hw)) return giveUp(kBtCancelled);
    if (hw.nowUs(hw.ctx) >= deadline) {
      ++p.txTimeouts;
      return giveUp(kBtTx);
    }
    if (p.rxOn) (void)portPoll(p);
    if (p.baud < 1000000) hw.msleep(hw.ctx, 1);   // a millisecond is eleven bytes there
    else hw.udelay(hw.ctx, 10);
  }
  seWr(p, kMIrqClear, kMCmdDone | kMTxFifoWatermark, "clear the main sequencer's done");
  p.txBytes += n;
  return kBtOk;
}

// The answer the chip waits for after its 0xfd. Not while the line is between two speeds (flow control off): it waits until then. The chip
// may hold CTS for a while in the middle of a download, so the deadline is a generous one.
constexpr unsigned kIbsAckMs = 500;
inline int portServiceIbs(Port &p)
{
  int rc = kBtOk;
  for (unsigned i = 0; i < 4 && p.pendingWakeAck && p.flow && !rc; ++i) {
    p.pendingWakeAck = false;
    const uint8_t ack = kIbsWakeAck;
    rc = portTransmit(p, &ack, 1, kIbsAckMs);
    if (!rc) ++p.ibsAcks;
  }
  return rc;
}

// Asks the chip to wake (0xfd) and waits for its 0xfc: 0 acknowledged, 1 not within timeoutMs (the chip is taken as awake: at 115200 the
// ROM does not always answer), negative when the port failed.
inline int portWake(Port &p, unsigned timeoutMs)
{
  const Hw &hw = *p.hw;
  p.wakeAcked = false;
  const uint8_t wake = kIbsWakeInd;
  int rc = portTransmit(p, &wake, 1, 100);
  if (rc) return rc;
  const uint64_t t0 = hw.nowUs(hw.ctx);
  while (!p.wakeAcked) {
    if (cancelled(hw)) return kBtCancelled;
    const size_t got = portPoll(p);
    rc = portServiceIbs(p);
    if (rc) return rc;
    if (got) continue;
    if (hw.nowUs(hw.ctx) - t0 >= uint64_t(timeoutMs) * 1000) break;
    detail::pause(hw, t0);
  }
  p.chipSleeping = false;
  if (p.wakeAcked) {
    p.wakeTimeouts = 0;
    return 0;
  }
  ++p.wakeTimeouts;
  return 1;
}

// Before the next packet of a host that had said 0xfe: the chip is asked until it answers, every 100 ms as Linux does, because the byte that wakes its receiver may
// be lost there. A chip that is silent for so long is gone: what would be sent to it now is lost as well.
constexpr unsigned kWakeEachMs = 100, kWakeTries = 10;
inline int portHostAwake(Port &p)
{
  if (!p.hostAsleep) return kBtOk;
  for (unsigned i = 0; i < kWakeTries; ++i) {
    if (i) ++p.wakesAgain;
    const int rc = portWake(p, kWakeEachMs);
    if (!rc) {
      p.hostAsleep = false;
      ++p.hostWakes;
      return kBtOk;
    }
    if (rc != 1 && rc != kBtTx) return rc;
  }
  return kBtTx;
}

// The host has nothing to say for now.
inline int portHostAsleep(Port &p)
{
  if (!p.sleeps || p.hostAsleep) return kBtOk;
  const uint8_t sleep = kIbsSleepInd;
  int rc = portServiceIbs(p);
  if (!rc) rc = portTransmit(p, &sleep, 1, 100);
  if (rc) return rc;
  p.hostAsleep = true;
  ++p.hostSleeps;
  return kBtOk;
}

// A packet, whole: first an answer the chip waits for, then a wake-up. Without the host's half that is when the chip said that it sleeps (not again once it has
// ignored three).
inline int portSend(Port &p, const uint8_t *b, size_t n, unsigned timeoutMs)
{
  int rc = portServiceIbs(p);
  if (!rc && p.sleeps) {
    rc = portHostAwake(p);
  } else if (!rc && p.chipSleeping && p.flow && p.wakeTimeouts < 3) {
    rc = portWake(p, 50);
    if (rc > 0) rc = kBtOk;
  }
  if (!rc) rc = portTransmit(p, b, n, timeoutMs);
  if (rc) return rc;
  p.lastTxUs = p.hw->nowUs(p.hw->ctx);
  (void)portPoll(p);
  return portServiceIbs(p);
}

// The next packet of `type` from the queue: its length, 0 at the timeout, negative when the port failed. Others are dropped and counted.
inline int portPacket(Port &p, uint8_t type, uint8_t *out, size_t cap, unsigned timeoutMs)
{
  const Hw &hw = *p.hw;
  const uint64_t t0 = hw.nowUs(hw.ctx);
  for (;;) {
    while (p.evCount) {
      const unsigned at = p.evHead;
      p.evHead = (p.evHead + 1) % Port::kQueue;
      --p.evCount;
      if (p.evType[at] != type || p.evLen[at] > cap) {
        ++p.droppedPackets;
        continue;
      }
      for (size_t i = 0; i < p.evLen[at]; ++i) out[i] = p.ev[at][i];
      return int(p.evLen[at]);
    }
    if (cancelled(hw)) return kBtCancelled;
    const size_t got = portPoll(p);
    if (const int rc = portServiceIbs(p)) return rc;
    if (got) continue;
    if (hw.nowUs(hw.ctx) - t0 >= uint64_t(timeoutMs) * 1000) return 0;
    detail::pause(hw, t0);
  }
}

// Waits, and answers the chip meanwhile.
inline void portIdle(Port &p, unsigned ms)
{
  const Hw &hw = *p.hw;
  const uint64_t t0 = hw.nowUs(hw.ctx);
  do {
    if (p.rxOn) (void)portPoll(p);
    if (portServiceIbs(p)) return;
    hw.msleep(hw.ctx, 1);
  } while (hw.nowUs(hw.ctx) - t0 < uint64_t(ms) * 1000 && !cancelled(hw));
}

// Every byte sent has left: no TX command running and the TX FIFO empty. 0, kBtTx or kBtCancelled.
inline int portDrain(Port &p, unsigned timeoutMs)
{
  using namespace detail;
  const Hw &hw = *p.hw;
  const uint64_t t0 = hw.nowUs(hw.ctx);
  while ((seRd(p, kGeniStatus) & kMCmdActive) || (seRd(p, kTxFifoStatus) & kTxWordsMask)) {
    if (cancelled(hw)) return kBtCancelled;
    if (hw.nowUs(hw.ctx) - t0 >= uint64_t(timeoutMs) * 1000) return kBtTx;
    pause(hw, t0);
  }
  return kBtOk;
}

// The engine's RCG to one of its table's rates (DFS off): M, N, D, CFG, then the update bit, at most 500 us for it to clear.
inline int rcgProgram(const Hw &hw, uint32_t hz, uint32_t *cfgAfter, unsigned *polls)
{
  using detail::gccRd;
  constexpr uint32_t r = kGccRcg;
  const RcgPlan plan = planRcg(hz, gccRd(hw, r + kRcgCfg), gccRd(hw, r + kRcgM), gccRd(hw, r + kRcgN), gccRd(hw, r + kRcgD));
  if (!plan.ok) return kBtClock;
  if (plan.mnd) {
    hw.write(hw.ctx, kWinGcc, r + kRcgM, plan.m, "SE5 clock source: M");
    hw.write(hw.ctx, kWinGcc, r + kRcgN, plan.n, "SE5 clock source: N");
    hw.write(hw.ctx, kWinGcc, r + kRcgD, plan.d, "SE5 clock source: D");
  }
  hw.write(hw.ctx, kWinGcc, r + kRcgCfg, plan.cfg, "SE5 clock source: CFG");
  hw.write(hw.ctx, kWinGcc, r, gccRd(hw, r) | kRcgCmdUpdate, "SE5 clock source: update");
  unsigned n = 0;
  for (; n < kRcgUpdatePolls && (gccRd(hw, r) & kRcgCmdUpdate); ++n) hw.udelay(hw.ctx, 1);
  if (polls) *polls = n;
  if (cfgAfter) *cfgAfter = gccRd(hw, r + kRcgCfg);
  if (gccRd(hw, r) & kRcgCmdUpdate) return kBtRcg;
  return rcgRate(gccRd(hw, r + kRcgCfg), gccRd(hw, r + kRcgM), gccRd(hw, r + kRcgN)) == hz ? kBtOk : kBtRcg;
}

// The line to another speed: the receiver stopped, the source (DFS: a level; else the RCG), both serial clocks, the receiver started
// again; what was received at the old speed is forgotten.
inline int portSetBaud(Port &p, uint32_t baud)
{
  using namespace detail;
  const ClockPlan c = planClock(baud, p.qupVersion, p.levels, p.levelCount);
  if (!c.ok || c.errorPpm > p.maxErrorPpm || c.errorPpm < -p.maxErrorPpm) return kBtClock;
  if (const int rc = portDrain(p, 100)) return rc;
  if (!portStopRx(p)) return kBtEngine;
  if (!p.dfs && c.sourceHz != p.rcgHz) {
    if (const int rc = rcgProgram(*p.hw, c.sourceHz, nullptr, nullptr)) {
      portStartRx(p);
      return rc;
    }
    p.rcgHz = c.sourceHz;
  }
  seWr(p, kSerMClkCfg, c.serClkCfg, "serial clock (main)");
  seWr(p, kSerSClkCfg, c.serClkCfg, "serial clock (secondary)");
  seWr(p, kClkSel, p.dfs ? c.level & 7u : 0u, "the source level");
  p.baud = c.baud;
  portStartRx(p);
  const bool owed = p.pendingWakeAck;   // the chip still waits for that one, at whichever speed
  portForget(p);
  p.pendingWakeAck = owed;
  return kBtOk;
}

// Flow control on (CTS honoured unless it never asserted, RFR by the engine) or off (CTS ignored, RFR held not ready): the receiver
// stopped around it, as set_termios does. RFR says "not ready" before the receiver stops and "ready" only after it runs again: at 8 Mbit/s
// the chip's first byte follows within a microsecond, and a stopped receiver would lose it.
inline int portSetFlow(Port &p, bool on)
{
  using namespace detail;
  if (const int rc = portDrain(p, 100)) return rc;
  const bool rx = p.rxOn;
  if (!on) {
    seWr(p, kUartManualRfr, kRfrManual | kRfrNotReady, "RFR held not ready");
    p.hw->udelay(p.hw->ctx, p.baud < 1000000 ? 200 : 10);   // the byte on its way still arrives
  }
  if (rx && !portStopRx(p)) return kBtEngine;
  if (on && p.ignoreCts && !(seRd(p, kGeniIos) & kIosCts)) p.ignoreCts = false;   // the chip drives it after all
  const bool honour = on && !p.ignoreCts;
  seWr(p, kUartTxTransCfg, honour ? 0u : kUartCtsMask, honour ? "TX: CTS honoured" : "TX: CTS ignored");
  p.flow = on;
  if (rx) portStartRx(p);
  if (on) seWr(p, kUartManualRfr, 0, "RFR by the engine");
  return kBtOk;
}

// qcaSetup's view of the port.
struct PortSetup {
  Port *port;
  const FwIo *fw;
};
inline SetupIo portSetupIo(PortSetup &ps)
{
  SetupIo io;
  io.ctx = &ps;
  io.send = [](void *c, const uint8_t *b, size_t n) { return portSend(*static_cast<PortSetup *>(c)->port, b, n, 2000) ? -1 : 0; };
  io.drain = [](void *c, unsigned ms) { return portDrain(*static_cast<PortSetup *>(c)->port, ms) ? -1 : 0; };
  io.event = [](void *c, uint8_t *ev, size_t cap, unsigned ms) {
    const int n = portPacket(*static_cast<PortSetup *>(c)->port, kH4Event, ev, cap, ms);
    return n < 0 ? -1 : n;
  };
  io.periEvent = [](void *c, uint8_t *ev, size_t cap, unsigned ms) {
    const int n = portPacket(*static_cast<PortSetup *>(c)->port, kH4PeriEvent, ev, cap, ms);
    return n < 0 ? -1 : n;
  };
  io.wake = [](void *c, unsigned ms) { return portWake(*static_cast<PortSetup *>(c)->port, ms); };
  io.hostBaud = [](void *c, uint32_t baud) { return portSetBaud(*static_cast<PortSetup *>(c)->port, baud) ? -1 : 0; };
  io.hostFlow = [](void *c, bool on) { return portSetFlow(*static_cast<PortSetup *>(c)->port, on) ? -1 : 0; };
  io.idle = [](void *c, unsigned ms) { portIdle(*static_cast<PortSetup *>(c)->port, ms); };
  io.fwSize = [](void *c, const char *name, uint32_t *bytes) {
    const FwIo *f = static_cast<PortSetup *>(c)->fw;
    return f && f->size ? f->size(f->ctx, name, bytes) : -1;
  };
  io.fwRead = [](void *c, const char *name, uint32_t off, uint8_t *to, uint32_t n) {
    const FwIo *f = static_cast<PortSetup *>(c)->fw;
    return f && f->read ? f->read(f->ctx, name, off, to, n) : -1;
  };
  io.step = [](void *c, int step, const char *what) { announce(*static_cast<PortSetup *>(c)->port->hw, step, what); };
  return io;
}

// ================================================================================================== the state of it all
struct Bringup {
  Port port;
  UartState uart;
  SetupResult setup;
  int powerRc = 0;
  int step = 0, error = 0;   // the step reached (negative: failed there) and why
  bool powered = false;      // BT_EN may be high
  bool up = false;           // the controller answers HCI
};

// From any state: the engine stopped (its commands cancelled, interrupt outputs off), the pins parked, BT_EN low. The clock votes stay (the
// vote word is shared) and so do the rails (the Wi-Fi side of the chip hangs on them). Used on every failure.
inline void safeOff(Bringup &b, const Hw &hw)
{
  if (!hwUsable(hw)) return;
  Port &p = b.port;
  UartState &u = b.uart;
  if (u.engineUp && u.clocked) {
    p.hw = &hw;
    hw.write(hw.ctx, kWinSe, kSeIrqEn, 0, "interrupt outputs off (polled)");
    (void)portStopTx(p);
    (void)portStopRx(p);
  }
  u.engineUp = false;
  if (u.pinsMuxed) parkPins(hw);
  u.pinsMuxed = false;
  if (b.powered) (void)hw.power(hw.ctx, false);
  b.powered = false;
  b.up = false;
}

inline int powerOn(Bringup &b, const Hw &hw)
{
  announce(hw, kStepPark, "gpio24..27 parked (GPIO inputs, the device tree's default pulls)");
  parkPins(hw);
  b.step = kStepPark;
  announce(hw, kStepPower, "the chip's rails, RF clock and BT_EN (BaldurWcnPower)");
  b.powered = true;   // also after a failure: BT_EN may be high
  b.powerRc = hw.power(hw.ctx, true);
  if (b.powerRc) {
    safeOff(b, hw);
    b.step = -kStepPower;
    return b.error = kBtPower;
  }
  b.step = kStepPower;
  return kBtOk;
}

// The votes, and every branch running. 0, kBtVote or kBtBranch.
inline int uartClocks(UartState &u, const Hw &hw)
{
  u.voteBefore = hw.read(hw.ctx, kWinGcc, kGccVote);
  u.voteAfter = (u.voteBefore & kVoteBits) == kVoteBits
                    ? u.voteBefore
                    : hw.setBits(hw.ctx, kWinGcc, kGccVote, kVoteBits, "GCC votes: wrapper 3 m-ahb, s-ahb, core, core2x and SE5");
  u.voted = true;
  if ((u.voteAfter & kVoteBits) != kVoteBits) return kBtVote;
  bool on = false;
  for (u.branchPolls = 0; u.branchPolls < 200; ++u.branchPolls) {
    on = true;
    for (unsigned i = 0; i < kBranchCount; ++i) {
      u.cbcr[i] = hw.read(hw.ctx, kWinGcc, kBranches[i].cbcr);
      on = on && branchRuns(kBranches[i], u.cbcr[i], u.voteAfter, true);
    }
    if (on) break;
    hw.udelay(hw.ctx, 10);
  }
  u.clocked = on;
  return on ? kBtOk : kBtBranch;
}

// An engine at rest gets every setting: Linux's port set-up and line settings (planUart) at `baud`, polled, and what this driver has
// otherwise. `rfr`: the word for RFR. The receiver is not started.
inline int uartSettings(Port &p, UartState &u, const Hw &hw, uint32_t baud, uint32_t rfr, const char *rfrText)
{
  UartOptions uo;
  uo.baud = baud;
  uo.hwFlow = !p.ignoreCts;
  uo.interrupts = false;
  const UartPlan plan = planUart(uo, u.qupVersion, u.rx.depth, p.levels, p.levelCount);
  if (!plan.ok) return kBtClock;
  hw.write(hw.ctx, kWinSe, kUartManualRfr, rfr, rfrText);
  for (unsigned i = 0; i < plan.count; ++i) {
    const Write &w = plan.writes[i];
    const uint32_t v = planOrs(w.offset) ? hw.read(hw.ctx, kWinSe, w.offset) | w.value : w.value;
    hw.write(hw.ctx, kWinSe, w.offset, v, w.what);
  }
  u.planWrites = plan.count;
  hw.write(hw.ctx, kWinSe, kRxPack0, kRxPackOneByte, "RX packing: one byte a FIFO word");
  hw.write(hw.ctx, kWinSe, kRxPack1, 0, "RX packing 1: unused");
  hw.write(hw.ctx, kWinSe, kRxWatermark, 1, "RX watermark: the first byte");
  hw.write(hw.ctx, kWinSe, kUartRxStale, 32, "RX stale count: 32 bits (iceland), then the engine reports the last word");
  hw.write(hw.ctx, kWinSe, kRxRfrWatermark, u.rx.depth / 2, "RFR deasserted when the RX FIFO is half full");
  if (!u.dfs) hw.write(hw.ctx, kWinSe, kClkSel, 0, "the source level");
  p.baud = plan.clock.baud;
  return portFlushTx(p) ? kBtOk : kBtEngine;
}

inline int uartUp(Bringup &b, const Hw &hw, const Options &o)
{
  UartState &u = b.uart;
  Port &p = b.port;
  u = UartState();
  p.hw = &hw;
  p.maxErrorPpm = o.maxClockErrorPpm;
  p.ignoreCts = o.ignoreCts;
  p.raw = nullptr;
  p.rxOn = false;
  p.txBytes = p.rxBytes = 0;
  p.txTimeouts = p.cancels = p.aborts = p.flushedWords = p.droppedPackets = p.rxErrors = p.rxBreaks = 0;
  p.ibs = p.ibsAcks = p.wakeTimeouts = 0;
  p.sleeps = p.hostAsleep = false;
  p.chipSleeps = p.hostSleeps = p.hostWakes = p.wakesAgain = 0;
  portForget(p);
  auto failed = [&](int step, int error) {
    safeOff(b, hw);
    b.step = -step;
    return b.error = error;
  };

  announce(hw, kStepClocks, "GCC: the QUPv3 wrapper 3 and SE5 votes (0x52018), the five branches running");
  if (const int rc = uartClocks(u, hw)) return failed(kStepClocks, rc);
  b.step = kStepClocks;

  announce(hw, kStepSeCheck, "first reads of the wrapper (0x19c0000) and the engine (0x1994000): protocol, FIFO interface, depths");
  u.qupVersion = hw.read(hw.ctx, kWinQup, kQupHwVersion);
  u.fwRevision = hw.read(hw.ctx, kWinSe, kFwRevision);
  u.ifDisable = hw.read(hw.ctx, kWinSe, kIfDisable);
  u.hwParam0 = hw.read(hw.ctx, kWinSe, kHwParam0);
  u.hwParam1 = hw.read(hw.ctx, kWinSe, kHwParam1);
  u.tx = decodeFifo(u.hwParam0, u.qupVersion);
  u.rx = decodeFifo(u.hwParam1, u.qupVersion);
  if (decodeFwRevision(u.fwRevision).protocol != kProtoUart) return failed(kStepSeCheck, kBtProtocol);
  if ((u.ifDisable & kFifoIfDisable) || u.tx.depth < 8 || u.rx.depth < 8 || u.tx.widthBits != 32 || u.rx.widthBits != 32)
    return failed(kStepSeCheck, kBtFifo);
  p.qupVersion = u.qupVersion;
  p.txDepth = u.tx.depth;
  p.rxDepth = u.rx.depth;
  b.step = kStepSeCheck;

  // The source: a DFS level the clock select picks, or (DFS off, as the other SM8850P ports found it) the RCG's table entry.
  announce(hw, kStepSource, "the SE5 clock source for 115200 x 16 (a DFS level, else the RCG by hand)");
  constexpr uint32_t r = kGccRcg;
  u.dfsCmd = hw.read(hw.ctx, kWinGcc, r + kRcgDfsCmd);
  u.dfs = (u.dfsCmd & 1u) != 0;
  u.rcgCfgBefore = hw.read(hw.ctx, kWinGcc, r + kRcgCfg);
  u.rcgHzBefore = rcgRate(u.rcgCfgBefore, hw.read(hw.ctx, kWinGcc, r + kRcgM), hw.read(hw.ctx, kWinGcc, r + kRcgN));
  p.dfs = u.dfs;
  p.levelCount = 0;
  if (u.dfs) {
    for (unsigned l = 0; l < kRcgDfsLevels; ++l)   // index = the clock select's level (0: an unknown rate, never chosen)
      p.levels[p.levelCount++] = rcgRate(hw.read(hw.ctx, kWinGcc, r + kRcgDfsPerf + 4 * l), hw.read(hw.ctx, kWinGcc, r + kRcgDfsM + 4 * l),
                                         hw.read(hw.ctx, kWinGcc, r + kRcgDfsN + 4 * l));
  } else {
    for (const RcgEntry &e : kRcgTable) p.levels[p.levelCount++] = e.hz;
  }
  u.clock = planClock(kInitBaud, u.qupVersion, p.levels, p.levelCount);
  if (!u.clock.ok || u.clock.errorPpm > o.maxClockErrorPpm || u.clock.errorPpm < -o.maxClockErrorPpm) return failed(kStepSource, kBtClock);
  if (!u.dfs) {
    const int rc = rcgProgram(hw, u.clock.sourceHz, &u.rcgCfgAfter, &u.rcgPolls);
    u.rcgProgrammed = true;
    if (rc) return failed(kStepSource, rc);
  }
  p.rcgHz = u.rcgHz = u.clock.sourceHz;
  b.step = kStepSource;

  // The engine: what an earlier owner left is stopped, then Linux's port set-up and line settings (planUart), polled.
  announce(hw, kStepSeInit, "the engine: leftovers stopped, FIFO mode, 115200 8N1, hardware flow control, the receiver started");
  u.statusBefore = hw.read(hw.ctx, kWinSe, kGeniStatus);
  u.dmaBefore = hw.read(hw.ctx, kWinSe, kDmaDebug);
  u.txFifoBefore = hw.read(hw.ctx, kWinSe, kTxFifoStatus);
  u.engineUp = true;
  hw.write(hw.ctx, kWinSe, kSeIrqEn, 0, "interrupt outputs off (polled)");
  if (!portStopTx(p) || !portStopRx(p)) return failed(kStepSeInit, kBtEngine);
  if (u.dmaBefore & 3u) {
    hw.write(hw.ctx, kWinSe, kDmaTxFsmReset, 1, "TX DMA state machine: reset");
    hw.write(hw.ctx, kWinSe, kDmaRxFsmReset, 1, "RX DMA state machine: reset");
    if (!detail::sePoll(p, kDmaDebug, 3u, false, 1000)) return failed(kStepSeInit, kBtEngine);
  }
  if (const int rc = uartSettings(p, u, hw, kInitBaud, 0, "RFR by the engine")) return failed(kStepSeInit, rc);
  p.flow = true;
  portStartRx(p);
  b.step = kStepSeInit;

  // The pins to the engine. Then the line as the engine sees it: the chip asserts CTS (low) when it is ready to receive.
  announce(hw, kStepPins, "gpio24..27 to qup3_se5 (the device tree's active state); the chip's CTS");
  for (unsigned i = kPinCts; i <= kPinRx; ++i) {
    const Pin &pin = kPins[i];
    u.pinsMuxed = true;
    pinWrite(hw, pin, pin.pull, pin.function, "UART pin to qup3_se5");
    u.pinCfg[i] = hw.read(hw.ctx, kWinTlmm, pin.gpio * kTlmmStride);
    u.pinIo[i] = hw.read(hw.ctx, kWinTlmm, pin.gpio * kTlmmStride + 4);
    if (!pinAsDt(pin, decodePin(u.pinCfg[i], u.pinIo[i]))) return failed(kStepPins, kBtPins);
  }
  hw.udelay(hw.ctx, 200);
  const uint64_t t0 = hw.nowUs(hw.ctx);
  for (;;) {
    u.ios = hw.read(hw.ctx, kWinSe, kGeniIos);
    u.ctsMs = unsigned((hw.nowUs(hw.ctx) - t0) / 1000);
    if (!(u.ios & kIosCts) || u.ctsMs >= o.ctsWaitMs || cancelled(hw)) break;
    hw.msleep(hw.ctx, 1);
  }
  if ((u.ios & kIosCts) && !p.ignoreCts) {
    p.ignoreCts = true;   // honoured again at the next change of speed if the chip drives it by then
    hw.write(hw.ctx, kWinSe, kUartTxTransCfg, kUartCtsMask, "TX: CTS ignored (it did not assert)");
  }
  for (unsigned i = 0; i < 4; ++i) u.drained += unsigned(portPoll(p));
  portForget(p);
  b.step = kStepPins;
  return kBtOk;
}

// ================================================================================================== a sleep without the engine
// The controller stays up while the engine loses its clocks, and perhaps the chip's main supply with everything the engine knew. A byte
// that the controller sends then is gone, and with it the place in the stream: Bluetooth would be dead until the next bring-up. So the
// controller is told to wait by a pin that needs no engine (RTS as a plain output, high), what it had already begun is taken in, and what
// it was to get has left. It keeps its connections and what it has to say by itself.
constexpr uint32_t kKeptOffsets[] = {kSerSClkCfg, kRxPack0, kRxRfrWatermark, kUartRxStale, kUartRxWordLen, kByteGran};
static_assert(sizeof kKeptOffsets / sizeof kKeptOffsets[0] == sizeof(UartState::kept) / sizeof(uint32_t), "a place for every kept word");
constexpr uint32_t kPinOutHigh = 1u << 1;   // the TLMM word at +4
constexpr unsigned kTailQuietUs = 1000, kTailMostUs = 50000;   // 1 ms is over 300 bytes at 3.2 Mbit/s, 11 at 115200
constexpr unsigned kFallAsleepMs = 250;

// nullptr: at rest, the votes withdrawn; else why not, and the line works on.
inline const char *uartRest(Bringup &b, const Hw &hw)
{
  using namespace detail;
  UartState &u = b.uart;
  Port &p = b.port;
  u.forgotten = 0;
  const auto withdraw = [&] {
    if (u.voted) (void)hw.clearBits(hw.ctx, kWinGcc, kGccVote, kVoteBits, "GCC votes of the UART withdrawn");
    u.voted = u.clocked = false;
  };
  if (!b.up) {   // the controller is off and the engine stopped (safeOff): the next bring-up gives the votes again
    if (u.engineUp) return "the controller is on its way up";
    withdraw();
    return nullptr;
  }
  p.hw = &hw;
  const Pin &rts = kPins[kPinRts], &tx = kPins[kPinTx];
  const auto workOn = [&](const char *why) {
    if (!p.rxOn) portStartRx(p);
    pinWrite(hw, rts, rts.pull, rts.function, "RTS pin to the engine again");
    seWr(p, kUartManualRfr, 0, "RFR by the engine");
    return why;
  };
  if (portServiceIbs(p)) return "the controller does not take the answer it waits for";
  // A chip that wants to say 0xfe and is told to wait stays awake for as long as the line is held. So it is heard first. One that has too much to say for that is
  // held all the same.
  if (p.sleeps && !portHostAsleep(p)) {
    const uint64_t since = hw.nowUs(hw.ctx);
    while (!p.chipSleeping && hw.nowUs(hw.ctx) - since < kFallAsleepMs * 1000ull) {
      if (!portPoll(p)) pause(hw, since);
      if (portServiceIbs(p)) return "the controller does not take the answer it waits for";
    }
    u.sleptMs = unsigned((hw.nowUs(hw.ctx) - since) / 1000);
  }
  seWr(p, kUartManualRfr, kRfrManual | kRfrNotReady, "RFR held not ready");
  hw.write(hw.ctx, kWinTlmm, rts.gpio * kTlmmStride + 4, kPinOutHigh, "RTS pin: high as a plain output");
  hw.write(hw.ctx, kWinTlmm, rts.gpio * kTlmmStride,
           (hw.read(hw.ctx, kWinTlmm, rts.gpio * kTlmmStride) & ~kPinCfgMask) | pinConfig(1, 0, kUartDriveMa, true), "RTS pin: held not ready without the engine");
  if (portDrain(p, 100)) return workOn("the controller does not take what is being sent");
  uint64_t last = hw.nowUs(hw.ctx);
  const uint64_t from = last, full = p.backpressurePolls;
  for (uint64_t now = last; now - last < kTailQuietUs; now = hw.nowUs(hw.ctx)) {
    if (portPoll(p)) last = now;
    else if (p.backpressurePolls != full) return workOn("nobody takes what the controller sends");
    if (now - from > kTailMostUs) return workOn("the controller sends on although it is told to wait");
    hw.udelay(hw.ctx, 20);
  }
  if (!portStopRx(p)) return workOn("the receiver does not stop");
  if (seRd(p, kRxFifoStatus) & kRxWordsMask) return workOn("something was received at the last moment");
  pinWrite(hw, tx, tx.parked, 0, "TX pin parked: its pull-up keeps the line idle");
  seWr(p, kSeIrqEn, 0, "interrupt outputs off (polled)");
  for (unsigned i = 0; i < sizeof kKeptOffsets / sizeof kKeptOffsets[0]; ++i) u.kept[i] = seRd(p, kKeptOffsets[i]);
  withdraw();
  u.resting = true;
  return nullptr;
}

// After uartRest: nullptr: the line works as before, whether or not the engine has kept its settings; else why it does not (safeOff is due).
inline const char *uartBack(Bringup &b, const Hw &hw)
{
  using namespace detail;
  UartState &u = b.uart;
  Port &p = b.port;
  if (!u.resting) return nullptr;
  u.resting = false;
  p.hw = &hw;
  if (uartClocks(u, hw)) return "the UART's clocks do not come back";
  if (decodeFwRevision(seRd(p, kFwRevision)).protocol != kProtoUart) return "the serial engine has forgotten that it is a UART";
  for (unsigned i = 0; i < sizeof kKeptOffsets / sizeof kKeptOffsets[0]; ++i) u.forgotten += seRd(p, kKeptOffsets[i]) != u.kept[i];
  constexpr uint32_t r = kGccRcg;
  if (!p.dfs && rcgRate(gccRd(hw, r + kRcgCfg), gccRd(hw, r + kRcgM), gccRd(hw, r + kRcgN)) != p.rcgHz) {
    ++u.forgotten;
    if (rcgProgram(hw, p.rcgHz, nullptr, nullptr)) return "the UART's clock source does not come back";
  }
  if (!portStopTx(p) || !portStopRx(p)) return "the serial engine does not stop";
  if (uartSettings(p, u, hw, p.baud, kRfrManual | kRfrNotReady, "RFR held not ready")) return "the serial engine does not take its settings";
  const Pin &rts = kPins[kPinRts], &tx = kPins[kPinTx];
  pinWrite(hw, tx, tx.pull, tx.function, "TX pin to the engine again");
  pinWrite(hw, rts, rts.pull, rts.function, "RTS pin to the engine again");
  portStartRx(p);
  seWr(p, kUartManualRfr, 0, "RFR by the engine");   // the last thing: the controller's next byte follows at once
  return nullptr;
}

inline int controllerUp(Bringup &b, const Hw &hw, const Options &o, const FwIo &fw, uint8_t *nvm, size_t nvmCap)
{
  b.setup = SetupResult();
  b.port.hw = &hw;
  PortSetup ps{&b.port, &fw};
  const int rc = qcaSetup(portSetupIo(ps), o.setup, b.setup, nvm, nvmCap);
  b.step = b.setup.step;
  if (!rc) return kBtOk;
  safeOff(b, hw);
  return b.error = cancelled(hw) ? kBtCancelled : kBtSetup;
}

// One attempt by one route, from a fresh BT_EN pulse; the first failure leaves everything safe.
inline int bringUp(Bringup &b, const Hw &hw, const Options &o, const FwIo &fw, uint8_t *nvm, size_t nvmCap)
{
  b.up = false;
  b.step = 0;
  b.error = kBtOk;
  if (!hwUsable(hw)) return b.error = kBtArgument;
  b.uart = UartState();   // nothing of the attempt before is reported again; its engine and pins are off (safeOff)
  b.setup = SetupResult();
  int rc = powerOn(b, hw);
  if (!rc) rc = uartUp(b, hw, o);
  if (!rc) rc = controllerUp(b, hw, o, fw, nvm, nvmCap);
  b.up = !rc;
  // At the first speed this ROM stops answering after such a sleep (joonhoekim's kernel for this tablet). As in Linux the host begins asleep.
  if (b.up) b.port.sleeps = b.port.hostAsleep = o.setup.sleep && b.port.baud > kInitBaud;
  return rc;
}

// The routes one after the other, the preferred one first, until one works. What cannot depend on the route (power, clocks, pins, the
// engine) ends the climb at once. `report` is called after every attempt.
struct Climb {
  Route first = Route::mainline;
  int only = -1;                 // one route and no other
  void *ctx = nullptr;
  void (*report)(void *ctx, const Bringup &b, Route route, unsigned attempt, int rc) = nullptr;
};
constexpr unsigned kRouteCount = 4;
inline int climb(Bringup &b, const Hw &hw, Options o, const FwIo &fw, uint8_t *nvm, size_t nvmCap, Climb &c)
{
  Route order[kRouteCount];
  unsigned n = 0;
  if (c.only >= 0 && c.only < int(kRouteCount)) {
    order[n++] = Route(c.only);
  } else {
    order[n++] = c.first;
    for (unsigned i = 0; i < kRouteCount; ++i)
      if (Route(i) != c.first) order[n++] = Route(i);
  }
  int rc = kBtArgument;
  for (unsigned i = 0; i < n; ++i) {
    o.setup.route = order[i];
    rc = bringUp(b, hw, o, fw, nvm, nvmCap);
    if (c.report) c.report(c.ctx, b, order[i], i + 1, rc);
    if (!rc) {
      c.first = order[i];
      break;
    }
    if (rc != kBtSetup) break;
    if (b.port.txTimeouts) o.ignoreCts = true;
  }
  return rc;
}

}  // namespace baldurbt
