// SPDX-License-Identifier: BSD-2-Clause-Patent
// The host tests' world: a WCN7860 on the far end of a GENI UART, with GCC, TLMM and BT_EN, and one clock for all of it. The idea and the
// shape of the replies are those of UniXNU-xiaomipad8pro's tests/QcaSim.h and bt_bringup_host.cpp (UPSTREAM); written anew for this tablet:
//   - time passes with every register access, delay and sleep; bytes need their ten bit times in both directions, so a wait that is too short
//     or a FIFO that is too small shows;
//   - the chip has both sides: the peripheral side (packets 31/34: speed, patch, NVM, TME-L, activation) and the Bluetooth core (EDL commands,
//     HCI), and the in-band sleep of both: with `ibs` on, nothing is sent to the host before a 0xfd was answered with 0xfc;
//   - the engine: a cancelled command leaves its words in the TX FIFO, one received byte a FIFO word when the packing says so, RFR by the
//     watermark, status bits that latch, bytes at a wrong speed arrive as line errors;
//   - every access to the engine or its wrapper without the five clocks is counted: the machine would stop there.
// It answers what the drivers for this chip expect of it; it is not the chip.
#pragma once
#include "../BtBringup.h"
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace sim {
using namespace baldurbt;
using Bytes = std::vector<uint8_t>;

inline void append(Bytes &to, std::initializer_list<uint8_t> b) { to.insert(to.end(), b.begin(), b.end()); }
inline void word32(Bytes &to, uint32_t v) { append(to, {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)}); }

// A TLV patch of `bytes` bytes as the firmware partition's have it: type 1, total and data lengths, mode 3, product 21, ROM 0200.
inline Bytes makePatch(uint32_t bytes)
{
  Bytes f;
  word32(f, (bytes - 4) << 8 | 1);
  word32(f, bytes - 4);
  word32(f, bytes - 32);
  append(f, {1, 1, 3, 0, 0x21, 0, 0x00, 0x02, 1, 0, 0, 0});
  while (f.size() < bytes) f.push_back(uint8_t(f.size() * 7 + 3));
  return f;
}
inline Bytes makeElf(uint32_t bytes)
{
  Bytes f = {0x7f, 'E', 'L', 'F', 1, 1, 1};
  while (f.size() < bytes) f.push_back(uint8_t(f.size() * 5 + 1));
  return f;
}
inline Bytes makeNvm(uint32_t filler, uint8_t hci = 0x83)
{
  Bytes tags;
  const auto tag = [&](uint16_t id, const Bytes &data) {
    append(tags, {uint8_t(id), uint8_t(id >> 8), uint8_t(data.size()), uint8_t(data.size() >> 8), 0, 0, 0, 0, 0, 0, 0, 0});
    tags.insert(tags.end(), data.begin(), data.end());
  };
  tag(1, {9, 9});
  tag(kTagBdAddr, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66});
  tag(kTagHci, {hci, 0x11, 0x00, 0x00});
  tag(kTagDeepSleep, {0x01, 0x81, 0x00});
  tag(99, Bytes(filler, 0x5a));
  Bytes f;
  word32(f, uint32_t(tags.size()) << 8 | 2);
  f.insert(f.end(), tags.begin(), tags.end());
  return f;
}

