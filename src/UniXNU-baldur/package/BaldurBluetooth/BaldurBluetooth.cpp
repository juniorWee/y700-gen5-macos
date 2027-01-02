// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bluetooth of the Lenovo Legion Y700 Gen 5 (TB323FU, SM8850P): the WCN7860's Bluetooth side on QUPv3 wrapper 3 engine 5 (UART at 0x1994000,
// gpio24..27) for the unmodified bluetoothd and BlueTool of macOS 27.3. Facts and their sources: BtHw.h; what it does and needs:
// docs/baldur-bluetooth.md.
//
// Origin: UniXNU-xiaomipad8pro commit 3365412ecd7b by way of onepluspad-2pro-macos v0.14.1, drivers/soc/bluetooth/Sm8750Bluetooth.cpp, with
// parts of legion-y700-gen4-macos and UniXNU-iceland (UPSTREAM). Reworked: a plain object with its own thread instead of an IOKit driver
// class, the power side is package/BaldurWifi's, four routes to a running controller, other clocks, pins and firmware partitions.
//
// The way: baldur_bluetooth_start returns at once; the thread publishes the service "bluetooth" and /dev/cu.BLTH, surveys the hardware (loads
// only), powers the chip, starts the UART, loads the firmware from the tablet's own partition, gives the unit its address and has the Bluetooth
// daemons started again that ran before all this ("the daemons"). From then on it carries H4 packets between the UART and /dev/cu.BLTH;
// BtHciShim.h answers Apple's Broadcom vendor commands on the way. The first failure leaves everything safe (BtBringup.h safeOff) and Bluetooth
// off; the next client that opens the device starts it again, three times at most.
//
// Boot arguments:
//   baldur-bt=0 (or absent)  nothing at all
//   baldur-bt=1              look only: clocks, pins, the engine's registers if its clocks run, the rails; nothing is written
//   baldur-bt=2              the whole driver
//   baldur-bt=3              the same, but goes on when the power sequencer reports a failed rail vote
//   baldur-bt-try=1..4       one route only: 1 as Linux, 2 TLV patch, 3 peripheral side first at 8 Mbit/s, 4 at 115200
//   baldur-bt-nvm=<id>       this board id's NVM file instead of the reported one (0: brhbtnv20.bin)
//   baldur-bt-raw=1          no HCI shim, transport-encoding 1: for a host stack that speaks Qualcomm (QcaBluetooth's Type 0 bluetoothd)
//   baldur-bt-delay=<s>      seconds to wait before the hardware is touched
//   baldur-bt-fix=1          the HCI shim's corrections of 27 December 2026: a scan's duplicate filter from its own byte, LE Connection
//                            Update Complete always in the event mask, a refused scan stop leaves the scan on (UPSTREAM)
//   baldur-bt-sleep=<bits>   1 the chip sleeps whenever nobody has anything to say, as in Android and Linux; without it its firmware is told never to sleep,
//                            and it stays awake day and night. 2 before the tablet sleeps it stops listening for devices and calling, and goes on afterwards
//                            (BtRadio.h). Live: debug.baldur_bt_sleep (1 can only be taken back and given again in a chip that was started with it);
//                            debug.baldur_bt_sleeps says how it goes
//   icebt_le_fast=0          leaves the connection intervals that macOS asks LE devices for (BtLeAssist.h)
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <string.h>
#include <sys/errno.h>
#if __has_include(<new>)
#include <new>
#else   // the kernel has none; the compiler puts nothing in its place for this form
void *operator new(size_t, void *) noexcept;
#endif
#include "BaldurWcnPower.h"
#include "../BaldurQcom/ClockVotes.h"
#include "../BaldurPlatform/BaldurSwitch.h"
#include "BtAddress.h"
#include "BtBringup.h"
#include "BtDaemons.h"
#include "BtFirmware.h"
#include "BtHciShim.h"
#include "BtHw.h"
#include "BtLeAssist.h"
#include "BtRadio.h"
#include "BtTransport.h"
#include "BtUartIrq.h"
#include "GeniUart.h"
#include "HciH4.h"
#include "QcaCodec.h"

extern "C" {
void baldur_bluetooth_start(void);
void boot_log_flush_now(void) __attribute__((weak_import));   // package/BootLog.c: the log so far, to flash
boolean_t ml_set_interrupts_enabled(boolean_t enable);
}

using namespace baldurbt;

namespace {

void note(const char *format, ...) __attribute__((format(printf, 1, 2)));
void note(const char *format, ...)
{
  char line[420];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(line, sizeof line, format, arguments);
  va_end(arguments);
  IOLog("BALDUR Bluetooth: %s\n", line);
}
void flushLog()
{
  if (&boot_log_flush_now) boot_log_flush_now();
}

inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}
inline void wr32(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]\n dsb sy" : : "r"(v), "r"(a) : "memory"); }

uint64_t nowUs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000;
}

constexpr unsigned kMaxFailures = 3;      // climbs in a row that ended without a controller; then the driver stays off
constexpr unsigned kDetailedRuns = 3;     // climbs that are logged step by step
constexpr unsigned kKinds = 96;
constexpr unsigned kMaxDaemons = 6;
constexpr unsigned kGoSeconds = 300;      // so long the early half waits for baldur_bluetooth_start
constexpr unsigned kOpenSeconds = 60;     // so long after the controller is up somebody should have opened the device
constexpr uint32_t kSleepChip = 1, kSleepJobs = 2;      // baldur-bt-sleep
constexpr uint64_t kHostIdleUs = 2000000;               // nothing sent for so long: the chip may sleep (Linux's IBS_HOST_TX_IDLE_TIMEOUT_MS)
constexpr uint64_t kOwnMostUs = 400000;                 // the driver's own commands before a sleep: a millisecond each, but a lost wake-up of the chip costs 100

struct Daemon {
  const char *name;
  int pid;
};

struct Driver {
  uint32_t level = 0;
  bool raw = false;                       // baldur-bt-raw
  int nvmId = -1, only = -1;
  uint32_t delay = 0;

  IOLock *lock = nullptr;                 // everything below, and the UART
  bool want = false, powerRequest = false;
  int bootError = EAGAIN;                 // EAGAIN: a bring-up is due or runs; 0: up; else why it is down
  unsigned runs = 0, failures = 0;
  bool transport = false;
  IOService *radio = nullptr;
  Daemon old[kMaxDaemons] = {};           // the Bluetooth daemons that ran before the service was described
  unsigned olds = 0;
  uint64_t openBy = 0;                    // when the log says that nobody came; 0: somebody did

  uintptr_t win[kWinCount] = {};
  uint32_t loads = 0, writes = 0, refused = 0;
  const char *kind[kKinds] = {};
  unsigned kinds = 0;

  // One firmware file, whole, while it is sent.
  char fwName[24] = {};
  uint8_t *fwData = nullptr;
  uint32_t fwBytes = 0;

  uint8_t address[6] = {};
  Route route = Route::mainline;          // the one that worked last
  Bringup b;
  uint8_t *nvm = nullptr;                 // kNvmMaxBytes
  uint8_t *stream = nullptr;              // BALDUR_BT_TTY_FIFO_BYTES: received, not yet taken by the client
  size_t observed = 0;                    // of it: already counted

