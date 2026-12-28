// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hardware video decoding on the Legion Y700 Gen 5 (SM8850, Qualcomm Iris VPU 4.0) for VideoToolbox on macOS 27, native at EL1.
// From Sm8750Video.cpp of UniXNU-xiaomipad8pro with MiaM1ku's SM8850 support; file UPSTREAM says what is whose and what is changed.
// Boot arguments, firmware, the test plan: docs/baldur-video.md. The hardware's numbers and their sources: VideoHw.h.
//   baldur-video=0/absent  nothing at all
//   baldur-video=1  look: GCC's video branches; VIDEO_CC and the core only where clocks and power are already on; the SMMU's entries
//                   for the video streams. Every access is a load.
//   baldur-video=2  the VideoToolbox service; the hardware stays off until a process opens the first decoder, sleeps 1.5 s after
//                   the last picture and leaves no vote behind
//   baldur-video-step=2..5 (with baldur-video=2)  first, once: 2 power on and off, 3 + the firmware, 4 + its handshake, the SMMU
//                   bank, collapse and resume, 5 one built-in H.264 picture with its SHA-256. Each ends powered off. A failure is
//                   logged and the service is not published.
//   baldur-video-fix=1  yzddmr6's corrections of 26 and 27 December 2026 (UPSTREAM, "Corrections"); absent: everything as before them
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOSubMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/libkern.h>
#include <libkern/crypto/sha2.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/vnode.h>
#include <stdarg.h>
#include "BaldurVideoLog.h"
#include "LogLine.h"
extern "C" {
#include "Sm8750Scm.h"
#include "Sm8750MmVotes.h"
// The last stage reached, negative when it failed there (for a reader of the kernel's memory; also in the log).
volatile int32_t baldur_video_stage = 0;
// Upstream's names, for the camera driver too (Sm8750MmVotes.h): who wants how much of MXC, MMCX and the multimedia bus. For RPMh both
// drivers are one voter, so one's "off" would switch the other's off as well.
volatile uint32_t sm8750_rpmh_drv2_owner = 0, sm8750_mm_votes_owner = 0, sm8750_mm_votes[SM8750_MM_WORDS] = {};
// The owner's vpu40_2v.mbn, put in by scripts/build-baldur-video.py when it has the file (length 0 when not).
extern const uint32_t baldur_video_fw_len;
extern const uint8_t baldur_video_fw[];
}
#include "VideoBringup.h"
#include "VideoIrq.h"
#include "VideoEncSession.h"
#include "vt/Sm8750VideoNative.h"
#include "vt/Sm8750VideoVTContract.h"

extern "C" boolean_t pmap_valid_address(uint64_t);
extern "C" unsigned long gPhysBase, gPhysSize;
extern "C" proc_t kernproc;
extern "C" void boot_log_flush_now(void) __attribute__((weak_import));   // the log so far, to flash (BootLog.c); may sleep
// The framework's ArmCpu.cpp; mask works from the primary interrupt too.
extern "C" IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                                      uint32_t *readback, uint64_t *router);
extern "C" IOReturn armcpu_spi_mask(uint32_t intid, bool masked);

namespace sm8750video {
bool managedPage(uint64_t pa) { return pmap_valid_address(pa); }
uint64_t dramEnd() { return gPhysBase + gPhysSize; }
}
using namespace sm8750video;

namespace {

struct Args {
  SocProfile soc = SocProfile::Sm8850;
  uint32_t level = 0;   // of this moment: 1 the survey, 2-5 the steps, 6 VideoToolbox
  uint32_t cc, smmu, carveout, delay, repeat, samples;
  uint32_t cycles, holdMs, idleMs, resumes, unload, stop, mmcxFloor, step, vt, enc;
};
Args gArgs;
}  // namespace
bool baldurvideo::gFix = false;
bool baldurvideo::gRoom = false;
bool baldurvideo::gJump = false;
namespace {
extern "C" int baldur_video_vt_attach(bool publishNow);

// baldur-video-NAME=, or upstream's spelling sm8750-video-NAME=.
uint32_t bootArg(const char *name, uint32_t fallback, uint32_t most = ~0u)
{
  static const char *const prefixes[] = {"baldur-video-", "sm8750-video-"};
  uint32_t v = 0;
  for (const char *prefix : prefixes) {
    char full[48];
    snprintf(full, sizeof full, "%s%s", prefix, name);
    if (PE_parse_boot_argn(full, &v, sizeof v)) return v > most ? most : v;
  }
  return fallback;
}

// GopDisplay's PanelPower.h asks for MXC and MMCX at 384 (turbo) for the picture, once at boot, on the same RSC: a vote of ours
// replaces it, so none goes lower and in practice only MM1 is switched.
constexpr uint32_t kDisplayFloor = 0x180;

void readArgs(uint32_t level)
{
  gArgs.level = level;
  gArgs.step = bootArg("step", 0, 5);
  gArgs.vt = bootArg("vt", 1, 1);
  gArgs.enc = bootArg("enc", 0, 1);
  const uint32_t fix = bootArg("fix", 0, 3);
  baldurvideo::gFix = fix >= 1;
  baldurvideo::gRoom = fix >= 2;
  baldurvideo::gJump = fix >= 3;
  gArgs.cc = bootArg("cc", 1, 1);
  gArgs.smmu = bootArg("smmu", 2, 2);
  gArgs.carveout = bootArg("carveout", 0, 1);
  gArgs.delay = bootArg("delay", 0, 600);
  gArgs.repeat = bootArg("repeat", 0, 3600);
  gArgs.samples = bootArg("samples", 3, 100);
  gArgs.cycles = bootArg("cycles", 1, 1000);
  if (!gArgs.cycles) gArgs.cycles = 1;
  gArgs.holdMs = bootArg("hold-ms", 50, 60000);
  gArgs.idleMs = bootArg("idle-ms", kIdleCollapseMs, 600000);
  if (gArgs.idleMs < 100) gArgs.idleMs = 100;
  gArgs.resumes = bootArg("resumes", 3, 1000);
  gArgs.unload = 1;   // a step never leaves the core's firmware behind
  gArgs.stop = bootArg("stop", 0, kStepDone);
  gArgs.mmcxFloor = bootArg("mmcx-floor", kDisplayFloor, 0x1a0);
  if (gArgs.mmcxFloor < kDisplayFloor) gArgs.mmcxFloor = kDisplayFloor;
}

uint64_t nowUs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000;
}

// ------------------------------------------------------------------------------------------------------------------- the log
// 512 KiB of log is all that comes back from the tablet. The bring-up writes a lot once; after that the talk is held to a line a
// second, and lines that report a failure have a budget of their own.
struct LogBudget {
  volatile uint32_t left, dropped;
  volatile uint64_t refilledUs;
  bool take(uint64_t now)
  {
    uint64_t last = __atomic_load_n(&refilledUs, __ATOMIC_RELAXED);
    if (now - last >= 1000000 && __atomic_compare_exchange_n(&refilledUs, &last, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
      const uint64_t seconds = (now - last) / 1000000;
      if (last && __atomic_load_n(&left, __ATOMIC_RELAXED) < 60) __atomic_fetch_add(&left, uint32_t(seconds > 60 ? 60 : seconds), __ATOMIC_RELAXED);
    }
    uint32_t have = __atomic_load_n(&left, __ATOMIC_RELAXED);
    while (have)
      if (__atomic_compare_exchange_n(&left, &have, have - 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return true;
    __atomic_fetch_add(&dropped, 1u, __ATOMIC_RELAXED);
    return false;
  }
};
LogBudget gTalk = {1100, 0, 0}, gTrouble = {300, 0, 0};

bool trouble(const char *format)
{
  static const char *const words[] = {"FAIL", "fail", "FAULT", "quarantine", "timed out", "timeout", "refused", "first-error stage"};
  for (const char *word : words)
    if (strnstr(format, word, 400)) return true;
  return false;
}
// From the firmware's start to hardware mode nothing may take time: Linux has nothing between the two, and a line of the log costs up to 5 ms while the
// kernel's text is on the panel. In test 44 those 25 ms were there and the tablet stood still in this place. 1: only trouble is told; 2: until the next line.
volatile uint32_t gHurry;

void vnote(const char *fmt, va_list ap)
{
  if (gHurry == 2) gHurry = 0;
  else if (gHurry && !trouble(fmt)) return;
  LogBudget &budget = trouble(fmt) ? gTrouble : gTalk;
  if (!budget.take(nowUs())) return;
  if (const uint32_t n = __atomic_exchange_n(&budget.dropped, 0u, __ATOMIC_RELAXED)) IOLog("BALDUR Video: (%u lines left out)\n", n);
  erhai_log::vlogf("BALDUR Video: ", fmt, ap);
}
void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vnote(fmt, ap);
  va_end(ap);
}

// Each stage is on flash before it starts: when the machine stops, the last line of the log names it. Only the first ones of a boot,
// which take in the steps, the first session, its first sleep and its first resume; later ones wait for the log's own round.
void flushLog()
{
  static volatile uint32_t left = 200;
  if (!&boot_log_flush_now || !left) return;
  __atomic_fetch_sub(&left, 1u, __ATOMIC_RELAXED);   // the callers hold gCoreLock or are the only thread
  boot_log_flush_now();
}
void stage(int32_t value, const char *what)
{
  baldur_video_stage = value;
  if (value == sm8750video::kStepCtrlStatus) return;
  if (value == sm8750video::kStepHwMode) {
    gHurry = 2;
    return;
  }
  gHurry = 0;
  note("%s %d: %s", value < 0 ? "FAILED at stage" : "stage", value < 0 ? -value : value, what);
  flushLog();
  if (value == sm8750video::kStepBoot) gHurry = 1;
}

// Explicit ldr/str, as Sm8750Dpu, Sm8750Audio and Sm8750Wifi do: every store comes from a general register, never wzr (Qualcomm's
// trapped SMMU registers need that). Level 1 calls only load(); store() is reached only from VideoBringup.h (levels 2-4).
inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}
inline void wr32(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]" ::"r"(v), "r"(a) : "memory"); }
inline void dsb() { __asm__ volatile("dsb sy" ::: "memory"); }

// ------------------------------------------------------------------------------------------------ MMIO pages, mapped on demand
// Sm8750Dpu's scheme: a page is mapped (device memory, uncached) the first time one of its words is accessed. The survey touches at
// most 20 pages; levels 2-4 add VIDEO_CC's 0x9000 page, the core's AON page, DRV-2's two TCS pages and, while V3's plan looks for a
// free bank from the top, one page per bank it reads (a page that cannot be mapped reads as all ones: "in use", never taken).
struct Page {
  uint64_t pa;
  IOMemoryMap *map;
  uintptr_t va;
};
constexpr unsigned kMaxPages = 200;
Page gPages[kMaxPages];
unsigned gPageCount, gMapFailures;
uint64_t gLoads, gStores;

uintptr_t pageVa(uint64_t pa)
{
  const uint64_t base = pa & ~0xfffull;
  for (unsigned i = 0; i < gPageCount; ++i)
    if (gPages[i].pa == base) return gPages[i].va;
  if (gPageCount == kMaxPages) return 0;
  IODeviceMemory *m = IODeviceMemory::withRange(base, 0x1000);
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!map) return 0;
  gPages[gPageCount] = {base, map, uintptr_t(map->getVirtualAddress())};
  return gPages[gPageCount++].va;
}

uint32_t load(uint64_t pa)
{
  const uintptr_t va = pageVa(pa);
  if (!va) {
    ++gMapFailures;
    return 0xffffffffu;
  }
  ++gLoads;
  return rd32(va + uintptr_t(pa & 0xfff));
}

void store(uint64_t pa, uint32_t v)
{
  const uintptr_t va = pageVa(pa);
  if (!va) {
    ++gMapFailures;
    return;
  }
  ++gStores;
  wr32(va + uintptr_t(pa & 0xfff), v);
  dsb();
}

void unmapAll()
{
  for (unsigned i = 0; i < gPageCount; ++i) gPages[i].map->release();
  gPageCount = 0;
}

const char *onOff(uint32_t cbcr) { return branchOn(cbcr) ? "on" : "off"; }

// ------------------------------------------------------------------------------------------------------------- the report
void reportGcc(const Clocks &c)
{
  note("gcc: video ahb %08x (%s) xo %08x (%s) axi0 %08x (%s) axi1 %08x (%s)", c.gccAhb, onOff(c.gccAhb), c.gccXo, onOff(c.gccXo),
       c.gccAxi0, onOff(c.gccAxi0), c.gccAxi1, onOff(c.gccAxi1));
}