struct Chip {
  std::map<std::string, Bytes> files;      // the tablet's firmware partition, and what this chip expects to receive
  // Its nature.
  uint16_t boardId = 0x0034;
  bool ibs = false;                        // in-band sleep before the NVM turns it off
  bool nvmDecidesIbs = true;
  bool refusesElf = false;                 // a hardware error in the middle of an ELF rampatch
  bool refusesTlv = false;
  bool deafAt3M = false;                   // the peripheral speed frame does not work
  bool deafAtPeripheral = false;           // the peripheral side answers nothing
  bool needsPeripheral = false;            // the Bluetooth core is off until the peripheral side activated it
  bool alreadyPatched = false;             // the peripheral side and TME-L say 17 (patched)
  bool wantsTme = true;
  bool noBoardId = false, noPatchConfig = false, forgetsAddress = false, resetFails = false;
  bool ctsDead = false;                    // its RTS never asserts, but it listens
  unsigned deafCommands = 0;               // it ignores that many first commands
  uint64_t bootUs = 40000;
  unsigned ctsHoldEvery = 0, ctsHoldUs = 0;   // stops the host's sending for a while every so many bytes
  // Its state.
  bool on = false;
  uint64_t onAt = 0;
  uint32_t baud = 115200;
  bool active = false;                     // the Bluetooth core runs
  enum Phase { kRom, kPatched, kReady } phase = kRom;
  Bytes frame;
  size_t need = 0;
  Bytes rampatch, nvm, periPatch, periNvm, tme;
  bool nvmLoaded = false;
  uint8_t address[6] = {}, nvmAddress[6] = {};
  bool addressWritten = false;
  // Sending.
  struct Packet {
    uint32_t baud;
    Bytes bytes;
  };
  std::deque<Packet> packets;              // waiting for the host to be awake
  std::deque<std::pair<uint32_t, uint8_t>> line;   // bytes to go out, each with its speed
  bool hostAwake = false;
  uint64_t wakeSentAt = 0, quietSince = 0;
  // Its own sleep: both have said that they have nothing to say. Only 0xfd wakes its receiver then, and the first one after a sleep may be lost (losesWake).
  bool hostRests = false, losesWake = false;
  unsigned lostAsleep = 0, lostWakes = 0;
  bool asleep() const { return ibsOn() && hostRests && !hostAwake && !wakeSentAt && packets.empty() && line.empty(); }
  // What it does by itself: a report every so often while it listens, numbered.
  bool listens = false;
  uint8_t listening[6] = {}, classic = 0, set[16][3] = {};
  uint16_t setsOn = 0;
  uint64_t nextReport = 0, reportEveryUs = 20000;
  uint32_t reports = 0;
  // What happened.
  std::vector<std::string> log;
  unsigned junk = 0, garbage = 0, wakesSent = 0, wakesAnswered = 0, unaskedAcks = 0, hostWakes = 0, resets = 0, beforeBoot = 0, periCommands = 0;
  uint64_t received = 0, holdUntil = 0;
  Bytes sentToHost;                        // what HCI should give the host's client after the set-up (events and data only)

  uint32_t baudOf(uint8_t code) const { return code == 0x00 ? 115200 : code == 0x11 ? 3200000 : code == 0x15 ? 8000000 : 1; }
  void power(bool up, uint64_t now)
  {
    if (up == on) return;
    on = up;
    onAt = now;
    baud = 115200;
    active = !needsPeripheral;
    phase = kRom;
    frame.clear();
    need = 0;
    rampatch.clear();
    nvm.clear();
    periPatch.clear();
    periNvm.clear();
    tme.clear();
    nvmLoaded = addressWritten = false;
    packets.clear();
    line.clear();
    hostAwake = hostRests = listens = false;
    wakeSentAt = 0;
    setsOn = classic = 0;
  }
  bool ready(uint64_t now) const { return on && now >= onAt + bootUs; }
  bool rts(uint64_t now) const { return ready(now) && !ctsDead && now >= holdUntil; }   // to the host's CTS
  bool ibsOn() const { return nvmLoaded && phase == kReady && nvmDecidesIbs ? false : ibs; }

  void packet(const Bytes &b) { packets.push_back({baud, b}); }
  void reply(uint16_t opcode, const Bytes &ret)
  {
    Bytes e = {kH4Event, kEvCommandComplete, uint8_t(3 + ret.size()), 1, uint8_t(opcode), uint8_t(opcode >> 8)};
    e.insert(e.end(), ret.begin(), ret.end());
    packet(e);
  }
  void periReply(uint16_t op, uint8_t status, uint8_t sub, const Bytes &more)
  {
    Bytes e = {kH4PeriEvent, 0x00, 0xff, uint8_t(7 + more.size()), 0xf0, 0x01, 0x00, uint8_t(op), uint8_t(op >> 8), status, sub};
    e.insert(e.end(), more.begin(), more.end());
    packet(e);
  }
  void periNote(uint8_t a, uint8_t b, uint8_t c) { packet({kH4PeriEvent, 0x00, 0xff, 0x04, 0xf0, a, b, c}); }

