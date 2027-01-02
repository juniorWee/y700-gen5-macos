// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: UniXNU-xiaomipad8pro commit 3365412ecd7b by way of onepluspad-2pro-macos v0.14.1, drivers/soc/bluetooth/QcaCodec.h, with the
// peripheral-side sequence of legion-y700-gen4-macos (UPSTREAM). Reworked for this tablet: file names, four routes, repeated queries,
// in-band sleep handled below this file (BtBringup.h).
// The Qualcomm vendor side of HCI for the WCN7860 ("BRAHMA", ROM 0x200): the vendor commands and their replies, the firmware file names,
// the NVM file's tags, the download plan, and the controller set-up sequence as one blocking function over callbacks, so the host tests
// run it against a simulated controller and can make any step fail. Portable: no allocation (the caller lends the NVM buffer), nothing
// that identifies a unit (the Bluetooth address is compared and written, never reported).
//
// The behaviour is that of Linux's btqca.c and hci_qca.c, of the WCN7860 patch of tb323fu-linux (verified on this tablet) and of the
// other ports named below, read as the specification of the wire protocol only: opcodes, sub-commands, reply layouts, file names, tag
// numbers and the order of the steps are facts.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "HciH4.h"

namespace baldurbt {

// ------------------------------------------------------------------------------------------------------------------- opcodes
constexpr uint16_t kOpEdl = 0xfc00;            // the "EDL" vendor command: one sub-command byte, then its arguments
constexpr uint16_t kOpWriteBdAddr = 0xfc14, kOpLogging = 0xfc17, kOpSetBaud = 0xfc48;
constexpr uint16_t kOpReset = 0x0c03, kOpReadLocalVersion = 0x1001, kOpReadBdAddr = 0x1009;
constexpr uint8_t kEdlVersion = 0x19, kEdlTlvSegment = 0x1e, kEdlBuildInfo = 0x20, kEdlBoardId = 0x23, kEdlPatchConfig = 0x28;
constexpr uint8_t kLoggingSubOp = 0x14;
constexpr unsigned kSegmentMax = 243;          // bytes of a firmware file per segment command
// The baud codes of the vendor's speed commands.
inline int baudCode(uint32_t baud) { return baud == 115200 ? 0x00 : baud == 3200000 ? 0x11 : baud == 8000000 ? 0x15 : -1; }

// ------------------------------------------------------------------------------------------------------------- commands (H4)
inline size_t cmdEdl(uint8_t *out, size_t cap, uint8_t sub) { return h4Command(out, cap, kOpEdl, &sub, 1); }
inline size_t cmdPatchConfig(uint8_t *out, size_t cap)
{
  const uint8_t p[4] = {kEdlPatchConfig, 0x01, 0x00, 0x00};
  return h4Command(out, cap, kOpEdl, p, sizeof p);
}
inline size_t cmdSegment(uint8_t *out, size_t cap, const uint8_t *data, unsigned len)
{
  if (!len || len > kSegmentMax || cap < 6 + len) return 0;
  out[0] = kH4Command;
  out[1] = uint8_t(kOpEdl);
  out[2] = uint8_t(kOpEdl >> 8);
  out[3] = uint8_t(2 + len);
  out[4] = kEdlTlvSegment;
  out[5] = uint8_t(len);
  for (unsigned i = 0; i < len; ++i) out[6 + i] = data[i];
  return 6 + len;
}
inline size_t cmdSetBaud(uint8_t *out, size_t cap, uint8_t code) { return h4Command(out, cap, kOpSetBaud, &code, 1); }
// The chip's peripheral side owns the UART's speed (the Bluetooth core's own speed command does nothing by itself on this ROM): these seven
// raw bytes, the first being the packet type.
constexpr size_t kPeriFrameBytes = 7;
inline size_t periBaudFrame(uint8_t *out, size_t cap, uint8_t code)
{
  if (cap < kPeriFrameBytes) return 0;
  const uint8_t f[kPeriFrameBytes] = {kH4PeriCommand, 0x00, 0xf1, 0xff, 0x02, 0x02, code};
  for (size_t i = 0; i < kPeriFrameBytes; ++i) out[i] = f[i];
  return kPeriFrameBytes;
}
inline size_t cmdDisableLogging(uint8_t *out, size_t cap)
{
  const uint8_t p[2] = {kLoggingSubOp, 0x00};
  return h4Command(out, cap, kOpLogging, p, 2);
}
inline size_t cmdPlain(uint8_t *out, size_t cap, uint16_t opcode) { return h4Command(out, cap, opcode, nullptr, 0); }
// The public address, most significant byte first (the order it is written in, "XX:XX:..."): the controller wants it so.
inline size_t cmdWriteBdAddr(uint8_t *out, size_t cap, const uint8_t display[6]) { return h4Command(out, cap, kOpWriteBdAddr, display, 6); }

// ---------------------------------------------------------------------------------------------------------------- replies
// The EDL replies are Command Complete events of 0xfc00 whose return parameters start with 00 and the sub-command.
inline bool edlReply(const CommandComplete &cc, uint8_t sub) { return cc.opcode == kOpEdl && cc.retLen >= 2 && cc.ret[0] == 0 && cc.ret[1] == sub; }

struct QcaVersion {
  uint32_t product = 0, soc = 0;
  uint16_t patch = 0, rom = 0;
  uint8_t romCode = 0;       // what the file names carry: 0x20 for ROM 0x0200
};
// Version: 15 return bytes: 00 19, one byte, then product (4), patch (2), ROM (2), SoC (4), little endian.
inline bool parseVersion(const CommandComplete &cc, QcaVersion &v)
{
  if (!edlReply(cc, kEdlVersion) || cc.retLen != 15) return false;
  const uint8_t *p = cc.ret + 3;
  v.product = le32(p);
  v.patch = le16(p + 4);
  v.rom = le16(p + 6);
  v.soc = le32(p + 8);
  v.romCode = uint8_t(((v.rom & 0xf00u) >> 4) | (v.rom & 0xfu));
  return v.soc != 0 && v.rom != 0;
}
// Board id: 00 23, then three bytes of which the last two are the id (high byte first).
inline bool parseBoardId(const CommandComplete &cc, uint16_t &bid)
{
  if (!edlReply(cc, kEdlBoardId) || cc.retLen < 5) return false;
  bid = uint16_t(cc.ret[3] << 8 | cc.ret[4]);
  return true;
}
// Build information: 00 20, a length, that many characters (copied, non-printable ones as '?').
inline bool parseBuildInfo(const CommandComplete &cc, char *out, size_t cap)
{
  if (!edlReply(cc, kEdlBuildInfo) || cc.retLen < 3 || cc.retLen < size_t(3) + cc.ret[2] || !cap) return false;
  size_t n = cc.ret[2] < cap - 1 ? cc.ret[2] : cap - 1;
  for (size_t i = 0; i < n; ++i) {
    const uint8_t c = cc.ret[3 + i];
    out[i] = c >= 0x20 && c < 0x7f ? char(c) : '?';
  }
  out[n] = 0;
  return true;
}
// A firmware segment's acknowledgement: 00 1e and nothing else.
inline bool segmentAck(const CommandComplete &cc) { return edlReply(cc, kEdlTlvSegment) && cc.retLen == 2; }
struct LocalVersion {
  uint8_t hci = 0, lmp = 0;
  uint16_t hciRevision = 0, manufacturer = 0, lmpSubversion = 0;
};
inline bool parseLocalVersion(const CommandComplete &cc, LocalVersion &l)
{
  if (cc.opcode != kOpReadLocalVersion || cc.retLen != 9 || cc.ret[0] != 0) return false;
  l.hci = cc.ret[1];
  l.hciRevision = le16(cc.ret + 2);
  l.lmp = cc.ret[4];
  l.manufacturer = le16(cc.ret + 5);
  l.lmpSubversion = le16(cc.ret + 7);
  return true;
}

// ------------------------------------------------------------------------------------------------------------- file names
// "brhbtfw" + two hex digits of the ROM + ".mbn" (ELF) or ".tlv"; "brhbtnv" + ROM + ".b" + board id (at least two hex digits), or ".bin"
// when the board id is 0 or 0xffff (Linux's qca_get_nvm_name_by_board, the "qca/" directory dropped).
namespace detail {
inline bool put(char *out, size_t cap, size_t &at, const char *s)
{
  for (; *s; ++s) {
    if (at + 1 >= cap) return false;
    out[at++] = *s;
  }
  out[at] = 0;
  return true;
}
inline bool hex(char *out, size_t cap, size_t &at, uint32_t v, unsigned minDigits)
{
  char d[8];
  unsigned n = 0;
  do {
    d[n++] = "0123456789abcdef"[v & 15u];
    v >>= 4;
  } while (v && n < 8);
  while (n < minDigits && n < 8) d[n++] = '0';
  while (n) {
    if (at + 1 >= cap) return false;
    out[at++] = d[--n];
  }
  out[at] = 0;
  return true;
}
}  // namespace detail
inline bool rampatchName(char *out, size_t cap, uint8_t rom, bool tlv)
{
  size_t at = 0;
  if (!cap) return false;
  out[0] = 0;
  return detail::put(out, cap, at, "brhbtfw") && detail::hex(out, cap, at, rom, 2) && detail::put(out, cap, at, tlv ? ".tlv" : ".mbn");
}
inline bool nvmName(char *out, size_t cap, uint8_t rom, uint16_t bid)
{
  size_t at = 0;
  if (!cap) return false;
  out[0] = 0;
  if (!detail::put(out, cap, at, "brhbtnv") || !detail::hex(out, cap, at, rom, 2)) return false;
  if (bid == 0 || bid == 0xffff) return detail::put(out, cap, at, ".bin");
  return detail::put(out, cap, at, ".b") && detail::hex(out, cap, at, bid, 2);
}

// ------------------------------------------------------------------------------------------------------- firmware files
// The rampatch is an ELF (".mbn") or a TLV patch; the NVM is a TLV file of tags. Download modes: 0 every segment is acknowledged, 1 no
// vendor event, 2 no Command Complete, 3 neither. An ELF is sent in mode 3 (only the last segment, or a short one, is acknowledged), a TLV
// patch in the mode its header names (this tablet's: 3), the NVM in mode 0.
enum class FwKind : uint8_t { unknown, elf, tlvPatch, tlvNvm };
struct DownloadPlan {
  FwKind kind = FwKind::unknown;
  uint32_t bytes = 0;
  unsigned segments = 0;
  uint8_t mode = 0;
};
inline bool isElf(const uint8_t *p, size_t n) { return n >= 7 && p[0] == 0x7f && p[1] == 'E' && p[2] == 'L' && p[3] == 'F'; }
// `head` is the first bytes of the file (at least 16, or the whole file when shorter).
inline DownloadPlan planDownload(const uint8_t *head, size_t headBytes, uint32_t fileBytes, bool nvm)
{
  DownloadPlan p;
  p.bytes = fileBytes;
  p.segments = (fileBytes + kSegmentMax - 1) / kSegmentMax;
  if (nvm) {
    if (fileBytes < 4) return p;
    p.kind = FwKind::tlvNvm;
    p.mode = 0;
  } else if (fileBytes && isElf(head, headBytes < fileBytes ? headBytes : fileBytes)) {
    p.kind = FwKind::elf;
    p.mode = 3;
  } else {
    // A TLV patch: a 4-byte type/length word, then total size (4), data length (4), format, signature, download mode, ...
    if (fileBytes < 4 + 24 || headBytes < 15 || head[0] != 1 || (le32(head) >> 8) != fileBytes - 4) return p;
    p.kind = FwKind::tlvPatch;
    p.mode = head[14];
  }
  return p;
}
// Whether segment `index` (of `bytes` bytes) waits for its acknowledgement: always the last and a short one; the others unless the
// mode skips the vendor event (1, 3).
inline bool segmentWaits(const DownloadPlan &p, unsigned index, unsigned bytes)
{
  if (index + 1 >= p.segments || bytes < kSegmentMax) return true;
  return p.mode != 1 && p.mode != 3;
}

// The NVM file: a type/length word (type in 7:0, length in 31:8); type 4 encloses a second header; type 2 holds the tags, each a 12-byte
// header (id, length, eight reserved bytes) and its data. Tags of interest: 2 the default address, 17 the HCI transport (data[0] bit 7
// in-band sleep, data[1] the baud code), 27 the sleep enables (data[0] bit 0 deep sleep, data[1] bit 0 in-band sleep on this chip).
constexpr uint16_t kTagBdAddr = 2, kTagHci = 17, kTagDeepSleep = 27;
struct NvmInfo {
  bool ok = false;
  const char *why = nullptr;
  unsigned tags = 0;
  bool hci = false, sleep = false, address = false;
  uint8_t hciBefore = 0, hciAfter = 0, baudBefore = 0, baudAfter = 0, sleepBefore[2] = {}, sleepAfter[2] = {};
  size_t addressAt = 0;   // offset of the default address's six bytes in the file (little endian, as Read BD_ADDR returns it)
};
// Patches the tags in place: the speed the host will run at (Linux writes it too), and the sleeps. sleep: as Linux leaves them on this very tablet: the
// controller may sleep, and both sides say on the line when they do (Port::sleeps). The peripheral side has a file of the same form, and without the sleep in that
// one as well the chip never says that it sleeps. Else both are off: the chip then stays awake for as long as it is on, whether
// or not anybody has anything to say; what arrives of an in-band sleep all the same is answered. Bounds as Linux's qca_tlv_check_data.
inline NvmInfo patchNvm(uint8_t *f, size_t n, uint8_t baud, bool sleep = false)
{
  NvmInfo r;
  auto refuse = [&r](const char *why) {
    r.why = why;
    return r;
  };
  if (n < 4) return refuse("shorter than its header");
  size_t at = 0;
  uint32_t typeLen = le32(f);
  if ((typeLen & 0xffu) == 4) {
    if (n < 8) return refuse("an enclosing header without a second one");
    if ((typeLen >> 8) != n - 4) return refuse("the enclosing length does not match the file");
    at = 4;
    typeLen = le32(f + 4);
  }
  if ((typeLen & 0xffu) != 2) return refuse("not a tag list (type is not 2)");
  const size_t length = typeLen >> 8, data = at + 4;
  if (!length) return refuse("empty tag list");
  if (n < data + length) return refuse("the tag list is longer than the file");
  size_t idx = 0;
  for (; idx + 12 <= length;) {
    uint8_t *t = f + data + idx;
    const uint16_t id = le16(t), tagLen = le16(t + 2);
    if (length < idx + 12 + tagLen) return refuse("a tag runs past the list");
    uint8_t *d = t + 12;
    ++r.tags;
    if (id == kTagBdAddr) {
      if (tagLen != 6) return refuse("the address tag is not six bytes");
      r.address = true;
      r.addressAt = size_t(d - f);
    } else if (id == kTagHci) {
      if (tagLen < 3) return refuse("the HCI tag is shorter than three bytes");
      r.hci = true;
      r.hciBefore = d[0];
      r.baudBefore = d[1];
      d[0] = uint8_t(sleep ? d[0] | 0x80u : d[0] & ~0x80u);
      d[1] = baud;
      r.hciAfter = d[0];
      r.baudAfter = d[1];
    } else if (id == kTagDeepSleep) {
      if (tagLen < 2) return refuse("the sleep tag is shorter than two bytes");
      r.sleep = true;
      for (unsigned i = 0; i < 2; ++i) {
        r.sleepBefore[i] = d[i];
        if (!sleep) d[i] = uint8_t(d[i] & ~0x01u);
        else if (!i) d[i] = uint8_t(d[i] | 0x01u);   // the second as the file has it, and it has it on
        r.sleepAfter[i] = d[i];
      }
    }
    idx += 12 + tagLen;
  }
  if (idx != length) return refuse("truncated tag header");
  r.ok = true;
  return r;
}

// ------------------------------------------------------------------------------------------------------ the set-up sequence
// Four routes to a running controller. Each starts from a fresh BT_EN pulse at 115200; the owner tries the next one when one fails.
//   mainline     what Linux does on this very tablet: 3.2 Mbit/s by the peripheral speed frame, the ELF rampatch after the patch
//                configuration command
//   tlv          the same speed, the TLV rampatch, no configuration command (UniXNU-iceland, same chip, same macOS)
//   peripheral   8 Mbit/s and the vendor's whole peripheral-side sequence, as this tablet's Android: patch and NVM of the peripheral side,
//                TME-L, activation of the Bluetooth core, then the ELF rampatch
//   slow         115200 all the way, TLV rampatch (UniXNU-wuji, same SoC): about 30 s, the last resort
// After the rampatch all go the same way: 10 ms; the board id; the NVM (patched) of that board; SoC logging off; HCI_Reset; the build
// information; the address (Read BD_ADDR against the NVM's default, then the unit's own, read back); HCI_Reset again; Read Local Version
// and the address once more (it must survive the reset; written again once if it did not).
enum class Route : uint8_t { mainline = 0, tlv, peripheral, slow };
inline const char *routeName(Route r)
{
  switch (r) {
  case Route::mainline: return "3.2 Mbit/s, ELF patch (as Linux)";
  case Route::tlv: return "3.2 Mbit/s, TLV patch";
  case Route::peripheral: return "8 Mbit/s, peripheral side first";
  default: return "115200, TLV patch (slow)";
  }
}
struct SetupIo {
  void *ctx = nullptr;
  int (*send)(void *ctx, const uint8_t *bytes, size_t n) = nullptr;            // into the engine, whole; 0 or negative
  int (*drain)(void *ctx, unsigned timeoutMs) = nullptr;                       // every byte sent has left the line; 0 or negative
  int (*event)(void *ctx, uint8_t *ev, size_t cap, unsigned timeoutMs) = nullptr;   // the next HCI event: its length, 0 timeout, <0 fault
  int (*periEvent)(void *ctx, uint8_t *ev, size_t cap, unsigned timeoutMs) = nullptr;   // the next peripheral-side packet, the same way
  int (*wake)(void *ctx, unsigned timeoutMs) = nullptr;                        // in-band wake: 0 acknowledged, 1 not in time, <0 fault
  int (*hostBaud)(void *ctx, uint32_t baud) = nullptr;                         // also forgets what was received at the old speed
  int (*hostFlow)(void *ctx, bool on) = nullptr;                               // on: CTS honoured, RFR automatic; off: RFR deasserted
  void (*idle)(void *ctx, unsigned ms) = nullptr;                              // waits; in-band wakes are answered meanwhile
  int (*fwSize)(void *ctx, const char *name, uint32_t *bytes) = nullptr;       // 0, or negative when the file is not there
  int (*fwRead)(void *ctx, const char *name, uint32_t offset, uint8_t *to, uint32_t n) = nullptr;
  void (*step)(void *ctx, int step, const char *what) = nullptr;
};
struct SetupOptions {
  Route route = Route::mainline;
  int nvmId = -1;                       // -1: the board id the chip reports; else this id's file (0: the plain .bin)
  const uint8_t *address = nullptr;     // the unit's public address, display order; never logged
  bool sleep = false;                   // the controller may sleep (patchNvm)
  unsigned queryMs = 1000, queryTries = 3, segmentMs = 3000, finalSegmentMs = 10000;
};
enum SetupStep : int {
  kStepVersion = 401, kStepPeriBaud = 402, kStepBaud = 403, kStepPeriSide = 404, kStepRampatch = 405, kStepBoardId = 406, kStepNvm = 407,
  kStepLogging = 408, kStepReset = 409, kStepBuildInfo = 410, kStepAddress = 411, kStepReset2 = 412, kStepLocalVersion = 413,
};
enum SetupError : int {
  kSetupOk = 0, kSetupArgument = -2, kSetupTransport = -3, kSetupTimeout = -4, kSetupBadReply = -5,
  kSetupStatus = -6, kSetupHardwareError = -7, kSetupNoFile = -8, kSetupBadFile = -9, kSetupBaud = -10,
};
inline const char *setupErrorName(int e)
{
  switch (e) {
  case kSetupOk: return "none";
  case kSetupArgument: return "bad arguments";
  case kSetupTransport: return "the UART failed";
  case kSetupTimeout: return "no reply within the timeout";
  case kSetupBadReply: return "a reply of the wrong shape";
  case kSetupStatus: return "a command failed (status)";
  case kSetupHardwareError: return "the controller reported a hardware error";
  case kSetupNoFile: return "a firmware file is missing";
  case kSetupBadFile: return "a firmware file is not usable";
  case kSetupBaud: return "the controller does not answer at the new speed";
  default: return "?";
  }
}
struct SetupResult {
  int step = 0, error = 0;
  QcaVersion version;
  uint32_t baud = 115200;
  uint16_t boardId = 0;
  bool boardIdRead = false, nvmFallback = false, rampatchOther = false;
  char rampatch[24] = {}, nvm[24] = {}, build[64] = {};
  DownloadPlan rampatchPlan, nvmPlan;
  unsigned acks = 0, unmatched = 0, repeats = 0;
  int patchConfig = 1;                // the patch configuration command: 0 accepted, a SetupError, or 1 when not sent
  NvmInfo nvmInfo, periNvm;           // periNvm: the peripheral route only
  LocalVersion local;
  bool addressRead = false, addressIsNvmDefault = false, addressSet = false, addressKept = false, addressRewritten = false;
  uint16_t lastOpcode = 0;
  uint8_t lastStatus = 0, hardwareError = 0;
  // The peripheral route: the status of version, speed, arbitration, reset, TME-L selection, TME-L version, activation (0xff: not
  // reached) and the notifications seen (bit 1 peripheral side ready, 2 TME-L ready, 3 Bluetooth core active).
  uint8_t peri[7] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, periNotes = 0;
  const char *periFile = "";
};

namespace detail {
struct Setup {
  const SetupIo &io;
  const SetupOptions &o;
  SetupResult &r;
  uint8_t ev[260];
  uint8_t frame[4 + 255];