void reportVideoCc(const Clocks &c)
{
  if (c.soc == SocProfile::Sm8850) {
    const uint64_t pll0 = pllHz(c.pllL, c.pllAlpha), pll1 = pllHz(c.pll1L, c.pll1Alpha),
                   pll2 = pllHz(c.pll2L, c.pll2Alpha), pll3 = pllHz(c.pll3L, c.pll3Alpha);
    const uint64_t core = mvs0Hz(c), ctrl = mvs0cHz(c);
    const Rcg m = rcg(c.mvs0RcgCmd, c.mvs0RcgCfg), mc = rcg(c.mvs0cRcgCmd, c.mvs0cRcgCfg);
    const int opp = oppIndex(core, SocProfile::Sm8850);
    char oppText[32];
    if (opp >= 0) snprintf(oppText, sizeof oppText, "OPP %u MHz", sm8850::kOppMHz[opp]);
    else snprintf(oppText, sizeof oppText, "no OPP");
    note("videocc(sm8850): pll0 %08x (%s) %llu MHz (mvs0c %llu MHz, root %s); pll1 %08x (%s) %llu MHz (mvs0 %llu MHz, %s, root %s); "
         "pll2 %08x %llu MHz; pll3 %08x %llu MHz",
         c.pllMode, pllLocked(c.pllMode) ? "locked" : "unlocked", (unsigned long long)(pll0 / 1000000),
         (unsigned long long)(ctrl / 1000000), mc.rootOff ? "off" : "on",
         c.pll1Mode, pllLocked(c.pll1Mode) ? "locked" : "unlocked", (unsigned long long)(pll1 / 1000000),
         (unsigned long long)(core / 1000000), oppText, m.rootOff ? "off" : "on",
         c.pll2Mode, (unsigned long long)(pll2 / 1000000), c.pll3Mode, (unsigned long long)(pll3 / 1000000));
    note("videocc(sm8850): gdsc mvs0c %08x (%s) mvs0 %08x (%s) vpp0 %08x (%s) vpp1 %08x (%s) mvs0a %08x (%s); "
         "branches mvs0c %08x/%08x mvs0 %08x/%08x(mem %08x) mvs0b %08x vpp0 %08x vpp1 %08x mvs0a %08x ahb %08x xo %08x ts %08x sleep %08x",
         c.mvs0cGdsc, gdscState(c.mvs0cGdsc), c.mvs0Gdsc, gdscState(c.mvs0Gdsc), c.vpp0Gdsc, gdscState(c.vpp0Gdsc),
         c.vpp1Gdsc, gdscState(c.vpp1Gdsc), c.mvs0aGdsc, gdscState(c.mvs0aGdsc),
         c.mvs0c, c.mvs0cFreerun, c.mvs0, c.mvs0Freerun, c.mvs0FreerunMem, c.mvs0b, c.vpp0, c.vpp1, c.mvs0a,
         c.ahb, c.xo, c.tsXo, c.sleep);
    return;
  }
  const uint64_t pll = pllHz(c.pllL, c.pllAlpha), src = mvs0SourceHz(c), core = mvs0Hz(c);
  const Rcg m = rcg(c.mvs0RcgCmd, c.mvs0RcgCfg), a = rcg(c.ahbRcgCmd, c.ahbRcgCfg);
  const int opp = oppIndex(core);
  char oppText[32];
  if (opp >= 0) snprintf(oppText, sizeof oppText, "OPP %u MHz", kOppMHz[opp]);
  else snprintf(oppText, sizeof oppText, "no OPP");
  note("videocc: pll0 mode %08x (%s, %s) opmode %08x state %08x L %u alpha %04x -> %llu MHz%s; mvs0 rcg cmd %08x cfg %08x (root %s, "
       "source %s, divider %u.%u) div %08x -> source %llu MHz, mvs0 %llu MHz (%s); mvs0c div2 %08x; ahb rcg cmd %08x cfg %08x "
       "(root %s, source %u)",
       c.pllMode, pllLocked(c.pllMode) ? "locked" : "not locked", pllRunning(c) ? "running" : "not running", c.pllOpmode, c.pllState,
       c.pllL & 0xffffu, c.pllAlpha & 0xffffu, (unsigned long long)(pll / 1000000),
       (c.pllL & 0xffffu) == kPllConfigL && (c.pllAlpha & 0xffffu) == kPllConfigAlpha ? " (Linux's configuration)" : "",
       c.mvs0RcgCmd, c.mvs0RcgCfg, m.rootOff ? "off" : "on", m.source == 0 ? "xo" : m.source == 1 ? "pll0" : "other",
       m.halfDivider / 2, m.halfDivider & 1u ? 5 : 0, c.mvs0Div, (unsigned long long)(src / 1000000),
       (unsigned long long)(core / 1000000), oppText, c.mvs0cDiv2, c.ahbRcgCmd, c.ahbRcgCfg, a.rootOff ? "off" : "on", a.source);
  note("videocc: gdsc mvs0c %08x (%s) cfg %08x, mvs0 %08x (%s) cfg %08x; branches mvs0c %08x (%s) mvs0c-freerun %08x (%s) mvs0 %08x "
       "(%s) mvs0-freerun %08x (%s, mem %08x) ahb %08x (%s) xo %08x (%s) sleep %08x (%s) shift %08x/%08x",
       c.mvs0cGdsc, gdscState(c.mvs0cGdsc), c.mvs0cGdscCfg, c.mvs0Gdsc, gdscState(c.mvs0Gdsc), c.mvs0GdscCfg, c.mvs0c, onOff(c.mvs0c),
       c.mvs0cFreerun, onOff(c.mvs0cFreerun), c.mvs0, onOff(c.mvs0), c.mvs0Freerun, onOff(c.mvs0Freerun), c.mvs0FreerunMem, c.ahb,
       onOff(c.ahb), c.xo, onOff(c.xo), c.sleep, onOff(c.sleep), c.mvs0cShift, c.mvs0Shift);
}

void reportCore(const Clocks &c, const Core &r)
{
  if (!r.controllerRead) {
    note("core: not read (%s)", c.why);
    return;
  }
  const uint32_t v = r.hwVersion;
  note("core: wrapper version %08x (%u.%u.%u; %s); ctrl init %08x status %08x (init %s, error %u, pc-ready %u, "
       "idle %u); queue table info %08x addr %08x; sfr %08x; uc region %08x + %08x; scia arg3 %08x h2x-int-en %08x x2rpmh %08x "
       "bridge-reset %08x",
       v, (v >> 28) & 7u, (v >> 16) & 0xfffu, v & 0xffffu,
       c.soc == SocProfile::Sm8850 ? "iris vpu4.0" : "venus v6 layout, inferred",
       r.ctrlInit, r.ctrlStatus, (r.ctrlStatus & 1u) ? "done" : "not done",
       ctrlError(r.ctrlStatus), (r.ctrlStatus >> 8) & 1u, (r.ctrlStatus >> 30) & 1u, r.qtblInfo, r.qtblAddr, r.sfrAddr, r.ucAddr,
       r.ucSize, r.sciaArg3, r.h2xIntEn, r.x2rpmh, r.bridgeReset);
  if (c.soc == SocProfile::Sm8850)
    note("core: efuse-monitor %08x (vpp0 %u vpp1 %u apv %u)", r.efuseMonitor,
         unsigned(!(r.efuseMonitor & sm8850::kEfuseDisableVpp0)),
         unsigned(!(r.efuseMonitor & sm8850::kEfuseDisableVpp1)),
         unsigned(!(r.efuseMonitor & sm8850::kEfuseDisableApv)));
  note("core: wrapper intr status %08x mask %08x; lpi debug %08x/%08x cpu-noc %08x/%08x; spare0 %08x; power status %08x (codec %s) "
       "clock config %08x; tz cpu status %08x (%s) axi-clock %08x fifo-reset %08x; aon lpi %08x/%08x sw-reset %08x clk %08x spare "
       "%08x video-ctl lpi %08x/%08x",
       r.intrStatus, r.intrMask, r.dbgLpiCtl, r.dbgLpiStatus, r.cpuNocLpiCtl, r.cpuNocLpiStatus, r.spare0, r.powerStatus,
       (r.powerStatus >> 1) & 1u ? "powered" : "collapsed", r.clockConfig, r.tzCpuStatus, (r.tzCpuStatus & 1u) ? "WFI" : "running",
       r.tzAxiClock, r.tzFifoReset, r.aonLpiCtl, r.aonLpiStatus, r.aonSwReset, r.aonClkCtl, r.aonSpare, r.aonVideoLpiCtl,
       r.aonVideoLpiStatus);
  if (r.codecRead) {
    if (c.soc == SocProfile::Sm8850)
      note("codec: idle status %08x %08x (vpu4 mask 0x7103)", r.idle[0], r.idle[1]);
    else
      note("codec: idle status %08x %08x %08x %08x (bit 22: idle)", r.idle[0], r.idle[1], r.idle[2], r.idle[3]);
  } else {
    note("codec: not read (the codec domain MVS0 is off or unclocked)");
  }
}

void reportSmmu(const SmmuSurvey &m)
{
  note("SMMU scr0 %08x idr0 %08x idr1 %08x: %u stream-match groups (%u free), %u banks (%u in use by valid groups), %u pages, "
       "coherent table walks %s%s%s",
       m.scr0, m.idr0, m.idr1, m.groups, m.freeGroups, m.banks, m.banksReferenced, m.pages, coherentWalks(m) ? "yes" : "no",
       m.error ? ": " : "", m.error ? m.error : "");
  if (m.error) return;
  if (!m.count)
    note("SMMU streams %s: no stream-match entry",
         gArgs.soc == SocProfile::Sm8850 ? "0x1940-0x194f/0x1a20-0x1a21" : "0x1940-0x194f");
  for (unsigned i = 0; i < m.count; ++i) {
    const SmmuEntry &e = m.found[i];
    note("SMMU group %u smr %08x (id %#x mask %#x) s2cr %08x (%s, bank %u) cbar %08x (%s) cba2r %08x", e.group, e.smr, e.smr & 0x7fffu,
         (e.smr >> 16) & 0x7fffu, e.s2cr, s2crType(e.s2cr), e.s2cr & 0xffu, e.bank.cbar, cbarType(e.bank.cbar), e.bank.cba2r);
    if (!e.bank.read) continue;
    const SmmuBank &b = e.bank;
    note("SMMU bank %u: sctlr %08x (translation %s) tcr %08x tcr2 %08x ttbr0 %08x%08x mair0 %08x fsr %08x", e.s2cr & 0xffu, b.sctlr,
         (b.sctlr & 1u) ? "on" : "off", b.tcr, b.tcr2, b.ttbr0hi, b.ttbr0lo, b.mair0, b.fsr);
  }
  if (m.more) note("SMMU: %u more matching groups not listed", m.more);
  note("SMMU route: %s", routeVerdict(m, gArgs.soc));
}

void summarize(const Clocks &c, const Core &r, const SmmuSurvey &m, char *out, size_t size)
{
  const CoreState s = coreState(c, r);
  const uint64_t core = c.ccRead ? mvs0Hz(c) : 0;
  if (c.soc == SocProfile::Sm8850) {
    snprintf(out, size,
             "sm8850 gcc ahb %s axi0 %s axi1 %s; %s; mvs0c %s mvs0 %s; mvs0 %llu MHz; core %s; smmu 1940:%s 1943:%s 1944:%s 1a20:%s free %u",
             onOff(c.gccAhb), onOff(c.gccAxi0), onOff(c.gccAxi1), c.ccRead ? "videocc read" : "videocc not read",
             c.ccRead ? (gdscOn(c.mvs0cGdsc) ? "on" : "off") : "?", c.ccRead ? (gdscOn(c.mvs0Gdsc) ? "on" : "off") : "?",
             (unsigned long long)(core / 1000000), coreStateName(s),
             streamWord(m, sm8850::kStreams[0]), streamWord(m, sm8850::kStreams[1]),
             streamWord(m, sm8850::kStreams[2]), streamWord(m, sm8850::kStreams[3]), m.freeGroups);
    return;
  }
  snprintf(out, size, "gcc ahb %s axi0 %s axi1 %s; %s; mvs0c %s mvs0 %s; pll0 %s %llu MHz; core %s; smmu 0x1940 %s 0x1947 %s free %u",
           onOff(c.gccAhb), onOff(c.gccAxi0), onOff(c.gccAxi1), c.ccRead ? "videocc read" : "videocc not read",
           c.ccRead ? (gdscOn(c.mvs0cGdsc) ? "on" : "off") : "?", c.ccRead ? (gdscOn(c.mvs0Gdsc) ? "on" : "off") : "?",
           c.ccRead ? (pllRunning(c) ? "running" : "off") : "?", (unsigned long long)(core / 1000000), coreStateName(s),
           streamWord(m, kStreamFirst), streamWord(m, kStreamSecond), m.freeGroups);
}

// ------------------------------------------------------------------------------------------------------ the secure world (V2, V3)
// BaldurVideoScm (MIT): one request of this driver at a time. The audio, GPU and CPU idle drivers have their own locks; TrustZone
// answers "busy" when two of them meet, and each of them asks again.
BaldurVideoScm gScm;
IOLock *gScmLock;
bool gScmReady;
uint64_t scmNowUs(void *) { return nowUs(); }
void scmSleepUs(void *, uint32_t us)
{
  if (us >= 1000) IOSleep(us / 1000);
  else IODelay(us);
}
void scmLock(void *) { IOLockLock(gScmLock); }
void scmUnlock(void *) { IOLockUnlock(gScmLock); }
const BaldurVideoScmOps gScmOps = {nullptr, BaldurVideoScmSmcInstruction, scmNowUs, scmSleepUs, scmLock, scmUnlock, nullptr, nullptr};
bool scmReady()
{
  if (gScmReady) return true;
  if (!gScmLock && !(gScmLock = IOLockAlloc())) return false;
  BaldurVideoScmInit(&gScm, &gScmOps);
  gScm.budget_us = 30u * 1000u * 1000u;   // as Sm8750Power: an image's authentication can take longer than the default second
  gScmReady = true;
  return true;
}
// One secure call with a line before it (and a moment for the console) and one after: a call that does not return leaves the first
// line last in the log. Ok means x0 == 0 and, for the calls that return a result, x1[31:0] == 0.
template <typename F>
int secure(const char *what, bool result, F call)
{
  if (!scmReady()) return -1;
  note("smc: %s: calling", what);
  IOSleep(20);
  Sm8750SmcResult r = {};
  const uint64_t t0 = nowUs();
  const BaldurVideoScmStatus status = call(&r);
  const bool ok = status == BaldurVideoScmOk && (!result || uint32_t(r.x1) == 0);
  note("smc: %s: %s (status %d, x0 %lld, x1 %#llx, %u SMCs: %u interrupted, %u wait-queue, %u busy; %llu us)", what, ok ? "ok" : "FAILED",
       int(status), (long long)r.x0, (unsigned long long)r.x1, r.calls, r.interrupted, r.waitq, r.busy,
       (unsigned long long)(nowUs() - t0));
  return ok ? 0 : 1;
}

// ------------------------------------------------------------------------------------------------------------ cache maintenance
void cleanToPoc(const void *start, uint64_t length)
{
  uint64_t ctr;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
  const uintptr_t line = uintptr_t(4) << ((ctr >> 16) & 15);
  for (uintptr_t a = uintptr_t(start) & ~(line - 1); a < uintptr_t(start) + length; a += line) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
  dsb();
}