  BtHciShim shim;
  BtRadio radioJobs;                      // what the controller does by itself
  uint32_t sleeps = 0;                    // baldur-bt-sleep, debug.baldur_bt_sleep
  struct Night {
    unsigned count = 0, chip = 0;         // sleeps of the tablet, and in how many of them the chip had said that it sleeps too
    unsigned jobs = 0, refused = 0, lost = 0;   // the last one: jobs stopped, commands the controller refused, and jobs that did not start again
    unsigned chipMs = 0, pauseUs = 0, resumeUs = 0, had = 0;
    bool slept = false;
    uint64_t backAt = 0;                  // the line is back, the jobs not all yet
  } night;
  BtLeAssist le;
  BtUartIrq irq;
  H4Decoder counter;                      // follows the controller's packets for the log only
  bool session = false;                   // a client has the device open
  H4Cursor cursor;                        // where in its packets the stream to the client stands
  bool starting = false;                  // the client came in the middle of one: its rest is not for it
  uint64_t sessionTx = 0, sessionRx = 0, sessionUs = 0;
  uint64_t txPackets = 0, rxPackets = 0, completions = 0, reports = 0, delivered = 0, links = 0, linkLines = 0;
  uint64_t statsAt = 0, statsTx = 0, statsRx = 0;
  uint32_t statsPauseS = 10;
};
Driver *gD;
uint32_t gStarted, gGo;
// A sleep in which the serial engine may lose its clocks: asked for by package/BaldurIdle, carried out by the worker, who alone uses the line.
enum : uint32_t { kRestNone, kRestIs, kRestRefused, kRestReturns };
uint32_t gWorking, gRestAsked, gRest;
const char *gRestWhy;
uint64_t gRestLook;                       // while it rests it looks so often whether it still should: a lost wake-up costs 20 ms

bool detailed() { return gD->runs <= kDetailedRuns; }

// ------------------------------------------------------------------------------------------------------------ the windows
constexpr const char *kWinName[kWinCount] = {"gcc", "tlmm", "se5", "qup3"};

bool mapWindows()
{
  for (unsigned i = 0; i < kWinCount; ++i) {
    if (gD->win[i]) continue;
    IODeviceMemory *m = IODeviceMemory::withRange(kWinBase[i], kWinBytes[i]);
    IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;   // for the life of the system
    if (m) m->release();
    if (!map) {
      note("cannot map the %s window (%#llx + %#llx)", kWinName[i], kWinBase[i], kWinBytes[i]);
      return false;
    }
    gD->win[i] = uintptr_t(map->getVirtualAddress());
  }
  return true;
}

bool inside(unsigned win, uint32_t off)
{
  if (win < kWinCount && gD->win[win] && !(off & 3) && uint64_t(off) + 4 <= kWinBytes[win]) return true;
  if (++gD->refused <= 8) note("refused an access outside the %s window: +%#x", win < kWinCount ? kWinName[win] : "?", off);
  return false;
}

// The survey's loads by physical address: all of them lie in the four windows.
uint32_t load(uint64_t pa)
{
  for (unsigned i = 0; i < kWinCount; ++i)
    if (pa >= kWinBase[i] && pa - kWinBase[i] < kWinBytes[i]) {
      if (!inside(i, uint32_t(pa - kWinBase[i]))) return 0xffffffffu;
      ++gD->loads;
      return rd32(gD->win[i] + uintptr_t(pa - kWinBase[i]));
    }
  ++gD->refused;
  return 0xffffffffu;
}

// ----------------------------------------------------------------------------------------------- BtBringup.h's view of the hardware
uint32_t hwRead(void *, unsigned win, uint32_t off) { return inside(win, off) ? rd32(gD->win[win] + off) : 0xffffffffu; }

// Every kind of write is logged once, by what it is. The TX FIFO's words are never logged: the unit's address is among them.
void hwWrite(void *, unsigned win, uint32_t off, uint32_t value, const char *what)
{
  if (!inside(win, off)) return;
  wr32(gD->win[win] + off, value);
  ++gD->writes;
  for (unsigned i = 0; i < gD->kinds; ++i)
    if (gD->kind[i] == what) return;
  if (gD->kinds == kKinds) return;
  gD->kind[gD->kinds++] = what;
  if (win == kWinSe && off == kTxFifo) note("write %s+%#x: %s", kWinName[win], off, what);
  else note("write %s+%#x = %08x: %s", kWinName[win], off, value, what);
}

// Only for the GCC vote word 0x152018: the touch driver and the PCIe code have votes of their own in it (ClockVotes.h).
uint32_t voteWord(unsigned win, uint32_t off, uint32_t add, uint32_t take, const char *what)
{
  if (!inside(win, off)) return 0;
  const uintptr_t at = gD->win[win] + off;
  uint32_t before, now;
  {
    const BaldurClockVotes turn;
    before = rd32(at);
    wr32(at, (before | add) & ~take);
    now = rd32(at);
  }
  ++gD->writes;
  if (!gRestAsked) note("write %s+%#x = %08x | %08x -> %08x: %s", kWinName[win], off, before, add, now, what);
  return now;
}
uint32_t hwSetBits(void *, unsigned win, uint32_t off, uint32_t bits, const char *what) { return voteWord(win, off, bits, 0, what); }
uint32_t hwClearBits(void *, unsigned win, uint32_t off, uint32_t bits, const char *what) { return voteWord(win, off, 0, bits, what); }
void hwUdelay(void *, unsigned us) { IODelay(us); }
void hwMsleep(void *, unsigned ms) { IOSleep(ms); }
uint64_t hwNow(void *) { return nowUs(); }

// The first steps of an attempt are the ones that can stop the machine (a block without a clock): the log goes to flash before each.
void hwStep(void *, int step, const char *what)
{
  if (!detailed()) return;
  note("step %d: %s", step, what);
  if (step < kStepVersion) flushLog();
}

int hwPower(void *, bool on)
{
  if (!on) return iceland_wcn_bt_reset(false);
  const int rc = iceland_wcn_power_get(ICELAND_WCN_BT);   // the rails once; BT_EN low 100 ms, high, 100 ms
  if (!rc) return 0;
  note("the power sequencer reports %d", rc);
  iceland_wcn_power_dump("bt");
  if (rc == -5 && gD->level >= 3) {
    note("baldur-bt=3: going on all the same");
    return 0;
  }
  return rc;
}
const Hw kHw = {nullptr, hwRead, hwWrite, hwSetBits, hwClearBits, hwUdelay, hwMsleep, hwNow, hwPower, nullptr, hwStep};

// ------------------------------------------------------------------------------------------------------------ the firmware
void fwDrop()
{
  baldur_bluetooth_fw_free(gD->fwData, gD->fwBytes);
  gD->fwData = nullptr;
  gD->fwBytes = 0;
  gD->fwName[0] = 0;
}
int fwHold(const char *name)
{
  if (gD->fwData && !strcmp(gD->fwName, name)) return 0;
  fwDrop();
  const char *from = "";
  const uint64_t t0 = nowUs();
  const int rc = baldur_bluetooth_fw_load(name, kFirmwareMaxBytes, &gD->fwData, &gD->fwBytes, &from);
  if (rc) {
    note("firmware %s: %s", name, baldur_bluetooth_fw_error(rc));
    return rc;
  }
  strlcpy(gD->fwName, name, sizeof gD->fwName);
  if (detailed()) note("firmware %s: %u bytes from %s in %llu ms", name, gD->fwBytes, from, (nowUs() - t0) / 1000);
  return 0;
}
int fwSize(void *, const char *name, uint32_t *bytes)
{
  const int rc = fwHold(name);
  if (!rc) *bytes = gD->fwBytes;
  return rc;
}
int fwRead(void *, const char *name, uint32_t offset, uint8_t *to, uint32_t n)
{
  const int rc = fwHold(name);
  if (rc) return rc;
  if (offset > gD->fwBytes || n > gD->fwBytes - offset) return -1;
  memcpy(to, gD->fwData + offset, n);
  return 0;
}
const FwIo kFwIo = {nullptr, fwSize, fwRead};