  int sendFrame(size_t n)
  {
    if (!n) return kSetupArgument;
    return io.send(io.ctx, frame, n) ? kSetupTransport : kSetupOk;
  }
  // Waits for the Command Complete of `opcode`; other events are counted and passed over (the vendor event after the last segment, the
  // firmware's log), a hardware error or a failing Command Status ends the wait.
  int waitFor(uint16_t opcode, CommandComplete &cc, unsigned timeoutMs)
  {
    r.lastOpcode = opcode;
    for (unsigned tries = 0; tries < 256; ++tries) {
      const int n = io.event(io.ctx, ev, sizeof ev, timeoutMs);
      if (n < 0) return kSetupTransport;
      if (n == 0) return kSetupTimeout;
      if (ev[0] == kEvHardwareError && n >= 3) {
        r.hardwareError = ev[2];
        return kSetupHardwareError;
      }
      CommandStatus cs;
      if (parseCommandStatus(ev, size_t(n), cs) && cs.opcode == opcode && cs.status) {
        r.lastStatus = cs.status;
        return kSetupStatus;
      }
      if (parseCommandComplete(ev, size_t(n), cc) && cc.opcode == opcode) return kSetupOk;
      ++r.unmatched;
    }
    return kSetupTimeout;
  }
  // A command that may be sent again when no answer comes: `frame` holds it, `n` its length. In-band wake between the tries.
  int query(size_t n, uint16_t opcode, CommandComplete &cc, unsigned tries = 0)
  {
    int e = kSetupTimeout;
    for (unsigned t = 0; t < (tries ? tries : o.queryTries) && e == kSetupTimeout; ++t) {
      if (t) {
        ++r.repeats;
        if (io.wake(io.ctx, 50) < 0) return kSetupTransport;
      }
      e = sendFrame(n);
      if (!e) e = waitFor(opcode, cc, o.queryMs);
    }
    return e;
  }
  void announce(int step, const char *what)
  {
    r.step = step;
    if (io.step) io.step(io.ctx, step, what);
  }
  int fail(int step, int error)
  {
    r.step = -step;
    r.error = error;
    return error;
  }
  int download(const char *name, uint32_t bytes, const DownloadPlan &plan, const uint8_t *buffer)
  {
    uint8_t seg[kSegmentMax];
    for (unsigned i = 0; i < plan.segments; ++i) {
      const uint32_t off = i * kSegmentMax, len = bytes - off < kSegmentMax ? bytes - off : kSegmentMax;
      const uint8_t *src = seg;
      if (buffer) src = buffer + off;
      else if (io.fwRead(io.ctx, name, off, seg, len)) return kSetupBadFile;
      int e = sendFrame(cmdSegment(frame, sizeof frame, src, len));
      if (e) return e;
      if (!segmentWaits(plan, i, len)) continue;
      CommandComplete cc;
      e = waitFor(kOpEdl, cc, i + 1 == plan.segments ? o.finalSegmentMs : o.segmentMs);
      if (e) return e;
      if (!segmentAck(cc)) {
        r.lastStatus = cc.retLen ? cc.ret[0] : 0xff;
        return kSetupBadReply;
      }
      ++r.acks;
    }
    return kSetupOk;
  }
  int readVersion(QcaVersion &v)
  {
    CommandComplete cc;
    const int e = query(cmdEdl(frame, sizeof frame, kEdlVersion), kOpEdl, cc);
    if (e) return e;
    return parseVersion(cc, v) ? kSetupOk : kSetupBadReply;
  }
};

// The peripheral side: packets 31 00 | opcode (fff0 patch/NVM, fff1 general) | length | sub-command ..., answered by packets 34 whose
// header names ff00 and a length. A request's reply carries 01, the opcode, a status, the sub-command (and for fff0 the subsystem: 0 the
// peripheral side itself, 3 TME-L); notifications start with 03 or 02.
struct PeriSide {
  Setup &s;
  uint8_t *scratch;
  size_t scratchCap;
  uint8_t pkt[260] = {};
  bool supported = false;