// ------------------------------------------------------------------------------------------------------------- the kernel's Hw
struct KernelHw {
  // MMIO, time, the log
  uint32_t rd(uint64_t pa) { return load(pa); }
  void wr(uint64_t pa, uint32_t v) { store(pa, v); }
  void delayUs(uint32_t us) { IODelay(us); }
  void sleepMs(uint32_t ms) { IOSleep(ms); }
  uint64_t nowUs() { return ::nowUs(); }
  void note(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
  {
    va_list ap;
    va_start(ap, fmt);
    vnote(fmt, ap);
    va_end(ap);
  }
  void stage(int n, const char *what) { ::stage(n, what); }
  void barrier() { dsb(); }
  void cleanToPoc(const void *p, uint64_t bytes) { ::cleanToPoc(p, bytes); }

  // Who may use this DRV's request slot 0 now: this driver or the cameras'. Released only by its holder.
  bool drv2Take(uint32_t *waits)
  {
    for (*waits = 0; *waits < 2000; ++*waits) {
      uint32_t nobody = 0;
      if (__atomic_compare_exchange_n(&sm8750_rpmh_drv2_owner, &nobody, kDrv2Tag, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return true;
      IOSleep(1);
    }
    ::note("rpmh: FAILED: the way to RPMh stays taken by %#x", sm8750_rpmh_drv2_owner);
    return false;
  }
  void drv2Give()
  {
    uint32_t mine = kDrv2Tag;
    (void)__atomic_compare_exchange_n(&sm8750_rpmh_drv2_owner, &mine, 0u, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
  }
  volatile uint32_t *mmWords() { return sm8750_mm_votes; }
  volatile uint32_t *mmLock() { return &sm8750_mm_votes_owner; }

  // The AOP command database: copied once with aligned 32-bit loads (no-map reserved memory, WC mapping per Linux MEMREMAP_WC).
  uint8_t *db = nullptr;
  uint32_t cmdDbMapMode = 0; // 0=unmapped, 1=WC, 2=inhibit-fallback
  const uint8_t *cmdDb(uint32_t *bytes)
  {
    *bytes = uint32_t(kCmdDbBytes);
    if (db) return db;
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kCmdDbBytes));
    IODeviceMemory *m = copy ? IODeviceMemory::withRange(kCmdDb, kCmdDbBytes) : nullptr;
    IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    uint32_t mode = map ? 1u : 0u;
    if (!map && m) {
      map = m->map(kIOMapAnywhere | kIOMapInhibitCache);
      if (map) mode = 2u;
    }
    if (m) m->release();
    if (!map) {
      if (copy) IOFreeData(copy, kCmdDbBytes);
      ::note("cmd-db: %#llx does not map", (unsigned long long)kCmdDb);
      return nullptr;
    }
    const uintptr_t va = uintptr_t(map->getVirtualAddress());
    for (uint32_t i = 0; i < kCmdDbBytes; i += 4) {
      const uint32_t w = rd32(va + i);
      memcpy(copy + i, &w, 4);
    }
    map->release();
    db = copy;
    cmdDbMapMode = mode;
    return db;
  }

  // The firmware: in the kernel when the build had the file, else from the mounted system. TrustZone checks its signature either way.
  uint8_t *fwBuf = nullptr;
  uint32_t fwSize = 0;
  int fwRead(const uint8_t **bytes, uint64_t *size)
  {
    fwRelease();
    *bytes = nullptr;
    *size = 0;
    if (baldur_video_fw_len) {
      ::note("firmware: vpu40_2v.mbn from the kernel, %u bytes", baldur_video_fw_len);
      *bytes = baldur_video_fw;
      *size = baldur_video_fw_len;
      return 0;
    }
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t file = nullptr;
    const char *path = nullptr;
    int err = ENOENT;
    for (const char *candidate : sm8850::kFirmwareFsPaths)
      if (!(err = vnode_lookup(candidate, 0, &file, ctx))) { path = candidate; break; }
    if (err) {
      ::note("firmware: FAILED: not in this kernel and no %s (errno %d)", sm8850::kFirmwareFsPaths[0], err);
      return err;
    }
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    err = vnode_isreg(file) ? vnode_getattr(file, &va, ctx) : EINVAL;
    if (!err && (!VATTR_IS_SUPPORTED(&va, va_data_size) || !va.va_data_size || va.va_data_size > sm8850::kCarveoutBytes)) err = EINVAL;
    const uint32_t want = err ? 0 : uint32_t(va.va_data_size);
    uint8_t *buf = want ? static_cast<uint8_t *>(IOMallocData(want)) : nullptr;
    if (!err && !buf) err = ENOMEM;
    uint32_t off = 0;
    while (!err && off < want) {
      int resid = int(want - off);
      err = vn_rdwr(UIO_READ, file, reinterpret_cast<caddr_t>(buf + off), int(want - off), off_t(off), UIO_SYSSPACE, 0,
                    vfs_context_ucred(ctx), &resid, kernproc);
      const uint32_t got = want - off - uint32_t(resid);
      if (!err && !got) err = EIO;
      off += err ? 0 : got;
    }
    vnode_put(file);
    if (err) {
      if (buf) IOFreeData(buf, want);
      ::note("firmware: FAILED: %s: errno %d, read %u of %u", path, err, off, want);
      return err;
    }
    fwBuf = buf;
    fwSize = want;
    ::note("firmware: %s, %u bytes", path, want);
    *bytes = buf;
    *size = want;
    return 0;
  }
  void fwRelease()
  {
    if (fwBuf) IOFreeData(fwBuf, fwSize);
    fwBuf = nullptr;
    fwSize = 0;
  }
  void sha256(const uint8_t *p, uint64_t n, uint8_t out[32])
  {
    SHA256_CTX c;
    SHA256_Init(&c);
    SHA256_Update(&c, p, size_t(n));
    SHA256_Final(out, &c);
  }
  IOBufferMemoryDescriptor *meta = nullptr;
  uint8_t *fwMetadata(uint64_t bytes, uint64_t *phys)
  {
    fwMetadataFree();
    meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous),
                                                            bytes, 0x0000000ffffff000ull);
    if (!meta || meta->prepare() != kIOReturnSuccess) {
      if (meta) meta->release();
      meta = nullptr;
      return nullptr;
    }
    *phys = meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    ::note("firmware: metadata %llu bytes at %#llx", (unsigned long long)bytes, (unsigned long long)*phys);
    return static_cast<uint8_t *>(meta->getBytesNoCopy());
  }
  void fwMetadataFree()
  {
    if (!meta) return;
    meta->complete();
    meta->release();
    meta = nullptr;
  }
  IOMemoryMap *carveMap = nullptr;
  volatile uint8_t *carveoutMap(uint64_t pa, uint64_t bytes)
  {
    IODeviceMemory *m = IODeviceMemory::withRange(pa, bytes);
    carveMap = m ? m->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    if (m) m->release();
    return carveMap ? reinterpret_cast<volatile uint8_t *>(carveMap->getVirtualAddress()) : nullptr;
  }
  void carveoutUnmap()
  {
    if (carveMap) carveMap->release();
    carveMap = nullptr;
  }

  // The secure calls (each logged before and after). One thread at a time brings the core up: nothing more to hold.
  void scmHold(bool) {}
  int scmPasInit(uint64_t metaPhys)
  {
    return secure("PAS init_image(9)", true, [&](Sm8750SmcResult *r) { return BaldurVideoScmPasInitImage(&gScm, kPasId, metaPhys, r); });
  }
  int scmPasMemSetup(uint64_t pa, uint64_t bytes)
  {
    return secure("PAS mem_setup(9)", true, [&](Sm8750SmcResult *r) { return BaldurVideoScmPasMemSetup(&gScm, kPasId, pa, bytes, r); });
  }
  int scmPasAuth()
  {
    return secure("PAS auth_and_reset(9)", true, [&](Sm8750SmcResult *r) { return BaldurVideoScmPasAuthAndReset(&gScm, kPasId, r); });
  }
  int scmMpVideoVar(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
  {
    const uint64_t args[4] = {a, b, c, d};
    return secure("MP_VIDEO_VAR (0x42000c08)", true, [&](Sm8750SmcResult *r) {
      return BaldurVideoScmCall(&gScm, kScmMpVideoVar, SM8750_SCM_ARGS(kScmMpVideoVarArgs, 0, 0, 0, 0), args, r);
    });
  }
  int scmPasShutdown()
  {
    const uint64_t args[4] = {kPasId, 0, 0, 0};
    return secure("PAS shutdown(9)", true, [&](Sm8750SmcResult *r) {
      return BaldurVideoScmCall(&gScm, SM8750_SCM_FID(0, BaldurVideoScmSvcPil, kScmPilShutdownCmd), SM8750_SCM_ARGS(1, 0, 0, 0, 0), args, r);
    });
  }
  int scmRemoteState(uint32_t state)
  {
    return secure(state ? "SET_REMOTE_STATE(1, 0)" : "SET_REMOTE_STATE(0, 0)", true,
                  [&](Sm8750SmcResult *r) { return BaldurVideoScmPasSetRemoteState(&gScm, state, 0, r); });
  }

  // Prepared XNU owners; coherent SMMU bank shares cacheable Normal WB-RWA ISH views directly.
  IOBufferMemoryDescriptor *ucMem = nullptr, *tableMem = nullptr;
  bool ucPrepared = false, tablePrepared = false;
  // One session's arena and its pages' physical addresses.
  struct ArenaOwner {
    IOBufferMemoryDescriptor *arenaMem = nullptr;
    uint64_t *pagesBuf = nullptr;
    uint64_t pagesBytes = 0;
    bool arenaPrepared = false;
  };
  void dmaOwners(const char *stage)
  {
    ::note("V9h boot reservation owners %s UC %u tables %u prepared %u/%u coherent 1", stage, unsigned(ucMem != nullptr),
           unsigned(tableMem != nullptr), unsigned(ucPrepared), unsigned(tablePrepared));
  }
  uint32_t tableAllocatedBytes = 0;
  bool dmaAllocCore(Dma &d)
  {
    if (ucMem || tableMem || d.uc || d.tables) return false;
    const uint64_t bytes = (uint64_t(kUcBytes) + 4096 + 0x3fff) & ~0x3fffull;
    const unsigned tablePages = d.session ? vsmmu::kMaxSessionTablePages : vsmmu::kTablePages;
    const uint64_t tableBytes = (tablePages * 4096ull + 16383) & ~16383ull;
    ucMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut), bytes, 0x0000000ffffff000ull);
    tableMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), tableBytes, 0x0000000fffffc000ull);
    if (!ucMem || !tableMem) {
      ::note("core DMA allocation refused UC %u tables %u", unsigned(ucMem != nullptr), unsigned(tableMem != nullptr));
      dmaFree(d);
      return false;
    }
    ucPrepared = ucMem->prepare() == kIOReturnSuccess;
    tablePrepared = tableMem->prepare() == kIOReturnSuccess;
    if (!ucPrepared || !tablePrepared) {
      dmaFree(d);
      return false;
    }
    uint8_t *cached = static_cast<uint8_t *>(ucMem->getBytesNoCopy());
    d.tables = static_cast<uint64_t *>(tableMem->getBytesNoCopy());
    IOByteCount tableSegment = 0;
    d.tablesPa = tableMem->getPhysicalSegment(0, &tableSegment, kIOMemoryMapperNone);
    bool ok = cached && d.tables && d.tablesPa && tableSegment >= tableBytes;
    if (ok) {
      bzero(cached, bytes);
      bzero(d.tables, tableBytes);
      for (unsigned i = 0; ok && i < vsmmu::kUcPages; ++i) {
        IOByteCount segment = 0;
        d.pages[i] = ucMem->getPhysicalSegment(4096ull * i, &segment, kIOMemoryMapperNone);
        ok = segment >= 4096 && (d.pages[i] & 4095) == 0 && managedPage(d.pages[i]);
      }
      d.scratch = ucMem->getPhysicalSegment(kUcBytes, nullptr, kIOMemoryMapperNone);
      ok = ok && (d.scratch & 4095) == 0 && managedPage(d.scratch);
      for (unsigned i = 0; ok && i < tableBytes / 4096; ++i)
        ok = ((d.tablesPa + 4096ull * i) & 4095) == 0 && managedPage(d.tablesPa + 4096ull * i);
    }
    d.uc = ok ? reinterpret_cast<volatile uint32_t *>(cached) : nullptr;
    if (!ok) {
      dmaFree(d);
      return false;
    }
    tableAllocatedBytes = uint32_t(tableBytes);
    dsb();
    ::note("dma: core UC %u bytes (%u pages, first %#llx), table %#llx (%llu pages)",
           kUcBytes, vsmmu::kUcPages, (unsigned long long)d.pages[0],
           (unsigned long long)d.tablesPa, (unsigned long long)(tableBytes / 4096));
    return true;
  }
  bool dmaAlloc(Dma &d) { return dmaAllocCore(d); }
  bool dmaAllocArena(const Dma &d, Arena &a, uint32_t arenaBytes)
  {
    if (a.owner || a.cpu || !arenaBytes || (arenaBytes & 4095u) || !d.uc || !d.tablesPa) return false;
    auto *o = new ArenaOwner;
    if (!o) return false;
    a.owner = o;
    static constexpr uint64_t arenaPhysicalMask = 0x0000000ffffff000ull;
    const unsigned arenaPages = arenaBytes / 4096;
    const uint64_t pagesBytes = uint64_t(arenaPages) * sizeof(uint64_t);
    o->pagesBuf = static_cast<uint64_t *>(IOMalloc(pagesBytes));
    o->pagesBytes = o->pagesBuf ? pagesBytes : 0;
    o->arenaMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut), arenaBytes, arenaPhysicalMask);
    if (!o->pagesBuf || !o->arenaMem) {
      ::note("V11 arena allocation refused bytes %u ledger %llu owners ledger %u arena %u",
             arenaBytes, (unsigned long long)pagesBytes, unsigned(o->pagesBuf != nullptr), unsigned(o->arenaMem != nullptr));
      dmaFreeArena(a);
      return false;
    }
    o->arenaPrepared = o->arenaMem->prepare() == kIOReturnSuccess;
    uint8_t *arenaCached = o->arenaPrepared ? static_cast<uint8_t *>(o->arenaMem->getBytesNoCopy()) : nullptr;
    if (!arenaCached) {
      dmaFreeArena(a);
      return false;
    }
    bzero(o->pagesBuf, pagesBytes);
    bzero(arenaCached, arenaBytes);
    a.pages = o->pagesBuf;
    a.bytes = arenaBytes;
    bool ok = true;
    for (unsigned i = 0; ok && i < arenaPages;) {
      IOByteCount segment = 0;
      const uint64_t pa = o->arenaMem->getPhysicalSegment(4096ull * i, &segment, kIOMemoryMapperNone);
      if (segment < 4096 || (pa & 4095ull)) {
        ok = false;
        break;
      }
      const uint64_t run64 = segment / 4096;
      const unsigned run = run64 > (arenaPages - i) ? (arenaPages - i) : unsigned(run64);
      for (unsigned k = 0; k < run; ++k) a.pages[i + k] = pa + 4096ull * k;
      i += run;
    }
    a.cpu = ok ? reinterpret_cast<volatile uint8_t *>(arenaCached) : nullptr;
    if (!ok || !a.cpu) {
      dmaFreeArena(a);
      return false;
    }
    dsb();
    ::note("V11 session arena allocated %u bytes (%u pages)", arenaBytes, arenaPages);
    return true;
  }
  void dmaFreeArena(Arena &a)
  {
    auto *o = static_cast<ArenaOwner *>(a.owner);
    if (o) {
      if (o->arenaMem) { if (o->arenaPrepared) o->arenaMem->complete(); o->arenaMem->release(); }
      if (o->pagesBuf) IOFree(o->pagesBuf, o->pagesBytes);
      delete o;
    }
    a = Arena{};
  }
  IOMemoryDescriptor *arenaMemory(const Arena &a) const
  {
    const auto *o = static_cast<const ArenaOwner *>(a.owner);
    return o ? o->arenaMem : nullptr;
  }
  void hashActive(const volatile uint8_t *base, char text[65])
  {
    SHA256_CTX ctx; SHA256_Init(&ctx);
    session::activeRows(base, [&](const uint8_t *p, unsigned n) { SHA256_Update(&ctx, p, n); });
    uint8_t hash[32]; SHA256_Final(hash, &ctx); session::hexDigest(hash, text);
  }
  void dmaFree(Dma &d)
  {
    if (ucMem) { if (ucPrepared) ucMem->complete(); ucMem->release(); }
    if (tableMem) { if (tablePrepared) tableMem->complete(); tableMem->release(); }
    ucMem = tableMem = nullptr;
    ucPrepared = tablePrepared = false;
    tableAllocatedBytes = 0;
    d.uc = nullptr; d.tables = nullptr; d.tablesPa = 0;
  }

};

