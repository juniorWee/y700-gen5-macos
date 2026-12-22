// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: UniXNU-xiaomipad8pro commit 3365412ecd7b by way of onepluspad-2pro-macos v0.14.1, drivers/soc/bluetooth/HciH4.h, with the
// peripheral packet type of legion-y700-gen4-macos (UPSTREAM). New here: H4Boundary, H4Cursor.
// HCI over a UART (H4, Bluetooth Core Specification Vol 4 Part A): the packet indicators, an encoder for commands, an incremental decoder
// that turns the byte stream from the controller into whole packets (bring-up), a filter that passes only whole packets on (macOS connected)
// and a cursor that knows where the client's stream stands. Portable (host tests in tests/); no allocation, bounded buffers, every length checked before it is used.
//
// The Qualcomm parts add single-byte in-band sleep messages (IBS) between packets: 0xfc WAKE_ACK, 0xfd WAKE_IND, 0xfe SLEEP_IND (Linux's
// hci_qca.c, read as the specification of the wire protocol), and packets 0x31/0x34 of the chip's peripheral side (three header bytes:
// two identifying ones, then the length). Neither is H4 proper: no H4 client may see them.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace baldurbt {

enum : uint8_t { kH4Command = 0x01, kH4Acl = 0x02, kH4Sco = 0x03, kH4Event = 0x04, kH4Iso = 0x05 };
enum : uint8_t { kH4PeriCommand = 0x31, kH4PeriEvent = 0x34, kIbsWakeAck = 0xfc, kIbsWakeInd = 0xfd, kIbsSleepInd = 0xfe };
enum : uint8_t { kEvCommandComplete = 0x0e, kEvCommandStatus = 0x0f, kEvHardwareError = 0x10, kEvVendor = 0xff };
inline bool isIbs(uint8_t b) { return b == kIbsWakeAck || b == kIbsWakeInd || b == kIbsSleepInd; }