  void peripheral(const uint8_t *p, size_t n)   // the packet without its indicator
  {
    ++periCommands;
    const uint16_t op = le16(p + 1);
    const uint8_t sub = p[4], len = p[3];
    if (n != size_t(4) + len) return;
    char what[40];
    std::snprintf(what, sizeof what, "peri %04x/%02x/%02x", op, sub, len > 1 ? p[5] : 0);
    if (!(op == 0xfff0 && sub == 6)) log.push_back(what);
    if (op == 0xfff1 && sub == 2) {
      const uint32_t to = baudOf(p[5]);
      if (deafAt3M && to == 3200000) return;
      if (deafAtPeripheral && to != 3200000) return;
      baud = to;
      periReply(op, 1, sub, {});
      return;
    }
    if (deafAtPeripheral) return;
    if (op == 0xfff0 && sub == 5) {
      Bytes v = {p[5]};
      word32(v, 0x21);
      append(v, {1, 0, 0x00, 0x02});
      word32(v, 0x40210200);
      v.push_back(0);
      periReply(op, 0, sub, v);
    } else if (op == 0xfff0 && sub == 8) {
      const uint8_t st = alreadyPatched ? 0x17 : p[5] == 3 && !wantsTme ? 5 : 0;
      periReply(op, st, sub, {p[5]});
    } else if (op == 0xfff0 && sub == 6) {
      const uint8_t ssid = p[5], count = p[6];
      if (count + 3 != len) return;
      const auto patchFile = [&] { return files[periPatch.empty() || periPatch[0] == 0x7f ? "brhperifw20.mbn" : "brhperifw20.tlv"].size(); };
      const bool nvmNext = ssid == 0 && !periPatch.empty() && periPatch.size() >= patchFile();
      Bytes &to = ssid == 3 ? tme : nvmNext ? periNvm : periPatch;
      to.insert(to.end(), p + 7, p + 7 + count);
      const size_t whole = ssid == 3 ? files["tmel_peach_20.elf"].size() : nvmNext ? files["brhperinv20.bin"].size() : patchFile();
      if (refusesTlv && &to == &periPatch && to[0] != 0x7f) return;   // not signed: never acknowledged
      if (nvmNext || to.size() >= whole) periReply(op, 0, sub, {ssid});
      if (ssid == 3 && to.size() >= whole) periNote(3, 0, 3);
    } else if (op == 0xfff1 && sub == 3) {
      periReply(op, 0, sub, {});
      periNote(3, 0, 0);
    } else if (op == 0xfff1 && sub == 0) {
      packet({kH4PeriEvent, 0x00, 0xff, 0x06, 0xf0, 0x00, 0x00, 0x01, uint8_t(op), uint8_t(op >> 8)});
      active = true;
      periNote(2, 1, 1);
    }
  }
  void segment(const uint8_t *data, unsigned count)
  {
    if (phase == kRom) {
      rampatch.insert(rampatch.end(), data, data + count);
      const bool elf = rampatch.size() > 4 && rampatch[0] == 0x7f;
      if ((elf ? refusesElf : refusesTlv) && rampatch.size() > 5000 && rampatch.size() <= 5000 + count) {
        packet({kH4Event, kEvHardwareError, 1, 0x0b});
        return;
      }
      if (rampatch.size() < files[elf ? "brhbtfw20.mbn" : "brhbtfw20.tlv"].size()) return;
      phase = kPatched;
      packet({kH4Event, kEvVendor, 2, 4, 0});
      reply(kOpEdl, {0x00, kEdlTlvSegment});
      return;
    }
    nvm.insert(nvm.end(), data, data + count);
    if (count < kSegmentMax) nvmLoaded = true;
    reply(kOpEdl, {0x00, kEdlTlvSegment});
  }
  std::function<bool(Chip &, const Bytes &)> host;   // what the running controller does with a packet that is not of the set-up