// ------------------------------------------------------------------------------------------------------------ the reports
void reportClocks(const Clocks &c)
{
  note("GCC votes 0x152018 %08x (ours %08x: %s); m-ahb %08x s-ahb %08x core %08x core2x %08x se5 %08x: the engine is %s", c.vote, kVoteBits,
       (c.vote & kVoteBits) == kVoteBits ? "set" : "not all set", c.cbcr[kBrMAhb], c.cbcr[kBrSAhb], c.cbcr[kBrCore], c.cbcr[kBrCore2x],
       c.cbcr[kBrSe], c.seOn ? "clocked" : "NOT clocked");
  note("SE5 clock source cmd %08x cfg %08x m %08x n %08x d %08x = %u Hz; dfs %08x (%s) %u %u %u %u %u %u %u %u Hz", c.rcgCmd, c.rcgCfg, c.rcgM,
       c.rcgN, c.rcgD, c.rcgHz, c.dfsCmd, c.dfs ? "on" : "off", c.dfsHz[0], c.dfsHz[1], c.dfsHz[2], c.dfsHz[3], c.dfsHz[4], c.dfsHz[5],
       c.dfsHz[6], c.dfsHz[7]);
}
void reportPins(const Pins &p)
{
  for (unsigned i = 0; i < kPinCount; ++i) {
    const PinDecode d = decodePin(p.pin[i].cfg, p.pin[i].io);
    note("gpio%u %s: %08x %08x: function %u, pull %s, %u mA, output %s, in %u%s", kPins[i].gpio, kPins[i].name, p.pin[i].cfg, p.pin[i].io,
         d.function, pullName(d.pull), d.driveMa, d.outputEnable ? "on" : "off", d.in, i > kPinRx ? "" : pinAsDt(kPins[i], d) ? " (UART)" : " (parked)");
  }
}
void reportSe(const Se &s)
{
  if (!s.read) {
    note("the engine's registers are not read: its clocks are off");
    return;
  }
  const FwRevision fw = decodeFwRevision(s.fwRevision);
  const Fifo tx = decodeFifo(s.hwParam0, s.qupVersion), rx = decodeFifo(s.hwParam1, s.qupVersion);
  note("QUP version %08x; SE5 firmware %08x: protocol %u (%s); FIFO interface %s (%08x); tx %u x %u bits, rx %u x %u bits; DMA mode %08x",
       s.qupVersion, s.fwRevision, fw.protocol, fw.protocol == kProtoUart ? "UART" : "NOT UART", (s.ifDisable & kFifoIfDisable) ? "OFF" : "on",
       s.ifDisable, tx.depth, tx.widthBits, rx.depth, rx.widthBits, s.dmaMode);
  note("SE5 status %08x m clk %08x select %u tx trans %08x rfr %08x m irq %08x s irq %08x irq en %08x tx fifo %08x rx fifo %08x ios %08x", s.status,
       s.mClk, s.clkSel & 7u, s.txTrans, s.manualRfr, s.mIrqStatus, s.sIrqStatus, s.seIrqEn, s.txFifoStatus, s.rxFifoStatus, s.ios);
}
// Loads only. The engine's block is read only when all five of its branches run without hardware gating.
void survey()
{
  note("survey (nothing is written)");
  flushLog();
  const Clocks c = surveyClocks(load, false);
  reportClocks(c);
  reportPins(surveyPins(load));
  if (c.seOn) {
    note("survey: reading the engine (0x1994000) and its wrapper (0x19c0000)");
    flushLog();
  }
  reportSe(surveySe(c, load));
  iceland_wcn_power_dump("bt survey");
}

void reportUart(const UartState &u, const Port &p)
{
  note("UART: votes %08x -> %08x; branches %08x %08x %08x %08x %08x after %u polls", u.voteBefore, u.voteAfter, u.cbcr[kBrMAhb],
       u.cbcr[kBrSAhb], u.cbcr[kBrCore], u.cbcr[kBrCore2x], u.cbcr[kBrSe], u.branchPolls);
  if (!u.clocked) return;
  note("UART: QUP %08x, firmware %08x (protocol %u), FIFO interface %s, tx %u rx %u words; left behind: status %08x dma %08x tx fifo %08x",
       u.qupVersion, u.fwRevision, decodeFwRevision(u.fwRevision).protocol, (u.ifDisable & kFifoIfDisable) ? "OFF" : "on", u.tx.depth, u.rx.depth,
       u.statusBefore, u.dmaBefore, u.txFifoBefore);
  note("UART: source %s %u -> %u Hz (cfg %08x -> %08x, %u polls), / %u / %u = %u baud (%d ppm)", u.dfs ? "DFS level" : "RCG", u.rcgHzBefore,
       u.clock.sourceHz, u.rcgCfgBefore, u.rcgCfgAfter, u.rcgPolls, u.clock.divider, u.clock.sampling, u.clock.baud, u.clock.errorPpm);
  note("UART: pins %08x %08x %08x %08x; ios %08x: rx line %u, CTS %s after %u ms; %u bytes drained; now %u baud, %u words of an old command flushed",
       u.pinCfg[0], u.pinCfg[1], u.pinCfg[2], u.pinCfg[3], u.ios, (u.ios & kIosRx) != 0,
       (u.ios & kIosCts) ? "high (the chip is not ready; ignored)" : "low (the chip is ready)", u.ctsMs, u.drained, p.baud, p.flushedWords);
}

void reportSetup(const SetupResult &r, const Port &p, Route route)
{
  if (route == Route::peripheral)
    note("controller: peripheral side: version %02x speed %02x arbitration %02x reset %02x TME-L %02x version %02x activation %02x (ff: not reached), "
         "notifications %02x, last file %s; its NVM: hci %02x -> %02x, sleep %02x %02x -> %02x %02x", r.peri[0], r.peri[1], r.peri[2], r.peri[3], r.peri[4],
         r.peri[5], r.peri[6], r.periNotes, r.periFile, r.periNvm.hciBefore, r.periNvm.hciAfter, r.periNvm.sleepBefore[0], r.periNvm.sleepBefore[1],
         r.periNvm.sleepAfter[0], r.periNvm.sleepAfter[1]);
  if (r.version.soc)
    note("controller: product %08x soc %08x rom %04x patch %04x, %u baud", r.version.product, r.version.soc, r.version.rom, r.version.patch, r.baud);
  if (r.rampatch[0])
    note("controller: rampatch %s%s, %u bytes, %u segments, %s mode %u; patch configuration %s", r.rampatch, r.rampatchOther ? " (the other form)" : "",
         r.rampatchPlan.bytes, r.rampatchPlan.segments, r.rampatchPlan.kind == FwKind::elf ? "ELF" : "TLV", r.rampatchPlan.mode,
         r.patchConfig == 1 ? "not sent" : setupErrorName(r.patchConfig));
  if (r.nvm[0])
    note("controller: board id %04x%s; NVM %s%s, %u bytes, %u segments, %u tags; hci %02x -> %02x, baud code %02x -> %02x, sleep %02x %02x -> %02x "
         "%02x%s%s", r.boardId, r.boardIdRead ? "" : " (NOT read)", r.nvm, r.nvmFallback ? " (no file for this id)" : "", r.nvmPlan.bytes,
         r.nvmPlan.segments, r.nvmInfo.tags, r.nvmInfo.hciBefore, r.nvmInfo.hciAfter, r.nvmInfo.baudBefore, r.nvmInfo.baudAfter,
         r.nvmInfo.sleepBefore[0], r.nvmInfo.sleepBefore[1], r.nvmInfo.sleepAfter[0], r.nvmInfo.sleepAfter[1], r.nvmInfo.why ? "; " : "",
         r.nvmInfo.why ? r.nvmInfo.why : "");
  if (r.build[0]) note("controller: firmware \"%s\"", r.build);
  if (r.addressRead)
    note("controller: started with %s; the unit's own address %s", r.addressIsNvmDefault ? "the NVM's default address" : "another address",
         r.addressRewritten ? "set, lost by the reset, set again" : r.addressKept ? "set, kept over a reset" : r.addressSet ? "set" : "NOT set");
  if (r.local.hci || r.local.lmp)
    note("controller: HCI %u.%04x LMP %u.%04x manufacturer %04x", r.local.hci, r.local.hciRevision, r.local.lmp, r.local.lmpSubversion,
         r.local.manufacturer);
  note("controller: %u segment answers, %u repeats, %u other events; %llu bytes sent, %llu received; TX timeouts %u, cancels %u, aborts %u, line errors "
       "%u, breaks %u, dropped %u; in-band sleep bytes %u, wakes of the chip answered %u", r.acks, r.repeats, r.unmatched, p.txBytes, p.rxBytes, p.txTimeouts, p.cancels,
       p.aborts, p.rxErrors, p.rxBreaks, p.droppedPackets, p.ibs, p.ibsAcks);
}