  void recordNotify(int n)
  {
    if (n < 7 || pkt[0] != 0 || pkt[1] != 0xff || pkt[3] != 0xf0) return;
    if (pkt[4] == 3 && pkt[5] == 0 && pkt[6] == 0) s.r.periNotes |= 1u << 1;
    if (pkt[4] == 3 && pkt[5] == 0 && pkt[6] == 3) s.r.periNotes |= 1u << 2;
    if (pkt[4] == 2 && pkt[5] == 1 && pkt[6] == 1) s.r.periNotes |= 1u << 3;
  }
  void forget(unsigned kind) { s.r.periNotes = uint8_t(s.r.periNotes & ~(1u << kind)); }

  int request(const uint8_t *cmd, size_t len, uint32_t newBaud, bool waitReply, uint8_t &statusOut)
  {
    statusOut = 0xff;
    const uint16_t expOp = le16(cmd + 2);
    const uint8_t expSub = cmd[5];
    const uint8_t expSsid = len > 6 ? cmd[6] : 0;
    if (newBaud && s.io.hostFlow(s.io.ctx, false)) return kSetupTransport;
    if (s.io.send(s.io.ctx, cmd, len)) {
      if (newBaud) s.io.hostFlow(s.io.ctx, true);
      return kSetupTransport;
    }
    if (newBaud) {
      int e = s.io.drain(s.io.ctx, 100);
      if (!e) {
        s.io.idle(s.io.ctx, 20);
        e = s.io.hostBaud(s.io.ctx, newBaud);
      }
      if (s.io.hostFlow(s.io.ctx, true) || e) return kSetupTransport;
      s.r.baud = newBaud;
    }
    if (!waitReply) return kSetupOk;
    for (unsigned tries = 0; tries < 512; ++tries) {
      const int n = s.io.periEvent(s.io.ctx, pkt, sizeof pkt, s.o.segmentMs);
      if (n < 0) return kSetupTransport;
      if (n == 0) return kSetupTimeout;
      if (n < 7 || pkt[0] != 0 || pkt[1] != 0xff || pkt[3] != 0xf0) continue;
      recordNotify(n);
      if (expOp == 0xfff1u && expSub == 0 && n >= 9 && pkt[4] == 0 && le16(pkt + 7) == 0xfff1u) {
        statusOut = pkt[5];
        return kSetupOk;
      }
      if (n < 10 || pkt[4] != 1 || le16(pkt + 6) != expOp || pkt[9] != expSub) continue;
      if (expOp == 0xfff0u) {
        if (n < 11 || pkt[10] != expSsid) continue;
        if (expSub == 5)
          supported = pkt[8] == 0 && n >= 24 && le32(pkt + 11) == 0x21u && le16(pkt + 17) == 0x200u && le32(pkt + 19) == 0x40210200u;
      }
      statusOut = pkt[8];
      return kSetupOk;
    }
    return kSetupTimeout;
  }