  void command(const Bytes &f)
  {
    const uint16_t op = le16(&f[1]);
    const uint8_t *p = f.data() + 4;
    if (!active) return;
    if (deafCommands) {
      --deafCommands;
      return;
    }
    char what[32];
    std::snprintf(what, sizeof what, "cmd %04x", op);
    if (op != kOpEdl || p[0] != kEdlTlvSegment) log.push_back(what);
    switch (op) {
    case kOpEdl:
      if (!f[3]) return;
      if (p[0] == kEdlVersion) {
        Bytes v = {0x00, kEdlVersion, 0x55};
        word32(v, 0x21);
        append(v, {uint8_t(phase == kRom ? 0 : 1), 0, 0x00, 0x02});
        word32(v, 0x40210200);
        reply(op, v);
      } else if (p[0] == kEdlPatchConfig) {
        if (!noPatchConfig) reply(op, {0x00, kEdlPatchConfig});
      } else if (p[0] == kEdlTlvSegment) {
        segment(p + 2, p[1]);
      } else if (p[0] == kEdlBoardId) {
        if (noBoardId) reply(op, {0x01});
        else reply(op, {0x00, kEdlBoardId, 0x02, uint8_t(boardId >> 8), uint8_t(boardId)});
      } else if (p[0] == kEdlBuildInfo) {
        reply(op, {0x00, kEdlBuildInfo, 5, 'B', 'T', 'F', 'W', '1'});
      }
      return;
    case kOpSetBaud: return;   // nothing by itself on this ROM
    case kOpLogging: reply(op, {0x00}); return;
    case kOpReset:
      ++resets;
      if (phase == kPatched && nvmLoaded) {   // the NVM takes effect: its speed, its address
        phase = kReady;
        NvmInfo tags;
        for (size_t at = 4; at + 12 <= nvm.size();) {
          const uint16_t id = le16(&nvm[at]), len = le16(&nvm[at + 2]);
          if (id == kTagBdAddr) std::memcpy(nvmAddress, &nvm[at + 12], 6);
          if (id == kTagHci) baud = baudOf(nvm[at + 13]), tags.hciAfter = nvm[at + 12];
          if (id == kTagDeepSleep) tags.sleepAfter[1] = nvm[at + 13];
          at += 12 + len;
        }
        // The peripheral side speaks on the line: without the sleep in its settings as well the chip never says that it sleeps.
        bool side = false;
        for (size_t at = 4; at + 12 <= periNvm.size(); at += size_t(12) + le16(&periNvm[at + 2]))
          if (le16(&periNvm[at]) == kTagHci) side = periNvm[at + 12] & 0x80;
        nvmDecidesIbs = !side || (!(tags.hciAfter & 0x80) && !(tags.sleepAfter[1] & 1));
        std::memcpy(address, nvmAddress, 6);
      } else if (forgetsAddress && addressWritten) {
        std::memcpy(address, nvmAddress, 6);
        forgetsAddress = false;
      }
      reply(op, {uint8_t(resetFails ? 0x0c : 0x00)});
      return;
    case kOpReadLocalVersion: reply(op, {0x00, 0x0d, 0x00, 0x00, 0x0d, 0x1d, 0x00, 0x07, 0x00}); return;
    case kOpReadBdAddr: {
      Bytes r = {0x00};
      r.insert(r.end(), address, address + 6);
      reply(op, r);
      return;
    }
    case kOpWriteBdAddr:
      for (unsigned i = 0; i < 6; ++i) address[i] = p[5 - i];
      addressWritten = true;
      reply(op, {0x00});
      return;
    default:
      if (!host || !host(*this, f)) reply(op, {0x00});
    }
  }
  // A byte from the host, sent at `speed`.
  void rx(uint8_t b, uint32_t speed, uint64_t now)
  {
    if (!on) return;
    if (!ready(now)) {
      ++beforeBoot;
      return;
    }
    if (speed > baud + baud / 32 || speed < baud - baud / 32) {
      ++garbage;
      frame.clear();
      return;
    }
    ++received;
    if (asleep() && frame.empty()) {
      if (b != kIbsWakeInd) {
        ++lostAsleep;
        return;
      }
      if (losesWake && !(lostWakes & 1)) {
        ++lostWakes;
        return;
      }
      if (losesWake) ++lostWakes;
    }
    if (ctsHoldEvery && received % ctsHoldEvery == 0) holdUntil = now + ctsHoldUs;
    if (frame.empty()) {
      if (b == kIbsWakeInd) {
        ++hostWakes;
        hostRests = false;
        line.push_back({baud, kIbsWakeAck});
        return;
      }
      if (b == kIbsWakeAck) {
        if (wakeSentAt) ++wakesAnswered, hostAwake = true, wakeSentAt = 0;
        else ++unaskedAcks;
        return;
      }
      if (b == kIbsSleepInd) {
        hostRests = true;
        return;
      }
      need = b == kH4Command ? 4 : b == kH4PeriCommand ? 5 : b == kH4Acl ? 5 : 0;
      if (!need) {
        ++junk;
        return;
      }
    }
    frame.push_back(b);
    if (frame[0] == kH4Command && frame.size() == 4) need = 4u + frame[3];
    if (frame[0] == kH4PeriCommand && frame.size() == 5) need = 5u + frame[4];
    if (frame[0] == kH4Acl && frame.size() == 5) need = 5u + le16(&frame[3]);
    if (frame.size() < need) return;
    Bytes f;
    f.swap(frame);
    if (f[0] == kH4PeriCommand) peripheral(f.data() + 1, f.size() - 1);
    else if (f[0] == kH4Command) command(f);
    else if (host) (void)host(*this, f);
  }
  // Moves waiting packets to the line; with in-band sleep only when the host has answered a 0xfd (sent again every 100 ms).
  void send(uint64_t now)
  {
    if (listens && now >= nextReport) {
      nextReport = now + reportEveryUs;
      Bytes e = {kH4Event, 0x3e, 40, 0x0d, 1};
      word32(e, ++reports);
      e.resize(43);
      packet(e);
    }
    if (packets.empty()) {
      if (ibsOn() && hostAwake && line.empty() && now - quietSince > 20000) {
        line.push_back({baud, kIbsSleepInd});
        hostAwake = false;
      }
      return;
    }
    quietSince = now;
    if (ibsOn() && !hostAwake) {
      if (!wakeSentAt || now - wakeSentAt > 100000) {
        line.push_back({baud, kIbsWakeInd});
        ++wakesSent;
        wakeSentAt = now;
      }
      return;
    }
    while (!packets.empty()) {
      for (uint8_t b : packets.front().bytes) line.push_back({packets.front().baud, b});
      if (phase == kReady && packets.front().bytes[0] != kH4PeriEvent)
        sentToHost.insert(sentToHost.end(), packets.front().bytes.begin(), packets.front().bytes.end());
      packets.pop_front();
    }
  }
};

