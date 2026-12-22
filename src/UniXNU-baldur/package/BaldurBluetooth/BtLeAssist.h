// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: UniXNU-iceland, package/bluetooth/IcelandBluetoothProbe.cpp, btLeTightenRange and btLeRewriteTxCmd (UPSTREAM).
// Faster Bluetooth LE keyboards and mice: macOS asks third-party devices for a connection interval of 15 ms and more; a request in the
// usual range of input devices (minimum 7.5 to 50 ms, maximum 10 to 80 ms) leaves here as 7.5 to 8.75 ms without latency. Longer idle links
// are untouched. Boot argument icebt_le_fast, on unless 0. Portable; the command stays the same length.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldurbt {

struct BtLeAssist {
  bool fast = true;
  uint64_t rewrites = 0;
  // The last request, for the log: units of 1.25 ms.
  uint16_t lastMin = 0, lastMax = 0, lastLatency = 0;

  static uint16_t get(const uint8_t *p) { return uint16_t(p[0] | p[1] << 8); }
  static void put(uint8_t *p, uint16_t v)
  {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
  }
  bool tighten(uint8_t *min, uint8_t *max, uint8_t *latency)
  {
    const uint16_t lo = get(min), hi = get(max), skip = get(latency);
    if (lo < 0x0006 || lo > 0x0028 || hi < 0x0008 || hi > 0x0040) return false;
    lastMin = lo;
    lastMax = hi;
    lastLatency = skip;
    put(min, 0x0006);
    put(max, 0x0007);
    if (skip <= 6) put(latency, 0);
    ++rewrites;
    return true;
  }
  // `cmd` is one whole H4 command. True when an interval in it was changed.
  bool rewrite(uint8_t *cmd, size_t bytes)
  {
    if (!fast || bytes < 4 || cmd[0] != 0x01 || bytes != size_t(4) + cmd[3]) return false;
    const uint16_t opcode = get(cmd + 1);
    const uint8_t length = cmd[3];
    uint8_t *p = cmd + 4;
    if (opcode == 0x200d && length == 25) return tighten(p + 13, p + 15, p + 17);   // LE Create Connection
    if (opcode == 0x2043 && length >= 26) {   // LE Extended Create Connection: PHY bits at 9, then 16 bytes for each PHY
      unsigned phys = 0;
      for (uint8_t bits = p[9] & 0x7; bits; bits >>= 1) phys += bits & 1;
      if (length != 10 + 16 * phys) return false;
      bool changed = false;
      for (unsigned i = 0; i < phys; ++i) {
        uint8_t *block = p + 10 + 16 * i;   // scan interval 2, scan window 2, then the connection's minimum, maximum, latency
        changed = tighten(block + 4, block + 6, block + 8) || changed;
      }
      return changed;
    }
    if ((opcode == 0x2013 || opcode == 0x2020) && length == 14)   // LE Connection Update; Remote Connection Parameter Request Reply
      return tighten(p + 2, p + 4, p + 6);
    return false;
  }
};

}  // namespace baldurbt