void report(void *, const Bringup &b, Route route, unsigned attempt, int rc)
{
  if (detailed()) {
    if (b.uart.voteAfter) reportUart(b.uart, b.port);
    if (b.uart.pinsMuxed || b.setup.step) reportSetup(b.setup, b.port, route);
  }
  if (!rc) {
    note("attempt %u (%s): the controller is up", attempt, routeName(route));
    return;
  }
  note("attempt %u (%s): FAILED at step %d: %s%s%s (last opcode %04x, status %02x, hardware error %02x)", attempt, routeName(route), -b.step,
       bringupErrorName(rc), rc == kBtSetup ? ": " : "", rc == kBtSetup ? setupErrorName(b.setup.error) : "", b.setup.lastOpcode, b.setup.lastStatus,
       b.setup.hardwareError);
  flushLog();
}

// ------------------------------------------------------------------------------------------------------------ what macOS sees
void readAddress()
{
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
  if (!id || !deriveAddress(static_cast<const uint8_t *>(id->getBytesNoCopy()), id->getLength(), gD->address)) {
    static const uint8_t seed[] = "TB323FU-baldur";
    note("no usable /chosen unique-chip-id: a fixed address, the same on every tablet of this kind");
    (void)deriveAddress(seed, sizeof seed - 1, gD->address);
  }
  if (chosen) chosen->release();
}

// The transport number decides what BlueTool does when bluetoothd asks it to boot the controller (26C5035r): for 1 (H4) it needs a boot script for
// the platform and has none, for 3 (H4 with Apple's UART extras) it only looks for newer firmware for a Mac's flash chip.
bool describe(IORegistryEntry *entry)
{
  uint32_t encoding = gD->raw ? 1 : 3, speed = kOperBaud;
  return entry->setProperty("transport-encoding", &encoding, sizeof encoding) && entry->setProperty("transport-speed", &speed, sizeof speed) &&
         entry->setProperty("local-mac-address", gD->address, 6);
}

// bluetoothd leaves the controller alone on a virtual machine and asks kern.hv_vmm_present whether it is on one. Where the device tree sets
// vmm-present (other parts of macOS need it on this board), the boot argument vmm-hide must name the two daemons (bsd/kern/hvg_sysctl.c). Only
// a word in the log: nothing here can change the answer.
bool listed(const char *list, const char *name)
{
  const size_t n = strlen(name);
  for (const char *at = list; *at;) {
    const char *end = at;
    while (*end && *end != ',') ++end;
    if (size_t(end - at) == n && !strncmp(at, name, n)) return true;
    at = *end ? end + 1 : end;
  }
  return false;
}
void checkVirtualMachine()
{
  IORegistryEntry *defaults = IORegistryEntry::fromPath("/defaults", gIODTPlane);
  OSData *present = defaults ? OSDynamicCast(OSData, defaults->getProperty("vmm-present")) : nullptr;
  uint32_t set = 0;
  if (present && present->getLength() == sizeof set) memcpy(&set, present->getBytesNoCopy(), sizeof set);
  if (defaults) defaults->release();
  if (!set) return;
  char list[256] = {};
  (void)PE_parse_boot_arg_str("vmm-hide", list, sizeof list);
  if (listed(list, "bluetoothd") && listed(list, "BlueTool")) return;
  note("WARNING: vmm-present is set and vmm-hide does not name both daemons: bluetoothd will take the tablet for a virtual machine and leave the "
       "controller alone. Needed: vmm-hide=bluetoothd,BlueTool");
}

// bluetoothd and BlueTool look for a service with the name "bluetooth"; without one bluetoothd takes the controller for a PCIe part and ends
// itself every ten seconds. Its properties are raw data. With a node in the device tree there is one from the start of the system.
bool publishRadio()
{
  if (!gD->raw) checkVirtualMachine();   // the raw way's bluetoothd does not ask
  readAddress();
  IORegistryEntry *node = IORegistryEntry::fromPath("/arm-io/bluetooth", gIODTPlane);
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  const bool described = node && describe(node), told = chosen && chosen->setProperty("mac-address-bluetooth0", gD->address, 6);
  note("device tree: /arm-io/bluetooth %s, /chosen mac-address-bluetooth0 %s", described ? "described" : "MISSING", told ? "set" : "NOT set");
  if (node) node->release();
  if (chosen) chosen->release();

  IOService *radio = nullptr;
  for (unsigned waits = 0;; ++waits) {   // before user space the device tree's own service may still be on its way
    OSDictionary *matching = IOService::nameMatching("bluetooth");
    radio = matching ? IOService::copyMatchingService(matching) : nullptr;
    if (matching) matching->release();
    if (radio || !described || waits == 20) break;
    IOSleep(100);
  }
  if (radio) {
    note("a service \"bluetooth\" exists already (%s): described, no second one", radio->getMetaClass()->getClassName());
    (void)describe(radio);
    gD->radio = radio;
    return true;
  }
  radio = new IOService;
  if (radio && !radio->init()) {
    radio->release();
    radio = nullptr;
  }
  if (!radio) return false;
  radio->setName("bluetooth");
  if (!radio->setProperty("device_type", "bluetooth") || !describe(radio) || !radio->attach(IOService::getPlatform())) {
    radio->release();
    return false;
  }
  radio->registerService();
  gD->radio = radio;
  note("service \"bluetooth\" published, transport encoding %u", gD->raw ? 1u : 3u);
  return true;
}

void publishState(const char *text)
{
  if (gD->radio) gD->radio->setProperty("baldur-state", text);
}

// ------------------------------------------------------------------------------------------------------------ the daemons
// bluetoothd and BlueTool read the service's properties once, when they start, and launchd starts bluetoothd long before this driver: what it
// saw then is the device tree's transport number and no address. So the ones that ran before publishRadio are ended when the controller is up.
// With baldur_bluetooth_early() none did: the address and the serial device are there before launchd is, and an open waits in the kernel for the
// controller. Without the device 26C5035r's bluetoothd tries for 15 s, aborts (CBCrash 1201), and does so again after launchd's next start.
// By SIGKILL: launchd starts bluetoothd again at once after an exit that was not a clean one (its job's KeepAlive), after a clean one only when
// a client asks for it; and a daemon that never had a controller has nothing to lose.
constexpr const char *kDaemonName[] = {"BlueTool", "bluetoothd"};   // the helper before the one that calls it

unsigned findDaemons(Daemon *out, unsigned max)
{
  unsigned n = 0;
  for (const char *name : kDaemonName) {
    int pids[kMaxDaemons];
    const unsigned found = baldur_bluetooth_find(name, pids, kMaxDaemons);
    for (unsigned i = 0; i < found && n < max; ++i) out[n++] = {name, pids[i]};
  }
  return n;
}

void noteOldDaemons()
{
  Driver &d = *gD;
  d.olds = findDaemons(d.old, kMaxDaemons);
  for (unsigned i = 0; i < d.olds; ++i)
    note("%s (pid %d) started before this driver: it is started again when the controller is up", d.old[i].name, d.old[i].pid);
  if (!d.olds) note("neither bluetoothd nor BlueTool runs yet");
}

void restartOldDaemons()
{
  Driver &d = *gD;
  for (unsigned i = 0; i < d.olds; ++i)
    note("%s (pid %d): %s", d.old[i].name, d.old[i].pid, baldur_bluetooth_end(d.old[i].name, d.old[i].pid) ? "ended, launchd starts it again" : "gone already");
  d.olds = 0;
  d.openBy = nowUs() + kOpenSeconds * 1000000ull;
}

