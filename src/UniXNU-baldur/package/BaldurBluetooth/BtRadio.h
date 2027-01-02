// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the controller does by itself for its host, as the commands that left for it and their answers say: listening for devices around it (a scan),
// calling (advertising), and answering classic devices that look for it. All of it goes on when nobody takes what it hears, so the radio's receiver is on
// for the whole of a sleep and the chip never rests. pause() names the commands that stop it, resume() those that start it again as it was: what Linux does
// in hci_suspend_sync(), except that connections stay. Portable; the commands go out through BtHciShim::own.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldurbt {

struct BtRadio {
  static constexpr unsigned kSets = 16;                       // as BtHciShim::kMaxAdvSets; a set above them is left alone
  struct Command {
    uint8_t bytes[4 + 2 + 4 * kSets] = {};
    uint8_t size = 0;
    uint16_t opcode() const { return uint16_t(bytes[1] | bytes[2] << 8); }
  };
  static constexpr unsigned kCommands = 5;
  enum : uint16_t {
    kReset = 0x0c03, kAnswerClassic = 0x0c1a, kCall = 0x200a, kListen = 0x200c, kCallSets = 0x2039, kRemoveSet = 0x203c, kClearSets = 0x203d,
    kListenMore = 0x2042
  };

  struct Jobs {
    bool listens = false, listensMore = false;                // by the old command, by the extended one
    uint8_t listen[2] = {}, listenMore[6] = {};               // their parameters
    bool calls = false;                                       // by the old command
    uint16_t sets = 0;                                        // by the extended one, a bit for each
    uint8_t set[kSets][3] = {};                               // duration, most events
    uint8_t classic = 0;                                      // bit 0 inquiries, bit 1 pages
    unsigned count() const { return unsigned(listens) + listensMore + calls + (sets != 0) + (classic != 0); }
  } now, before;                                              // as it is; as it was at pause()

  // So many commands the controller takes at this moment.
  uint8_t room = 1;

  void reset() { *this = BtRadio(); }

  // A whole H4 packet has left for the controller.
  void sent(const uint8_t *frame, size_t n)
  {
    if (n < 4 || frame[0] != 0x01 || n != size_t(4) + frame[3]) return;
    if (room) --room;
    Command *to = nullptr;
    switch (uint16_t(frame[1] | frame[2] << 8)) {
    case kListen: to = n == 6 ? &asked_[0] : nullptr; break;
    case kListenMore: to = n == 10 ? &asked_[1] : nullptr; break;
    case kCall: to = n == 5 ? &asked_[2] : nullptr; break;
    case kCallSets: to = n >= 6 && n == size_t(6) + 4 * frame[5] ? &asked_[3] : nullptr; break;
    case kAnswerClassic: to = n == 5 ? &asked_[4] : nullptr; break;
    case kRemoveSet: to = n == 5 ? &asked_[5] : nullptr; break;
    default: break;
    }
    if (!to || n > sizeof to->bytes) return;
    for (size_t i = 0; i < n; ++i) to->bytes[i] = frame[i];
    to->size = uint8_t(n);
  }

  // A whole event from the controller, without the H4 byte.
  void heard(const uint8_t *event, size_t n)
  {
    if (n >= 6 && event[0] == 0x0e) {                         // Command Complete: room, opcode, status
      room = event[2];
      answered(uint16_t(event[3] | event[4] << 8), event[5]);
    } else if (n >= 6 && event[0] == 0x0f) {                  // Command Status: status, room, opcode
      room = event[3];
      if (event[2]) answered(uint16_t(event[4] | event[5] << 8), event[2]);
    } else if (n >= 3 && event[0] == 0x3e) {
      if (event[2] == 0x11) now.listensMore = false;          // LE Scan Timeout
      else if (event[2] == 0x12 && n >= 5 && event[4] < kSets) now.sets &= uint16_t(~(1u << event[4]));          // LE Advertising Set Terminated
      else if ((event[2] == 0x01 || event[2] == 0x0a || event[2] == 0x29) && n >= 7 && !event[3] && event[6] == 1) now.calls = false;
    }
  }

