// SPDX-License-Identifier: BSD-2-Clause-Patent
// The TB323FU's (baldur, SM8850P) Bluetooth UART and its clocks, as BaldurBluetooth uses them. The file's shape is onepluspad-2pro-macos's
// BtHw.h (UPSTREAM); every value is this tablet's. Sources, all facts only:
//   DT    = the live device tree of this tablet: qcom,qup_uart@1994000 (qupv3_se18_4uart), geniqup@19c0000, pinctrl qupv3_se18_4uart_pins,
//           bluetooth node wcn786x
//   GCC   = Linux drivers/clk/qcom/gcc-kaanapali.c (gcc_qupv3_wrap3_*), clk-rcg2.c
//   PINS  = Linux drivers/pinctrl/qcom/pinctrl-kaanapali.c: gpio24..27 function 1 = qup3_se5
//   Android's /sys on this tablet: "FW ver=0x66, HW ver=4.3.0" for this engine (FIFO interface usable, 16 samples a bit)
// The rails, the RF clock and BT_EN (PMIC gpio5 of pmh0104@9) are the Wi-Fi port's: package/BaldurWifi/BaldurWcnPower.cpp.
#pragma once
#include <stdint.h>

namespace baldurbt {

// ---- the serial engine: QUPv3 wrapper 3 (geniqup@19c0000) engine 5 ("SE18" in the vendor's count) ----
constexpr uint64_t kSe = 0x01994000, kSeBytes = 0x4000;
constexpr uint64_t kQup = 0x019c0000, kQupBytes = 0x2000;
constexpr uint32_t kQupHwVersion = 0x4;        // the wrapper's QUPV3_HW_VER (major 31:28, minor 27:16, step 15:0)
constexpr uint32_t kSpiUart = 587;             // DT interrupts-extended <gic 0 0x24b 4>: level, INTID 619

// ---- GCC (clock-controller@100000) ----
constexpr uint64_t kGcc = 0x00100000;
// The wrapper 3 votes: one word, one bit per branch (BRANCH_HALT_VOTED). Shared with wrapper 4 (bits 22..26: the touch controller's SPI)
// and other users; this driver changes only its own five bits, under the lock that all have (ClockVotes.h), and takes them back for a sleep
// that may leave the engine without a supply (BtBringup.h uartRest).
constexpr uint32_t kGccVote = 0x52018;
enum : uint32_t { kVoteMAhb = 1u << 8, kVoteSAhb = 1u << 9, kVoteCore = 1u << 10, kVoteCore2x = 1u << 11, kVoteSe = 1u << 17 };
constexpr uint32_t kVoteBits = kVoteMAhb | kVoteSAhb | kVoteCore | kVoteCore2x | kVoteSe;
// Branch CBCRs: bit 31 CLK_OFF, bit 1 HW_CTL (hardware gating: may read CLK_OFF while idle although voted), bit 0 CLK_ENABLE.
struct Branch {
  const char *name;
  uint32_t cbcr;
  uint32_t vote;
  bool hwcg;   // GCC's hwcg_reg/hwcg_bit: the AHB branches are gated by hardware when idle
};
constexpr Branch kBranches[] = {
  {"m-ahb", 0x233f0, kVoteMAhb, true}, {"s-ahb", 0x233f4, kVoteSAhb, true}, {"core", 0x233f8, kVoteCore, false},
  {"core2x", 0x2340c, kVoteCore2x, false}, {"se5", 0xa8630, kVoteSe, false},
};
constexpr unsigned kBranchCount = sizeof kBranches / sizeof kBranches[0];
enum : unsigned { kBrMAhb = 0, kBrSAhb, kBrCore, kBrCore2x, kBrSe };
constexpr uint32_t kCbcrClkOff = 1u << 31, kCbcrHwCtl = 1u << 1;
// The engine's clock source: an RCG (gcc_qupv3_wrap3_s5_clk_src, DFS-capable): CMD +0 (bit 0 update, bit 31 root off), CFG +4 (4:0 half
// divider 2d-1, 10:8 source, 13:12 M/N mode), M +8, N +0xc (~(N - M)), D +0x10, 16-bit M/N; DFS: CMD_DFSR +0x14 (bit 0 enabled, 4:1 the
// current level), PERF_DFSR(l) +0x1c + 4l (CFG's layout), PERF_M_DFSR(l) +0x5c + 4l, PERF_N_DFSR(l) +0x9c + 4l, eight levels.
constexpr uint32_t kGccRcg = 0xa8640;
constexpr uint32_t kRcgCfg = 0x4, kRcgM = 0x8, kRcgN = 0xc, kRcgD = 0x10, kRcgDfsCmd = 0x14, kRcgDfsPerf = 0x1c, kRcgDfsM = 0x5c,
                   kRcgDfsN = 0x9c, kRcgDfsLevels = 8;
// gcc_parent_map_0: 0 TCXO 19.2 MHz, 1 GPLL0 600 MHz, 6 GPLL0 even 300 MHz.
constexpr uint32_t kRcgParentHz[8] = {19200000, 600000000, 0, 0, 0, 0, 300000000, 0};
// ftbl_gcc_qupv3_wrap3_s5_clk_src: rate, source, the half divider field (2 x divider - 1) and M/N (0/0: no M/N). What this driver may
// program when DFS is off (clk-rcg2's configure: M, N as ~(N - M), D as ~clamp(N, M, 2 (N - M)) in 16 bits, then CFG, then CMD bit 0 and
// a wait of at most 500 us for it to clear). 115200 x 16 = 7.3728 MHz / 4; 3200000 x 16 = 51.2 MHz; 8000000 x 16 = 128 MHz.
struct RcgEntry {
  uint32_t hz;
  uint8_t source, halfDivider;
  uint16_t m, n;
};
constexpr RcgEntry kRcgTable[] = {
  {7372800, 6, 1, 384, 15625},    {14745600, 6, 1, 768, 15625}, {19200000, 0, 1, 0, 0},    {29491200, 6, 1, 1536, 15625},
  {32000000, 6, 1, 8, 75},        {48000000, 6, 1, 4, 25},      {51200000, 6, 1, 64, 375}, {60000000, 6, 9, 0, 0},
  {64000000, 6, 1, 16, 75},       {66666666, 1, 17, 0, 0},      {75000000, 6, 7, 0, 0},    {80000000, 6, 1, 4, 15},
  {96000000, 6, 1, 8, 25},        {100000000, 1, 11, 0, 0},     {102400000, 6, 1, 128, 375}, {112000000, 6, 1, 28, 75},
  {117964800, 6, 1, 6144, 15625}, {120000000, 1, 9, 0, 0},      {128000000, 1, 1, 16, 75},
};
constexpr unsigned kRcgTableCount = sizeof kRcgTable / sizeof kRcgTable[0];
constexpr uint32_t kRcgCmdUpdate = 1u << 0, kRcgCmdRootOff = 1u << 31, kRcgUpdatePolls = 500;
constexpr uint32_t kRcgCfgMask = 0x1fu | 7u << 8 | 3u << 12 | 1u << 20;   // half divider, source, M/N mode, hardware control
constexpr uint64_t kGccBytes = 0xaa000;   // the window: the vote word, the five CBCRs, the RCG and its DFS table

// ---- TLMM (pinctrl@f000000, its tiles at 0xf100000): the UART's pins, and the Wi-Fi port's lines (read only) ----
// Pin n: configuration at n * 0x1000 (pull 1:0 (0 none, 1 down, 2 keeper, 3 up), function 5:2, drive 8:6 ((v + 1) * 2 mA), output
// enable 9), input (bit 0) and output (bit 1) at +4. gpio24..27 have no eGPIO switch (pinctrl-kaanapali.c).
constexpr uint64_t kTlmm = 0x0f100000;
constexpr uint32_t kTlmmStride = 0x1000;
struct Pin {
  const char *name;
  unsigned gpio;
  uint8_t function;   // the function of the DT's active state (0 = plain GPIO)
  int8_t pull;        // -1 down, 0 none, 1 up (the DT's active state)
  int8_t parked;      // the pull of the DT's default and shutdown states, where the pin is a plain GPIO
};
// DT pinctrl-1 (active) of the UART node: CTS no pull, RTS pull-down, TX pull-up, RX no pull, all 2 mA; pinctrl-0/-2 (default, shutdown):
// GPIOs with CTS no pull, RTS pull-down, TX pull-up, RX pull-down. The engine reports the RX line (SE_GENI_IOS bit 0) and CTS (bit 1,
// low = asserted). The first four are this driver's; the other two are only read.
constexpr Pin kPins[] = {{"CTS", 24, 1, 0, 0},  {"RTS", 25, 1, -1, -1},   {"TX", 26, 1, 1, 1},
                         {"RX", 27, 1, 0, -1},  {"WLAN_EN", 16, 0, 0, 0}, {"SW_CTRL", 18, 0, 0, 0}};
constexpr unsigned kPinCount = sizeof kPins / sizeof kPins[0];
enum : unsigned { kPinCts = 0, kPinRts, kPinTx, kPinRx, kPinWlanEn, kPinSwCtrl };
constexpr uint64_t tlmmCfg(unsigned gpio) { return kTlmm + uint64_t(gpio) * kTlmmStride; }
constexpr uint64_t tlmmIo(unsigned gpio) { return tlmmCfg(gpio) + 4; }
constexpr uint64_t kTlmmBytes = 0x1c000;   // the window: gpio0..27
constexpr unsigned kUartDriveMa = 2;

// ---- the link and the controller ----
// The chip starts at 115200. DT max-speed 3200000, which is also what the stock NVM (tag 17) and Linux on this tablet use.
constexpr uint32_t kInitBaud = 115200, kOperBaud = 3200000, kPeriBaud = 8000000;
constexpr unsigned kBtEnLowMs = 100, kBtEnHighMs = 100;   // BT_EN between two attempts

// ---- firmware (private: read at run time from the tablet's own partitions, never in this repository) ----
// Linux's names without "qca/": brhbtfw20.tlv/.mbn, brhbtnv20.bin/.bXX, brhperifw20.mbn, brhperinv20.bin; tmel_peach_20.elf.
constexpr uint32_t kFirmwareMaxBytes = 512 * 1024, kNvmMaxBytes = 16 * 1024;

}  // namespace baldurbt