// Once after each start of the controller: if nobody has opened the device, who could have.
void checkOpened(bool attached)
{
  Driver &d = *gD;
  if (!d.openBy || (!attached && nowUs() < d.openBy)) return;
  d.openBy = 0;
  if (attached) return;
  Daemon now[kMaxDaemons];
  const unsigned n = findDaemons(now, kMaxDaemons);
  note("WARNING: nobody has opened /dev/cu.BLTH in the %u s since the controller came up; %s", kOpenSeconds, n ? "running:" : "neither daemon runs");
  for (unsigned i = 0; i < n; ++i) note("  %s (pid %d)", now[i].name, now[i].pid);
}

// ------------------------------------------------------------------------------------------------------------ up and down
void transportWake(void *) { gD->irq.kick(); }

int transportPower(void *, bool on)
{
  Driver &d = *gD;
  if (!on) return ENOTSUP;
  IOLockLock(d.lock);
  int rc = 0;
  if (d.bootError && d.bootError != EAGAIN && d.failures >= kMaxFailures) {
    rc = ENXIO;
  } else if (d.bootError && d.bootError != EAGAIN) {
    d.want = true;
    d.bootError = EAGAIN;
    baldur_bluetooth_tty_boot_pending();
  } else {
    d.powerRequest = true;   // up, or about to be: the worker answers with the result
  }
  d.irq.kick();
  IOLockUnlock(d.lock);
  return rc;
}

void forgetStream()
{
  gD->b.port.raw = nullptr;
  gD->b.port.rawHave = 0;
  gD->observed = 0;
  gD->counter.reset();
  gD->cursor.reset();
  gD->starting = false;
  gD->shim.resetController();
  gD->radioJobs.reset();
  gD->night.backAt = 0;
}

// Tells the waiting clients how it stands; connects a controller that has just come up to the stream.
void transportResult()
{
  Driver &d = *gD;
  Port &p = d.b.port;
  if (!d.bootError && p.raw != d.stream) {
    forgetStream();
    p.boundary.reset();
    p.raw = d.stream;
    p.rawCap = BALDUR_BT_TTY_FIFO_BYTES;
    uint32_t seen = 0;
    const bool attached = d.irq.attached;
    const IOReturn rc = d.irq.bindAndAttach(d.win[kWinSe], seen);
    if (!attached) note("interrupt %u: %#x (%08x)%s", kSpiUart + 32, rc, seen, rc ? "; the UART is polled every millisecond instead" : "");
  } else if (d.bootError) {
    d.irq.mask(true);
  }
  baldur_bluetooth_tty_boot_result(d.bootError, d.b.setup.build, d.b.setup.baud);
}

// The radio off after a failure while it was up; the next client that opens the device starts it again.
void takeDown(const char *why)
{
  Driver &d = *gD;
  note("the controller is taken down: %s", why);
  d.irq.mask(true);
  safeOff(d.b, kHw);
  forgetStream();
  d.session = false;
  d.bootError = EIO;
  baldur_bluetooth_tty_power_result(false, EIO, nullptr, d.b.port.baud);
  baldur_bluetooth_tty_finish_close();
  publishState("down");
}

void bringUpController()
{
  Driver &d = *gD;
  ++d.runs;
  d.bootError = EIO;
  d.irq.mask(true);
  if (d.b.powered || d.b.up) safeOff(d.b, kHw);
  forgetStream();
  note("bring-up %u", d.runs);
  const char *partition = nullptr;
  int fw = BtFwNotReady;
  for (unsigned i = 0; i < 20 && fw == BtFwNotReady; ++i) {
    if (i) IOSleep(500);
    fw = baldur_bluetooth_fw_open(&partition);
  }
  note("firmware: %s%s", fw ? "no partition: " : "partition ", fw ? baldur_bluetooth_fw_error(fw) : partition);
  if (fw) note("firmware: only %s is left", BALDUR_BT_FIRMWARE_FOLDER);
  Options o;
  o.setup.nvmId = d.nvmId;
  o.setup.address = d.address;
  o.setup.sleep = d.sleeps & kSleepChip;
  Climb climbing;
  climbing.first = d.route;
  climbing.only = d.only;
  climbing.report = report;
  const uint64_t t0 = nowUs();
  const int rc = climb(d.b, kHw, o, kFwIo, d.nvm, kNvmMaxBytes, climbing);
  fwDrop();
  baldur_bluetooth_fw_close();
  char state[120];
  if (rc) {
    ++d.failures;
    snprintf(state, sizeof state, "failed at step %d: %s", -d.b.step, bringupErrorName(rc));
    note("%s; %llu ms, %u failed bring-ups in a row%s", state, (nowUs() - t0) / 1000, d.failures,
         d.failures >= kMaxFailures ? ": Bluetooth stays off until the next start" : "");
  } else {
    d.failures = 0;
    d.route = climbing.first;
    d.bootError = 0;
    snprintf(state, sizeof state, "up: %s, %u baud, NVM %s", d.b.setup.build, d.b.setup.baud, d.b.setup.nvm);
    note("%s; %llu ms, %u register writes, %u refused", state, (nowUs() - t0) / 1000, d.writes, d.refused);
  }
  publishState(state);
  transportResult();
  if (!rc) restartOldDaemons();
  flushLog();
}

// ------------------------------------------------------------------------------------------------------------ the traffic
// Links coming and going, never with an address.
void linkEvent(const uint8_t *ev, size_t bytes)
{
  const char *what = nullptr;
  unsigned status = 0, handle = 0, extra = 0;
  if (bytes >= 7 && ev[0] == 0x3e && (ev[2] == 0x01 || ev[2] == 0x0a || ev[2] == 0x29)) {
    what = "LE connection, role";
    status = ev[3];
    handle = le16(ev + 4);
    extra = ev[6];
  } else if (bytes >= 11 && ev[0] == 0x3e && ev[2] == 0x03) {
    what = "LE connection interval, units of 1.25 ms";
    status = ev[3];
    handle = le16(ev + 4);
    extra = le16(ev + 6);
  } else if (bytes >= 13 && ev[0] == 0x03) {
    what = "classic connection, type";
    status = ev[2];
    handle = le16(ev + 3);
    extra = ev[11];
  } else if (bytes >= 6 && ev[0] == 0x05) {
    what = "disconnection, reason";
    status = ev[2];
    handle = le16(ev + 3);
    extra = ev[5];
  } else if (bytes >= 3 && ev[0] == kEvHardwareError) {
    what = "HARDWARE ERROR";
    extra = ev[2];
  }
  if (!what) return;
  ++gD->links;
  if (++gD->linkLines <= 64) note("%s %u: status %02x handle %03x", what, extra, status, handle & 0xfffu);
}

void countPacket(uint8_t type, const uint8_t *packet, size_t bytes)
{
  if (!packet) return;
  Driver &d = *gD;
  ++d.rxPackets;
  if (type != kH4Event || bytes < 3) return;
  d.radioJobs.heard(packet, bytes);
  if (packet[0] == kEvCommandComplete && bytes >= 5) {
    if (++d.completions <= 80) note("answer to %04x: status %02x", le16(packet + 3), bytes > 5 ? packet[5] : 0xffu);
  } else if (packet[0] == kEvCommandStatus && bytes >= 6 && packet[2]) {
    if (++d.completions <= 80) note("answer to %04x: refused, status %02x", le16(packet + 4), packet[2]);
  }
  if (packet[0] == 0x3e && (packet[2] == 0x02 || packet[2] == 0x0d)) ++d.reports;
  linkEvent(packet, bytes);
}

// To the client: from the first whole packet after it opened the device or emptied its queue (the stream may stand inside a packet then),
// and never a byte twice. What comes while nobody has it open is dropped here.
size_t deliver(const uint8_t *bytes, size_t n)
{
  Driver &d = *gD;
  for (;;) {
    if (d.starting) {
      if (const size_t rest = d.cursor.finish(bytes, n)) return rest;
      d.starting = false;
    }
    bool flushed = false;
    const size_t taken = d.session ? baldur_bluetooth_tty_receive(bytes, uint32_t(n), &flushed) : n;
    if (flushed) {
      d.starting = !d.cursor.between();
      continue;
    }
    d.cursor.feed(bytes, taken);
    if (d.session) d.delivered += taken;
    return taken;
  }
}