struct Board {
  Chip chip;
  uint64_t ns = 1000000000ull;
  unsigned accessNs = 150;
  uint64_t us() const { return ns / 1000; }
  // GCC, TLMM
  std::map<uint32_t, uint32_t> gcc, tlmm;
  uint32_t rcgLive[4] = {};                // CFG, M, N, D as the clock runs with them
  bool stuckBranch = false, rcgStuck = false, votesLost = false, dfsOn = false;
  unsigned rcgPending = 0;
  // The engine
  std::map<uint32_t, uint32_t> se;
  uint32_t fwRevision = 0x0266, qupVersion = 0x40030000, hwParam0 = 0x20400000, hwParam1 = 0x20400000;   // 64 words of 32 bits
  bool mActive = false, sActive = false;
  uint32_t txRemaining = 0, txWordLeft = 0, txWord = 0, mIrq = 0, sIrq = 0;
  std::deque<uint32_t> txFifo;
  std::deque<uint32_t> rxFifo;
  uint64_t txFreeAt = 0, rxFreeAt = 0;
  bool ghostWords = true;                  // a cancelled command leaves its words in the FIFO
  size_t rxPeak = 0;
  // Power
  int powerRc = 0;
  unsigned powerOns = 0, powerOffs = 0;
  bool btEn = false;
  // Faults and counts
  unsigned unclocked = 0, overruns = 0, lineErrors = 0, seWrites = 0, writes = 0, badPinWrites = 0, votesCleared = 0, votesWithdrawn = 0;
  uint64_t cancelAtReceived = 0;
  std::vector<int> steps;
  bool ticking = false;

  Board()
  {
    chip.files["brhbtfw20.mbn"] = makeElf(307044);
    chip.files["brhbtfw20.tlv"] = makePatch(293904);
    chip.files["brhbtnv20.bin"] = makeNvm(13800);
    chip.files["brhbtnv20.b34"] = makeNvm(13900);
    chip.files["brhperifw20.mbn"] = makeElf(32180);
    chip.files["brhperifw20.tlv"] = makePatch(26000);
    chip.files["brhperinv20.bin"] = makeNvm(600, 0x15);   // as Lenovo's: its sleep is off
    chip.files["tmel_peach_20.elf"] = makeElf(68952);
    gcc[kGccRcg + kRcgCfg] = 0;
    gcc[kGccRcg + kRcgCmdUpdate] = 0;
    for (unsigned i = kPinCts; i <= kPinRx; ++i) tlmm[kPins[i].gpio * kTlmmStride] = 0x2400 | pinConfig(kPins[i].parked, 0, 2, false);
  }
  uint32_t g(uint32_t off) const
  {
    const auto it = gcc.find(off);
    return it == gcc.end() ? 0 : it->second;
  }
  uint32_t r(uint32_t off) const
  {
    const auto it = se.find(off);
    return it == se.end() ? 0 : it->second;
  }
  bool clocked() const { return (g(kGccVote) & kVoteBits) == kVoteBits && !stuckBranch; }
  unsigned pinFunction(unsigned gpio) const
  {
    const auto it = tlmm.find(gpio * kTlmmStride);
    return it == tlmm.end() ? 0 : (it->second >> 2) & 15u;
  }
  uint32_t sourceHz() const
  {
    if (dfsOn) {
      const unsigned l = r(kClkSel) & 7u;
      return rcgRate(g(kGccRcg + kRcgDfsPerf + 4 * l), g(kGccRcg + kRcgDfsM + 4 * l), g(kGccRcg + kRcgDfsN + 4 * l));
    }
    return rcgRate(rcgLive[0], rcgLive[1], rcgLive[2]);
  }
  uint32_t baud(uint32_t clkReg) const
  {
    const SerClk k = decodeSerClk(r(clkReg));
    return k.enabled && k.divider ? sourceHz() / k.divider / 16 : 0;
  }
  uint32_t hostBaud() const { return baud(kSerMClkCfg); }
  uint32_t rxDepth() const { return (hwParam1 >> 16) & 0xff; }
  bool rfr() const
  {
    if (pinFunction(25) != 1) {              // a plain pin: what it is driven to, else what its pull says (parked: down, ready)
      const auto at = [this](uint32_t off) { const auto it = tlmm.find(off); return it == tlmm.end() ? 0u : it->second; };
      const uint32_t cfg = at(25 * kTlmmStride);
      return cfg >> 9 & 1u ? !(at(25 * kTlmmStride + 4) >> 1 & 1u) : (cfg & 3u) != 3u;
    }
    const uint32_t m = r(kUartManualRfr);
    if (m & kRfrManual) return !(m & kRfrNotReady);
    return rxFifo.size() < r(kRxRfrWatermark);
  }
  unsigned tail = 0, tailLeft = 0;         // so many bytes the chip still sends after it was told to wait
  uint64_t lostBytes = 0;                  // sent by a running controller while nobody received
  // The main supply went and came back: the engine knows nothing but what it is (or not even that).
  void forget(bool alsoFirmware)
  {
    se.clear();
    mActive = sActive = false;
    txRemaining = txWordLeft = mIrq = sIrq = 0;
    txFifo.clear();
    rxFifo.clear();
    lastDue = false;
    for (uint32_t &w : rcgLive) w = 0;
    for (unsigned i = 0; i < 4; ++i) gcc[kGccRcg + 4 + 4 * i] = 0;
    if (alsoFirmware) fwRevision = 0;
  }
  bool ctsAsserted() const { return pinFunction(24) == 1 && chip.rts(us()); }
  static uint64_t byteNs(uint32_t speed) { return speed ? 10000000000ull / speed : 1000000; }