KernelHw gHw;
Bringup<KernelHw> gBringup(gHw);

// Level-6 decoder interrupt state (DT interrupts = <GIC_SPI 174 IRQ_TYPE_LEVEL_HIGH>, INTID 206).
// Mirrors Linux drivers/media/platform/qcom/iris/ (iris_vpu_interrupt_init,
// iris_vpu_clear_interrupt, iris_vpu_watchdog, iris_hfi_isr_handler): primary handler
// only acknowledges/clears the hardware interrupt and wakes the VT worker thread;
// queue reads and frame copies stay in the worker.
struct IrisIrq {
  uintptr_t statusVa = 0;   // kIris + kWrapperIntrStatus (0x0aab000c)
  uintptr_t maskVa = 0;     // kIris + kWrapperIntrMask (0x0aab0010)
  uintptr_t clearVa = 0;    // kIris + kCpuCsA2hSoftIntClr (0x0aaa001c)
  bool tried = false;
  bool attached = false;
  uint32_t readback = 0;
  uint64_t router = 0;
  volatile uint32_t active = 0;
  volatile uint32_t inFlight = 0;
  volatile uint32_t watchdog = 0;
  volatile uint32_t stormed = 0;
  volatile uint32_t stormLogged = 0;
  volatile uint32_t eventGen = 0;
  volatile uint64_t count = 0;
  volatile uint64_t spurious = 0;
  video_irq::Storm storm;      // primary handler only (one CPU at a time for a level SPI)
  uint64_t ticks100ms = 0;
  uint32_t stormStatus = 0;    // WRAPPER_INTR_STATUS the stuck line showed
};
IrisIrq gIrisIrq;

void irisWake()
{
  __atomic_add_fetch(&gIrisIrq.eventGen, 1u, __ATOMIC_SEQ_CST);
  thread_wakeup_prim((event_t)(uintptr_t)&gIrisIrq.eventGen, FALSE, THREAD_AWAKENED);
}

// Primary interrupt context (ArmCpu.cpp, before EOI): must not allocate, sleep or log.
// Mirrors Linux iris_vpu_clear_interrupt() and iris_vpu_watchdog() (iris_vpu_common.c).
void irisPrimaryIrq(void *)
{
  IrisIrq &q = gIrisIrq;
  __atomic_add_fetch(&q.inFlight, 1u, __ATOMIC_SEQ_CST);
  if (!__atomic_load_n(&q.active, __ATOMIC_SEQ_CST) || !q.statusVa || !q.clearVa) {
    (void)armcpu_spi_mask(kIrisIntid, true);
    dsb();
    __atomic_sub_fetch(&q.inFlight, 1u, __ATOMIC_SEQ_CST);
    return;
  }
  const uint32_t status = rd32(q.statusVa);
  const uint32_t wd = status & kWrapperIntrA2hWd;
  if (wd) {
    // Mirror Linux iris_hfi_isr_handler / iris_vpu_watchdog: keep IRQ masked and
    // disabled once watchdog fires so the level-high SPI cannot re-trigger.
    __atomic_fetch_or(&q.watchdog, wd, __ATOMIC_RELEASE);
    __atomic_store_n(&q.active, 0u, __ATOMIC_SEQ_CST);
    wr32(q.maskVa, rd32(q.maskVa) | kWrapperIntrA2hCpu | kWrapperIntrA2hWd);
    wr32(q.clearVa, kClearXtensa2HostIntr);
    dsb();
    (void)armcpu_spi_mask(kIrisIntid, true);
    dsb();
    __atomic_fetch_add(&q.count, 1u, __ATOMIC_RELAXED);
    irisWake();
    __atomic_sub_fetch(&q.inFlight, 1u, __ATOMIC_SEQ_CST);
    return;
  }
  wr32(q.clearVa, kClearXtensa2HostIntr);
  dsb();
  // A message raised again right after the clear asserts the line anew: handled, not spurious.
  const bool handled = status & kWrapperIntrA2hCpu;
  if (handled) {
    __atomic_fetch_add(&q.count, 1u, __ATOMIC_RELAXED);
    irisWake();
  } else {
    __atomic_fetch_add(&q.spurious, 1u, __ATOMIC_RELAXED);
  }
  if (q.storm.note(handled, mach_absolute_time(), q.ticks100ms)) {
    q.stormStatus = status;
    __atomic_store_n(&q.stormed, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&q.active, 0u, __ATOMIC_SEQ_CST);
    wr32(q.maskVa, rd32(q.maskVa) | kWrapperIntrA2hCpu | kWrapperIntrA2hWd);
    dsb();
    (void)armcpu_spi_mask(kIrisIntid, true);
    dsb();
    irisWake();
  }
  __atomic_sub_fetch(&q.inFlight, 1u, __ATOMIC_SEQ_CST);
}

// Called in thread context once the level-6 core is powered and PAS 9 + HFI are up.
// Mirrors Linux iris_vpu_interrupt_init() (iris_vpu_common.c): unmask A2HCPU and A2HWD
// in WRAPPER_INTR_MASK after clearing any stale A2H status from cold bring-up.
void irisIrqEnable()
{
  IrisIrq &q = gIrisIrq;
  if (q.tried) {
    if (q.attached && q.maskVa && q.clearVa && !__atomic_load_n(&q.active, __ATOMIC_ACQUIRE)) {
      wr32(q.clearVa, kClearXtensa2HostIntr);
      q.storm = {};
      __atomic_store_n(&q.stormed, 0u, __ATOMIC_RELEASE);
      __atomic_store_n(&q.stormLogged, 0u, __ATOMIC_RELEASE);
      __atomic_store_n(&q.active, 1u, __ATOMIC_SEQ_CST);
      wr32(q.maskVa, rd32(q.maskVa) & ~(kWrapperIntrA2hCpu | kWrapperIntrA2hWd));
      dsb();
      (void)armcpu_spi_mask(kIrisIntid, false);
      dsb();
    }
    return;
  }
  q.tried = true;
  const uint64_t iris = irisBaseOf(gArgs.soc);
  const uintptr_t wrapPage = pageVa(iris + kWrapperIntrStatus);
  const uintptr_t cpuPage = pageVa(iris + kCpuCsA2hSoftIntClr);
  if (!wrapPage || !cpuPage) {
    note("irq: cannot map WRAPPER/CPU_CS pages; progress-timeout fallback only");
    return;
  }
  q.statusVa = wrapPage + uintptr_t((iris + kWrapperIntrStatus) & 0xfff);
  q.maskVa = wrapPage + uintptr_t((iris + kWrapperIntrMask) & 0xfff);
  q.clearVa = cpuPage + uintptr_t((iris + kCpuCsA2hSoftIntClr) & 0xfff);
  const uint32_t stale = rd32(q.statusVa);
  wr32(q.clearVa, kClearXtensa2HostIntr);
  const uint32_t maskBefore = rd32(q.maskVa);
  wr32(q.maskVa, maskBefore | kWrapperIntrA2hCpu | kWrapperIntrA2hWd);
  dsb();
  const IOReturn rc = armcpu_spi_attach(kIrisIntid, false, irisPrimaryIrq, nullptr, &q.readback, &q.router);
  // Group 1 (bit 0), enabled (bit 1), level-triggered (bit 2 == 0).
  if (rc != kIOReturnSuccess || (q.readback & 0x7u) != 0x3u) {
    if (rc == kIOReturnSuccess) (void)armcpu_spi_mask(kIrisIntid, true);
    note("irq: SPI %u (INTID %u, level) attach refused rc %#x readback %#x router %#llx; progress-timeout fallback only",
         kIrisSpi, kIrisIntid, unsigned(rc), q.readback, (unsigned long long)q.router);
    return;
  }
  q.attached = true;
  q.storm = {};
  nanoseconds_to_absolutetime(100000000ull, &q.ticks100ms);
  __atomic_store_n(&q.active, 1u, __ATOMIC_SEQ_CST);
  wr32(q.maskVa, maskBefore & ~(kWrapperIntrA2hCpu | kWrapperIntrA2hWd));
  dsb();
  (void)armcpu_spi_mask(kIrisIntid, false);   // a stray one before `active` has masked it
  note("irq: SPI %u (INTID %u, level) attached readback %#x router %#llx stale %08x mask %08x->%08x",
       kIrisSpi, kIrisIntid, q.readback, (unsigned long long)q.router, stale, maskBefore, rd32(q.maskVa));
}

// Quiesce SPI 174 before PAS shutdown / power-off (mirrors Linux iris_vpu_disable_irq).
void irisIrqDisable(const Bringup<KernelHw> &core)
{
  IrisIrq &q = gIrisIrq;
  __atomic_store_n(&q.active, 0u, __ATOMIC_SEQ_CST);
  if (q.attached) {
    (void)armcpu_spi_mask(kIrisIntid, true);
    dsb();
  }
  if (q.maskVa && core.power.controllerReadable() && !core.watchdogSeen && !core.quarantineReason) {
    wr32(q.maskVa, rd32(q.maskVa) | kWrapperIntrA2hCpu | kWrapperIntrA2hWd);
    dsb();
  }
  video_irq::quiesce(q.inFlight, [] { __asm__ volatile("yield"); });
}

// Level 6: the boot-lifetime core is shared by up to vload::kMaxSessions sessions (iris core->instances). gCoreLock serializes
// the core, the HFI queues and every session's state; a session's frames are read by its worker outside it.
struct NativeOwner {
  Lease lease;
  session::SelfTest<Bringup<KernelHw>> tx;
  IOMemoryDescriptor *loans[stream::Raws] = {};
  bool loanActive[stream::Raws] = {};
  codec::Config config;
  diagnostic::History history;
  int error = 0;
  bool prepared = false, attempted = false, residentCleanReject = false;
  NativeOwner() : tx(gBringup, lease.layout) {}
};
struct NativeEncOwner {
  Lease lease;
  session::EncSession<Bringup<KernelHw>> tx;
  int error = 0;
  bool prepared = false, attempted = false, residentCleanReject = false;
  NativeEncOwner() : tx(gBringup, lease.layout) {}
};
IOLock *gCoreLock;
vload::Sessions gSessions;
NativeOwner *gDecoders[vload::kMaxSessions];
NativeEncOwner *gEncoders[vload::kMaxSessions];
IOService *gVideoService;
session::Observation gPreviousNative;
bool gTimeoutCaptured=false;
// Independent of the session lifetime. IOLog also reaches the event-window export.
struct SnapshotText {
  char text[32768]={};
  unsigned used=0;
  bool truncated=false;
  void note(const char *fmt,...) __attribute__((format(printf,2,3))) {
    char line[960];va_list ap;va_start(ap,fmt);vsnprintf(line,sizeof line,fmt,ap);va_end(ap);
    ::note("%s",line);
    if(used>=sizeof text-1){truncated=true;return;}
    const int n=snprintf(text+used,sizeof text-used,"%s\n",line);
    if(n<0||unsigned(n)>=sizeof text-used){truncated=true;used=sizeof text-1;}
    else used+=unsigned(n);
  }
} gTimeoutText;
diagnostic::Hardware gTimeoutHardware;
session::Observation gTimeoutCurrent;

struct RuntimeStats {
  uint32_t decOk = 0, decErr = 0, encOk = 0, encErr = 0;
  uint64_t decFrames = 0, encFrames = 0, zcHits = 0;
  uint32_t lastSid = 0, lastCodec = 0, lastW = 0, lastH = 0, lastN = 0, lastDec = 0, lastErrType = 0;
  int lastRc = 0;
} gVideoStats;

void exportVideoStats()
{
  if (!gVideoService) return;
  char s[256];
  snprintf(s, sizeof s,
           "dec=%u/%u frames=%llu enc=%u/%u enc-frames=%llu zc-hits=%llu last[sid=%08x rc=%d c=%u %ux%u N=%u dec=%u etype=%08x]",
           gVideoStats.decOk, gVideoStats.decErr, (unsigned long long)gVideoStats.decFrames,
           gVideoStats.encOk, gVideoStats.encErr, (unsigned long long)gVideoStats.encFrames,
           (unsigned long long)gVideoStats.zcHits, gVideoStats.lastSid, gVideoStats.lastRc,
           gVideoStats.lastCodec, gVideoStats.lastW, gVideoStats.lastH, gVideoStats.lastN,
           gVideoStats.lastDec, gVideoStats.lastErrType);
  gVideoService->setProperty("baldur-video-stats", s);
}

