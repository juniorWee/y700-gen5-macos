// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
// Sm8750Video V1: the rails (MXC, MMCX) and the video bus (BCM MM1) by RPMh, from apps DRV-2, under Sm8750Gpu's DRV-2 owner word.
// Portable (host tests in tests/bringup_host.cpp against a cmd-db image and a DRV-2 model).
//
// - cmd-db: the resources by name in a snapshot of the AOP command database (the layout of Linux drivers/soc/qcom/cmd-db.c as
//   Sm8750Gpu's Sm8750Rpmh.c and Sm8750Wifi's WifiSurvey.h read it: a 144-byte header with eight 16-byte slave records, 24-byte
//   entries, aux data from the data area): an ARC's level table (u16 vlvl per hlvl, zero padded) and a BCM's address.
// - corners: the first hlvl whose vlvl reaches the request (Linux rpmhpd_set_performance_state, Sm8750Gpu's Sm8750RpmhArcLevel).
// - one transaction: Sm8750Gpu's Sm8750RpmhWriteActive protocol (Sm8750Rpmh.h, MIT; re-expressed here, nothing linked): the DRV-2
//   lock word taken first (10 us steps, at most 2 s: the owner's drv2Take), DRV-2's version (layout v2 or v3) and TCS/command counts
//   checked, the first idle ACTIVE TCS (CONTROL, CMD_ENABLE and WAIT_FOR_CMPL 0, its IRQ_STATUS bit clear, STATUS 1; one that never
//   completed earlier is never used again), its IRQ_ENABLE bit masked, MSGID/ADDR/DATA per command, WAIT_FOR_CMPL, CMD_ENABLE, AMC
//   mode, every write read back (100 x 1 us); the trigger; completion polled every 1 ms for at most 100 ms (STATUS 1 and every
//   CMD_STATUS issued + completed); the TCS put back (CONTROL, CMD_ENABLE, WAIT_FOR_CMPL 0, IRQ_CLEAR, IRQ_ENABLE as it was). A TCS
//   that does not complete is left triggered with its interrupt masked, as evidence, and marked stuck.
// - the votes this driver holds: MXC at svs and MMCX at max(low_svs, the display's floor)
//   while the core is powered; MXC back to 0 at power-off, MMCX never below the floor (the boot framebuffer's display needs NOM_L1
//   and a DRV-2 vote replaces the DRV's earlier one); MM1 on while powered, off after. Only what changes is sent. These
//   needs go through the shared multimedia-vote helper (Sm8750MmVotes.h): the vote is the maximum of every
//   client's need (Sm8750Camera's level 3 is the other client) with the highest floor any client declares; alone, the same commands.
// The Hw adds to VideoOps.h's: bool drv2Take(uint32_t *waits) (the owner word; false after 2 s), void drv2Give(), and the shared
// votes' words: volatile uint32_t *mmWords(), volatile uint32_t *mmLock().
#pragma once
#include <stdint.h>
#include "Sm8750MmVotes.h"
#include "VideoOps.h"