inline uint16_t le16(const uint8_t *p) { return uint16_t(p[0] | p[1] << 8); }
inline uint32_t le32(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

// An H4 command: 01, opcode (little endian), parameter length, parameters. Returns the frame's length, 0 when it does not fit.
inline size_t h4Command(uint8_t *out, size_t cap, uint16_t opcode, const uint8_t *params, uint8_t len)
{
  if (cap < size_t(4) + len || (len && !params)) return 0;
  out[0] = kH4Command;
  out[1] = uint8_t(opcode);
  out[2] = uint8_t(opcode >> 8);
  out[3] = len;
  for (uint8_t i = 0; i < len; ++i) out[4 + i] = params[i];
  return size_t(4) + len;
}

// The header bytes that follow an indicator (0: no packet starts with it) and the body length a complete header names.
inline size_t h4HeaderLength(uint8_t type)
{
  switch (type) {
  case kH4Command: return 3;
  case kH4Acl: return 4;
  case kH4Sco: return 3;
  case kH4Event: return 2;
  case kH4Iso: return 4;
  case kH4PeriEvent: return 3;
  default: return 0;
  }
}
inline size_t h4BodyLength(uint8_t type, const uint8_t *header)
{
  switch (type) {
  case kH4Command: return header[2];
  case kH4Acl: return le16(header + 2);
  case kH4Sco: return header[2];
  case kH4Event: return header[1];
  case kH4Iso: return le16(header + 2) & 0x3fffu;
  case kH4PeriEvent: return header[2];
  default: return 0;
  }
}

// The byte-stream decoder. feed() hands each complete packet to sink(type, packet, length), the packet being its header and
// payload without the indicator byte, and each IBS byte to sink(byte, nullptr, 0). A byte that cannot start a packet is skipped and
// counted (resynchronisation); a packet longer than the buffer is skipped whole and counted.
class H4Decoder {
 public:
  static constexpr size_t kMax = 4 + 2064;   // header (4) + full-MTU A2DP ACL (BtHciShim.h kTxBufBytes)
  struct Stats {
    uint64_t packets = 0, ibs = 0, resyncs = 0, oversized = 0, bytes = 0;
  };

  template <class Sink> size_t feed(const uint8_t *in, size_t n, Sink &&sink)
  {
    for (size_t i = 0; i < n; ++i) {
      const uint8_t b = in[i];
      ++stats_.bytes;
      if (!type_) {
        if (isIbs(b)) {
          ++stats_.ibs;
          sink(b, static_cast<const uint8_t *>(nullptr), size_t(0));
          continue;
        }
        header_ = h4HeaderLength(b);
        if (!header_) {
          ++stats_.resyncs;
          continue;
        }
        type_ = b;
        have_ = 0;
        need_ = header_;
        skip_ = false;
        continue;
      }
      if (!skip_) buf_[have_] = b;
      ++have_;
      if (have_ < need_) continue;
      if (need_ == header_) {
        const size_t payload = h4BodyLength(type_, buf_);
        need_ = header_ + payload;
        if (need_ > kMax) {
          skip_ = true;
          ++stats_.oversized;
        }
        if (payload) continue;
      }
      if (!skip_) {
        ++stats_.packets;
        sink(type_, static_cast<const uint8_t *>(buf_), have_);
      }
      type_ = 0;
    }
    return n;
  }
  bool idle() const { return type_ == 0; }
  const Stats &stats() const { return stats_; }
  void reset()
  {
    type_ = 0;
    have_ = need_ = header_ = 0;
    skip_ = false;
  }

 private:
  uint8_t buf_[kMax] = {};
  uint8_t type_ = 0;
  size_t have_ = 0, need_ = 0, header_ = 0;
  bool skip_ = false;
  Stats stats_;
};

// Once macOS is connected it takes the controller's byte stream itself. This filter follows the packet boundaries in that stream and passes
// only whole packets on, unchanged: in-band sleep bytes go to sleep(byte); the chip's peripheral-side packets (0x34) and bytes that cannot
// start a packet are dropped and counted. A header is held until it is complete and names a plausible length, so a damaged stream costs
// packets, never the client's framing.
class H4Boundary {
 public:
  static constexpr size_t kMaxBody = 2064;
  static constexpr size_t kMaxHeld = 5;   // an indicator and four header bytes: the most that feed() may pass on beyond the bytes it got
  struct Stats {
    uint64_t packets = 0, ibs = 0, peripheral = 0, resyncs = 0, oversized = 0;
  };

  template <class Pass, class Sleep> void feed(uint8_t b, Pass &&pass, Sleep &&sleep)
  {
    if (body_) {
      --body_;
      if (!drop_) pass(static_cast<const uint8_t *>(&b), size_t(1));
      return;
    }
    if (!need_) {
      if (isIbs(b)) {
        ++stats_.ibs;
        sleep(b);
        return;
      }
      const size_t header = b == kH4Command ? 0 : h4HeaderLength(b);   // a controller sends no commands
      if (!header) {
        ++stats_.resyncs;
        last_ = b;
        return;
      }
      held_[0] = b;
      have_ = 1;
      need_ = 1 + header;
      return;
    }
    held_[have_++] = b;
    if (have_ < need_) return;
    const size_t body = h4BodyLength(held_[0], held_ + 1);
    need_ = 0;
    if (body > kMaxBody) {
      ++stats_.oversized;
      return;
    }
    drop_ = held_[0] == kH4PeriEvent;
    body_ = body;
    if (drop_) {
      ++stats_.peripheral;
      return;
    }
    ++stats_.packets;
    pass(static_cast<const uint8_t *>(held_), have_);
  }
  bool idle() const { return !need_ && !body_; }
  // The bytes that are sure to follow: the rest of the header, or of the body (0: between two packets).
  size_t remaining() const { return need_ ? need_ - have_ : body_; }
  const Stats &stats() const { return stats_; }
  uint8_t lastDropped() const { return last_; }
  void reset()
  {
    need_ = have_ = body_ = 0;
    drop_ = false;
  }

 private:
  uint8_t held_[kMaxHeld] = {};
  size_t have_ = 0, need_ = 0, body_ = 0;
  bool drop_ = false;
  uint8_t last_ = 0;
  Stats stats_;
};

// Where a stream of whole packets stands: between two of them, or inside one.
class H4Cursor {
 public:
  bool between() const { return !need_ && !body_; }
  void feed(const uint8_t *p, size_t n)
  {
    while (n) {
      if (body_) {
        const size_t some = n < body_ ? n : body_;
        body_ -= some;
        p += some;
        n -= some;
        continue;
      }
      if (!need_) {
        const size_t header = h4HeaderLength(*p);
        if (header) {
          held_[0] = *p;
          have_ = 1;
          need_ = 1 + header;
        }
      } else {
        held_[have_++] = *p;
        if (have_ == need_) {
          need_ = 0;
          body_ = h4BodyLength(held_[0], held_ + 1);
        }
      }
      ++p;
      --n;
    }
  }
  // The bytes of these that end the packet the stream is inside of.
  size_t finish(const uint8_t *p, size_t n)
  {
    size_t i = 0;
    for (; i < n && !between(); ++i) feed(p + i, 1);
    return i;
  }
  void reset() { need_ = have_ = body_ = 0; }
  // As another framer has it: inside a packet of which `n` bytes went by, the first of them (its whole header, once that is through) at `packet`.
  void at(const uint8_t *packet, size_t n)
  {
    reset();
    const size_t header = n ? 1 + h4HeaderLength(packet[0]) : 1;
    if (header == 1) return;
    for (size_t i = 0; i < n && i < header; ++i) held_[i] = packet[i];
    if (n < header) {
      have_ = n;
      need_ = header;
      return;
    }
    const size_t whole = header + h4BodyLength(held_[0], held_ + 1);
    body_ = whole > n ? whole - n : 0;
  }

 private:
  uint8_t held_[5] = {};
  size_t have_ = 0, need_ = 0, body_ = 0;
};

// Events: [code][parameter length][parameters].
struct CommandComplete {
  uint8_t ncmd = 0;
  uint16_t opcode = 0;
  const uint8_t *ret = nullptr;   // the return parameters (the first is the status of most commands)
  size_t retLen = 0;
};
inline bool parseCommandComplete(const uint8_t *ev, size_t len, CommandComplete &cc)
{
  if (len < 5 || ev[0] != kEvCommandComplete || size_t(ev[1]) + 2 != len || ev[1] < 3) return false;
  cc.ncmd = ev[2];
  cc.opcode = le16(ev + 3);
  cc.ret = ev + 5;
  cc.retLen = len - 5;
  return true;
}
struct CommandStatus {
  uint8_t status = 0, ncmd = 0;
  uint16_t opcode = 0;
};
inline bool parseCommandStatus(const uint8_t *ev, size_t len, CommandStatus &cs)
{
  if (len != 6 || ev[0] != kEvCommandStatus || ev[1] != 4) return false;
  cs.status = ev[2];
  cs.ncmd = ev[3];
  cs.opcode = le16(ev + 4);
  return true;
}

}  // namespace baldurbt