void formatBringupDiag(char *buf, size_t cap, const char *kind, uint32_t sid, int rc,
                       const Bringup<KernelHw> &core, const Lease *lease, bool resident, bool prepared, bool attempted)
{
  const rpmh::Resources &r = core.res;
  const PowerState &p = core.pst;
  const FwState &f = core.fst;
  const vsmmu::Plan &pl = core.plan;
  const Report &rep = core.rep;
  snprintf(buf, cap,
           "kind=%s sid=%08x rc=%d(%s) soc=%s res=%u prep=%u att=%u stage=%d q=%d hfi=%u "
           "rep[step=%d err=%d ctrl=%08x fsr=%08x ver=%.32s] "
           "db[mode=%u magic=%08x err=%d miss=%s fail=%#x/%u/%u mxc=%#x(%u) mmcx=%#x(%u) mm1=%#x] "
           "pwr[on=%u rails=%u bus=%u cc=%u efuse=%08x step=%d val=%08x err=%d req=%u] "
           "smmu[bank=%d free=%u n=%u err=%s] "
           "fw[load=%u sz=%llu span=%#llx segs=%u step=%d err=%d] "
           "dma[held=%u uc=%u arena=%u lay=%u c=%u %ux%u d=%u dpb=%u]",
           kind, sid, rc, errorName(rc), core.isSm8850() ? "sm8850" : "sm8750",
           unsigned(resident), unsigned(prepared), unsigned(attempted),
           int(baldur_video_stage), core.quarantineReason, unsigned(core.firstHfi),
           rep.failedStep, rep.error, rep.ctrlStatus, rep.fsr, rep.version ? rep.versionText : "-",
           gHw.cmdDbMapMode, r.magic, r.error, r.missing ? r.missing : "-",
           r.failedEntry.addr, r.failedEntry.slave, r.failedEntry.auxLen,
           r.mxc.addr, r.mxc.count, r.mmcx.addr, r.mmcx.count, r.mm1,
           unsigned(p.on), unsigned(p.railsUp), unsigned(p.busOn), unsigned(p.ccConfigured),
           p.efuse, p.failedStep, p.failedValue, p.error, core.votes.requests,
           int(pl.bank), pl.freeGroups, pl.streamCount, pl.error ? pl.error : "-",
           unsigned(f.loaded), (unsigned long long)f.size, (unsigned long long)f.span, f.loadable, f.failedStep, f.error,
           unsigned(core.dmaHeld), unsigned(core.mem.uc != nullptr), lease ? lease->arena.bytes : 0u,
           lease ? lease->layout.arenaBytes() : 0u, lease ? unsigned(lease->layout.codec) : 0u, lease ? lease->layout.geo.width : 0u,
           lease ? lease->layout.geo.height : 0u, lease ? lease->layout.geo.bitDepth : 0u, lease ? lease->layout.dpbCount : 0u);
}

void exportBringupDiag(const char *kind, uint32_t sid, int rc, const Bringup<KernelHw> &core, const Lease *lease,
                       bool resident, bool prepared, bool attempted)
{
  char diag[768];
  formatBringupDiag(diag, sizeof diag, kind, sid, rc, core, lease, resident, prepared, attempted);
  note("diag: %s", diag);
  if (gVideoService) {
    gVideoService->setProperty("baldur-video-diag", diag);
    if (core.rep.summary[0]) gVideoService->setProperty("baldur-video-bringup", core.rep.summary);
  }
}

void nativeSnapshot(NativeOwner &owner, bool sampleMmio)
{
  if(gTimeoutCaptured)return;
  gTimeoutCaptured=true;
  // All sampling precedes formatting/logging and any worker error cleanup.
  gTimeoutCurrent=owner.tx.observation();
  gTimeoutHardware.capture(gBringup,sampleMmio);
  auto &s=gTimeoutText;
  s.note("V6f native owner prepared %u attempted %u sessions %u serial %u previous-valid %u",
    unsigned(owner.prepared),unsigned(owner.attempted),gBringup.leaseCount(),gSessions.serial,unsigned(gPreviousNative.sid!=0));
  session::printTimeoutObservation(s,gTimeoutHardware,gPreviousNative,gTimeoutCurrent,owner.history);
  const bool exported=gVideoService&&gVideoService->setProperty("baldur-video-first-error",s.text);
  ::note("V6f snapshot exported IORegistry %u bytes %u truncated %u",unsigned(exported),s.used,unsigned(s.truncated));
}
void nativeTimeoutSnapshot(void *context,const session::SelfTest<Bringup<KernelHw>> &)
{
  nativeSnapshot(*static_cast<NativeOwner *>(context),true);
}

void nativeStartTrace(Bringup<KernelHw> &core, uint32_t sid, bool resident, int rc)
{
  if (rc || !core.power.ccReadable() || !core.power.controllerReadable()) {
    note("V9h session start %08x resident %u registers-unavailable rc %d",sid,unsigned(resident),rc);
    return;
  }
  const uint64_t iris = core.irisBase();
  const uint32_t memOff = core.isSm8850() ? sm8850::kCcMvs0FreerunMem : kCcMvs0FreerunMem;
  note("V9h session start %08x resident %u CTRL_STATUS %08x mem %08x AON-LPM mvp %08x/%08x video-ctl %08x/%08x",
       sid,unsigned(resident),core.ops.rd(iris+kCtrlStatus),core.ops.rd(core.videoCcBase()+memOff),
       core.ops.rd(iris+kAonNocLpiCtl),core.ops.rd(iris+kAonNocLpiStatus),
       core.ops.rd(iris+kAonVideoCtlNocLpiCtl),core.ops.rd(iris+kAonVideoCtlNocLpiStatus));
}

// Under gCoreLock.
NativeOwner *decoder(uint32_t sid)
{
  const int i = gSessions.index(sid);
  return i < 0 ? nullptr : gDecoders[i];
}
NativeEncOwner *encoder(uint32_t sid)
{
  const int i = gSessions.index(sid);
  return i < 0 ? nullptr : gEncoders[i];
}
struct CoreHold {
  CoreHold() { IOLockLock(gCoreLock); }
  ~CoreHold() { IOLockUnlock(gCoreLock); }
};

// A core failure (firmware, watchdog, SMMU) ends every session; anything else ends its session only.
int coreError()
{
  const auto &core = gBringup;
  return core.quarantineReason ? core.quarantineReason : core.rep.error ? core.rep.error : core.watchdogSeen ? kErrWatchdog
         : core.rep.fsr ? kErrFault : 0;
}
// Takes the core out of service: PAS shutdown, the streams detached, power and votes off, the memory freed. After a watchdog or an
// SMMU fault Bringup::teardown() touches nothing instead: then power, bank and memory stay as they are until the restart.
void coreFailed(int rc)
{
  auto &core = gBringup;
  irisIrqDisable(core);
  if ((core.pst.on || core.dmaHeld) && !core.teardownRc) (void)core.teardown();   // once: a second try cannot know more
  if (!core.quarantineReason) core.quarantineReason = rc;
  note("core FAILED: %d (%s): out of service, power %s, memory %s", core.quarantineReason, errorName(core.quarantineReason),
       core.pst.on ? "KEPT until the restart" : "off", core.dmaHeld ? "kept" : "freed");
  irisWake();   // every session's worker ends its session
}
// Before anything that reaches the firmware or the core's registers: a sleeping core is woken with its sessions.
int coreAwake()
{
  auto &core = gBringup;
  if (const int rc = coreError()) return rc;
  core.idle.touch(nowUs());
  if (!core.residentCollapsed) return 0;
  const int rc = core.resumeResident();
  if (rc) coreFailed(rc);
  else irisIrqEnable();
  return rc;
}

// The core sleeps gArgs.idleMs after the last activity, with its sessions open or without any (Linux's autosuspend).
volatile uint32_t gIdleEvent;
bool pictureInWork()
{
  for (const NativeOwner *o : gDecoders)
    if (o && o->attempted && !o->error && !o->tx.r.error && !o->tx.r.closed &&
        (o->tx.ledger.pending || !o->tx.ledger.inputsEmpty() || o->tx.outputCount || (o->tx.ledger.draining && !o->tx.ledger.paused)))
      return true;
  for (const NativeEncOwner *o : gEncoders)
    if (o) return true;
  return false;
}
void idleKick()   // under gCoreLock
{
  gBringup.idle.touch(nowUs());
  IOLockWakeup(gCoreLock, const_cast<uint32_t *>(&gIdleEvent), true);
}
void idleThread(void *, wait_result_t)
{
  thread_set_thread_name(current_thread(), "baldur-video-idle");
  auto &core = gBringup;
  unsigned refusals = 0;
  IOLockLock(gCoreLock);
  for (;;) {
    if (!core.firstHfi || core.residentCollapsed || core.quarantineReason) {
      (void)IOLockSleep(gCoreLock, const_cast<uint32_t *>(&gIdleEvent), THREAD_UNINT);
      continue;
    }
    if (pictureInWork()) core.idle.touch(nowUs());
    if (const uint64_t left = core.idle.leftUs(nowUs())) {
      uint64_t wait = 0;
      nanoseconds_to_absolutetime(left * 1000 + 1000000, &wait);
      (void)IOLockSleepDeadline(gCoreLock, const_cast<uint32_t *>(&gIdleEvent), mach_absolute_time() + wait, THREAD_UNINT);
      continue;
    }
    irisIrqDisable(core);
    const int rc = core.idleCollapse();
    if (rc == kErrPc && !coreError()) {   // the firmware is still busy: later again, each time later
      irisIrqEnable();
      core.idle.touch(nowUs() + (refusals < 6 ? 500000ull << refusals : 30000000ull));
      if (++refusals <= 3 || !(refusals % 100)) note("idle: the firmware is not ready to sleep (%u times): later again", refusals);
    } else if (rc) {
      coreFailed(rc);
    } else {
      refusals = 0;
      note("idle: asleep, power and votes off, sessions kept %u", core.leaseCount());
    }
  }
}
// The busy budget is what VideoToolbox must hear as "not available now", so its caller decodes in software.
int nativeStatus(int rc) { return rc == kErrBusy ? -16 : rc; }

// Brings the core up for the first session, then maps this session's arena. kErrBusy and kErrNoMemory are refused before any
// hardware or HFI is touched.
int bringUp(Lease &lease, uint32_t sid)
{
  auto &core = gBringup;
  if (core.quarantineReason) return core.quarantineReason;
  int rc = core.admit(lease);
  const bool resident = core.firstHfi;
  if (!rc && !resident) {
    Options options;
    options.soc = gArgs.soc;
    options.level = 6;
    options.idleMs = gArgs.idleMs;
    options.mmcxFloor = gArgs.mmcxFloor;
    options.mxcFloor = kDisplayFloor;
    rc = core.run(options);
    note("core up for the first session: %s", core.rep.summary);
  }
  if (!rc) rc = core.prepareResidentSession(lease);
  if (!rc) irisIrqEnable();
  nativeStartTrace(core, sid, resident, rc);
  idleKick();
  return rc;
}
// A new core object at the same place: configured, no hardware touched, no memory held.
void newCore()
{
  gBringup.~Bringup<KernelHw>();
  new (&gBringup) Bringup<KernelHw>(gHw);
  gBringup.opt.soc = gArgs.soc;
  gBringup.pst.soc = gArgs.soc;
  gBringup.firmware.soc = gArgs.soc;
  gBringup.firmware.pinBytes = 0;   // the owner's own file; TrustZone checks it
  gBringup.votes.rscBase = rscDrv2BaseOf(gArgs.soc);
  gBringup.dma.session = true;
}
// After a failure that ended with everything off, the next decoder may try again, a few times per boot.
unsigned gRestarts;
void coreRestart()   // under gCoreLock
{
  auto &core = gBringup;
  if (!core.quarantineReason || core.pst.on || core.dmaHeld || core.leaseCount() || gRestarts == 3) return;
  for (unsigned i = 0; i < vload::kMaxSessions; ++i)
    if (gDecoders[i] || gEncoders[i]) return;
  ++gRestarts;
  const int was = core.quarantineReason;
  newCore();
  core.dmaHeld = gHw.dmaAllocCore(core.dma);
  if (!core.dmaHeld) core.quarantineReason = kErrNoMemory;
  note("core: new start %u of 3 after %d (%s): %s", gRestarts, was, errorName(was), core.dmaHeld ? "ready" : "FAILED, no memory");
}
// With baldur-video-fix=1 work runs on a kernel thread of its own and the caller waits for the result. A cold start under the system call that
// opens a session shares its 16 KiB stack with everything above it; upstream saw "Invalid kernel stack pointer" there.
template <typename Work> int onOwnStack(const Work &work)
{
  if (!baldurvideo::gFix) return work();
  struct Call { const Work &work; int rc; bool done; } call{work, 0, false};
  const thread_continue_t body = [](void *argument, wait_result_t) {
    auto &c = *static_cast<Call *>(argument);
    const int rc = c.work();
    IOLockLock(gCoreLock);
    c.rc = rc;
    c.done = true;
    IOLockWakeup(gCoreLock, &c, true);
    IOLockUnlock(gCoreLock);
    thread_terminate(current_thread());
  };
  thread_t thread = nullptr;
  if (kernel_thread_start(body, &call, &thread) != KERN_SUCCESS) return kErrNoMemory;
  thread_deallocate(thread);
  IOLockLock(gCoreLock);
  while (!call.done) IOLockSleep(gCoreLock, &call, THREAD_UNINT);
  IOLockUnlock(gCoreLock);
  return call.rc;
}
bool cleanReject(int rc)
{
  const auto &core = gBringup;
  return (rc == kErrBusy || rc == kErrNoMemory) && !core.watchdogSeen && !core.rep.fsr && !core.quarantineReason;
}

}  // namespace

extern "C" bool baldur_video_native_ready(void)
{
  if (gArgs.level != 6 || !gCoreLock) return false;
  const auto &core = gBringup;
  return core.quarantineReason ? !core.pst.on && !core.dmaHeld && gRestarts < 3 : core.dmaHeld;
}

extern "C" int baldur_video_native_open(uint32_t *sessionId)
{
  if (!baldur_video_native_ready()) return -45;
  int rc;
  unsigned open;
  {
    CoreHold hold;
    coreRestart();
    rc = gBringup.quarantineReason ? -45 : gSessions.acquire(sessionId);
    open = gBringup.leaseCount();
  }
  note("V5 native reserve result %d session %08x sessions %u", rc, rc ? 0 : *sessionId, open);
  return rc;
}