// What the shim answered by itself goes out only between two of the controller's packets.
void flushAnswers()
{
  BtHciShim &shim = gD->shim;
  if (shim.rxFramer.pos == 0 && shim.rxAvailable()) (void)shim.drainRx(deliver);
}

void flushReceived()
{
  Driver &d = *gD;
  Port &p = d.b.port;
  (void)d.shim.drainHeldRx(deliver);
  flushAnswers();
  if (p.rawHave > d.observed) {
    d.counter.feed(d.stream + d.observed, p.rawHave - d.observed, countPacket);
    d.observed = p.rawHave;
  }
  while (p.rawHave && !(d.shim.rxFramer.pos == 0 && d.shim.rxAvailable())) {
    const size_t taken = d.shim.forwardRealRx(d.stream, p.rawHave, deliver);
    if (!taken) break;
    memmove(d.stream, d.stream + taken, p.rawHave - taken);
    p.rawHave -= taken;
    d.observed -= taken;
    flushAnswers();
  }
}

// What the shim kept of the last vendor command's parameters (noteVsc), as text: " 42 00 00 00".
const char *vscText(char (&out)[16])
{
  size_t at = 0;
  out[0] = 0;
  for (unsigned i = 0; i < gD->shim.lastVscShown; ++i) at += size_t(snprintf(out + at, sizeof out - at, " %02x", gD->shim.lastVscP[i]));
  return out;
}

void sessionChange(bool attached)
{
  Driver &d = *gD;
  d.session = attached;
  if (attached) {
    // The shim dropped the rest of its own answers with the last session; what it knows about the controller's packets is right.
    if (!d.raw) d.cursor.at(d.shim.rxFramer.hdr, d.shim.rxFramer.pos);
    d.starting = !d.cursor.between();
    d.sessionTx = d.txPackets;
    d.sessionRx = d.rxPackets;
    d.sessionUs = nowUs();
    return;
  }
  const uint64_t tx = d.txPackets - d.sessionTx, rx = d.rxPackets - d.sessionRx, ms = (nowUs() - d.sessionUs) / 1000;
  char vsc[16];
  note("the client closed after %llu ms: %llu packets sent, %llu received, %llu vendor commands answered here; last command %04x (%u bytes), last "
       "vendor command %04x%s -> %02x", ms, tx, rx, d.shim.vscCount, d.shim.lastTxOp, d.shim.lastTxPlen, d.shim.lastVscOp, vscText(vsc),
       d.shim.lastVscStatus);
  d.shim.resetSession();
  if (tx && !rx && ms >= 2000) takeDown("it answered nothing in this session");
}

void statistics()
{
  Driver &d = *gD;
  const uint64_t now = nowUs();
  if (now < d.statsAt) return;
  const Port &p = d.b.port;
  d.statsAt = now + uint64_t(d.statsPauseS) * 1000000;
  if (p.rxBytes == d.statsRx && p.txBytes == d.statsTx) return;
  d.statsRx = p.rxBytes;
  d.statsTx = p.txBytes;
  if (d.statsPauseS < 300) d.statsPauseS *= 2;
  const H4Boundary::Stats &s = p.boundary.stats();
  char line[390];
  snprintf(line, sizeof line, "sent %llu packets (%llu bytes), received %llu (%llu bytes), advertising reports %llu, link events %llu, vendor commands %llu, "
           "intervals shortened %llu; interrupts %llu, waiting %zu, back-pressure %llu, line errors %u, TX timeouts %u, stalls %u; peripheral %llu, "
           "in-band %llu (the chip slept %u times, was woken %u), lost sync %llu", d.txPackets, p.txBytes, d.rxPackets, p.rxBytes, d.reports, d.links,
           d.shim.vscCount, d.le.rewrites, d.irq.irqCount, p.rawHave, p.backpressurePolls, p.rxErrors, p.txTimeouts, d.shim.transStalls, s.peripheral, s.ibs,
           p.chipSleeps, p.hostWakes, s.resyncs);
  note("%s", line);
}

// With nothing sent for a while the chip may sleep as far as we are concerned; with the switch off it has to stay awake. Not 0: it does not wake up any more.
int chipMaySleep()
{
  Port &p = gD->b.port;
  if (!p.sleeps) return 0;
  if (!(__atomic_load_n(&gD->sleeps, __ATOMIC_RELAXED) & kSleepChip)) return portHostAwake(p);
  if (!p.hostAsleep && nowUs() - p.lastTxUs >= kHostIdleUs && portHostAsleep(p)) p.lastTxUs = nowUs();   // it holds the line: asked again later
  return 0;
}

// After a sleep, once everything that was stopped goes on again.
void noteNight()
{
  Driver &d = *gD;
  Driver::Night &n = d.night;
  if (!n.backAt || d.shim.ownBusy()) return;
  n.resumeUs = unsigned(nowUs() - n.backAt);
  n.backAt = 0;
  const unsigned has = d.radioJobs.now.count();
  n.lost = has < n.had ? n.had - has : 0;
  if (n.count > 24 && n.count % 32 && !n.lost && !n.refused) return;
  note("sleep %u: %u of its own jobs stopped in %u us, %s after %u ms, going on again in %u us%s", n.count, n.jobs, n.pauseUs,
       n.slept ? "the chip slept" : d.b.port.sleeps ? "the chip STAYED AWAKE" : "its sleep is off", n.chipMs, n.resumeUs,
       n.lost ? "; not all of them DO" : n.refused ? "; one could not be stopped" : "");
}

// One round: the controller's bytes to the client, the client's packets to the controller.
void pump()
{
  Driver &d = *gD;
  Port &p = d.b.port;
  const bool attached = baldur_bluetooth_tty_active();
  if (attached != d.session) {
    sessionChange(attached);
    if (d.bootError) return;
  }
  checkOpened(attached);
  flushReceived();
  (void)portPoll(p);
  (void)portServiceIbs(p);
  flushReceived();
  if (!attached) {
    baldur_bluetooth_tty_finish_close();
    if (!d.shim.ownBusy()) {
      noteNight();
      if (chipMaySleep()) takeDown("it does not wake up");
      statistics();
      return;
    }
  }
  for (size_t budget = BALDUR_BT_TTY_FIFO_BYTES; budget;) {
    flushAnswers();
    d.shim.ownMay = d.radioJobs.room != 0;
    const int action = d.shim.pullFrame([&](uint8_t *to, uint32_t max) -> uint32_t {
      const uint32_t cap = max < budget ? max : uint32_t(budget);
      const uint32_t got = cap && attached ? baldur_bluetooth_tty_tx_take(to, cap) : 0;
      budget -= got;
      return got;
    }, nowUs());
    if (!action) break;
    if (action == 2) {
      char vsc[16];
      if (d.shim.vscCount <= 48)
        note("vendor command %04x%s (%u bytes): answered here with %02x, %u bytes", d.shim.lastVscOp, vscText(vsc), d.shim.lastVscPlen,
             d.shim.lastVscStatus, d.shim.lastVscEvLen);
      continue;
    }
    uint8_t *frame = d.shim.txBuf;
    const size_t n = d.shim.txHave;
    if (d.le.rewrite(frame, n) && d.le.rewrites <= 32)
      note("LE interval %u..%u latency %u asked for with %04x: 6..7 instead", d.le.lastMin, d.le.lastMax, d.le.lastLatency, le16(frame + 1));
    ++d.txPackets;
    if (d.txPackets <= 80 && frame[0] == kH4Command && n >= 4) note("command %04x, %u bytes", le16(frame + 1), frame[3]);
    const int rc = portSend(p, frame, n, 1000);
    if (!rc) d.radioJobs.sent(frame, n);
    d.shim.consumeForwarded();
    if (rc) {
      takeDown(p.hostAsleep ? "it does not wake up" : "a packet could not be sent (CTS held for a second?)");
      return;
    }
    flushReceived();
  }
  if (__atomic_load_n(&baldur_bluetooth_tty_drain_waiters, __ATOMIC_ACQUIRE) && !d.shim.txPending() &&
      !(detail::seRd(p, kGeniStatus) & kMCmdActive) && !(detail::seRd(p, kTxFifoStatus) & kTxWordsMask))
    (void)baldur_bluetooth_tty_wire_idle();
  noteNight();
  if (chipMaySleep()) takeDown("it does not wake up");
  statistics();
}