  int waitNotify(unsigned kind)
  {
    const uint8_t bit = uint8_t(1u << kind);
    for (unsigned tries = 0; tries < 512 && !(s.r.periNotes & bit); ++tries) {
      const int n = s.io.periEvent(s.io.ctx, pkt, sizeof pkt, s.o.segmentMs);
      if (n < 0) return kSetupTransport;
      if (n == 0) return kSetupTimeout;
      recordNotify(n);
    }
    return s.r.periNotes & bit ? kSetupOk : kSetupTimeout;
  }

  enum File : unsigned { kPatch = 0, kNvm, kTme };
  int downloadFile(const char *name, File kind)
  {
    s.r.periFile = name;
    uint32_t size = 0;
    if (s.io.fwSize(s.io.ctx, name, &size)) return kSetupNoFile;
    if (size < 24 || size > 131072) return kSetupBadFile;   // this tablet's tmel_peach_20.elf is 68952 bytes
    uint8_t head[24] = {};
    if (s.io.fwRead(s.io.ctx, name, 0, head, sizeof head)) return kSetupBadFile;
    if (kind == kNvm ? head[0] != 2 || (le32(head) >> 8) != size - 4 : !isElf(head, sizeof head) || head[4] != 1 || head[5] != 1) return kSetupBadFile;
    if (kind == kNvm) {
      if (size > scratchCap || s.io.fwRead(s.io.ctx, name, 0, scratch, size)) return kSetupBadFile;
      // This side owns the line, so it is the one that says on it when the chip sleeps, and its file comes with that off (Lenovo's: 15, Android sends 95).
      s.r.periNvm = patchNvm(scratch, size, uint8_t(baudCode(8000000)), s.o.sleep);
      if (!s.r.periNvm.ok) return kSetupBadFile;
    }
    uint8_t cmd[kSegmentMax + 8] = {kH4PeriCommand, 0x00, 0xf0, 0xff, 0x00, 0x06, uint8_t(kind == kTme ? 3 : 0), 0x00};
    for (uint32_t off = 0; off < size;) {
      const uint32_t len = size - off > kSegmentMax ? kSegmentMax : size - off;
      cmd[4] = uint8_t(len + 3);
      cmd[7] = uint8_t(len);
      if (kind == kNvm) {
        for (uint32_t i = 0; i < len; ++i) cmd[8 + i] = scratch[off + i];
      } else if (s.io.fwRead(s.io.ctx, name, off, cmd + 8, len)) {
        return kSetupBadFile;
      }
      const bool wait = kind == kNvm || off + len == size;
      uint8_t st = 0;
      const int rc = request(cmd, len + 8, 0, wait, st);
      if (rc) return rc;
      if (wait && st != 0) {
        s.r.lastStatus = st;
        return kSetupStatus;
      }
      off += len;
    }
    return kSetupOk;
  }