static int prepareDecoder(uint32_t sid, const codec::Config *format)
{
  // All work here depends on the validated format, not an access unit. VT's
  // synchronous StartSession must finish it before item/window eligibility.
  if (!format || !codec::nativeAdmitted(*format)) return -22;
  CoreHold hold;
  const int index = gSessions.index(sid);
  if (index < 0 || gDecoders[index] || gEncoders[index]) return -22;
  auto *owner = new NativeOwner;
  if (!owner) return kErrNoMemory;
  gDecoders[index] = owner;
  const uint64_t prepareUs = nowUs();
  owner->config = *format;
  note("V9c cycle begin reason session-format session %08x previous %08x previous-close %d previous-teardown %d",
       sid,gPreviousNative.sid,gPreviousNative.closeRc,gPreviousNative.teardownRc);
  owner->tx.timeoutObserver=nativeTimeoutSnapshot;owner->tx.observerContext=owner;
  owner->tx.history=&owner->history;owner->tx.streaming=true;
  owner->tx.sessionId=sid;owner->tx.checkGolden=false;
  owner->tx.initialRawCount=0;
  owner->tx.accessUnit=nullptr;owner->tx.accessUnitBytes=0;
  const uint32_t align = format->codecAlign();
  const uint32_t codedWidth = caps::codedAlignUp(format->s.codedWidth, align);
  const uint32_t codedHeight = caps::codedAlignUp(format->s.codedHeight, align);
  const auto *ccaps = caps::findById(format->codec());
  auto &d = owner->lease.demand;
  d.kind = format->format();
  d.kindLimit = ccaps->maxSessions;
  d.mbpf = vload::mbpf(codedWidth, codedHeight);
  d.fps = vload::kMaximumFps;
  d.decoder = true;
  d.pipes = vppPipesOf(gArgs.soc);
  int rc = owner->lease.layout.initCodec(format->codec(), codedWidth, codedHeight, format->depth, format->dpbFrames(),
                                         gArgs.soc == SocProfile::Sm8850)
               ? kOk : kErrNoMemory;
  if (!rc) {
    owner->tx.activeWidth = format->s.width;
    owner->tx.activeHeight = format->s.height;
    d.stage = owner->tx.hfiStageValue();
    rc = bringUp(owner->lease, sid);
  }
  owner->residentCleanReject = cleanReject(rc);
  owner->prepared = rc == 0;
  auto &core = gBringup;
  if (!rc) {
    note("V11 session arena leased session %08x codec %08x iova %08x layout %u dpb %u raw %u sessions %u",
         sid, format->format(), owner->lease.layout.iovaBase, owner->lease.layout.arenaBytes(),
         owner->lease.layout.dpbCount, owner->lease.layout.rawCount, core.leaseCount());
    owner->tx.expectedPoc = format->s.pocType;
    owner->tx.expectedProfile = format->hfiProfile();
    owner->tx.expectedLevel = format->hfiLevel();
    owner->tx.expectedDepth = format->depth;
    owner->tx.expectedTier = format->hfiTier();
    owner->tx.psc.poc = owner->tx.expectedPoc;
    owner->tx.psc.profile = owner->tx.expectedProfile;
    owner->tx.psc.level = owner->tx.expectedLevel;
    owner->tx.psc.depth = (format->depth << 16) | format->depth;
    owner->tx.psc.tier = format->hfiTier();
    owner->tx.psc.n = ccaps->defaultMinOutput;
    owner->tx.psc.resolution = (codedWidth << 16) | codedHeight;
    owner->tx.psc.crop[0] = (format->s.left << 16) | format->s.top;
    owner->tx.psc.crop[1] = ((format->s.right + codedWidth - format->s.codedWidth) << 16) |
                            (format->s.bottom + codedHeight - format->s.codedHeight);
    owner->tx.psc.color = format->s.color;
    owner->tx.initialPsc = owner->tx.psc;
    owner->attempted = true;
    rc = owner->tx.prepareInput();
  }
  if (rc && !owner->residentCleanReject) { owner->error = rc; nativeSnapshot(*owner, false); }
  exportBringupDiag("dec", sid, rc, core, &owner->lease, core.firstHfi, owner->prepared, owner->attempted);
  note("V9j eager-session input-ready session %08x status %d elapsed-us %llu before-dsta-reply 1 ETB %u",
       sid,rc,(unsigned long long)(nowUs()-prepareUs),owner->tx.r.etb);
  return nativeStatus(rc);
}

extern "C" int baldur_video_native_prepare(uint32_t sid, const codec::Config *format)
{
  return baldur_video_native_ready() ? onOwnStack([&] { return prepareDecoder(sid, format); }) : -22;
}

extern "C" int baldur_video_native_submit(uint32_t sid, const uint8_t *bytes, uint32_t size, uint64_t token,
                                         const codec::Config *format)
{
  codec::Picture pic;
  if (!baldur_video_native_ready() || !format || !codec::nativeAdmitted(*format) ||
      !codec::normalized(bytes, size, *format, &pic)) return -22;
  const bool expectNoShow = (format->isAv1() || format->isVp9()) && !pic.showFrame;
  CoreHold hold;
  NativeOwner *owner = decoder(sid);
  if (!owner || !owner->prepared || owner->error || !owner->config.same(*format) ||
      size > owner->lease.layout.inputBytes()) return -22;
  if (const int awake = coreAwake()) return awake;
  auto &d = owner->lease.demand;
  const uint64_t cycles = d.cycles();
  d.queued(nowUs(), size);
  if (d.cycles() != cycles) (void)gBringup.retune();
  int rc = 0;
  if (!owner->tx.r.etb) {
    if (!owner->tx.nativeInput(sid, bytes, size, token, expectNoShow)) return -22;
    const uint64_t inputUs = nowUs();
    rc = owner->tx.transaction();
    note("V11 native first-input session %08x status %d elapsed-us %llu output-ready %u",
         sid, rc, (unsigned long long)(nowUs() - inputUs), unsigned(owner->tx.rawStarted));
    if (!rc) gSessions.start(sid);
    if (rc) { owner->error = rc; nativeSnapshot(*owner, false); }
  } else {
    rc = owner->tx.streamSubmit(bytes, size, token, expectNoShow);
  }
  return rc;
}
extern "C" int baldur_video_native_poll(uint32_t sid,native::Frame *frame)
{
  if (!frame || !gCoreLock) return -22;
  CoreHold hold;
  NativeOwner *owner = decoder(sid);
  if (!owner) return -22;
  NativeOwner &o = *owner;
  if (const int dead = coreError()) return dead;
  if (gBringup.residentCollapsed) return 1;   // asleep: nothing is in work, no register may be read
  const uint32_t wd = __atomic_load_n(&gIrisIrq.watchdog, __ATOMIC_ACQUIRE);
  if (wd) gBringup.watchdogSeen |= wd;
  if (__atomic_load_n(&gIrisIrq.stormed, __ATOMIC_ACQUIRE) &&
      !__atomic_exchange_n(&gIrisIrq.stormLogged, 1u, __ATOMIC_ACQ_REL)) {
    note("irq: SPI %u stuck (status %08x, count %llu spurious %llu): line disabled until the next session or power-up",
         kIrisSpi, gIrisIrq.stormStatus, (unsigned long long)__atomic_load_n(&gIrisIrq.count, __ATOMIC_RELAXED),
         (unsigned long long)__atomic_load_n(&gIrisIrq.spurious, __ATOMIC_RELAXED));
  }
  // Caller may already hold one output loan during a guest request. Pumping
  // continues without replacing it; other RAW completions remain in the ledger.
  const unsigned delivered = gBringup.router.delivered, dropped = gBringup.router.dropped;
  const int rc=o.tx.pump();
  if (gBringup.router.dropped != dropped) note("V12 HFI messages for no open session dropped %u", gBringup.router.dropped);
  // Messages this pump handed to other sessions: their workers look again.
  if (gBringup.router.delivered != delivered) irisWake();
  if (rc) return rc;
  if (gBringup.mem.uc) {
    const uint32_t h = hfi::qhdr(hfi::kMsgq);
    if (gBringup.mem.ld(h + hfi::kQRead) != gBringup.mem.ld(h + hfi::kQWrite)) irisWake();
  }
  if(frame->hasFrame())return 1;
  session::SelfTest<Bringup<KernelHw>>::OutputFrame f;
  if(!o.tx.popOutput(f))return 1;
  if (f.index == ~0u) {
    // EBD+HFI_PROP_NO_OUTPUT without an output RAW loan: record has no image buffer.
    frame->memory = nullptr; frame->cpu = nullptr; frame->length = 0; frame->iova = 0;
    frame->token = f.token; frame->index = ~0u; frame->noOutput = true; frame->zeroCopySlot = -1;
    frame->layout = native::Layout{};
    frame->layout.codec = o.config.format();
    frame->layout.bitdepth = o.config.depth;
    frame->layout.format = o.config.pixelFormat();
    return 0;
  }
  auto *b=o.lease.layout.find(session::Raw,f.index);
  if(!b||b->queued||b->pendingRelease||b->readonly||o.loanActive[f.index])return kErrHfi;
  IOMemoryDescriptor *loan = nullptr;
  if (f.zeroCopySlot < 0) {
    loan=IOSubMemoryDescriptor::withSubRange(gHw.arenaMemory(o.lease.arena),b->off,b->size,kIODirectionInOut);
    if(!loan)return kErrNoMemory;
  }
  o.loans[f.index]=loan;
  o.loanActive[f.index]=true;
  frame->memory=loan;frame->cpu=loan ? (o.lease.layout.cpu+b->off) : nullptr;frame->length=b->size;
  frame->iova=b->iova();frame->token=f.token;frame->index=f.index;frame->zeroCopySlot=f.zeroCopySlot;
  const auto &l=o.lease.layout;const auto &psc=o.tx.psc;
  const uint32_t pixelBytes=o.config.depth==10?2:1;
  frame->layout.width=o.config.s.width;frame->layout.height=o.config.s.height;
  frame->layout.codedWidth=l.geo.width;frame->layout.codedHeight=l.geo.height;
  frame->layout.cropLeft=psc.crop[0]>>16;frame->layout.cropTop=psc.crop[0]&65535;
  frame->layout.stride=l.geo.stride;frame->layout.scanlines=l.geo.scanlines;
  frame->layout.yOffset=frame->layout.cropTop*l.geo.stride+frame->layout.cropLeft*pixelBytes;
  frame->layout.uvOffset=l.uvOffset()+(frame->layout.cropTop/2)*l.geo.stride+frame->layout.cropLeft*pixelBytes;
  frame->layout.bytes=l.rawBytes();frame->layout.codec=o.config.format();frame->layout.bitdepth=o.config.depth;frame->layout.format=o.config.pixelFormat();
  frame->layout.rawCount=o.tx.rawQueueCount();
  frame->noOutput=!f.bytes;
  return 0;
}
struct ZeroCopyPin {
  IOMemoryDescriptor *md = nullptr;
};
static void freeZeroCopyPin(void *h)
{
  auto *pin = static_cast<ZeroCopyPin *>(h);
  if (!pin) return;
  if (pin->md) {
    pin->md->complete();
    pin->md->release();
  }
  delete pin;
}
extern "C" bool baldur_video_native_layout(uint32_t sid, native::Layout *out)
{
  if (!out || !gCoreLock) return false;
  CoreHold hold;
  NativeOwner *owner = decoder(sid);
  if (!owner || !owner->tx.rawStarted) return false;
  NativeOwner &o = *owner;
  const auto &l = o.lease.layout;
  const auto &psc = o.tx.psc;
  const uint32_t pixelBytes = o.config.depth == 10 ? 2 : 1;
  out->width = o.config.s.width;
  out->height = o.config.s.height;
  out->codedWidth = l.geo.width;
  out->codedHeight = l.geo.height;
  out->cropLeft = psc.crop[0] >> 16;
  out->cropTop = psc.crop[0] & 65535;
  out->stride = l.geo.stride;
  out->scanlines = l.geo.scanlines;
  out->yOffset = out->cropTop * out->stride + out->cropLeft * pixelBytes;
  out->uvOffset = l.uvOffset() + (out->cropTop / 2) * out->stride + out->cropLeft * pixelBytes;
  out->bytes = l.rawBytes();
  out->codec = o.config.format();
  out->bitdepth = o.config.depth;
  out->format = o.config.pixelFormat();
  out->rawCount = o.tx.rawQueueCount();
  return true;
}
// A session whose window the bank's IOVA space cannot hold copies its frames ("slots-full").
extern "C" bool baldur_video_native_zerocopy_init(uint32_t sid)
{
  if (!gCoreLock) return false;
  CoreHold hold;
  NativeOwner *o = decoder(sid);
  if (!o || !o->tx.rawStarted || coreError()) return false;
  (void)gBringup.configureExternalBuffers(o->lease, o->lease.layout.rawBytes(), o->tx.rawQueueCount() + stream::Credits);
  return true;
}
extern "C" int baldur_video_native_zerocopy_bind(uint32_t sid, IOMemoryDescriptor *md, uint64_t offset,
                                                uint32_t bytes, uint32_t *outIova, int *outSlot)
{
  if (!gCoreLock || !md || !bytes || (bytes & 4095u) || (offset & 4095u) || !outIova || !outSlot)
    return -22;
  {
    CoreHold hold;
    NativeOwner *o = decoder(sid);
    if (!o) return -22;
    if (coreAwake()) return kErrNoMemory;
    const int hitRc = gBringup.tryExternalBufferHit(o->lease, md, offset, bytes, outIova, outSlot);
    if (hitRc == kOk) return 0;
    if (hitRc != kErrNoMemory) return hitRc;
  }
  if (offset > md->getLength() || bytes > md->getLength() - offset) return -22;
  if (md->prepare() != kIOReturnSuccess) return kErrNoMemory;
  const unsigned pageCount = bytes / 4096u;
  uint64_t *pages = static_cast<uint64_t *>(IOMalloc(uint64_t(pageCount) * sizeof(uint64_t)));
  if (!pages) {
    md->complete();
    return kErrNoMemory;
  }
  bool ok = true;
  for (unsigned i = 0; ok && i < pageCount;) {
    IOByteCount seg = 0;
    const uint64_t pa = md->getPhysicalSegment(offset + 4096ull * i, &seg, kIOMemoryMapperNone);
    if (seg < 4096 || (pa & 4095)) { ok = false; break; }
    unsigned run = uint32_t(seg / 4096);
    if (run > pageCount - i) run = pageCount - i;
    for (unsigned k = 0; k < run; ++k) {
      const uint64_t p = pa + 4096ull * k;
      if (!managedPage(p)) { ok = false; break; }
      pages[i + k] = p;
    }
    i += run;
  }
  ZeroCopyPin *pin = ok ? new ZeroCopyPin{} : nullptr;
  if (!ok || !pin) {
    IOFree(pages, uint64_t(pageCount) * sizeof(uint64_t));
    if (pin) delete pin;
    md->complete();
    return ok ? kErrNoMemory : -22;
  }
  md->retain();
  pin->md = md;
  bool handleOwned = false;
  int rc = kErrNoMemory;
  // Unbind order in core: unmap -> barrier -> per-bank tlbSync -> freeZeroCopyPin (complete+release).
  {
    CoreHold hold;
    NativeOwner *o = decoder(sid);
    if (!o) rc = -22;
    else if (!coreAwake())
      rc = gBringup.importExternalBuffer(o->lease, md, offset, bytes, pages, pageCount, pin,
                                         outIova, outSlot, freeZeroCopyPin, &handleOwned);
  }
  IOFree(pages, uint64_t(pageCount) * sizeof(uint64_t));
  if (rc && !handleOwned) {
    md->complete();
    pin->md->release();
    delete pin;
  }
  return rc;
}
extern "C" void baldur_video_native_zerocopy_release_inflight(uint32_t sid, int slot)
{
  if (!gCoreLock) return;
  CoreHold hold;
  NativeOwner *o = decoder(sid);
  if (o && slot >= 0) (void)gBringup.releaseExternalBufferInFlight(o->lease, slot);
}
extern "C" int baldur_video_native_raw_free_index(uint32_t sid)
{
  if (!gCoreLock) return -22;
  CoreHold hold;
  NativeOwner *o = decoder(sid);
  return o ? o->tx.findFreeRaw() : -22;
}
extern "C" int baldur_video_native_raw_requeue(uint32_t sid, uint32_t index, uint32_t extIova, int extSlot)
{
  if (!gCoreLock || index >= stream::Raws) return -22;
  CoreHold hold;
  NativeOwner *o = decoder(sid);
  if (!o) return -22;
  if (const int rc = coreAwake()) return rc;
  return o->tx.requeueRaw(index, extIova, extSlot);
}
extern "C" int baldur_video_native_frame_release_ext(uint32_t sid, native::Frame *frame,
                                                    uint32_t nextExtIova, int nextSlot, bool requeue)
{
  if (!frame || !gCoreLock) return -22;
  CoreHold hold;
  NativeOwner *owner = decoder(sid);
  if (!owner) return -22;
  NativeOwner &o=*owner;
  if(frame->index==~0u && !frame->memory && frame->noOutput){
    const uint64_t tok=frame->token; *frame=native::Frame{};
    return o.tx.ledger.retire(tok)?0:-22;
  }
  if(!frame->hasFrame()||frame->index>=stream::Raws)return -22;
  if(!o.loanActive[frame->index]||o.loans[frame->index]!=frame->memory)return -22;
  const auto index=frame->index;const auto token=frame->token;const int oldSlot=frame->zeroCopySlot;
  if(o.loans[index]){o.loans[index]->release();o.loans[index]=nullptr;}
  o.loanActive[index]=false;*frame=native::Frame{};
  if(oldSlot>=0 && (!requeue || oldSlot!=nextSlot)) (void)gBringup.releaseExternalBufferInFlight(o.lease, oldSlot);
  if (coreError()) { (void)o.tx.ledger.release(index, token); (void)o.tx.ledger.retire(token); return coreError(); }   // the frame is given back all the same
  if (requeue && coreAwake()) return coreError();
  return o.tx.releaseOutput(index,token,nextExtIova,nextSlot,requeue);
}
extern "C" int baldur_video_native_frame_release(uint32_t sid,native::Frame *frame)
{
  return baldur_video_native_frame_release_ext(sid, frame, 0, -1, true);
}
extern "C" void baldur_video_native_cancel(uint32_t sid)
{
  if (!gCoreLock) return;
  CoreHold hold;
  if (NativeOwner *o = decoder(sid)) o->tx.cleanup = true;
}
extern "C" int baldur_video_native_drain(uint32_t sid)
{
  if (!gCoreLock) return -22;
  CoreHold hold;
  if (gSessions.index(sid) < 0) return -22;
  NativeOwner *o = decoder(sid);
  if (!o) return 0;
  if (const int rc = coreAwake()) return rc;
  return o->tx.beginDrain();
}
extern "C" int baldur_video_native_drain_status(uint32_t sid,uint64_t *noOutputToken)
{
  if (!gCoreLock) return -22;
  CoreHold hold;
  if (gSessions.index(sid) < 0) return -22;
  NativeOwner *o = decoder(sid);
  if (!o) return 1;
  auto &tx=o->tx;
  const int status=tx.drainStatus();
  if(status!=2)return status;
  // All FBDs preceding LAST must be copied/released first; no-output does not
  // consume a CVPixelBuffer. Never infer it merely from EBD.
  if(tx.outputCount||!tx.ledger.loansEmpty())return 0;
  for(auto &f:tx.ledger.frames)if(f.phase==stream::Phase::Submitted){
    if(!noOutputToken)return -22;
    *noOutputToken=f.token;
    return tx.retireNoOutput(f.token)?kErrHfi:2;
  }
  return 0;
}