  void push(uint8_t b)
  {
    if (rxFifo.size() >= rxDepth()) {
      ++overruns;
      sIrq |= 1u << 24;
      return;
    }
    const bool single = r(kRxPack0) == 0xf;
    if (single || rxFifo.empty()) rxFifo.push_back(b);
    else rxFifo.push_back(b);   // four-byte packing is not modelled: the driver does not use it
    if (rxFifo.size() > rxPeak) rxPeak = rxFifo.size();
    lastByteNs = ns;
    lastDue = true;
  }
  // Which of the two comparisons the engine makes is not written down anywhere: the driver has to do with both.
  bool strictWatermark = false;
  bool atWatermark() const
  {
    const uint32_t w = r(kRxWatermark);
    return w && (strictWatermark ? rxFifo.size() > w : rxFifo.size() >= w);
  }
  // The stale counter: a line that is silent for so many bits after a byte ends the packet: "last word".
  uint64_t lastByteNs = 0;
  bool lastDue = false;
  void stale()
  {
    if (!lastDue || !clocked() || ns - lastByteNs < uint64_t(r(kUartRxStale)) * byteNs(baud(kSerSClkCfg)) / 10) return;
    lastDue = false;
    sIrq |= kSRxFifoLast;
  }
  // Everything that happens on the line until `until`.
  void run(uint64_t until)
  {
    if (ticking) return;
    ticking = true;
    for (;;) {
      bool moved = false;
      chip.send(us());
      // TX
      if (clocked() && mActive && txRemaining && (r(kUartTxTransCfg) & kUartCtsMask || ctsAsserted())) {
        const uint64_t at = txFreeAt > ns ? txFreeAt : ns;
        if (at <= until) {
          if (!txWordLeft && !txFifo.empty()) {
            txWord = txFifo.front();
            txFifo.pop_front();
            txWordLeft = 4;
          }
          if (txWordLeft) {
            ns = at;
            const uint32_t speed = hostBaud();
            const uint8_t b = uint8_t(txWord);
            txWord >>= 8;
            --txWordLeft;
            txFreeAt = at + byteNs(speed);
            if (pinFunction(26) == 1) chip.rx(b, speed, us());
            if (!--txRemaining) {
              txWordLeft = 0;
              mActive = false;
              mIrq |= kMCmdDone;
            }
            moved = true;
          }
        }
      }
      // RX
      if (chip.line.empty()) tailLeft = 0;     // only what was on its way at that moment
      if (!chip.line.empty() && chip.on) {
        const uint64_t at = rxFreeAt > ns ? rxFreeAt : ns;
        const bool go = rfr();
        if (go) tailLeft = tail;
        if (at <= until && (go || tailLeft)) {
          if (!go) --tailLeft;
          ns = at;
          const auto [speed, b] = chip.line.front();
          chip.line.pop_front();
          rxFreeAt = at + byteNs(speed);
          if (clocked() && sActive && pinFunction(27) == 1) {
            const uint32_t mine = baud(kSerSClkCfg);
            if (mine > speed + speed / 32 || mine < speed - speed / 32) {
              ++lineErrors;
              sIrq |= 1u << 10;
              push(uint8_t(b ^ 0x5a));
            } else {
              push(b);
            }
          } else if (chip.phase == Chip::kReady) {
            ++lostBytes;
          }
          moved = true;
        }
      }
      if (!moved) break;
    }
    if (ns < until) ns = until;
    chip.send(us());                       // what came due meanwhile
    stale();
    ticking = false;
  }
  void pass(uint64_t nanoseconds) { run(ns + nanoseconds); }
  // The engine's interrupt line to the GIC (level).
  bool interrupt() const
  {
    const uint32_t status = sIrq | (atWatermark() ? kSRxFifoWatermark : 0u);
    return clocked() && (r(kSeIrqEn) & (1u << 3)) && (status & r(kSIrqEn));
  }