  int run()
  {
    static constexpr uint8_t kCmdVersion[] = {0x31, 0x00, 0xf0, 0xff, 0x02, 0x05, 0x00};
    static constexpr uint8_t kCmdBaud8M[] = {0x31, 0x00, 0xf1, 0xff, 0x02, 0x02, 0x15};
    static constexpr uint8_t kCmdArbitrate[] = {0x31, 0x00, 0xf0, 0xff, 0x03, 0x08, 0x00, 0x00};
    static constexpr uint8_t kCmdReset[] = {0x31, 0x00, 0xf1, 0xff, 0x01, 0x03};
    static constexpr uint8_t kCmdTme[] = {0x31, 0x00, 0xf0, 0xff, 0x03, 0x08, 0x03, 0x00};
    static constexpr uint8_t kCmdTmeVersion[] = {0x31, 0x00, 0xf0, 0xff, 0x02, 0x05, 0x03};
    static constexpr uint8_t kCmdActivate[] = {0x31, 0x00, 0xf1, 0xff, 0x03, 0x00, 0x01, 0x01};
    static constexpr uint8_t kPatched = 0x17;
    uint8_t *st = s.r.peri;
    const auto bad = [&](uint8_t status, int error) {
      s.r.lastStatus = status;
      return error;
    };

    s.announce(kStepPeriSide, "peripheral side: in-band wake, its version, then 8 Mbit/s");
    if (s.io.wake(s.io.ctx, 150) < 0) return kSetupTransport;
    supported = false;
    int rc = request(kCmdVersion, sizeof kCmdVersion, 0, true, st[0]);
    if (rc) return rc;
    if (st[0] != 0 || !supported) return bad(st[0], kSetupBadReply);
    rc = request(kCmdBaud8M, sizeof kCmdBaud8M, 8000000u, true, st[1]);
    if (rc) return rc == kSetupTimeout ? kSetupBaud : rc;
    if (st[1] != 1) return bad(st[1], kSetupBaud);

    s.announce(kStepPeriSide, "peripheral side: arbitration, its patch and NVM, its reset");
    rc = request(kCmdArbitrate, sizeof kCmdArbitrate, 0, true, st[2]);
    if (rc) return rc;
    if (st[2] == 0) {
      forget(1);
      rc = downloadFile("brhperifw20.mbn", kPatch);
      if (rc) return rc;
      rc = downloadFile("brhperinv20.bin", kNvm);
      if (rc) return rc;
      rc = request(kCmdReset, sizeof kCmdReset, 0, true, st[3]);
      if (rc) return rc;
      if (st[3] != 0) return bad(st[3], kSetupStatus);
      rc = waitNotify(1);
      if (rc) return rc;
    } else if (st[2] != kPatched) {
      return bad(st[2], kSetupStatus);
    }

    s.announce(kStepPeriSide, "peripheral side: TME-L selected, its version, tmel_peach_20.elf");
    if (s.io.wake(s.io.ctx, 150) < 0) return kSetupTransport;
    rc = request(kCmdTme, sizeof kCmdTme, 0, true, st[4]);
    if (rc) return rc;
    if (st[4] == 0 || st[4] == kPatched) {
      supported = false;
      rc = request(kCmdTmeVersion, sizeof kCmdTmeVersion, 0, true, st[5]);
      if (rc) return rc;
      if (st[5] != 0 || !supported) return bad(st[5], kSetupBadReply);
      if (st[4] == 0) {
        forget(2);
        rc = downloadFile("tmel_peach_20.elf", kTme);
        if (rc) return rc;
        s.announce(kStepPeriSide, "peripheral side: waiting for TME-L");
        rc = waitNotify(2);
        if (rc) return rc;
      }
    } else if (st[4] != 5 && st[4] != 6) {   // 5, 6: this chip wants no TME-L file
      return bad(st[4], kSetupStatus);
    }

    s.announce(kStepPeriSide, "peripheral side: activating the Bluetooth core");
    forget(3);
    rc = request(kCmdActivate, sizeof kCmdActivate, 0, true, st[6]);
    if (rc) return rc;
    if (st[6] == 0) {
      rc = waitNotify(3);
      if (rc) return rc;
    } else if (st[6] != kPatched) {
      return bad(st[6], kSetupStatus);
    }
    return s.io.wake(s.io.ctx, 150) < 0 ? kSetupTransport : kSetupOk;
  }
};
}  // namespace detail

inline int qcaSetup(const SetupIo &io, const SetupOptions &o, SetupResult &r, uint8_t *nvmBuffer, size_t nvmCap)
{
  if (!io.send || !io.drain || !io.event || !io.periEvent || !io.wake || !io.hostBaud || !io.hostFlow || !io.idle || !io.fwSize || !io.fwRead ||
      !nvmBuffer)
    return r.error = kSetupArgument;
  detail::Setup s{io, o, r, {}, {}};
  CommandComplete cc;
  int e;
  const uint32_t target = o.route == Route::peripheral ? 8000000u : o.route == Route::slow ? 115200u : 3200000u;
  const uint8_t code = uint8_t(baudCode(target));

  if (o.route == Route::peripheral) {
    detail::PeriSide ps{s, nvmBuffer, nvmCap};
    e = ps.run();
    if (e) return s.fail(kStepPeriSide, e);
  }

  s.announce(kStepVersion, o.route == Route::peripheral ? "the controller's version" : "the controller's version at 115200");
  e = s.readVersion(r.version);
  if (e) return s.fail(kStepVersion, e);

  if (o.route == Route::mainline || o.route == Route::tlv) {
    // The peripheral side takes the speed; its answer comes at the new speed and is lost, as in Linux. The Bluetooth core's own command
    // follows at the old speed (Linux and iceland both send it; it does nothing by itself on this ROM).
    s.announce(kStepPeriBaud, "in-band wake, the peripheral side's speed frame (3.2 Mbit/s)");
    if (io.wake(io.ctx, 10) < 0) return s.fail(kStepPeriBaud, kSetupTransport);
    if (s.sendFrame(periBaudFrame(s.frame, sizeof s.frame, code))) return s.fail(kStepPeriBaud, kSetupTransport);
    io.idle(io.ctx, 100);
    s.announce(kStepBaud, "flow control off, the vendor's speed command, the host to 3.2 Mbit/s, flow control on, the version again");
    if (io.hostFlow(io.ctx, false)) return s.fail(kStepBaud, kSetupTransport);
    if (s.sendFrame(cmdSetBaud(s.frame, sizeof s.frame, code)) || io.drain(io.ctx, 100)) {
      io.hostFlow(io.ctx, true);
      return s.fail(kStepBaud, kSetupTransport);
    }
    io.idle(io.ctx, 10);
    e = io.hostBaud(io.ctx, target) ? kSetupTransport : kSetupOk;
    if (io.hostFlow(io.ctx, true) && !e) e = kSetupTransport;
    if (e) return s.fail(kStepBaud, e);
    r.baud = target;
    QcaVersion again;
    e = s.readVersion(again);
    if (e) return s.fail(kStepBaud, e == kSetupTimeout ? int(kSetupBaud) : e);
  }

  // Lenovo's Android gives this chip the signed form (ELF) on the peripheral way, and under Linux the other one was never acknowledged here.
  const bool tlv = o.route == Route::tlv || o.route == Route::slow;
  if (o.route == Route::mainline) {
    s.announce(kStepRampatch, "the patch configuration command");
    r.patchConfig = s.query(cmdPatchConfig(s.frame, sizeof s.frame), kOpEdl, cc, 1);   // Linux ignores its result, so does this
    if (r.patchConfig == kSetupTransport) return s.fail(kStepRampatch, kSetupTransport);
  }
  s.announce(kStepRampatch, "the rampatch, from the tablet's own firmware partition");
  if (!rampatchName(r.rampatch, sizeof r.rampatch, r.version.romCode, tlv)) return s.fail(kStepRampatch, kSetupArgument);
  uint32_t bytes = 0;
  if (io.fwSize(io.ctx, r.rampatch, &bytes)) {
    r.rampatchOther = true;
    if (!rampatchName(r.rampatch, sizeof r.rampatch, r.version.romCode, !tlv) || io.fwSize(io.ctx, r.rampatch, &bytes))
      return s.fail(kStepRampatch, kSetupNoFile);
  }
  {
    uint8_t head[16] = {};
    const uint32_t headBytes = bytes < sizeof head ? bytes : uint32_t(sizeof head);
    if (headBytes && io.fwRead(io.ctx, r.rampatch, 0, head, headBytes)) return s.fail(kStepRampatch, kSetupBadFile);
    r.rampatchPlan = planDownload(head, headBytes, bytes, false);
  }
  if (r.rampatchPlan.kind == FwKind::unknown) return s.fail(kStepRampatch, kSetupBadFile);
  e = s.download(r.rampatch, bytes, r.rampatchPlan, nullptr);
  if (e) return s.fail(kStepRampatch, e);
  io.idle(io.ctx, 10);

  s.announce(kStepBoardId, "the board id");
  e = s.query(cmdEdl(s.frame, sizeof s.frame, kEdlBoardId), kOpEdl, cc);
  r.boardIdRead = !e && parseBoardId(cc, r.boardId);
  if (!r.boardIdRead) r.boardId = 0;

  s.announce(kStepNvm, "the board's NVM, from the firmware partition, patched");
  if (!nvmName(r.nvm, sizeof r.nvm, r.version.romCode, o.nvmId >= 0 ? uint16_t(o.nvmId) : r.boardId)) return s.fail(kStepNvm, kSetupArgument);
  if (io.fwSize(io.ctx, r.nvm, &bytes)) {
    r.nvmFallback = true;
    if (!nvmName(r.nvm, sizeof r.nvm, r.version.romCode, 0) || io.fwSize(io.ctx, r.nvm, &bytes)) return s.fail(kStepNvm, kSetupNoFile);
  }
  if (bytes > nvmCap || !bytes || io.fwRead(io.ctx, r.nvm, 0, nvmBuffer, bytes)) return s.fail(kStepNvm, kSetupBadFile);
  r.nvmInfo = patchNvm(nvmBuffer, bytes, code, o.sleep);
  if (!r.nvmInfo.ok) return s.fail(kStepNvm, kSetupBadFile);
  r.nvmPlan = planDownload(nvmBuffer, bytes, bytes, true);
  e = s.download(r.nvm, bytes, r.nvmPlan, nvmBuffer);
  if (e) return s.fail(kStepNvm, e);

  // A plain command whose only answer is a status.
  const auto statusCommand = [&](size_t n, uint16_t opcode) {
    const int rc = s.query(n, opcode, cc);
    if (rc) return rc;
    r.lastStatus = cc.retLen ? cc.ret[0] : 0xff;
    return r.lastStatus ? int(kSetupStatus) : int(kSetupOk);
  };
  s.announce(kStepLogging, "SoC logging off");
  e = statusCommand(cmdDisableLogging(s.frame, sizeof s.frame), kOpLogging);
  if (e && e != kSetupStatus) return s.fail(kStepLogging, e);

  s.announce(kStepReset, "HCI_Reset");
  e = statusCommand(cmdPlain(s.frame, sizeof s.frame, kOpReset), kOpReset);
  if (e) return s.fail(kStepReset, e);

  s.announce(kStepBuildInfo, "the firmware's build information");
  e = s.query(cmdEdl(s.frame, sizeof s.frame, kEdlBuildInfo), kOpEdl, cc);
  if (e) return s.fail(kStepBuildInfo, e);
  if (!parseBuildInfo(cc, r.build, sizeof r.build)) return s.fail(kStepBuildInfo, kSetupBadReply);

  s.announce(kStepAddress, "the address: the NVM's default or not, then this unit's own (never logged)");
  const auto readAddress = [&](uint8_t out[6]) {
    const int rc = s.query(cmdPlain(s.frame, sizeof s.frame, kOpReadBdAddr), kOpReadBdAddr, cc);
    if (rc) return rc;
    if (cc.retLen != 7 || cc.ret[0]) return int(kSetupBadReply);
    for (unsigned i = 0; i < 6; ++i) out[i] = cc.ret[1 + i];   // least significant first, as the controller sends it
    return int(kSetupOk);
  };
  const auto isOurs = [&](const uint8_t a[6]) {
    bool same = true;
    for (unsigned i = 0; i < 6; ++i) same = same && a[i] == o.address[5 - i];
    return same;
  };
  const auto writeAddress = [&]() {
    int rc = s.query(cmdWriteBdAddr(s.frame, sizeof s.frame, o.address), kOpWriteBdAddr, cc);
    if (rc) return rc;
    if (cc.retLen && cc.ret[0]) {
      r.lastStatus = cc.ret[0];
      return int(kSetupStatus);
    }
    uint8_t now[6];
    rc = readAddress(now);
    if (rc) return rc;
    return isOurs(now) ? int(kSetupOk) : int(kSetupBadReply);
  };
  uint8_t found[6];
  e = readAddress(found);
  if (e) return s.fail(kStepAddress, e);
  r.addressRead = true;
  if (r.nvmInfo.address) {
    bool same = true;
    for (unsigned i = 0; i < 6; ++i) same = same && found[i] == nvmBuffer[r.nvmInfo.addressAt + i];
    r.addressIsNvmDefault = same;
  }
  if (o.address) {
    e = writeAddress();
    if (e) return s.fail(kStepAddress, e);
    r.addressSet = true;
  }

  s.announce(kStepReset2, "HCI_Reset again (as a host stack starts)");
  e = statusCommand(cmdPlain(s.frame, sizeof s.frame, kOpReset), kOpReset);
  if (e) return s.fail(kStepReset2, e);

  s.announce(kStepLocalVersion, "Read Local Version Information; the address after the reset");
  e = s.query(cmdPlain(s.frame, sizeof s.frame, kOpReadLocalVersion), kOpReadLocalVersion, cc);
  if (e) return s.fail(kStepLocalVersion, e);
  if (!parseLocalVersion(cc, r.local)) return s.fail(kStepLocalVersion, kSetupBadReply);
  if (o.address) {
    e = readAddress(found);
    if (e) return s.fail(kStepLocalVersion, e);
    r.addressKept = isOurs(found);
    if (!r.addressKept) {   // the reset dropped it: once more, then it must hold
      r.addressRewritten = true;
      e = writeAddress();
      if (e) return s.fail(kStepLocalVersion, e);
    }
  }
  r.step = kStepLocalVersion;
  r.error = kSetupOk;
  return kSetupOk;
}

}  // namespace baldurbt