extern "C" int baldur_video_native_close(uint32_t sid)
{
  if (!gCoreLock) return -45;
  CoreHold hold;
  const int index = gSessions.index(sid);
  NativeOwner *owner = index < 0 ? nullptr : gDecoders[index];
  bool loans=false;
  if(owner)for(unsigned i=0;i<stream::Raws;++i)loans|=(owner->loans[i]!=nullptr||owner->loanActive[i]);
  const int start = gSessions.closing(sid,loans);
  if (start) return start; // never free while worker or descriptor consumer owns it
  auto &core = gBringup;
  int rc = 0;
  bool held = false;
  if (owner) {
    // STOP and CLOSE go to the firmware: wake it first. A failed bring-up is taken down below.
    if (owner->attempted) (void)coreAwake();
    const int coreRc = coreError();
    const int sessionRc = owner->error ? owner->error : owner->tx.r.error;
    bool recovered = false;
    if (!coreRc && owner->residentCleanReject && !owner->attempted) {
      rc = 0;
      recovered = true;
      note("V9c cycle end reason resident-layout-rejected session %08x error %d close 0", sid, sessionRc);
    } else if (!coreRc && !sessionRc && owner->attempted) {
      owner->tx.ledger.cancel();
      rc = owner->tx.shutdown(true);
      note("V6 ownership session %08x input-reuse %u raw-reuse %u high-water %u cancelled %u loans %u zc-hits %llu zc-misses %llu zc-evictions %llu",sid,
           owner->tx.ledger.inputReuse,owner->tx.ledger.rawReuse,owner->tx.ledger.highWater,owner->tx.ledger.cancelled,unsigned(loans),
           (unsigned long long)owner->lease.extSlots.hits,(unsigned long long)owner->lease.extSlots.misses,(unsigned long long)owner->lease.extSlots.evictions);
    } else if (!coreRc && sessionRc && owner->prepared && owner->attempted && owner->tx.sessionRecoverable()) {
      // Session-scoped failure on a healthy resident core (e.g. rejected PSC or
      // firmware HFI_ERROR_*): run bounded STOP/CLOSE to fence arena DMA so only
      // this session fails while keeping the VPU resident (Linux iris_common.c).
      owner->tx.ledger.cancel();
      const int closeRc = owner->tx.shutdown(true, true);
      if (!closeRc && (!owner->tx.openSent || owner->tx.r.closed) && !owner->tx.coreFatal &&
          !core.watchdogSeen && !core.rep.fsr) {
        rc = 0;
        recovered = true;
        note("V9c cycle end reason session-error-recovered session %08x error %d close 0", sid, sessionRc);
      } else {
        rc = closeRc ? closeRc : sessionRc;
      }
    } else {
      rc = coreRc ? coreRc : sessionRc;
    }
    if (rc) {
      nativeSnapshot(*owner,false);
      coreFailed(rc);
    }
    if (owner->prepared && !recovered)
      note("V9c cycle end reason %s session %08x status %d",rc?"native-failure":"healthy-session-close",sid,rc);
    held = core.dmaHeld;
    // Only after firmware STOP/CLOSE or core power-off/teardown: unmap -> bank tlbSync -> complete/release.
    const bool fwQuiesced = !core.pst.on || !core.fst.loaded ||
                            !owner->tx.rawStarted || owner->tx.r.stopRaw || owner->tx.r.closed;
    if (!core.quarantineReason || !core.pst.on) {
      const int zcRc = core.unbindAllExternalBuffers(owner->lease, freeZeroCopyPin, fwQuiesced);
      if (zcRc && !rc) {
        rc = zcRc;
        nativeSnapshot(*owner, false);
        coreFailed(rc);
        held = core.dmaHeld;
      }
    } else {
      owner->lease.extSlots.leaked += owner->lease.extSlots.activeCount();
    }
    gVideoStats.zcHits += owner->lease.extSlots.hits;
    gVideoStats.lastCodec = uint32_t(owner->lease.layout.codec);
    gVideoStats.lastW = owner->lease.layout.geo.width;
    gVideoStats.lastH = owner->lease.layout.geo.height;
    gVideoStats.lastN = owner->tx.psc.n;
    gPreviousNative=owner->tx.observation();gPreviousNative.closeRc=rc;
    gPreviousNative.teardownRc=core.teardownRc;gPreviousNative.dmaHeld=held;
    note("V6 native close session %08x result %d ETB %u EBD %u PSC %u decoded %u drain-ack %u LAST %u STOP %u/%u CLOSE %u "
         "teardown %d dma-held %u watchdog %u fault-bits %08x zc-restored %llu zc-leaked %llu zc-tlb-fail %llu",
         sid, rc, owner->tx.r.etb, owner->tx.r.ebd, owner->tx.r.psc,
         owner->tx.r.decoded, unsigned(owner->tx.r.drainAck), unsigned(owner->tx.r.last), unsigned(owner->tx.r.stopRaw),
         unsigned(owner->tx.r.stopInput), unsigned(owner->tx.r.closed), core.teardownRc, unsigned(held),
         unsigned(core.watchdogSeen != 0), core.rep.fsr,
         (unsigned long long)owner->lease.extSlots.restored, (unsigned long long)owner->lease.extSlots.leaked,
         (unsigned long long)owner->lease.extSlots.tlbFailures);
    if (!rc) {
      rc = core.releaseResidentSession(owner->lease);
      if (rc) {
        nativeSnapshot(*owner, false);
        coreFailed(rc);
        held = core.dmaHeld;
      }
    }
    ++(rc || sessionRc ? gVideoStats.decErr : gVideoStats.decOk);
    gVideoStats.decFrames += owner->tx.r.decoded;
    gVideoStats.lastSid = sid;
    gVideoStats.lastRc = rc ? rc : sessionRc;
    gVideoStats.lastDec = owner->tx.r.decoded;
    exportVideoStats();
    // With the core off and its table gone nothing can write to the session's memory any more: give that back after a failure too.
    if (rc && !core.pst.on && !core.dmaHeld) (void)core.releaseResidentSession(owner->lease);
    if (!rc || (!core.pst.on && !core.dmaHeld)) {
      delete owner;
      gDecoders[index] = nullptr;
    } else note("V9c cycle quarantined session %08x status %d dma-held %u no-reopen 1",sid,rc,unsigned(held));
    idleKick();
  } else note("V5 native close session %08x result 0 no-input 1 firmware-open %u DMA 0", sid,unsigned(core.firstHfi));
  // Boot backing stays wired in both cases. Only quarantine poisons the entry.
  gSessions.closed(sid, rc && held);
  return rc;
}

extern "C" uint32_t baldur_video_native_event_seq(void)
{
  return __atomic_load_n(&gIrisIrq.eventGen, __ATOMIC_SEQ_CST);
}

extern "C" void baldur_video_native_wake(void)
{
  irisWake();
}

extern "C" int baldur_video_native_wait(uint32_t seen, uint64_t deadlineUs)
{
  IrisIrq &q = gIrisIrq;
  if (__atomic_load_n(&q.eventGen, __ATOMIC_SEQ_CST) != seen) return 0;
  if (deadlineUs != UINT64_MAX) {
    const uint64_t nowAbs = mach_absolute_time();
    uint64_t nowNs = 0;
    absolutetime_to_nanoseconds(nowAbs, &nowNs);
    const uint64_t now = nowNs / 1000;
    if (now >= deadlineUs) return 3;
    const uint64_t deltaUs = deadlineUs - now;
    const uint64_t clampedUs = deltaUs > (UINT64_MAX / 1000ull) ? (UINT64_MAX / 1000ull) : deltaUs;
    uint64_t deltaAbs = 0, oneUsAbs = 0;
    nanoseconds_to_absolutetime(clampedUs * 1000ull, &deltaAbs);
    nanoseconds_to_absolutetime(1000ull, &oneUsAbs);
    assert_wait_deadline((event_t)(uintptr_t)&q.eventGen, THREAD_UNINT, nowAbs + deltaAbs + oneUsAbs + 1);
  } else {
    // 60 s bounded wakeup (iris_core.h): avoid untimed sleep if an IRQ is lost.
    assert_wait_timeout((event_t)(uintptr_t)&q.eventGen, THREAD_UNINT, 60000u, kMillisecondScale);
  }
  if (__atomic_load_n(&q.eventGen, __ATOMIC_SEQ_CST) != seen) {
    clear_wait(current_thread(), THREAD_AWAKENED);
    return 0;
  }
  const wait_result_t r = thread_block(THREAD_CONTINUE_NULL);
  return (r == THREAD_AWAKENED || __atomic_load_n(&q.eventGen, __ATOMIC_SEQ_CST) != seen) ? 1 : 2;
}

extern "C" uint64_t baldur_video_native_deadline_us(uint32_t sid)
{
  if (!gCoreLock) return UINT64_MAX;
  CoreHold hold;
  NativeOwner *o = decoder(sid);
  return o && !gBringup.residentCollapsed ? o->tx.deadline : UINT64_MAX;   // asleep: nothing is waited for
}

extern "C" uint64_t baldur_video_native_irq_count(void)
{
  return __atomic_load_n(&gIrisIrq.count, __ATOMIC_RELAXED);
}

extern "C" int baldur_video_native_enc_prepare(uint32_t sid, const session::EncParams *params)
{
  if (!baldur_video_native_ready() || !params) return -22;
  session::EncGeometry geom;
  if (!geom.configure(params->width, params->height, params->stage1,
                      params->rateControl == 2 || params->rateControl == 3, params->hevc, params->bitDepth,
                      gArgs.soc == SocProfile::Sm8850))
    return -22;
  CoreHold hold;
  const int index = gSessions.index(sid);
  if (index < 0 || gDecoders[index] || gEncoders[index]) return -22;
  auto *owner = new NativeEncOwner;
  if (!owner) return kErrNoMemory;
  gEncoders[index] = owner;
  auto &d = owner->lease.demand;
  d.mbpf = vload::mbpf(params->width, params->height);
  d.fps = params->fps ? params->fps : vload::kDefaultFps;
  d.stage = params->stage1 ? 1 : 2;
  d.pipes = vppPipesOf(gArgs.soc);
  d.maxInput = geom.raw;   // iris_scale_clocks sizes an encoder's cycles by its raw input frames
  int rc = session::populateEncLayout(owner->lease.layout, geom) ? kOk : kErrNoMemory;
  if (!rc) rc = bringUp(owner->lease, sid);
  owner->residentCleanReject = cleanReject(rc);
  owner->prepared = (rc == 0);
  if (!rc) {
    owner->attempted = true;
    rc = owner->tx.start(sid, *params);
    if (!rc) {
      gSessions.start(sid);
      note("V11 native enc ready session %08x %ux%u layout %u iova %08x sessions %u",
           sid, params->width, params->height, owner->lease.layout.bytes, owner->lease.layout.iovaBase, gBringup.leaseCount());
    }
  }
  if (rc && !owner->residentCleanReject) owner->error = rc;
  return nativeStatus(rc);
}