bool received(const Port &p) { return (detail::seRd(p, kRxFifoStatus) & kRxWordsMask) != 0; }
// What the receive interrupt should wait for: the next packet's first byte, or the rest of this one, a quarter of the FIFO at a time.
uint32_t awaited(const Port &p)
{
  const size_t rest = p.boundary.remaining(), most = p.rxDepth / 4;
  return rest <= 1 || most <= 1 ? 1u : uint32_t(rest < most ? rest : most);
}

// Until the driver's own commands are sent and answered. False: they are not yet, and stay where they are, before anything of the client's.
bool ownDone()
{
  Driver &d = *gD;
  const uint64_t since = nowUs();
  while (!d.bootError && d.shim.ownBusy() && nowUs() - since < kOwnMostUs) {
    pump();
    if (!d.bootError && d.shim.ownBusy()) detail::pause(kHw, since);
  }
  return !d.shim.ownBusy();
}

// Before a sleep of the tablet the controller stops what it does by itself, and afterwards it goes on as before.
void stopJobs()
{
  Driver &d = *gD;
  const bool before = ownDone();           // what the sleep before this one gave back
  d.night = {d.night.count, d.night.chip};
  if (d.raw || d.bootError || !before || !(__atomic_load_n(&d.sleeps, __ATOMIC_RELAXED) & kSleepJobs)) return;
  BtRadio::Command list[BtRadio::kCommands];
  const uint64_t since = nowUs();
  const uint32_t refused = d.shim.ownRefused;
  d.night.jobs = d.radioJobs.pause(list);
  for (unsigned i = 0; i < d.night.jobs; ++i) (void)d.shim.ownAdd(list[i].bytes, list[i].size);
  (void)ownDone();
  d.night.refused = uint8_t(d.shim.ownRefused - refused);
  d.night.pauseUs = unsigned(nowUs() - since);
}
void startJobs()
{
  Driver &d = *gD;
  if (d.bootError || !d.b.up) return;
  BtRadio::Command list[BtRadio::kCommands];
  d.night.had = d.radioJobs.before.count();
  d.night.backAt = nowUs();
  if (!d.night.had || d.shim.ownBusy()) return;   // busy: it has not even stopped yet (stopJobs), and what was asked of it comes first
  const unsigned n = d.radioJobs.resume(list);
  for (unsigned i = 0; i < n; ++i) (void)d.shim.ownAdd(list[i].bytes, list[i].size);
}

// The lock is held. Between two rounds of the worker: nothing of the driver's is on its way through the line.
void restIfAsked()
{
  Driver &d = *gD;
  const auto asked = [] { return __atomic_load_n(&gRestAsked, __ATOMIC_SEQ_CST) != 0; };
  if (!asked()) {
    if (gRest) __atomic_store_n(&gRest, kRestNone, __ATOMIC_SEQ_CST);
    return;
  }
  if (gRest) return;                       // it said no: the line works on
  stopJobs();
  const bool bound = d.irq.seVa != 0;
  d.irq.mask(true);                        // the interrupt's handler must not look at an engine without clocks
  const char *why = uartRest(d.b, kHw);
  gRestWhy = why;
  if (!why && d.b.up) {
    ++d.night.count;
    d.night.chipMs = d.b.uart.sleptMs;
    d.night.slept = d.b.port.sleeps && d.b.port.hostAsleep && d.b.port.chipSleeping;
    d.night.chip += d.night.slept;
  }
  __atomic_store_n(&gRest, why ? kRestRefused : kRestIs, __ATOMIC_SEQ_CST);
  while (!why && asked()) IOLockSleepDeadline(d.lock, &d.want, mach_absolute_time() + gRestLook, THREAD_UNINT);
  if (!why) __atomic_store_n(&gRest, kRestReturns, __ATOMIC_SEQ_CST);   // whoever asks again now has to wait for the next round
  const char *wrong = why ? nullptr : uartBack(d.b, kHw);
  if (wrong) {
    takeDown(wrong);
  } else if (bound) {
    uint32_t seen = 0;
    (void)d.irq.bindAndAttach(d.win[kWinSe], seen);
  }
  if (d.b.uart.forgotten) note("the serial engine came back without %u of its settings; it has them again", d.b.uart.forgotten);
  if (!why) __atomic_store_n(&gRest, kRestNone, __ATOMIC_SEQ_CST);
  startJobs();                             // before anything of the client's: it may have changed its mind meanwhile
}

// The worker: one bring-up, then rounds; it sleeps until the receive interrupt, a client or 250 ms.
void work()
{
  Driver &d = *gD;
  nanoseconds_to_absolutetime(20000000, &gRestLook);
  IOLockLock(d.lock);
  d.want = true;
  __atomic_store_n(&gWorking, 1u, __ATOMIC_SEQ_CST);
  for (;;) {
    restIfAsked();
    while (!d.want && !d.powerRequest && d.bootError && !__atomic_load_n(&gRestAsked, __ATOMIC_SEQ_CST)) {
      if (!baldur_bluetooth_tty_active()) baldur_bluetooth_tty_finish_close();
      IOLockSleep(d.lock, &d.want, THREAD_UNINT);
    }
    if (d.want) {
      d.want = d.powerRequest = false;
      bringUpController();
    }
    if (d.powerRequest) {
      d.powerRequest = false;
      transportResult();
    }
    if (d.bootError) {
      if (__atomic_load_n(&gRestAsked, __ATOMIC_SEQ_CST)) IOLockSleepDeadline(d.lock, &d.want, mach_absolute_time() + gRestLook, THREAD_UNINT);
      continue;
    }
    const uint32_t seen = d.irq.wake.load();
    const uint64_t rx = d.b.port.rxBytes, tx = d.txPackets, out = d.delivered, answers = d.shim.vscCount;
    pump();
    if (d.bootError) continue;
    const bool drain = __atomic_load_n(&baldur_bluetooth_tty_drain_waiters, __ATOMIC_ACQUIRE) != 0;
    const bool active = baldur_bluetooth_tty_active();
    const bool idle = !d.want && !d.powerRequest && !d.b.port.rawHave && active == d.session &&
                      !(active && (d.shim.hasTxWork() || baldur_bluetooth_tty_tx_pending())) && !d.shim.ownBusy() && !d.shim.hasDrainableRx() && !drain;
    if (d.irq.sleepIfIdle(idle, seen, received(d.b.port), awaited(d.b.port))) continue;
    // Not asleep: more to do at once, or something is held up (a full client queue, a transaction, no interrupt), which a millisecond paces.
    const bool moved = d.b.port.rxBytes != rx || d.txPackets != tx || d.delivered != out || d.shim.vscCount != answers || d.irq.wake.load() != seen ||
                       (received(d.b.port) && d.b.port.rawHave + H4Boundary::kMaxHeld < d.b.port.rawCap);
    IOLockUnlock(d.lock);
    if (!moved) IOSleep(1);
    IOLockLock(d.lock);
  }
}