  unsigned pause(Command (&out)[kCommands])
  {
    before = now;
    unsigned n = 0;
    if (now.listens) put(out[n++], kListen, {0, 0});
    if (now.listensMore) put(out[n++], kListenMore, {0, 0, 0, 0, 0, 0});
    if (now.calls) put(out[n++], kCall, {0});
    if (now.sets) putSets(out[n++], now, now.sets, false);
    if (now.classic) put(out[n++], kAnswerClassic, {0});
    return n;
  }

  // Only what was stopped: a command that the controller refused changed nothing.
  unsigned resume(Command (&out)[kCommands])
  {
    unsigned n = 0;
    if (before.classic && !now.classic) put(out[n++], kAnswerClassic, {before.classic});
    if (const uint16_t sets = uint16_t(before.sets & ~now.sets)) putSets(out[n++], before, sets, true);
    if (before.calls && !now.calls) put(out[n++], kCall, {1});
    if (before.listensMore && !now.listensMore) {
      const uint8_t *p = before.listenMore;
      put(out[n++], kListenMore, {p[0], p[1], p[2], p[3], p[4], p[5]});
    }
    if (before.listens && !now.listens) put(out[n++], kListen, {before.listen[0], before.listen[1]});
    before = Jobs();
    return n;
  }

private:
  Command asked_[6];

  template <size_t N> static void put(Command &c, uint16_t opcode, const uint8_t (&p)[N])
  {
    c.bytes[0] = 0x01;
    c.bytes[1] = uint8_t(opcode);
    c.bytes[2] = uint8_t(opcode >> 8);
    c.bytes[3] = uint8_t(N);
    for (size_t i = 0; i < N; ++i) c.bytes[4 + i] = p[i];
    c.size = uint8_t(4 + N);
  }
  static void putSets(Command &c, const Jobs &jobs, uint16_t sets, bool on)
  {
    put(c, kCallSets, {uint8_t(on), 0});
    for (uint8_t h = 0; h < kSets; ++h) {
      if (!(sets >> h & 1)) continue;
      uint8_t *p = c.bytes + c.size;
      p[0] = h;
      for (unsigned i = 0; i < 3; ++i) p[1 + i] = on ? jobs.set[h][i] : uint8_t(0);
      ++c.bytes[5];
      c.size = uint8_t(c.size + 4);
    }
    c.bytes[3] = uint8_t(c.size - 4);
  }

  void answered(uint16_t opcode, uint8_t status)
  {
    if (status) return;
    const uint8_t *p = nullptr;
    switch (opcode) {
    case kReset: now = Jobs(); break;
    case kListen:
      p = asked_[0].bytes + 4;
      now.listens = asked_[0].size && p[0];
      if (now.listens) now.listen[0] = p[0], now.listen[1] = p[1];
      break;
    case kListenMore:
      p = asked_[1].bytes + 4;
      now.listensMore = asked_[1].size && p[0];
      for (unsigned i = 0; now.listensMore && i < 6; ++i) now.listenMore[i] = p[i];
      break;
    case kCall: now.calls = asked_[2].size && asked_[2].bytes[4]; break;
    case kCallSets: {
      if (!asked_[3].size) break;
      p = asked_[3].bytes + 4;
      if (!p[0] && !p[1]) now.sets = 0;
      for (unsigned i = 0; i < p[1]; ++i) {
        const uint8_t *s = p + 2 + 4 * i;
        if (s[0] >= kSets) continue;
        const uint16_t bit = uint16_t(1u << s[0]);
        now.sets = uint16_t(p[0] ? now.sets | bit : now.sets & ~bit);
        for (unsigned k = 0; p[0] && k < 3; ++k) now.set[s[0]][k] = s[1 + k];
      }
      break;
    }
    case kRemoveSet:
      if (asked_[5].size && asked_[5].bytes[4] < kSets) now.sets &= uint16_t(~(1u << asked_[5].bytes[4]));
      break;
    case kClearSets: now.sets = 0; break;
    case kAnswerClassic: now.classic = asked_[4].size ? asked_[4].bytes[4] & 3 : 0; break;
    default: break;
    }
  }
};

}  // namespace baldurbt