  uint32_t read(unsigned win, uint32_t off)
  {
    pass(accessNs);
    if (win == kWinGcc) {
      for (const Branch &b : kBranches)
        if (off == b.cbcr) {
          const bool voted = (g(kGccVote) & b.vote) != 0;
          if (b.hwcg) return kCbcrHwCtl | (voted && !stuckBranch ? 0u : kCbcrClkOff);
          return voted && !stuckBranch ? 1u : kCbcrClkOff;
        }
      if (off == kGccRcg) {
        if (rcgPending && !rcgStuck) {
          if (!--rcgPending)
            for (unsigned i = 0; i < 4; ++i) rcgLive[i] = g(kGccRcg + 4 + 4 * i);
        }
        return g(off) | (rcgPending ? kRcgCmdUpdate : 0u);
      }
      if (off == kGccRcg + kRcgDfsCmd) return dfsOn ? 1u : 0u;
      return g(off);
    }
    if (win == kWinTlmm) return tlmm.count(off) ? tlmm[off] : (off & 4) ? 1u : 0u;
    if (!clocked()) {
      ++unclocked;
      return 0xffffffffu;
    }
    if (win == kWinQup) return off == kQupHwVersion ? qupVersion : 0;
    switch (off) {
    case kFwRevision: return fwRevision;
    case kHwParam0: return hwParam0;
    case kHwParam1: return hwParam1;
    case kGeniStatus: return (mActive ? kMCmdActive : 0u) | (sActive ? kSCmdActive : 0u);
    case kMIrqStatus: return mIrq;
    case kSIrqStatus: return sIrq | (atWatermark() ? kSRxFifoWatermark : 0u);
    case kTxFifoStatus: return uint32_t(txFifo.size());
    case kRxFifoStatus: return uint32_t(rxFifo.size()) | (rxFifo.empty() ? 0u : kRxLast | 1u << kRxLastValidShift);
    case kRxFifo: {
      if (rxFifo.empty()) return 0;
      const uint32_t w = rxFifo.front();
      rxFifo.pop_front();
      return w;
    }
    case kGeniIos: return (chip.on && pinFunction(27) == 1 ? kIosRx : 0u) | (ctsAsserted() ? 0u : kIosCts);
    case kMCmdCtrl:
    case kSCmdCtrl: return 0;
    default: return r(off);
    }
  }
  void write(unsigned win, uint32_t off, uint32_t v)
  {
    pass(accessNs);
    ++writes;
    if (win == kWinGcc) {
      if (off == kGccVote && (g(kGccVote) & ~v & ~kVoteBits)) ++votesCleared;   // somebody else's
      if (off == kGccVote && (g(kGccVote) & ~v & kVoteBits)) ++votesWithdrawn;
      if (off == kGccRcg) {
        if (v & kRcgCmdUpdate) rcgPending = 3;
        gcc[off] = v & ~kRcgCmdUpdate;
      } else {
        gcc[off] = v;
      }
      return;
    }
    if (win == kWinTlmm) {
      const unsigned gpio = off / kTlmmStride;
      const bool level = off == 25 * kTlmmStride + 4 && !(v & ~2u);   // RTS as a plain output
      if (gpio < 24 || gpio > 27 || (off % kTlmmStride && !level) || (tlmm.count(off) && ((tlmm[off] ^ v) & ~0x3ffu))) ++badPinWrites;
      tlmm[off] = v;
      return;
    }
    if (!clocked()) {
      ++unclocked;
      return;
    }
    if (win == kWinQup) return;
    ++seWrites;
    switch (off) {
    case kMCmd0:
      if ((v >> kOpcodeShift) == kUartStartTx) {
        mActive = true;
        txRemaining = r(kUartTxTransLen);
      }
      break;
    case kTxFifo:
      if (txFifo.size() < ((hwParam0 >> 16) & 0xff)) txFifo.push_back(v);
      break;
    case kSCmd0:
      if ((v >> kOpcodeShift) == kUartStartRead) sActive = true;
      break;
    case kMCmdCtrl:
      if (v & (kCmdCancel | kCmdAbort)) {
        mActive = false;
        txWordLeft = 0;
        if (!ghostWords) txFifo.clear();
        mIrq |= v & kCmdCancel ? kIrqCmdCancel : kIrqCmdAbort;
      }
      break;
    case kSCmdCtrl:
      if (v & (kCmdCancel | kCmdAbort)) {
        sActive = false;
        sIrq |= v & kCmdCancel ? kIrqCmdCancel : kIrqCmdAbort;
      }
      break;
    case kMIrqClear: mIrq &= ~v; break;
    case kSIrqClear: sIrq &= ~v; break;
    case 0x64c: se[kSIrqEn] |= v; break;    // S_IRQ_EN_SET, S_IRQ_EN_CLEAR
    case 0x650: se[kSIrqEn] &= ~v; break;
    default: se[off] = v; break;
    }
  }
  uint32_t setBits(unsigned win, uint32_t off, uint32_t bits)
  {
    const uint32_t now = read(win, off);
    if (!votesLost) write(win, off, now | bits);
    return read(win, off);
  }
  uint32_t clearBits(unsigned win, uint32_t off, uint32_t bits)
  {
    write(win, off, read(win, off) & ~bits);
    return read(win, off);
  }
  // BaldurWcnPower's part: BT_EN low 100 ms, high, 100 ms.
  int power(bool on)
  {
    if (!on) {
      ++powerOffs;
      btEn = false;
      chip.power(false, us());
      return 0;
    }
    ++powerOns;
    chip.power(false, us());
    pass(100000000ull);
    btEn = true;
    chip.power(true, us());
    pass(100000000ull);
    return powerRc;
  }
  bool safe() const
  {
    bool ok = !btEn && !chip.on;
    for (unsigned i = kPinCts; i <= kPinRx; ++i) {
      const auto it = tlmm.find(kPins[i].gpio * kTlmmStride);
      ok = ok && it != tlmm.end() && (it->second & 0x3ffu) == pinConfig(kPins[i].parked, 0, kUartDriveMa, false);
    }
    return ok && !mActive && !sActive;
  }
};