// debug.baldur_bt_sleep and debug.baldur_bt_sleeps: read and written from any thread, so plain words only.
struct sysctl_oid gSleepOid, gSleepsOid;
int sleepSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
  uint32_t wanted = 0;
  int changed = 0;
  const int error = baldur_switch::number(oid, request, __atomic_load_n(&gD->sleeps, __ATOMIC_RELAXED), 0, kSleepChip | kSleepJobs, &wanted, &changed);
  if (error || !changed) return error;
  __atomic_store_n(&gD->sleeps, wanted, __ATOMIC_RELAXED);
  gD->irq.kick();
  return 0;
}
int sleepsSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
  const Driver &d = *gD;
  const Port &p = d.b.port;
  const BtRadio::Jobs &jobs = d.radioJobs.now;
  const Driver::Night &n = d.night;
  char text[420];
  const int length = snprintf(text, sizeof text,
      "chip: %s, slept %u times, asked for us %u times; we: %s, %u times, woke it %u times, asked again %u; "
      "its jobs: listens %u, calls %u (sets %x), classic %u; sleeps of the tablet: %u, the chip slept in %u; the last: %u jobs stopped in %u us, asleep "
      "after %u ms, on again in %u us, refused %u, lost %u",
      !d.b.up ? "off" : !p.sleeps ? "never sleeps" : p.chipSleeping && p.hostAsleep ? "sleeps" : "awake", p.chipSleeps, p.ibsAcks,
      !p.sleeps ? "never say so" : p.hostAsleep ? "rest" : "talk", p.hostSleeps, p.hostWakes, p.wakesAgain, jobs.listens || jobs.listensMore,
      jobs.calls || jobs.sets, jobs.sets, jobs.classic, n.count, n.chip, n.jobs, n.pauseUs, n.chipMs, n.resumeUs, n.refused, n.lost);
  return SYSCTL_OUT(request, text, size_t(length < int(sizeof text) ? length : int(sizeof text) - 1) + 1);
}

bool prepare()
{
  void *memory = IOMallocZero(sizeof(Driver));
  if (!memory) return false;
  gD = ::new (memory) Driver();
  Driver &d = *gD;
  (void)PE_parse_boot_argn("baldur-bt", &d.level, sizeof d.level);
  (void)PE_parse_boot_argn("baldur-bt-delay", &d.delay, sizeof d.delay);
  if (d.delay > 120) d.delay = 120;
  uint32_t value = 0;
  d.raw = PE_parse_boot_argn("baldur-bt-raw", &value, sizeof value) && value;
  if (PE_parse_boot_argn("baldur-bt-nvm", &value, sizeof value) && value <= 0xffff) d.nvmId = int(value);
  if (PE_parse_boot_argn("baldur-bt-try", &value, sizeof value) && value >= 1 && value <= kRouteCount) d.only = int(value) - 1;
  if (PE_parse_boot_argn("icebt_le_fast", &value, sizeof value)) d.le.fast = value != 0;
  d.shim.passThrough = d.raw;
  d.shim.fix = PE_parse_boot_argn("baldur-bt-fix", &value, sizeof value) && value;
  if (d.shim.fix) note("baldur-bt-fix=1: the corrections of the HCI shim are on");
  if (PE_parse_boot_argn("baldur-bt-sleep", &value, sizeof value)) d.sleeps = value & (kSleepChip | kSleepJobs);
  // Only the peripheral side can say that the chip sleeps, and only this way of starting gives it its program and its settings. The others stay behind it.
  if (d.sleeps & kSleepChip) d.route = Route::peripheral;
  d.nvm = static_cast<uint8_t *>(IOMallocZeroData(kNvmMaxBytes));
  d.stream = static_cast<uint8_t *>(IOMallocZeroData(BALDUR_BT_TTY_FIFO_BYTES));
  d.lock = IOLockAlloc();
  return d.nvm && d.stream && d.lock && d.irq.init(d.lock, &d.want);
}

void bluetoothThread(void *, wait_result_t)
{
  thread_set_thread_name(current_thread(), "baldur-bluetooth");
  if (!prepare()) {
    note("no memory: Bluetooth stays off");
    thread_terminate(current_thread());
    return;
  }
  Driver &d = *gD;
  note("level %u, route %s, NVM %s, %s, LE intervals %s", d.level, d.only < 0 ? "any" : routeName(Route(d.only)), d.nvmId < 0 ? "by board id" : "forced",
       d.raw ? "raw (Qualcomm host stack)" : "with the HCI shim (stock bluetoothd)", d.le.fast ? "shortened" : "as asked");
  if (d.level >= 2) {
    const baldur_bluetooth_tty_ops ops = {nullptr, transportWake, transportPower};
    const int rc = baldur_bluetooth_tty_init(&ops);
    d.transport = !rc;
    baldur_switch::publish(gSleepOid, "baldur_bt_sleep", sleepSysctl, "Bluetooth: 1 its chip sleeps when it has nothing to do, 2 it stops listening while the tablet sleeps",
                           baldur_switch::Who::Screen);
    baldur_switch::publishText(gSleepsOid, "baldur_bt_sleeps", sleepsSysctl, "Bluetooth: how its chip sleeps");
    if (rc || !publishRadio()) {
      note("macOS cannot see the controller (device %d, service %s): Bluetooth stays off", rc, d.radio ? "published" : "NOT published");
      if (d.transport) baldur_bluetooth_tty_boot_result(ENXIO, "", 0);
      thread_terminate(current_thread());
      return;
    }
    noteOldDaemons();
  }
  // Up to here nothing touched the hardware; the rest waits for its turn among the board's drivers.
  for (unsigned waits = 0; !__atomic_load_n(&gGo, __ATOMIC_ACQUIRE); ++waits) {
    if (waits >= kGoSeconds * 10) {
      note("nobody started the controller in %u s: Bluetooth stays off", kGoSeconds);
      if (d.transport) baldur_bluetooth_tty_boot_result(ENXIO, "", 0);
      thread_terminate(current_thread());
      return;
    }
    IOSleep(100);
  }
  if (d.delay) IOSleep(d.delay * 1000);
  if (!mapWindows()) {
    if (d.transport) baldur_bluetooth_tty_boot_result(ENXIO, "", 0);
    thread_terminate(current_thread());
    return;
  }
  survey();
  if (d.level >= 2) work();
  note("look only: done, %u loads, nothing written", d.loads);
  thread_terminate(current_thread());
}

}  // namespace

static void startOnce(uint32_t least)
{
  uint32_t level = 0;
  if (!PE_parse_boot_argn("baldur-bt", &level, sizeof level) || level < least) return;
  if (__atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
  IOLog("BALDUR Bluetooth: start\n");
  thread_t thread = nullptr;
  if (kernel_thread_start(bluetoothThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
  else IOLog("BALDUR Bluetooth: no thread, Bluetooth stays off\n");
}

// Before user space: what macOS sees of the controller, and its serial device. The controller itself waits for baldur_bluetooth_start.
extern "C" void baldur_bluetooth_early(void) { startOnce(2); }

extern "C" void baldur_bluetooth_start(void)
{
  __atomic_store_n(&gGo, 1u, __ATOMIC_RELEASE);
  startOnce(1);
}

// Before and after a sleep in which the chip's main supply may go (package/BaldurIdle), from a thread. true: nobody touches the serial line until
// baldur_bluetooth_rest(false), and what the controller has to say waits in the controller. false: the line works on, WHY not.
extern "C" bool baldur_bluetooth_rest(bool rest, const char **why)
{
  if (why) *why = nullptr;
  __atomic_store_n(&gRestAsked, rest ? 1u : 0u, __ATOMIC_SEQ_CST);
  if (!__atomic_load_n(&gWorking, __ATOMIC_SEQ_CST)) return true;   // nobody has begun; whoever does finds the word above first
  for (unsigned n = 0; n < 900; ++n) {
    const uint32_t is = __atomic_load_n(&gRest, __ATOMIC_SEQ_CST);
    if (is == (rest ? kRestIs : kRestNone)) return true;
    if (rest && is == kRestRefused) {
      if (why) *why = gRestWhy;
      __atomic_store_n(&gRestAsked, 0u, __ATOMIC_SEQ_CST);
      return false;
    }
    gD->irq.kick();
    IOSleep(1);
  }
  if (why) *why = rest ? "its worker is busy" : "its worker does not come back";
  __atomic_store_n(&gRestAsked, 0u, __ATOMIC_SEQ_CST);
  return false;
}