namespace sm8750video {
namespace rpmh {

// --------------------------------------------------------------------------------------------------------------------- cmd-db
constexpr uint32_t kMagic = 0x0c0330db, kDataOffset = 144, kEntryBytes = 24, kSlaves = 8;
constexpr unsigned kSlaveArc = 3, kSlaveBcm = 5, kMaxLevels = 32;
enum : int { kFound = 0, kNotCmdDb = -1, kNotFound = -2, kCorrupt = -3 };

inline uint32_t le16(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; }
inline uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

struct Entry {
  uint32_t addr = 0, slave = 0, auxOffset = 0, auxLen = 0;
};
// A unique entry of that name (1..8 characters, zero padded) in a slave of that type: its address carries the type in 31:16.
inline int find(const uint8_t *db, uint32_t bytes, const char *name, unsigned slave, Entry *out)
{
  if (!db || bytes < kDataOffset || le32(db + 4) != kMagic) return kNotCmdDb;
  uint8_t key[8] = {};
  unsigned length = 0;
  while (length < 8 && name[length]) {
    key[length] = uint8_t(name[length]);
    ++length;
  }
  if (!length || name[length]) return kNotFound;
  unsigned matches = 0;
  Entry e;
  for (unsigned s = 0; s < kSlaves; ++s) {
    const uint8_t *h = db + 8 + 16 * s;
    const uint32_t id = le16(h), table = kDataOffset + le16(h + 2), data = kDataOffset + le16(h + 4), count = le16(h + 6);
    if (!id || !count) continue;
    if (table > bytes || count > (bytes - table) / kEntryBytes || data > bytes) return kCorrupt;
    for (uint32_t n = 0; n < count; ++n) {
      const uint8_t *p = db + table + kEntryBytes * n;
      bool same = true;
      for (unsigned i = 0; i < 8 && same; ++i) same = p[i] == key[i];
      if (!same) continue;
      const uint32_t addr = le32(p + 16);
      if (!addr) continue;
      ++matches;
      e.slave = id;
      e.addr = addr;
      e.auxLen = le16(p + 20);
      e.auxOffset = data + le16(p + 22);
    }
  }
  if (!matches) return kNotFound;
  *out = e;
  if (matches != 1 || e.slave != slave || (e.addr >> 16) != slave || (e.addr & 3) || e.auxOffset > bytes || e.auxLen > bytes - e.auxOffset)
    return kCorrupt;
  return kFound;
}

struct Arc {
  uint32_t addr = 0;
  uint16_t vlvl[kMaxLevels] = {};
  unsigned count = 0;   // usable levels (up to the zero padding)
};
inline int arc(const uint8_t *db, uint32_t bytes, const char *name, Arc *a, Entry *diag = nullptr)
{
  Entry e;
  const int rc = find(db, bytes, name, kSlaveArc, &e);
  if (diag) *diag = e;
  if (rc) return rc;
  const uint32_t entries = e.auxLen / 2;
  if (!entries) return kCorrupt;
  Arc out;
  out.addr = e.addr;
  const uint32_t scan = entries < kMaxLevels ? entries : kMaxLevels;
  for (uint32_t i = 0; i < scan; ++i) out.vlvl[i] = uint16_t(le16(db + e.auxOffset + 2 * i));
  out.count = 1;
  while (out.count < scan && out.vlvl[out.count]) ++out.count;   // hlvl 0 may be 0 (off); later zeros are padding
  if (out.count < 2) return kCorrupt;                            // a dummy ARC: nothing to vote
  *a = out;
  return kFound;
}
inline int bcm(const uint8_t *db, uint32_t bytes, const char *name, uint32_t *addr, Entry *diag = nullptr)
{
  Entry e;
  const int rc = find(db, bytes, name, kSlaveBcm, &e);
  if (diag) *diag = e;
  if (rc) return rc;
  *addr = e.addr;
  return kFound;
}
// The first hlvl whose vlvl reaches the request; false when every level is lower.
inline bool level(const Arc &a, uint32_t vlvl, uint32_t *hlvl)
{
  for (uint32_t h = 0; h < a.count; ++h)
    if (a.vlvl[h] >= vlvl) {
      *hlvl = h;
      return true;
    }
  return false;
}

// ------------------------------------------------------------------------------------------------------------ one transaction
constexpr uint32_t kRscId = 0x00, kRscConfig = 0x0c, kIrqEnable = kRscTcsBlock, kIrqStatus = kRscTcsBlock + 4, kIrqClear = kRscTcsBlock + 8;
constexpr unsigned kDrvId = 2;   // DRV_PRNT_CHLD_CONFIG: NTCS of DRV n at [6n+5:6n], NCMD [31:27]
constexpr uint32_t kMsgIdWrite = 0x00010108, kCmdComplete = 0x00010100, kAmcEnable = 1u << 16, kAmcTrigger = 1u << 24;
constexpr unsigned kMaxCommands = 4, kReadbackTries = 100, kCompletePolls = 100;
struct Layout {
  uint32_t wait, control, status, enable, msgid, stride;
};
inline Layout layoutFor(uint32_t id)   // Linux rpmh_rsc_reg_offset_ver_2_7 / _ver_3_0
{
  return ((id >> 16) & 0xffu) == 2 ? Layout{0x10, 0x14, 0x18, 0x1c, 0x30, 20} : Layout{0x20, 0x24, 0x28, 0x2c, 0x34, 24};
}
struct Cmd {
  uint32_t addr, data;
};
enum TcsStep : uint8_t { kTcsNone, kTcsLock, kTcsHardware, kTcsSelect, kTcsProgram, kTcsPoll, kTcsCleanup, kTcsDone };
struct TcsResult {
  uint32_t id = 0, config = 0, tcs = ~0u, status = 0, busy = 0, polls = 0, lockWaits = 0, irqEnable = 0;
  uint32_t cmdStatus[kMaxCommands] = {};
  uint32_t badReg = 0, badValue = 0;   // a write that did not read back
  TcsStep step = kTcsNone;
};

template <class O>
bool wrChecked(O &ops, uint32_t reg, uint32_t value, const char *what, TcsResult *r, uint64_t rscBase = kRscDrv2)
{
  ops.wr(rscBase + reg, value, what);
  uint32_t seen = 0;
  for (unsigned i = 0; i < kReadbackTries; ++i) {
    if ((seen = ops.rd(rscBase + reg)) == value) return true;
    ops.hw.delayUs(1);
  }
  r->badReg = reg;
  r->badValue = seen;
  return false;
}
inline bool commandOk(const Cmd &c)
{
  if (!c.addr || (c.addr & 3)) return false;
  switch (c.addr >> 16) {
  case kSlaveArc: return c.data <= 0xff;
  case kSlaveBcm: return !(c.data & 0x90000000u);
  default: return false;
  }
}

// Holding the DRV-2 lock: one request of n commands through an idle ACTIVE TCS. 0, or kErrRpmh with r->step where it stopped.
template <class O>
int transactLocked(O &ops, const Cmd *cmds, unsigned n, uint32_t waitMask, bool stuck[kRscActiveTcs], TcsResult *r,
                   uint64_t rscBase = kRscDrv2)
{
  r->step = kTcsHardware;
  r->id = ops.rd(rscBase + kRscId);
  r->config = ops.rd(rscBase + kRscConfig);
  const uint32_t major = (r->id >> 16) & 0xffu, ntcs = (r->config >> (6 * kDrvId)) & 0x3fu, ncmd = (r->config >> 27) & 0x1fu;
  if ((major != 2 && major != 3) || ntcs < kRscActiveTcs || ntcs > 16 || ncmd < 3 || ncmd > 16 || n > ncmd) return kErrRpmh;
  const Layout l = layoutFor(r->id);
  r->step = kTcsSelect;
  unsigned slot = kRscActiveTcs;
  for (unsigned t = 0; t < kRscActiveTcs && slot == kRscActiveTcs; ++t) {
    const uint32_t b = kRscTcsBlock + t * kRscTcsStride;
    if (stuck[t] || ops.rd(rscBase + b + l.control) || ops.rd(rscBase + b + l.enable) || ops.rd(rscBase + b + l.wait) ||
        (ops.rd(rscBase + kIrqStatus) & (1u << t)) || ops.rd(rscBase + b + l.status) != 1) {
      r->busy |= 1u << t;
      continue;
    }
    slot = t;
  }
  if (slot == kRscActiveTcs) return kErrRpmh;
  r->tcs = slot;
  const uint32_t base = kRscTcsBlock + slot * kRscTcsStride, bit = 1u << slot, all = (1u << n) - 1;
  r->step = kTcsProgram;
  const uint32_t irq = r->irqEnable = ops.rd(rscBase + kIrqEnable);
  bool ok = wrChecked(ops, kIrqEnable, irq & ~bit, "rsc IRQ_ENABLE: this TCS masked", r, rscBase);
  for (unsigned i = 0; ok && i < n; ++i) {
    const uint32_t at = base + l.msgid + i * l.stride;
    ok = wrChecked(ops, at, kMsgIdWrite, "rsc MSGID: write, response required", r, rscBase) &&
         wrChecked(ops, at + 4, cmds[i].addr, "rsc ADDR", r, rscBase) &&
         wrChecked(ops, at + 8, cmds[i].data, "rsc DATA", r, rscBase);
  }
  ok = ok && wrChecked(ops, base + l.wait, waitMask, "rsc WAIT_FOR_CMPL", r, rscBase) &&
       wrChecked(ops, base + l.enable, all, "rsc CMD_ENABLE", r, rscBase) &&
       wrChecked(ops, base + l.control, kAmcEnable, "rsc CONTROL: AMC mode", r, rscBase);
  int rc = ok ? kOk : kErrRpmh;
  if (ok) {
    ops.wr(rscBase + base + l.control, kAmcEnable | kAmcTrigger, "rsc CONTROL: AMC mode + trigger");
    r->step = kTcsPoll;
    rc = kErrRpmh;
    for (unsigned p = 0; p < kCompletePolls; ++p) {
      ops.hw.sleepMs(1);
      r->polls = p + 1;
      r->status = ops.rd(rscBase + base + l.status);
      bool done = r->status == 1;
      for (unsigned i = 0; i < n; ++i) {
        const uint32_t v = ops.rd(rscBase + base + l.msgid + 12 + i * l.stride);
        r->cmdStatus[i] = v;
        done = done && v != 0xffffffffu && (v & kCmdComplete) == kCmdComplete;
      }
      if (done) {
        rc = kOk;
        break;
      }
    }
    if (rc) {   // still the hardware's: left triggered with its interrupt masked, never used again
      stuck[slot] = true;
      return rc;
    }
  }
  r->step = kTcsCleanup;
  if (!wrChecked(ops, base + l.control, kAmcEnable, "rsc CONTROL: trigger off", r, rscBase) ||
      !wrChecked(ops, base + l.control, 0, "rsc CONTROL: AMC mode off", r, rscBase) ||
      !wrChecked(ops, base + l.enable, 0, "rsc CMD_ENABLE: none", r, rscBase) ||
      !wrChecked(ops, base + l.wait, 0, "rsc WAIT_FOR_CMPL: none", r, rscBase))
    return kErrRpmh;
  ops.wr(rscBase + kIrqClear, bit, "rsc IRQ_CLEAR: this TCS");
  const uint32_t now = ops.rd(rscBase + kIrqEnable);
  if (!wrChecked(ops, kIrqEnable, (now & ~bit) | (irq & bit), "rsc IRQ_ENABLE: as it was", r, rscBase)) return kErrRpmh;
  if (rc == kOk) r->step = kTcsDone;
  return rc;
}

// BALDUR: SM8850's RSC (id 00040300, version 4: the registers of version 3) with one request slot of this driver's. The three active
// slots have fixed users in this kernel: 0 the USB rails (once, at the USB driver's start) and, under the same DRV-2 word as here,
// the cameras; 1 the audio DSP's; 2 Wi-Fi, Bluetooth and early the panel. The order of the writes is BaldurWcnPower's and QcomRpmh.c's,
// which this tablet has answered; the RSC's configuration word is not judged and nothing is asked to read back.
template <class O>
int transactSlot(O &ops, const Cmd *cmds, unsigned n, unsigned slot, bool stuck[kRscActiveTcs], TcsResult *r, uint64_t rscBase)
{
  r->step = kTcsHardware;
  r->id = ops.rd(rscBase + kRscId);
  const uint32_t major = (r->id >> 16) & 0xffu;
  if (major < 3 || major > 4) return kErrRpmh;
  const Layout l = layoutFor(r->id);
  const uint32_t base = kRscTcsBlock + slot * kRscTcsStride, bit = 1u << slot, all = (1u << n) - 1;
  r->step = kTcsSelect;
  r->tcs = slot;
  if (stuck[slot]) return kErrRpmh;
  for (unsigned i = 0; !((r->status = ops.rd(rscBase + base + l.status)) & 1u); ++i) {
    if (i == kCompletePolls) {   // somebody's request that never ended: not overwritten
      r->busy = bit;
      return kErrRpmh;
    }
    ops.hw.sleepMs(1);
  }
  r->step = kTcsProgram;
  if ((r->irqEnable = ops.rd(rscBase + kIrqEnable)) & bit) ops.wr(rscBase + kIrqEnable, r->irqEnable & ~bit, "rsc IRQ_ENABLE: this TCS masked");
  ops.wr(rscBase + base + l.control, 0, "rsc CONTROL: off");
  ops.wr(rscBase + kIrqClear, bit, "rsc IRQ_CLEAR: this TCS");
  for (unsigned i = 0; i < n; ++i) {
    const uint32_t at = base + l.msgid + i * l.stride;
    ops.wr(rscBase + at, kMsgIdWrite, "rsc MSGID: write, response required");
    ops.wr(rscBase + at + 4, cmds[i].addr, "rsc ADDR");
    ops.wr(rscBase + at + 8, cmds[i].data, "rsc DATA");
  }
  ops.wr(rscBase + base + l.wait, all, "rsc WAIT_FOR_CMPL");
  ops.wr(rscBase + base + l.enable, all, "rsc CMD_ENABLE");
  ops.wr(rscBase + base + l.control, kAmcEnable, "rsc CONTROL: AMC mode");
  ops.wr(rscBase + base + l.control, kAmcEnable | kAmcTrigger, "rsc CONTROL: AMC mode + trigger");
  r->step = kTcsPoll;
  bool done = false;
  for (unsigned p = 0; p < kCompletePolls && !done; ++p) {
    ops.hw.sleepMs(1);
    r->polls = p + 1;
    r->status = ops.rd(rscBase + base + l.status);
    done = r->status & 1u;
    for (unsigned i = 0; i < n; ++i) {
      const uint32_t v = r->cmdStatus[i] = ops.rd(rscBase + base + l.msgid + 12 + i * l.stride);
      done = done && v != 0xffffffffu && (v & kCmdComplete) == kCmdComplete;
    }
  }
  if (!done) {   // still the hardware's
    stuck[slot] = true;
    return kErrRpmh;
  }
  ops.wr(rscBase + kIrqClear, bit, "rsc IRQ_CLEAR: this TCS");
  ops.wr(rscBase + base + l.control, 0, "rsc CONTROL: off");
  ops.wr(rscBase + base + l.enable, 0, "rsc CMD_ENABLE: none");
  r->step = kTcsDone;
  return kOk;
}

template <class O>
int send(O &ops, const Cmd *cmds, unsigned n, uint32_t waitMask, bool stuck[kRscActiveTcs], TcsResult *r,
         uint64_t rscBase = kRscDrv2)
{
  *r = TcsResult{};
  if (!n || n > kMaxCommands || !waitMask || (waitMask & ~((1u << n) - 1))) return kErrArgument;
  for (unsigned i = 0; i < n; ++i)
    if (!commandOk(cmds[i])) return kErrArgument;
  r->step = kTcsLock;
  if (!ops.hw.drv2Take(&r->lockWaits)) return kErrRpmh;
  const int rc = rscBase == sm8850::kRscDrv2 ? transactSlot(ops, cmds, n, sm8850::kRscSlot, stuck, r, rscBase)
                                             : transactLocked(ops, cmds, n, waitMask, stuck, r, rscBase);
  ops.hw.drv2Give();
  if (rc)
    ops.hw.note("rpmh: FAILED: %u command(s), first %#x = %#x: step %u, rsc id %08x, slot %d status %08x, command status %08x, %u ms", n,
                cmds[0].addr, cmds[0].data, unsigned(r->step), r->id, int(r->tcs), r->status, r->cmdStatus[0], r->polls);
  return rc;
}

// -------------------------------------------------------------------------------------------------------- the video's votes
struct Resources {
  Arc mxc, mmcx;
  uint32_t mm1 = 0;
  int error = kNotCmdDb;
  const char *missing = nullptr;
  uint32_t magic = 0, dbBytes = 0;
  Entry failedEntry;
};
inline Resources resources(const uint8_t *db, uint32_t bytes)
{
  Resources r;
  r.dbBytes = bytes;
  r.magic = (db && bytes >= 8) ? le32(db + 4) : 0u;
  Entry diag;
  int rc = arc(db, bytes, kArcMxc, &r.mxc, &diag);
  if (rc) { r.missing = kArcMxc; r.failedEntry = diag; }
  if (!rc && (rc = arc(db, bytes, kArcMmcx, &r.mmcx, &diag))) { r.missing = kArcMmcx; r.failedEntry = diag; }
  if (!rc && (rc = bcm(db, bytes, kBcmMm1, &r.mm1, &diag))) { r.missing = kBcmMm1; r.failedEntry = diag; }
  if (!rc && (r.mxc.addr == r.mmcx.addr || r.mm1 == r.mxc.addr || r.mm1 == r.mmcx.addr)) {
    rc = kCorrupt;
    r.missing = "distinct addresses";
  }
  r.error = rc;
  return r;
}

// The votes go through the shared multimedia-vote helper (package/include/Sm8750MmVotes.h, Sm8750Gpu's words): the video core is
// one client; Sm8750Camera's level 3 is another; the display's floor is the highest MMCX floor any client declares. With Sm8750Video
// alone the commands are exactly those this file sent before the helper (railsUp: MXC svs and MMCX max(low_svs, floor) in one TCS,
// only what changes; railsDown: MXC 0, MMCX to the floor, only what changes and only for what was sent; bus: MM1 on/off when it
// changes); with another client the maximum of the needs is voted, so the video core's release never drops the camera's need.
// The Hw adds: volatile uint32_t *mmWords() (sm8750_mm_votes), volatile uint32_t *mmLock() (sm8750_mm_votes_owner).
struct Votes {
  uint32_t floorVlvl = kMmcxDisplayFloor;   // MMCX is never voted or lowered below this (sm8750-video-mmcx-floor)
  uint32_t mxcFloorVlvl = 0;                // BALDUR: likewise for MXC, which the display's boot vote covers on this board
  uint64_t rscBase = kRscDrv2;              // DRV-2; SM8850's also selects transactSlot()
  bool mm1On = false;                       // the video core's own MM1 need
  bool stuck[kRscActiveTcs] = {};
  uint32_t requests = 0, unchanged = 0;
  TcsResult last;
  Sm8750MmVotes mm{};                        // this client's view of the shared votes (its counters persist)
};
static_assert(kDrv2Tag == Sm8750MmTagVideo, "the shared votes' video tag is Sm8750Video's DRV-2 tag");
static_assert(kBcmMm1On == SM8750_MM_BCM_ON && kBcmMm1Off == SM8750_MM_BCM_OFF, "MM1's command words");

template <class O>
struct MmContext {
  O *ops;
  const Resources *res;
  Votes *v;
  static uint32_t address(void *c, unsigned r)
  {
    const Resources &x = *static_cast<MmContext *>(c)->res;
    return r == SM8750_MM_MXC ? x.mxc.addr : r == SM8750_MM_MMCX ? x.mmcx.addr : r == SM8750_MM_MM1 ? x.mm1 : 0;
  }
  static int arcLevel(void *c, unsigned r, uint32_t vlvl, uint32_t *hlvl)
  {
    const Resources &x = *static_cast<MmContext *>(c)->res;
    if (r != SM8750_MM_MXC && r != SM8750_MM_MMCX) return -3;
    return level(r == SM8750_MM_MXC ? x.mxc : x.mmcx, vlvl, hlvl) ? 0 : -3;
  }
  static int sendCmds(void *c, const Sm8750MmCmd *cmds, unsigned n)
  {
    MmContext &k = *static_cast<MmContext *>(c);
    Cmd out[SM8750_MM_RESOURCES];
    for (unsigned i = 0; i < n && i < SM8750_MM_RESOURCES; ++i) out[i] = {cmds[i].addr, cmds[i].data};
    ++k.v->requests;
    return send(*k.ops, out, n, (1u << n) - 1, k.v->stuck, &k.v->last, k.v->rscBase) ? -1 : 0;
  }
  static void sleepMs(void *c, uint32_t ms) { static_cast<MmContext *>(c)->ops->hw.sleepMs(ms); }
  static void report(void *c, uint32_t event, uint32_t a, uint32_t b)
  {
    if (event == Sm8750MmLockWaiting || event == Sm8750MmLockBusy || event == Sm8750MmLockLost)
      static_cast<MmContext *>(c)->ops->hw.note("rpmh: the shared multimedia-vote lock %s %#x%s", event == Sm8750MmLockWaiting ? "is held by"
                                                : event == Sm8750MmLockBusy ? "stayed held by" : "was lost to", a,
                                                event == Sm8750MmLockBusy ? ": nothing voted" : "");
    (void)b;
  }
};
// One update of the video client's needs (mask: the resources it changes). 0 or kErrRpmh.
template <class O>
int mmUpdate(O &ops, const Resources &res, Votes &v, uint32_t mask, const uint32_t need[SM8750_MM_RESOURCES])
{
  MmContext<O> ctx{&ops, &res, &v};
  const Sm8750MmVotesOps mmOps = {&ctx, MmContext<O>::address, MmContext<O>::arcLevel, MmContext<O>::sendCmds, MmContext<O>::sleepMs,
                                 MmContext<O>::report};
  v.mm.words = ops.hw.mmWords();
  v.mm.lock = ops.hw.mmLock();
  v.mm.tag = Sm8750MmTagVideo;
  v.mm.client = SM8750_MM_VIDEO;
  v.mm.floor[SM8750_MM_MMCX] = v.floorVlvl;
  v.mm.floor[SM8750_MM_MXC] = v.mxcFloorVlvl;
  v.mm.ops = &mmOps;
  const int rc = sm8750_mm_votes_update(&v.mm, mask, need);
  v.mm.ops = nullptr;
  if (!rc && !v.mm.count) ++v.unchanged;
  return rc ? kErrRpmh : kOk;
}

// The rails for a powered core: MXC to mxcVlvl, MMCX to max(mmcxVlvl, floor), one TCS, only what changes. 0 or kErrRpmh.
template <class O>
int railsLevel(O &ops, const Resources &res, Votes &v, uint32_t mxcVlvl, uint32_t mmcxVlvl)
{
  if (res.error) return kErrRpmh;
  const uint32_t need[SM8750_MM_RESOURCES] = {mxcVlvl, mmcxVlvl, 0};
  const int rc = mmUpdate(ops, res, v, 1u << SM8750_MM_MXC | 1u << SM8750_MM_MMCX, need);
  const Sm8750MmVotes &m = v.mm;
  if (m.count)
    ops.hw.note("rpmh: rails opp: mxc.lvl hlvl %u (vlvl %#x), mmcx.lvl hlvl %u (vlvl %#x, floor %#x; others mxc %#x mmcx %#x): %u "
                "command(s), TCS %d, %s after %u ms",
                m.level[SM8750_MM_MXC], m.vote[SM8750_MM_MXC], m.level[SM8750_MM_MMCX], m.vote[SM8750_MM_MMCX], v.floorVlvl,
                m.others[SM8750_MM_MXC], m.others[SM8750_MM_MMCX], m.count, int(v.last.tcs), rc ? "FAILED" : "completed", v.last.polls);
  else if (rc)
    ops.hw.note("rpmh: rails opp: nothing sent (%s)", m.error == Sm8750MmBusy ? "the shared vote lock stayed held" : "no level or address");
  return rc;
}
// The rails for a powered core: MXC to mxcNeed, MMCX to max(mmcxNeed, floor), one TCS, only what changes. 0 or kErrRpmh.
template <class O>
int railsUp(O &ops, const Resources &res, Votes &v, uint32_t mxcNeed = kMxcNeed, uint32_t mmcxNeed = kMmcxNeed)
{
  if (res.error) return kErrRpmh;
  const uint32_t need[SM8750_MM_RESOURCES] = {mxcNeed, mmcxNeed, 0};
  const int rc = mmUpdate(ops, res, v, 1u << SM8750_MM_MXC | 1u << SM8750_MM_MMCX, need);
  const Sm8750MmVotes &m = v.mm;
  if (m.count)
    ops.hw.note("rpmh: rails up: mxc.lvl hlvl %u (vlvl %#x), mmcx.lvl hlvl %u (vlvl %#x, floor %#x; others mxc %#x mmcx %#x): %u "
                "command(s), TCS %d, %s after %u ms",
                m.level[SM8750_MM_MXC], m.vote[SM8750_MM_MXC], m.level[SM8750_MM_MMCX], m.vote[SM8750_MM_MMCX], v.floorVlvl,
                m.others[SM8750_MM_MXC], m.others[SM8750_MM_MMCX], m.count, int(v.last.tcs), rc ? "FAILED" : "completed", v.last.polls);
  else if (rc)
    ops.hw.note("rpmh: rails up: nothing sent (%s)", m.error == Sm8750MmBusy ? "the shared vote lock stayed held" : "no level or address");
  return rc;
}
// After the power-off: MXC and MMCX to their floors (BALDUR: the display's level; nothing when already there). Only what changes; with
// another client's need (the camera's), its level instead.
template <class O>
int railsDown(O &ops, const Resources &res, Votes &v)
{
  if (res.error) return kErrRpmh;
  const uint32_t need[SM8750_MM_RESOURCES] = {0, 0, 0};
  const int rc = mmUpdate(ops, res, v, 1u << SM8750_MM_MXC | 1u << SM8750_MM_MMCX, need);
  const Sm8750MmVotes &m = v.mm;
  if (m.count)
    ops.hw.note("rpmh: rails down: mxc.lvl hlvl %u (others %#x), mmcx.lvl hlvl %u (vlvl %#x): %u command(s), TCS %d, %s after %u ms",
                m.level[SM8750_MM_MXC], m.others[SM8750_MM_MXC], m.level[SM8750_MM_MMCX], m.vote[SM8750_MM_MMCX], m.count,
                int(v.last.tcs), rc ? "FAILED" : "completed", v.last.polls);
  return rc;
}
// BCM MM1 on (x 0, y 1, commit) or off (commit, valid 0); waited on. Off is sent only when no other client needs it.
template <class O>
int bus(O &ops, const Resources &res, Votes &v, bool on)
{
  if (res.error) return kErrRpmh;
  const uint32_t need[SM8750_MM_RESOURCES] = {0, 0, on ? kBcmMm1On : 0u};
  const int rc = mmUpdate(ops, res, v, 1u << SM8750_MM_MM1, need);
  const Sm8750MmVotes &m = v.mm;
  if (m.count)
    ops.hw.note("rpmh: MM1 %s (%08x): TCS %d, %s after %u ms", on ? "on" : "off", m.level[SM8750_MM_MM1], int(v.last.tcs),
                rc ? "FAILED" : "completed", v.last.polls);
  else if (!rc && !on && m.others[SM8750_MM_MM1])
    ops.hw.note("rpmh: MM1 stays on (another client needs it)");
  if (!rc) v.mm1On = on;
  return rc;
}

}  // namespace rpmh
}  // namespace sm8750video