extern "C" int baldur_video_native_enc_acquire_input(uint32_t sid, uint32_t *index, uint8_t **cpu, uint32_t *capacity)
{
  if (!index || !cpu || !capacity || !gCoreLock) return -22;
  CoreHold hold;
  NativeEncOwner *o = encoder(sid);
  return o ? o->tx.acquireInput(*index, *cpu, *capacity) : -22;
}

extern "C" void baldur_video_native_enc_abort_input(uint32_t sid, uint32_t index)
{
  if (!gCoreLock) return;
  CoreHold hold;
  if (NativeEncOwner *o = encoder(sid)) o->tx.abortInput(index);
}

extern "C" int baldur_video_native_enc_submit_input(uint32_t sid, uint32_t index, uint64_t token, bool forceKeyFrame,
                                                   uint32_t dynamicBitrate, int32_t dynamicGop, uint32_t dynamicColorInfo)
{
  if (!gCoreLock) return -22;
  CoreHold hold;
  NativeEncOwner *o = encoder(sid);
  if (!o) return -22;
  if (const int rc = coreAwake()) return rc;
  return o->tx.submitInput(index, token, forceKeyFrame, dynamicBitrate, dynamicGop, dynamicColorInfo);
}

extern "C" int baldur_video_native_enc_poll(uint32_t sid, native::EncOutput *out)
{
  if (!gCoreLock) return -22;
  CoreHold hold;
  NativeEncOwner *owner = encoder(sid);
  if (!owner) return -22;
  auto &o = *owner;
  if (const int dead = coreError()) return dead;
  if (gBringup.residentCollapsed) return 1;
  const uint32_t wd = __atomic_load_n(&gIrisIrq.watchdog, __ATOMIC_ACQUIRE);
  if (wd) gBringup.watchdogSeen |= wd;
  const unsigned delivered = gBringup.router.delivered;
  const int rc = o.tx.pump();
  if (gBringup.router.delivered != delivered) irisWake();
  if (rc) return rc;
  if (!out) return 1;
  session::EncOutput f;
  if (!o.tx.popOutput(f)) return 1;
  const auto *b = o.lease.layout.find(session::Bitstream, f.index);
  if (!b || f.offset > b->capacity || f.bytes > b->capacity - f.offset) return kErrHfi;
  out->cpu = o.lease.layout.cpu + b->off + f.offset;
  out->bytes = f.bytes;
  out->index = f.index;
  out->flags = f.flags;
  out->token = f.token;
  return 0;
}

extern "C" int baldur_video_native_enc_release_output(uint32_t sid, uint32_t index)
{
  if (!gCoreLock) return -22;
  CoreHold hold;
  NativeEncOwner *o = encoder(sid);
  if (!o) return -22;
  if (const int rc = coreAwake()) return rc;
  return o->tx.releaseOutput(index);
}

extern "C" void baldur_video_native_enc_cancel(uint32_t sid)
{
  if (!gCoreLock) return;
  CoreHold hold;
  if (NativeEncOwner *o = encoder(sid)) o->tx.cleanup = true;
}

extern "C" int baldur_video_native_enc_close(uint32_t sid)
{
  if (!gCoreLock) return -45;
  CoreHold hold;
  const int index = gSessions.index(sid);
  NativeEncOwner *owner = index < 0 ? nullptr : gEncoders[index];
  const int start = gSessions.closing(sid, false);
  if (start) return start;
  auto &core = gBringup;
  int rc = 0;
  bool held = false;
  if (owner) {
    if (owner->attempted) (void)coreAwake();
    const int coreRc = coreError();
    const int sessionRc = owner->error ? owner->error : owner->tx.stats.error;
    bool recovered = false;
    if (!coreRc && owner->residentCleanReject && !owner->attempted) {
      rc = 0;
      recovered = true;
      note("V11 enc cycle end reason resident-layout-rejected session %08x error %d close 0", sid, sessionRc);
    } else {
      rc = coreRc ? coreRc : sessionRc;
      if (!rc && owner->attempted) rc = owner->tx.shutdown();
      if (rc) coreFailed(rc);
    }
    held = core.dmaHeld;
    note("V11 native enc close session %08x result %d raw %u/%u bs %u/%u stop %u/%u close %u teardown %d",
         sid, rc, owner->tx.stats.rawQueued, owner->tx.stats.rawDone,
         owner->tx.stats.bsQueued, owner->tx.stats.bsDone,
         unsigned(owner->tx.stats.stopRawAck), unsigned(owner->tx.stats.stopBsAck),
         unsigned(owner->tx.stats.closeAck), core.teardownRc);
    if (!rc) {
      rc = core.releaseResidentSession(owner->lease);
      if (rc && !recovered) {
        coreFailed(rc);
        held = core.dmaHeld;
      }
    }
    if (rc && !core.pst.on && !core.dmaHeld) (void)core.releaseResidentSession(owner->lease);
    if (!rc || (!core.pst.on && !core.dmaHeld)) { delete owner; gEncoders[index] = nullptr; }
    ++(rc ? gVideoStats.encErr : gVideoStats.encOk);
    exportVideoStats();
    idleKick();
  }
  gSessions.closed(sid, rc && held);
  return rc;
}

extern "C" uint64_t baldur_video_native_enc_deadline_us(uint32_t sid)
{
  if (!gCoreLock) return UINT64_MAX;
  CoreHold hold;
  NativeEncOwner *o = encoder(sid);
  return o && !gBringup.residentCollapsed ? o->tx.deadlineUs() : UINT64_MAX;
}

// ------------------------------------------------------------------------------------------------------------ the driver
// In the registry for its properties only: baldur-video-stats, -diag, -bringup, -survey, -first-error.
class BaldurVideo : public IOService {
  OSDeclareDefaultStructors(BaldurVideo)
};
OSDefineMetaClassAndStructors(BaldurVideo, IOService)

namespace {
IOService *publishObject()
{
  IOService *root = IOService::getPlatform();
  BaldurVideo *o = OSTypeAlloc(BaldurVideo);
  if (!o || !root || !o->init() || !o->attach(root)) {
    OSSafeReleaseNULL(o);
    return nullptr;
  }
  if (!o->start(root)) {
    o->detach(root);
    o->release();
    return nullptr;
  }
  o->registerService();
  return o;   // for the whole boot
}

void survey()
{
  unsigned loads = 0;
  Clocks c;
  stage(1, "GCC video branches (read only)");
  surveyGcc(c, load, &loads, gArgs.soc);
  reportGcc(c);
  stage(2, gArgs.cc ? "VIDEO_CC behind GCC's video AHB (read only)" : "VIDEO_CC skipped (baldur-video-cc=0)");
  surveyVideoCc(c, load, gArgs.cc, &loads, gArgs.soc);
  if (c.ccRead) reportVideoCc(c);
  note("gate: %s", c.why);
  Core r;
  if (c.controller) {
    stage(3, "the core's controller registers (and the codec's idle words when its domain is on), read only");
    r = surveyCore(c, load, &loads);
  } else {
    stage(3, "the core skipped: its gate is closed");
  }
  reportCore(c, r);
  const CoreState s = coreState(c, r);
  note("core: %s: %s", coreStateName(s), coreVerdict(s));
  SmmuSurvey m;
  if (gArgs.smmu) {
    stage(4, gArgs.soc == SocProfile::Sm8850
                 ? (gArgs.smmu >= 2 ? "SMMU streams 0x1940-0x194f/0x1a20-0x1a21 and their banks (read only)"
                                    : "SMMU streams 0x1940-0x194f/0x1a20-0x1a21 (global pages, read only)")
                 : (gArgs.smmu >= 2 ? "SMMU streams 0x1940-0x194f and their banks (read only)"
                                    : "SMMU streams 0x1940-0x194f (global pages, read only)"));
    m = surveySmmu(gArgs.smmu, [](uint32_t off) { return load(kSmmu + off); }, gArgs.soc);
    reportSmmu(m);
  }
  Carveout fw;
  if (gArgs.carveout) {
    stage(5, "the firmware carveout's first words (read only; memory XNU does not own)");
    fw = surveyCarveout(load, &loads, gArgs.soc);
    note("carveout %#llx: %08x %08x %08x %08x %08x %08x %08x %08x: %s", (unsigned long long)carveoutOf(gArgs.soc), fw.words[0],
         fw.words[1], fw.words[2], fw.words[3], fw.words[4], fw.words[5], fw.words[6], fw.words[7], carveoutVerdict(fw));
  }
  char summary[240];
  summarize(c, r, m, summary, sizeof summary);
  if (gVideoService) gVideoService->setProperty("baldur-video-survey", summary);
  note("summary: %s", summary);
  for (uint32_t i = 1; gArgs.repeat && i <= gArgs.samples; ++i) {
    IOSleep(gArgs.repeat * 1000);
    unsigned again = 0;
    const Clocks k = surveyClocks(load, gArgs.cc, &again, gArgs.soc);
    note("sample %u (+%u s): gcc ahb %08x axi0 %08x axi1 %08x; mvs0c gdsc %08x mvs0 gdsc %08x pll0 mode %08x mvs0 %08x", i, i * gArgs.repeat,
         k.gccAhb, k.gccAxi0, k.gccAxi1, k.mvs0cGdsc, k.mvs0Gdsc, k.pllMode, k.mvs0);
  }
  stage(6, "done");
  note("done: %llu MMIO loads, %llu stores; %u pages mapped, %u map failures", (unsigned long long)gLoads, (unsigned long long)gStores,
       gPageCount, gMapFailures);
}

// One of upstream's levels 2-5: ends with the core off, its firmware stopped and its memory freed.
int step(uint32_t level)
{
  Options o;
  o.soc = gArgs.soc;
  o.level = level;
  o.cycles = gArgs.cycles;
  o.holdMs = gArgs.holdMs;
  o.idleMs = gArgs.idleMs;
  o.resumes = level == 4 ? gArgs.resumes : 0;
  o.unload = gArgs.unload != 0;
  o.stop = int(gArgs.stop);
  o.mmcxFloor = gArgs.mmcxFloor;
  o.mxcFloor = kDisplayFloor;
  gArgs.level = level;
  note("step %u: writes start here; every register write is logged the first time", level);
  const uint64_t loads0 = gLoads, stores0 = gStores;
  const int rc = gBringup.run(o);
  if (gVideoService) gVideoService->setProperty("baldur-video-bringup", gBringup.rep.summary);
  note("step %u %s: %s", level, rc ? "FAILED" : "ok", gBringup.rep.summary);
  note("step %u: %llu loads, %llu stores (%u distinct); %u pages mapped, %u map failures; %u votes; power %s, memory %s", level,
       (unsigned long long)(gLoads - loads0), (unsigned long long)(gStores - stores0), gBringup.log.logged, gPageCount, gMapFailures,
       gBringup.votes.requests, gBringup.pst.on ? "STILL ON" : "off", gBringup.dmaHeld ? "STILL HELD" : "freed");
  return rc ? rc : gBringup.pst.on || gBringup.dmaHeld ? kErrOffCheck : kOk;
}

void driverThread(void *, wait_result_t)
{
  thread_set_thread_name(current_thread(), "baldur-video");
  const uint32_t asked = gArgs.level;
  note("start: baldur-video=%u fix=%u step=%u idle-ms=%u floor=%#x firmware-in-kernel %u bytes; Iris %#llx VIDEO_CC %#llx INTID %u streams "
       "%#x/%#x/%#x/%#x carveout %#llx", asked, unsigned(baldurvideo::gFix) + baldurvideo::gRoom + baldurvideo::gJump, gArgs.step, gArgs.idleMs, gArgs.mmcxFloor, baldur_video_fw_len,
       (unsigned long long)sm8850::kIris, (unsigned long long)sm8850::kVideoCc, kIrisIntid, sm8850::kStreams[0], sm8850::kStreams[1],
       sm8850::kStreams[2], sm8850::kStreams[3], (unsigned long long)sm8850::kCarveout);
  flushLog();
  if (gArgs.delay) IOSleep(gArgs.delay * 1000);
  gVideoService = publishObject();
  newCore();
  if (asked == 1) {
    survey();
    unmapAll();
    return;
  }
  if (gArgs.step >= 2) {
    survey();
    if (const int rc = step(gArgs.step)) {
      note("step FAILED: %d (%s): VideoToolbox is not told of this decoder, macOS decodes in software", rc, errorName(rc));
      return;   // register pages stay mapped: a kept core may still be looked at
    }
    newCore();
  }
  gCoreLock = IOLockAlloc();
  if (!gCoreLock || !scmReady()) {
    note("FAILED: no locks");
    return;
  }
  gArgs.level = 6;
  gBringup.dmaHeld = gHw.dmaAllocCore(gBringup.dma);
  thread_t idle = nullptr;
  if (!gBringup.dmaHeld || kernel_thread_start(idleThread, nullptr, &idle) != KERN_SUCCESS) {
    note("FAILED: no %s: VideoToolbox is not told of this decoder", gBringup.dmaHeld ? "thread" : "memory");
    gArgs.level = 0;   // native_ready() stays false
    return;
  }
  thread_deallocate(idle);
  const int vt = baldur_video_vt_attach(gArgs.vt != 0);
  if (!gArgs.vt) {
    note("ready, not published (baldur-video-vt=0); sysctl kern.baldur_video_vt=1 publishes it");
    return;
  }
  note("VideoToolbox service %s (%d); the core stays off until a process opens a decoder; processes that asked before now do not see it",
       vt ? "FAILED" : "published", vt);
}
}  // namespace

// Encoding is upstream's and untested on this SoC: VideoToolbox is not told of it unless baldur-video-enc=1.
extern "C" bool baldur_video_encoder_wanted(void) { return gArgs.enc != 0; }

extern "C" void baldur_video_log(const char *format, ...)
{
  va_list ap;
  va_start(ap, format);
  vnote(format, ap);
  va_end(ap);
}

extern "C" void baldur_video_start(void)
{
  static volatile uint32_t once;
  uint32_t level = 0;
  if (!PE_parse_boot_argn("baldur-video", &level, sizeof level) || !level || __atomic_exchange_n(&once, 1u, __ATOMIC_ACQ_REL)) return;
  readArgs(level > 2 ? 2 : level);
  thread_t t = nullptr;
  if (kernel_thread_start(driverThread, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
  else note("FAILED: no thread");
}