inline Hw hwFor(Board &b)
{
  Hw h;
  h.ctx = &b;
  h.read = [](void *c, unsigned w, uint32_t off) { return static_cast<Board *>(c)->read(w, off); };
  h.write = [](void *c, unsigned w, uint32_t off, uint32_t v, const char *) { static_cast<Board *>(c)->write(w, off, v); };
  h.setBits = [](void *c, unsigned w, uint32_t off, uint32_t bits, const char *) { return static_cast<Board *>(c)->setBits(w, off, bits); };
  h.clearBits = [](void *c, unsigned w, uint32_t off, uint32_t bits, const char *) { return static_cast<Board *>(c)->clearBits(w, off, bits); };
  h.udelay = [](void *c, unsigned us) { static_cast<Board *>(c)->pass(uint64_t(us) * 1000); };
  h.msleep = [](void *c, unsigned ms) { static_cast<Board *>(c)->pass(uint64_t(ms) * 1100000); };   // sleeps are never shorter
  h.nowUs = [](void *c) { return static_cast<Board *>(c)->us(); };
  h.power = [](void *c, bool on) { return static_cast<Board *>(c)->power(on); };
  h.cancelled = [](void *c) {
    const Board *x = static_cast<Board *>(c);
    return x->cancelAtReceived && x->chip.received >= x->cancelAtReceived;
  };
  h.step = [](void *c, int step, const char *) { static_cast<Board *>(c)->steps.push_back(step); };
  return h;
}
inline FwIo fwFor(Board &b)
{
  FwIo f;
  f.ctx = &b;
  f.size = [](void *c, const char *name, uint32_t *bytes) {
    const auto &files = static_cast<Board *>(c)->chip.files;
    const auto it = files.find(name);
    if (it == files.end() || it->second.empty()) return -4;
    *bytes = uint32_t(it->second.size());
    return 0;
  };
  f.read = [](void *c, const char *name, uint32_t off, uint8_t *to, uint32_t n) {
    const auto &files = static_cast<Board *>(c)->chip.files;
    const auto it = files.find(name);
    if (it == files.end() || size_t(off) + n > it->second.size()) return -5;
    std::memcpy(to, it->second.data() + off, n);
    return 0;
  };
  return f;
}

// The tablet's own files instead of the made-up ones.
inline bool loadFiles(Chip &chip, const char *folder)
{
  bool all = true;
  static const char *const names[] = {"brhbtfw20.mbn",   "brhbtfw20.tlv",   "brhbtnv20.bin",     "brhbtnv20.b2e", "brhbtnv20.b34",
                                      "brhperifw20.mbn", "brhperifw20.tlv", "brhperinv20.bin", "tmel_peach_20.elf"};
  for (const char *name : names) {
    FILE *f = std::fopen((std::string(folder) + "/" + name).c_str(), "rb");
    if (!f) {
      all = false;
      continue;
    }
    Bytes b;
    uint8_t block[4096];
    for (size_t n; (n = std::fread(block, 1, sizeof block, f)) != 0;) b.insert(b.end(), block, block + n);
    std::fclose(f);
    chip.files[name] = b;
  }
  return all;
}

}  // namespace sim
