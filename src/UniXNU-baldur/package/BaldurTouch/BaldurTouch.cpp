// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB323FU (baldur, SM8850P) Novatek NT36536 touch screen for macOS 27.3, as two HID devices fed from the same contacts:
//   - a multi-touch Touch Screen tied to the built-in display (TouchScreenHid.h, TouchNative.h): macOS's own direct touch;
//   - an absolute pointer (TouchHid.h, TouchGesture.h): tap clicks, long press or two-finger tap right-clicks, one finger drags, two
//     fingers scroll. It is the fallback; five fingers held for 1.5 s switch between the two.
// Sources: clocks and pins are UniXNU-iceland's (same SoC, serial engine and controller), the DMA transfers UniXNU-wuji's
// (BaldurGpiSpi.cpp), the run-time IOHIDDevice tb322fc-unixnu-macos's, both HID formats and the gestures UniXNU-xiaomipad8pro's (PianoTouch).
// The controller has no flash; the tablet's own firmware file is linked in at build time from a private directory.
// The reset line first only gets the vendor's pull-up, as in tb323fu-linux; it is pulsed only when the controller does not answer.
// The pen (PenReport.h) is a third HID device. Boot argument baldur-pen: 0 or absent off (nothing more is read than before), 1 its block is read
// and described in the log, 2 it draws and keeps the hand's touches out, 3 as 2 and the controller is told to look for pens, as Android tells it.
// It wants the panel at 120 Hz (baldur-hz=120): at 164 Hz the controller stops following pens (tb323fu-linux).
// Boot argument baldur-touch-latch: 1 (default) once the interrupt pin's latch has proved itself, the controller is only read when it has news
// (TouchLatch.h); 0 always.
// Boot argument baldur-touch-chunk: bytes per write of the firmware download: 64 (default, as before: about 4000 writes, 720 ms) or up to 4096
// (as Linux's driver writes, across the controller's pages: about 60 writes); the second attempt goes the other way. work/drivers/touch-wake.
// While the picture is lifted above the on-screen keyboard (docs/baldur-keyboard.md) a finger on the keyboard goes to baldur-osk through /dev/baldurlift
// and macOS never hears of it; any other goes to the row of macOS's picture that is seen under it. Decided where it lands, until it is lifted.
// Boot argument baldur-touch: 0 off, 1 only identify the controller, 2 start with the pointer, 3 start with direct touch (default).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include <sys/vnode.h>

extern "C" {
#include "BaldurNvtProtocol.h"
extern const uint8_t baldur_touch_fw[];
extern const uint32_t baldur_touch_fw_len;
}
#include "BaldurTouchBoard.h"
#include "../BaldurQcom/ClockVotes.h"
#include "../BaldurQcom/PlainIo.h"
#include "BaldurGpiSpi.h"
#include "BaldurHidDevice.h"
#include "TouchHid.h"
#include "TouchGesture.h"
#include "TouchNative.h"
#include "PenReport.h"
#include "TouchHealth.h"
#include "TouchLatch.h"
#include "../BaldurGopDisplay/PanelTurn.h"
#include "../BaldurGopDisplay/PanelHold.h"
#include "../BaldurGopDisplay/PanelLift.h"

extern "C" bool baldur_screen_touch(void) __attribute__((weak_import)), baldur_screen_lit(void) __attribute__((weak_import));   // package/BaldurPlatform/BaldurScreen.cpp
extern "C" void iceland_gpu_input_boost(uint32_t ms) __attribute__((weak_import));   // the GPU driver's
extern "C" void baldur_scan_touched(uint32_t kind) __attribute__((weak_import));
extern "C" void baldur_idle_touched(void) __attribute__((weak_import));   // package/BaldurIdle: no slow wake-ups for a while
extern "C" void baldur_light_touched(void) __attribute__((weak_import));   // package/BaldurSensors: a hand over the sensor is not the evening
extern "C" void baldur_scan_wake(void) __attribute__((weak_import));   // the display driver's: the full refresh rate again
extern "C" uint32_t baldur_panel_turn(void);   // the display driver's: a landscape display on the upright panel
extern "C" uint32_t baldur_panel_lift_zone(void) __attribute__((weak_import));   // PanelTurn.cpp: baldur_lift::Zone, 0: nothing is lifted
extern "C" bool baldur_panel_lift_touch(const uint8_t *report) __attribute__((weak_import));   // PanelLiftNode.cpp
extern "C" void baldur_panel_lift_fingers(void) __attribute__((weak_import));
static_assert(pianotouch::kScreenReportBytes == kBaldurLiftReport, "one report for both");

namespace {

constexpr int32_t kPanelW = 1904, kPanelH = 3040;
constexpr uint64_t kCrystalHz = 19200000ull;
constexpr unsigned kClockDivider = 4u;   // 4.8 MHz

uint32_t gStarted = 0, gMode = 3, gPen = 0, gLatchOn = 1, gChunk = 0;
volatile uint32_t gRest, gResting, gRunning;                        // sleep with the glass: asked by the panel's thread; done by worker(), which is there to do it
baldur_touch::Latch gLatch;
static_assert(baldur_pen::kFrame == NVT_FRAME_LEN && baldur_pen::kAt == NVT_COORD_BUF_LEN, "where the pen's block is");

struct Region {
    IOMemoryMap *map = nullptr;
    uintptr_t va = 0;
};
struct Touch {
    Region gccVote, gccHalt, gccS0, spiPins, irqPin, resetPin, wrapper, se;
    nvt_bus bus;
    nvt_chip chip;
    nvt_fw fw;
    nvt_fw_info info;
    pianotouch::NativeRouter router;       // zeroed memory is their initial state
    pianotouch::NativeDelivery delivery;
    pianotouch::NativeOut screenOut;
    pianotouch::NativeRouter keysRouter;   // the fingers on the lifted keyboard
    pianotouch::NativeOut keysOut;
    baldur_lift::Fingers lifted;           // whose each finger is
    baldur_pen::Tracker pen;
    uint8_t scratch[NVT_TRANSFER_LEN + 16u];
    uint8_t rx[NVT_READ_MAX + 16u];
};
Touch *gT = nullptr;

uint32_t rd32(uintptr_t base, uint32_t off) { return baldur_io::load32(base + off); }
void wr32(uintptr_t base, uint32_t off, uint32_t v) { baldur_io::store32(base + off, v); }
bool mapRegion(Region &r, uint64_t pa, uint64_t bytes)
{
    IODeviceMemory *m = IODeviceMemory::withRange(pa, bytes);
    r.map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(m);
    r.va = r.map ? uintptr_t(r.map->getVirtualAddress()) : 0;
    return r.va != 0;
}
uint64_t nowMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ull;
}
uint64_t nowUs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ull;
}
int busXfer(void *, const uint8_t *tx, uint8_t *rx, size_t len) { return baldur_gpi_spi_transfer(tx, rx, len); }
void busDelay(void *, unsigned ms)
{
    if (ms) IOSleep(ms);
}

bool mapAll()
{
    Touch &t = *gT;
    return mapRegion(t.gccVote, TB_GCC_BASE + (TB_GCC_VOTE_ENABLE & ~0xfffu), 0x1000) &&
           mapRegion(t.gccHalt, TB_GCC_BASE + (TB_HALT_M_AHB & ~0xfffu), 0x1000) &&
           mapRegion(t.gccS0, TB_GCC_BASE + (TB_S0_RCG & ~0xfffu), 0x1000) &&
           mapRegion(t.spiPins, TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_SPI_MISO), 4u * TB_GPIO_STRIDE) &&
           mapRegion(t.irqPin, TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_IRQ), TB_GPIO_STRIDE) &&
           mapRegion(t.resetPin, TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_RESET), TB_GPIO_STRIDE) &&
           mapRegion(t.wrapper, TB_QUP_WRAPPER_BASE, 0x1000) && mapRegion(t.se, TB_SE_BASE, TB_SE_SIZE);
}

bool startBus()
{
    Touch &t = *gT;
    const uint32_t voteOff = TB_GCC_VOTE_ENABLE & 0xfffu, rcg = TB_S0_RCG & 0xfffu;
    uint64_t levelHz[TB_DFS_LEVELS];
    for (unsigned l = 0; l < TB_DFS_LEVELS; ++l)
        levelHz[l] = tb_dfs_level_hz(rd32(t.gccS0.va, rcg + TB_RCG_PERF_CFG(l)), rd32(t.gccS0.va, rcg + TB_RCG_PERF_M(l)),
                                     rd32(t.gccS0.va, rcg + TB_RCG_PERF_N(l)));
    const uint32_t vote = rd32(t.gccVote.va, voteOff);
    IOLog("BALDUR Touch: vote=%#x dfsr=%#x dfs0=%llu dfs1=%llu pin48=%#x reset ctl=%#x io=%#x irq ctl=%#x io=%#x\n", vote,
          rd32(t.gccS0.va, rcg + TB_RCG_DFSR_CMD), levelHz[0], levelHz[1], rd32(t.spiPins.va, 0), rd32(t.resetPin.va, 0),
          rd32(t.resetPin.va, 4), rd32(t.irqPin.va, 0), rd32(t.irqPin.va, 4));
    {
        const BaldurClockVotes turn;                            // Bluetooth's and PCIe's votes are in the same word
        wr32(t.gccVote.va, voteOff, rd32(t.gccVote.va, voteOff) | TB_VOTE_ALL);
    }
    const uint32_t halts[4] = {TB_HALT_M_AHB & 0xfffu, TB_HALT_S_AHB & 0xfffu, TB_HALT_CORE & 0xfffu, TB_HALT_CORE_2X & 0xfffu};
    bool on = false;
    for (unsigned n = 0; n < 200u && !on; ++n) {
        on = !(rd32(t.gccS0.va, TB_HALT_S0 & 0xfffu) & TB_CBCR_CLK_OFF);
        for (uint32_t h : halts) on = on && !(rd32(t.gccHalt.va, h) & TB_CBCR_CLK_OFF);
        if (!on) IODelay(20);
    }
    if (!on) {
        IOLog("BALDUR Touch: serial engine clocks did not start (vote=%#x)\n", rd32(t.gccVote.va, voteOff));
        return false;
    }
    for (unsigned g = 0; g < 4u; ++g) {
        uint32_t cfg = tb_pin_cfg(TB_FUNC_QUP4_SE0, TB_DRIVE_6MA);
        if (rd32(t.spiPins.va, g * TB_GPIO_STRIDE) & (1u << 11)) cfg |= 1u << 12;   // eGPIO: the application processor owns the pin
        wr32(t.spiPins.va, g * TB_GPIO_STRIDE, cfg);
    }
    wr32(t.irqPin.va, 0, tb_pin_cfg(0u, 0u));
    if (gLatchOn) {
        using namespace baldur_touch;
        const uint32_t was = rd32(t.irqPin.va, kPinInterrupt);
        wr32(t.irqPin.va, kPinInterrupt, latching(was));
        wr32(t.irqPin.va, kPinStatus, 0);
        const uint32_t is = rd32(t.irqPin.va, kPinInterrupt);
        gLatch.possible = is == latching(was);
        IOLog("BALDUR Touch: interrupt pin %#x -> %#x, status %#x\n", was, is, rd32(t.irqPin.va, kPinStatus));
    }
    // Reset: GPIO input with the vendor's pull-up (16 mA code 7). Wait only when this released it.
    const bool wasLow = !(rd32(t.resetPin.va, 4) & 1u);
    wr32(t.resetPin.va, 0, tb_pin_cfg(0u, 7u) | 3u);
    IOSleep(wasLow ? 50 : 1);
    unsigned level = 0;   // the crystal among the clock source's levels
    while (level < TB_DFS_LEVELS && levelHz[level] != kCrystalHz) ++level;
    IOLog("BALDUR Touch: engine fw=%#x if-disable=%#x level=%u reset was %s now io=%#x irq io=%#x\n", rd32(t.se.va, 0x68),
          rd32(t.se.va, 0x64), level, wasLow ? "low" : "high", rd32(t.resetPin.va, 4), rd32(t.irqPin.va, 4));
    return level < TB_DFS_LEVELS && baldur_gpi_spi_start(reinterpret_cast<volatile uint32_t *>(t.se.va), level, kClockDivider);
}

// The reset line driven low and high. The boot loader leaves it low while the panel shows a picture, so the panel does not need it.
void pulseReset()
{
    Touch &t = *gT;
    wr32(t.resetPin.va, 4, 0u);
    wr32(t.resetPin.va, 0, tb_pin_cfg(0u, 7u) | (1u << 9) | 3u);
    IOSleep(10);
    wr32(t.resetPin.va, 4, 2u);
    IOSleep(50);
    IOLog("BALDUR Touch: reset pulsed, io=%#x irq io=%#x\n", rd32(t.resetPin.va, 4), rd32(t.irqPin.va, 4));
}

bool identify(bool engReset)
{
    nvt_chip &c = gT->chip;
    const int rc = nvt_identify_nt36536(&c, engReset);
    IOLog("BALDUR Touch: identify%s rc=%d id=%02x %02x %02x %02x %02x %02x cascade=%d\n", engReset ? " after engineering reset" : "", rc, c.id[0], c.id[1], c.id[2], c.id[3],
          c.id[4], c.id[5], c.cascade);
    return rc == 0;
}

// Whether the controller scans. A finger is no proof that one can ask for, but the electrodes' raw values are never twice the same while it does (RAW_PIPE0_ADDR
// in Novatek's map of the NT36536). Looked at once after each load, and told by sysctl debug.baldur_touch_state.
struct Scan {
    uint32_t loads, wakes, lost, state, changed;                    // state: the firmware's own word (0xa0 started, 0xa1 its reference is taken)
    uint64_t atMs;                                                  // the last look
} gScan;

bool loadFirmware()
{
    Touch &t = *gT;
    nvt_chip &c = t.chip;
    const uint64_t start = nowMs();
    int rc = nvt_download_firmware_nt36536(&c, &t.fw);
    IOLog("BALDUR Touch: firmware rc=%d attempt=%u stage=%u polls=%u state=%02x crc=%02x ilm=%08x/%08x dlm=%08x/%08x in %llu ms, %u-byte writes\n",
          rc, c.dl_attempt, c.dl_stage, c.dl_polls, c.dl_reset_state[0], c.crc_flags, c.crc_golden[0], c.crc_result[0], c.crc_golden[1],
          c.crc_result[1], nowMs() - start, c.dl_chunk);
    if (rc) return false;
    ++gScan.loads;
    if (gLatch.possible) wr32(t.irqPin.va, baldur_touch::kPinStatus, 0);    // what it announced while it started is no report
    rc = nvt_get_fw_info_nt36536(&c, &t.info);
    IOLog("BALDUR Touch: info rc=%d version=%02x type=%02x protocol=%02x PID=%04x range=%ux%u nodes=%ux%u\n", rc, t.info.fw_ver,
          t.info.fw_type, t.info.fw_eventbuf_prot, t.info.pid, t.info.abs_x_max, t.info.abs_y_max, t.info.x_num, t.info.y_num);
    return true;
}

void lookAtScan()
{
    constexpr uint32_t kRaw = 0x10BAA0u;
    uint8_t before[64], after[64], state = 0;
    if (nvt_read(&gT->chip, kRaw, before, sizeof before)) return;
    IOSleep(40);
    if (nvt_read(&gT->chip, kRaw, after, sizeof after) || nvt_read(&gT->chip, gT->chip.event_buf_addr + 0x60u, &state, 1)) return;
    uint32_t changed = 0;
    for (unsigned i = 0; i < sizeof after; ++i) changed += before[i] != after[i];
    gScan.state = state, gScan.changed = changed, gScan.atMs = nowMs();
    if (gScan.loads <= 40u || !changed)
        IOLog("BALDUR Touch: %s: state %02x, %u of %u raw bytes changed in 40 ms (load %u, wake %u)\n", changed ? "it scans" : "it does NOT scan", state, changed,
              unsigned(sizeof after), gScan.loads, gScan.wakes);
}
struct sysctl_oid gScanOid;
int scanSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    char text[160];
    int changed = 0;
    snprintf(text, sizeof text, "%s, state %02x, %u of 64 changed; %u loads, %u wakes, lost %u times", !gScan.atMs ? "not looked yet" : gScan.changed ? "scans" : "does not scan",
             gScan.state, gScan.changed, gScan.loads, gScan.wakes, gScan.lost);
    return request->newptr ? EPERM : sysctl_io_string(request, text, sizeof text, 0, &changed);
}
void scanStart()
{
    gScanOid.oid_parent = &sysctl__debug_children;
    gScanOid.oid_number = OID_AUTO;
    gScanOid.oid_kind = CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gScanOid.oid_name = "baldur_touch_state";
    gScanOid.oid_handler = scanSysctl;
    gScanOid.oid_fmt = "A";
    gScanOid.oid_descr = "whether the touch controller scans, looked at after each start of its firmware";
    gScanOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gScanOid);
}

void penOn()   // what Android's driver sends for its "pen support" (nvt_support_pen_set): host command 0x7b, 1
{
    if (gPen < 3) return;
    const uint8_t command[2] = {0x7b, 1};
    const int rc = nvt_write(&gT->chip, gT->chip.event_buf_addr + 0x50u, command, sizeof command);
    IOLog("BALDUR Touch: pen: the controller was told to look for pens, rc=%d\n", rc);
}

// Only an aggregate of packet kinds reaches the log. Keep samples and raw blocks out of this path.
void penNote(baldur_pen::Kind kind, uint64_t now)
{
    static uint32_t summaries, count[4];
    static uint64_t since;
    if (summaries >= 40) return;
    ++count[unsigned(kind)];
    if (!since) since = now;
    if (now - since < 30000) return;
    since = now;
    if (summaries < 3 || count[0]) {
        ++summaries;
        IOLog("BALDUR Touch: pen: in 30 s %u readings with data, %u without a pen, %u of another format, %u broken\n",
              count[0], count[1], count[2], count[3]);
    }
    memset(count, 0, sizeof count);
}

bool checksumOk(const uint8_t *raw)   // bytes 0..63 and their negated sum
{
    uint8_t sum = 0;
    for (unsigned i = 0; i < NVT_COORD_BUF_LEN; ++i) sum = uint8_t(sum + raw[i]);
    return sum == 0;
}
// What the firmware wrote down about itself before it hung, 2 x 64 bytes; Lenovo's driver logs it at the same moment (MMAP_HISTORY_EVENT0/1 of the cascade map).
// Its meaning is Novatek's, but the same or another history after the next wake says whether it is the same hang.
void firmwareHistory()
{
    uint8_t bytes[128];
    if (nvt_read(&gT->chip, 0x124D7Cu, bytes, 64u) || nvt_read(&gT->chip, 0x124DBCu, bytes + 64, 64u)) return;
    for (unsigned row = 0; row < sizeof bytes; row += 32) {
        char text[2 * 32 + 1];
        for (unsigned i = 0; i < 32; ++i) snprintf(text + 2 * i, 3, "%02x", bytes[row + i]);
        IOLog("BALDUR Touch: the firmware's history %u: %s\n", row / 32, text);
    }
}
bool firmwareLost(const uint8_t *raw)   // the patterns Novatek's driver treats as a restarted or hung controller
{
    bool restarted = true, hung = true;
    for (unsigned i = 0; i < 6u; ++i) {
        restarted = restarted && raw[i] == 0x77u;
        hung = hung && (raw[i] == 0xfdu || raw[i] == 0xfeu);
    }
    return restarted || hung;
}

// The UUID our display publishes ("IOMFBUUID"); WindowServer drops the touches of a touch screen that does not name a display by it.
// NativeLegacyDisplay's instances carry Apple's own vtable on this board (GopDisplayStart.cpp), so to IOKit their class is
// IOMobileFramebufferLegacy and their registry name IOMobileFramebuffer: matching "NativeLegacyDisplay" finds nothing.
bool displayUuidOf(OSDictionary *match, char out[37])
{
    OSIterator *it = match ? IOService::getMatchingServices(match) : nullptr;
    OSSafeReleaseNULL(match);
    bool found = false;
    while (OSObject *o = it && !found ? it->getNextObject() : nullptr) {
        IOService *display = OSDynamicCast(IOService, o);
        if (display && display->getProperty("external") == kOSBooleanTrue) continue;   // the monitor of package/BaldurDp is no touch screen
        OSObject *value = display ? display->copyProperty("IOMFBUUID") : nullptr;
        const OSString *text = OSDynamicCast(OSString, value);
        if (text && pianotouch::screenUuidValid(text->getCStringNoCopy())) {
            strlcpy(out, text->getCStringNoCopy(), 37);
            found = true;
        }
        OSSafeReleaseNULL(value);
    }
    OSSafeReleaseNULL(it);
    return found;
}
bool displayUuid(char out[37])
{
    return displayUuidOf(IOService::serviceMatching("IOMobileFramebufferLegacy"), out) ||
           displayUuidOf(IOService::nameMatching("IOMobileFramebuffer"), out);
}

void quit(const char *why)
{
    IOLog("BALDUR Touch: stopped: %s\n", why);
    __atomic_store_n(&gRunning, 0u, __ATOMIC_RELEASE);
    (void)thread_terminate(current_thread());
}

uint64_t gTestTap;           // x | y << 16 | milliseconds << 32; 0: none
uint32_t gTestTo;            // x | y << 16: where that finger moves to, and back; the same place: it rests. Written before gTestTap

// ---- the lock screen's keys: a keyboard of the kernel's own, fed through sysctl debug.baldur_key (HID usage | modifier byte << 8, one press and
// release) by root or the console user. The lock screen takes a kernel keyboard's keys and not a user-space device's (2026-12-24: IOHIDUserDevice
// typed into TextEdit, never into the password field), so the on-screen keyboard sends its keys here while the screen is locked.
constexpr uint8_t kKeysDescriptor[] = {     // the usual eight bytes: modifiers, nothing, six keys
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xc0};
constexpr uint32_t kKeysProductId = 0x5056, kKeysLocationId = 0x4b455930;    // 'KEY0'
IOService *gKeys;
IOBufferMemoryDescriptor *gKeysReport;
IOLock *gKeysLock;
struct sysctl_oid gKeysOid;

bool consoleUser(uid_t uid)     // whoever owns /dev/console: loginwindow gives it to the user at the console
{
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t node = nullptr;
    if (vnode_lookup("/dev/console", 0, &node, ctx)) return false;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_uid);
    const int err = vnode_getattr(node, &va, ctx);
    vnode_put(node);
    return !err && VATTR_IS_SUPPORTED(&va, va_uid) && va.va_uid == uid;
}

}  // namespace

// Root, or the user whose desktop is on the screen: for debug.baldur_key and /dev/baldurlift.
extern "C" bool baldur_at_the_screen(void)
{
    const uid_t uid = kauth_getuid();
    return !uid || consoleUser(uid);
}

namespace {

int keysSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int value = 0, changed = 0;
    const int err = sysctl_io_number(request, 0, sizeof value, &value, &changed);
    if (err || !changed) return err;
    if (!baldur_at_the_screen()) return EPERM;
    const uint8_t usage = uint8_t(value), held = uint8_t(value >> 8);
    if (!gKeys || !gKeysReport || !usage) return ENODEV;
    const uint8_t reports[4][8] = {{held}, {held, 0, usage}, {held}, {0}};
    IOReturn rc = kIOReturnSuccess;
    IOLockLock(gKeysLock);
    for (unsigned i = held ? 0u : 1u; i < (held ? 4u : 3u) && rc == kIOReturnSuccess; ++i) {
        memcpy(gKeysReport->getBytesNoCopy(), reports[i], sizeof reports[i]);
        rc = baldur_hid_handle_report(gKeys, gKeysReport, 0, 0);
    }
    IOLockUnlock(gKeysLock);
    return rc == kIOReturnSuccess ? 0 : EIO;
}

void keysStart(IOService *platform)
{
    BaldurHidConfig cfg = {};
    cfg.transport = "SPI";
    cfg.manufacturer = "Novatek";
    cfg.product = "TB323FU Keys";
    cfg.vendorId = pianotouch::kVendorId;
    cfg.productId = kKeysProductId;
    cfg.locationId = kKeysLocationId;
    cfg.primaryUsagePage = 0x01u;
    cfg.primaryUsage = 0x06u;
    cfg.reportDescriptor = kKeysDescriptor;
    cfg.reportDescriptorLen = sizeof kKeysDescriptor;
    cfg.builtIn = true;
    gKeysLock = IOLockAlloc();
    gKeysReport = IOBufferMemoryDescriptor::withCapacity(8, kIODirectionOut, false);
    if (gKeysReport) gKeysReport->setLength(8);
    if (gKeysLock && gKeysReport) gKeys = baldur_hid_create_device(platform, &cfg);
    if (gKeys) {
        gKeysOid.oid_parent = &sysctl__debug_children;
        gKeysOid.oid_number = OID_AUTO;
        gKeysOid.oid_kind = CTLTYPE_INT | CTLFLAG_WR | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;
        gKeysOid.oid_arg1 = nullptr;
        gKeysOid.oid_name = "baldur_key";
        gKeysOid.oid_handler = keysSysctl;
        gKeysOid.oid_fmt = "I";
        gKeysOid.oid_descr = "one key for the lock screen: HID usage | modifiers << 8 (root or the console user)";
        gKeysOid.oid_version = SYSCTL_OID_VERSION;
        sysctl_register_oid(&gKeysOid);
    }
    IOLog("BALDUR Touch: keys: %s\n", gKeys ? "device published, debug.baldur_key" : "device FAILED");
}

// The touch controller is a part of the panel's own chip and sleeps with the glass (PanelSleep.h): told so before the glass is (host command 0x11, "deep
// sleep"), and given its firmware again when there are pictures again, as Linux and Android do it. Nothing is read from it meanwhile.
bool askedToRest() {return __atomic_load_n(&gRest, __ATOMIC_ACQUIRE);}
void restWithGlass()
{
    static uint32_t rests, late;
    const int rc = nvt_write_byte(&gT->chip, gT->chip.event_buf_addr + 0x50u, 0x11);
    __atomic_store_n(&gResting, 1u, __ATOMIC_RELEASE);
    while (askedToRest()) {
        assert_wait(const_cast<uint32_t *>(&gRest), THREAD_UNINT);
        if (!askedToRest()) thread_wakeup(const_cast<uint32_t *>(&gRest));
        (void)thread_block(THREAD_CONTINUE_NULL);
    }
    const uint64_t from = nowMs();
    bool back = false;
    for (unsigned tries = 0; tries < 3u && !back && !askedToRest(); ++tries) {
        if (tries) pulseReset();
        back = identify(false) && loadFirmware();
        if (!back) ++late;
    }
    if (back) penOn(), ++gScan.wakes;
    __atomic_store_n(&gResting, 0u, __ATOMIC_RELEASE);
    if (++rests <= 20u || !back) IOLog("BALDUR Touch: slept with the glass (rc=%d), %s after %llu ms; %u times, %u tries more\n", rc, back ? "back" : "NOT back", nowMs() - from, rests, late);
}

void worker(void *, wait_result_t)
{
    IOSleep(3000);   // the display and HID families first
    gT = static_cast<Touch *>(IOMallocData(sizeof(Touch)));
    if (!gT) return quit("no memory");
    memset(gT, 0, sizeof(*gT));
    if (!mapAll()) return quit("register map");
    if (!startBus()) return quit("bus");
    gT->bus = {nullptr, busXfer, busDelay};
    gT->chip.bus = &gT->bus;
    gT->chip.scratch = gT->scratch;
    gT->chip.rxbuf = gT->rx;
    gT->chip.dl_chunk_first = gChunk;
    bool found = false;
    for (unsigned n = 0; n < 3u && !found; ++n) {   // as it is, after its reset line, after the engineering reset too
        if (n) pulseReset();
        found = identify(n > 1u);
    }
    if (!found) return quit("controller did not answer");
    if (gMode < 2u) return quit("identify only");
    const int parsed = nvt_fw_parse_nt36536(&gT->fw, baldur_touch_fw, baldur_touch_fw_len);
    IOLog("BALDUR Touch: firmware file %u bytes, parse rc=%d, %u parts\n", baldur_touch_fw_len, parsed, gT->fw.count);
    if (parsed) return quit("firmware file");
    if (!loadFirmware()) return quit("firmware download");
    penOn();

    IOService *platform = IOService::getPlatform();
    if (!platform || !baldur_hid_ensure_ready()) return quit("IOHIDDevice");
    static constexpr pianotouch::TouchDescriptor kDescriptor = pianotouch::kTouchDescriptorDefault;
    BaldurHidConfig cfg = {};
    cfg.transport = "SPI";
    cfg.manufacturer = "Novatek";
    cfg.product = "TB323FU Touch Pointer";
    cfg.vendorId = pianotouch::kVendorId;
    cfg.productId = pianotouch::kProductId;
    cfg.locationId = 0x54434830u;
    cfg.primaryUsagePage = 0x01u;
    cfg.primaryUsage = 0x02u;
    cfg.reportDescriptor = kDescriptor.bytes;
    cfg.reportDescriptorLen = kDescriptor.length;
    IOService *hid = baldur_hid_create_device(platform, &cfg);

    static char uuid[37] = {};
    unsigned waited = 0;
    while (!displayUuid(uuid) && waited < 20000u) {
        IOSleep(500);
        waited += 500u;
    }
    BaldurHidConfig screenCfg = {};
    screenCfg.transport = "SPI";
    screenCfg.manufacturer = "Novatek";   // never Apple's: AppleMultitouchDriver would take it
    screenCfg.product = "TB323FU Touch Screen";
    screenCfg.vendorId = pianotouch::kScreenVendorId;
    screenCfg.productId = pianotouch::kScreenProductId;
    screenCfg.locationId = pianotouch::kScreenLocationId;
    screenCfg.primaryUsagePage = pianotouch::kPageDigitizer;
    screenCfg.primaryUsage = pianotouch::kUsageTouchScreen;
    // The display driver turns every frame for the upright panel: touches are turned back before macOS sees them.
    uint32_t turn = baldur_panel_turn();
    // What macOS turns the desktop by on top (PanelHold.h). BackBoard does that for the touch screen; the pointer and the pen have to be turned here.
    uint32_t desktop = baldur_panel_desktop();
    const int32_t deskW = turn ? kPanelH : kPanelW, deskH = turn ? kPanelW : kPanelH;
    static constexpr pianotouch::ScreenDescriptor kUpright = pianotouch::kScreenDescriptor, kLandscape = pianotouch::kScreenDescriptorLandscape;
    screenCfg.reportDescriptor = turn ? kLandscape.bytes : kUpright.bytes;
    screenCfg.reportDescriptorLen = turn ? kLandscape.length : kUpright.length;
    screenCfg.digitizer = true;
    screenCfg.displayUUID = uuid[0] ? uuid : nullptr;
    IOService *screen = baldur_hid_create_device(platform, &screenCfg);
    IOBufferMemoryDescriptor *screenReport =
        IOBufferMemoryDescriptor::withCapacity(pianotouch::kScreenReportBytes, kIODirectionOut, false);
    IOLog("BALDUR Touch: pointer %s, touch screen %s, display UUID %s after %u ms\n", hid ? "published" : "failed",
          screen ? "published" : "failed", uuid[0] ? "found" : "missing", waited);
    // The pen: no touch screen's properties, or IOHIDEventDriver would make one collection event of it instead of a tablet's.
    IOService *penDevice = nullptr;
    IOBufferMemoryDescriptor *penReport = nullptr;
    if (gPen >= 2) {
        BaldurHidConfig penCfg = {};
        penCfg.transport = "SPI";
        penCfg.manufacturer = "Novatek";
        penCfg.product = "TB323FU Pen";
        penCfg.vendorId = baldur_pen::kVendorId;
        penCfg.productId = baldur_pen::kProductId;
        penCfg.locationId = baldur_pen::kLocationId;
        penCfg.primaryUsagePage = 0x0du;
        penCfg.primaryUsage = 0x02u;
        penCfg.reportDescriptor = baldur_pen::kDescriptor.bytes;
        penCfg.reportDescriptorLen = baldur_pen::kDescriptor.length;
        penReport = IOBufferMemoryDescriptor::withCapacity(baldur_pen::kReport, kIODirectionOut, false);
        if (penReport) penReport->setLength(baldur_pen::kReport), penDevice = baldur_hid_create_device(platform, &penCfg);
    }
    if (gPen) IOLog("BALDUR Touch: pen: level %u, %s\n", gPen, gPen < 2 ? "only looking" : penDevice ? "device published" : "device FAILED");
    keysStart(platform);
    scanStart();
    baldur_pen::Tracker &pen = gT->pen;
    IOBufferMemoryDescriptor *report = IOBufferMemoryDescriptor::withCapacity(pianotouch::kPointerBytes, kIODirectionOut, false);
    if (!hid || !report || !screenReport) return quit("HID device");
    report->setLength(pianotouch::kPointerBytes);
    screenReport->setLength(pianotouch::kScreenReportBytes);
    pianotouch::NativeRouter &router = gT->router;
    pianotouch::NativeDelivery &delivery = gT->delivery;
    pianotouch::NativeOut &screenOut = gT->screenOut;
    pianotouch::nativeReset(router, true);   // the display's own axes: BackBoard applies a rotation set in macOS itself
    bool direct = gMode >= 3u && screen && uuid[0], toggled = false;   // without the UUID direct touches go nowhere
    uint64_t fiveSinceMs = 0;

    static pianotouch::Gesture gesture;
    pianotouch::GestureConfig gestureCfg;
    gestureCfg.gestures = true;
    gestureCfg.slopPx = 48;
    gestureCfg.scrollPx = 4;
    pianotouch::gestureReset(gesture, gestureCfg);

    uint32_t slotFrames[NVT_MAX_FINGERS + 1] = {};
    uint32_t reports = 0, reportErrors = 0, readErrors = 0, sumErrors = 0, sumGood = 0, reloads = 0, settled = 0;
    baldur_touch::Health health;
    uint64_t loadedMs = nowMs(), scanSeen = 0;              // the firmware, last; and the load that was looked at (lookAtScan)
    uint32_t keysBefore = 0;
    uint64_t lastKeysMs = 0;
    int32_t keysX[NVT_MAX_FINGERS + 1] = {}, keysY[NVT_MAX_FINGERS + 1] = {};
    bool keysDown = false;                                  // fingers on the lifted keyboard; down: fingers that are macOS's
    bool useSum = true, down = false, dark = false, palm = false;
    bool testing = false, again = false;                    // again: what was read is not dealt with yet, so read once more whatever the pin says
    unsigned pace = 4;
    uint64_t lastGoodMs = nowMs(), lastTouchMs = 0;
    uint64_t lastFingerMs = lastGoodMs, turnUs = 0;         // the last frame with a finger in it; when this turn of the loop began
    uint32_t wakeTold = 0;
    uint32_t heldBefore = 0;
    int32_t sentX[NVT_MAX_FINGERS + 1] = {}, sentY[NVT_MAX_FINGERS + 1] = {};
    auto send = [&](const pianotouch::GestureOut &out) {
        for (unsigned r = 0; r < out.n; ++r) {
            uint8_t bytes[pianotouch::kMaxReportBytes] = {};
            const bool upright = desktop % 180 == 90;
            if (pianotouch::pointerReport(out.r[r], upright ? deskH : deskW, upright ? deskW : deskH, false, bytes) != pianotouch::kPointerBytes) continue;
            memcpy(report->getBytesNoCopy(), bytes, pianotouch::kPointerBytes);
            const IOReturn rc = baldur_hid_handle_report(hid, report, 0, 0);
            if (rc != kIOReturnSuccess && ++reportErrors <= 5u) IOLog("BALDUR Touch: report error %#x\n", rc);
            ++reports;
        }
    };
    auto sendScreen = [&]() {
        delivery.submit(screenOut, [&](const uint8_t *bytes) {
            memcpy(screenReport->getBytesNoCopy(), bytes, pianotouch::kScreenReportBytes);
            const IOReturn rc = baldur_hid_handle_report(screen, screenReport, 0, 0);
            ++reports;
            if (rc == kIOReturnSuccess) return true;
            if (++reportErrors <= 5u) IOLog("BALDUR Touch: touch screen report error %#x\n", rc);
            return false;
        });
    };
    auto sendKeys = [&]() {
        for (unsigned r = 0; r < gT->keysOut.count; ++r) (void)baldur_panel_lift_touch(gT->keysOut.report[r]);     // nobody reads them any more: that is all right
    };
    auto release = [&]() {
        if (keysDown) {
            pianotouch::nativeCancel(gT->keysRouter, gT->keysOut);
            sendKeys();
            keysDown = false;
        }
        if (screen) {
            pianotouch::nativeCancel(router, screenOut);
            sendScreen();
        }
        pianotouch::GestureOut out;
        pianotouch::gestureCancel(gesture, out, nowMs());
        send(out);
        memset(slotFrames, 0, sizeof(slotFrames));
        down = false;
    };
    auto sendPen = [&](const baldur_pen::Reports &out) {
        for (unsigned r = 0; penDevice && r < out.count; ++r) {
            memcpy(penReport->getBytesNoCopy(), out.bytes[r], baldur_pen::kReport);
            const IOReturn rc = baldur_hid_handle_report(penDevice, penReport, 0, 0);
            ++reports;
            if (rc != kIOReturnSuccess && ++reportErrors <= 5u) IOLog("BALDUR Touch: pen: report error %#x\n", rc);
        }
    };
    auto penLeaves = [&](uint64_t ms) {
        baldur_pen::Reports out;
        pen.leave(ms, baldur_hold::shown(turn, desktop), out);
        sendPen(out);
    };
    // The pen is macOS's own business with its own places on the glass: with it the picture stays where it is. So it does without a landscape display.
    const bool lifts = turn && gPen < 2 && baldur_panel_lift_zone && baldur_panel_lift_touch && baldur_panel_lift_fingers;
    if (lifts) pianotouch::nativeReset(gT->keysRouter, false), baldur_panel_lift_fingers();
    __atomic_store_n(&gRunning, 1u, __ATOMIC_RELEASE);
    IOLog("BALDUR Touch: ready (%s, irq=%u)\n", direct ? "direct touch" : "pointer", rd32(gT->irqPin.va, 4) & 1u);

    for (;;) {
        if (askedToRest()) {
            if (down || keysDown) release();
            penLeaves(nowMs());
            restWithGlass();
            health = {}, loadedMs = nowMs(), dark = palm = false, turnUs = 0;
            memset(slotFrames, 0, sizeof slotFrames);
            continue;
        }
        // How long the turn before took, its sleep included: the most a finger that came meanwhile has waited for this loop (wakeNote below).
        const uint64_t turnBeganUs = nowUs(), lastTurnUs = turnUs;
        turnUs = turnBeganUs;
        // The buffer always holds the current state, and the interrupt is a short pulse: only its latch can tell that there is something new.
        static uint8_t last[NVT_FRAME_LEN];
        bool fired = false;
        if (gLatch.possible) {
            fired = rd32(gT->irqPin.va, baldur_touch::kPinStatus) & 1u;
            if (fired) wr32(gT->irqPin.va, baldur_touch::kPinStatus, 0);       // before the report is read: one that comes meanwhile stays announced
            const bool busy = down || keysDown || pen.here || palm || dark || health.doubt() || testing || __atomic_load_n(&gTestTap, __ATOMIC_ACQUIRE);
            if (!gLatch.look(fired, busy, nowMs()) && !again) {
                IOSleep(gLatch.believed && !busy && baldur_screen_lit && !baldur_screen_lit() ? 20 : pace);
                continue;
            }
            again = false;
        }
        uint8_t raw[NVT_FRAME_LEN] = {};
        nvt_finger fingers[NVT_MAX_FINGERS];
        unsigned count = 0;
        const int rc = nvt_read_frame_nt36536(&gT->chip, fingers, &count, raw, gPen ? NVT_FRAME_LEN : NVT_COORD_BUF_LEN);
        const uint64_t now = nowMs();
        using baldur_touch::Report;
        const Report state = rc ? Report::Error : firmwareLost(raw) ? Report::Gone : Report::Good;
        if (gLatch.possible && state == Report::Good) {
            const bool was = gLatch.believed, over = gLatch.ended;
            gLatch.result(fired, memcmp(raw, last, sizeof raw) != 0);
            memcpy(last, raw, sizeof last);
            static uint64_t toldMs = 0;
            if (gLatch.believed != was || gLatch.ended != over || now - toldMs >= 300000u) {
                // Any contact could be on a software keyboard. Aggregate counts only.
                IOLog("BALDUR Touch: announcements %s: %u changes announced, %u not; %u reads, %u spared, %u reports, %u errors\n",
                      gLatch.believed ? "believed" : gLatch.ended ? "not to be relied on" : "on trial", gLatch.announced, gLatch.missed, gLatch.reads,
                      gLatch.spared, reports, reportErrors);
                toldMs = now;
            }
        }
        if (rc && ++readErrors <= 5u) IOLog("BALDUR Touch: read error %d\n", rc);
        const uint64_t stood = health.stands(now);
        const uint32_t announced = health.announced();
        if (health.see(state, fired, now)) {
            if (down || keysDown) release();
            penLeaves(now);
            ++gScan.lost;
            if (++reloads <= 20u)
                IOLog("BALDUR Touch: reload %u, %u in a row (%s, first byte %02x, for %llu ms, announced %u times)\n", reloads, health.reloads + 1u,
                      rc ? "read errors" : "firmware lost", raw[0], health.stands(now), health.announced());
            if (!rc && reloads <= 5u) firmwareHistory();
            if (health.reloads) pulseReset();               // the last time did not help: from further back
            if ((!rc || startBus()) && identify(false) && loadFirmware()) penOn();
            health.loaded(loadedMs = nowMs());
            continue;
        }
        if (stood && state == Report::Good && ++settled <= 20u)
            IOLog("BALDUR Touch: the controller said for %llu ms that it hangs, announced %u times, until %llu ms after its firmware; then it went on\n", stood,
                  announced, now - loadedMs);
        if (const uint32_t held = baldur_panel_turn(), mac = baldur_panel_desktop(); held != turn || mac != desktop) {   // the tablet was turned round
            if (down || keysDown) release();
            penLeaves(now);
            turn = held;
            desktop = mac;
        }
        if (scanSeen != loadedMs && !down && now - loadedMs >= 300u) scanSeen = loadedMs, lookAtScan();
        bool good = state == Report::Good;
        if (good && useSum) {
            if (checksumOk(raw)) {
                if (count) ++sumGood;
            } else {
                good = false;
                if (++sumErrors <= 3u) IOLog("BALDUR Touch: invalid checksum (%u)\n", sumErrors);
                if (sumErrors >= 200u && !sumGood) {   // this firmware does not send one
                    useSum = false;
                    IOLog("BALDUR Touch: no valid checksum with a touch yet, no longer checked\n");
                }
            }
        }
        if (!good) {
            again = true;
            if ((down || keysDown) && now - lastGoodMs > 100u) release();
            if (gPen) {
                baldur_pen::Reports out;
                pen.quiet(now, baldur_hold::shown(turn, desktop), false, out);
                sendPen(out);
            }
            IOSleep(health.stands(now) > 100u ? 20 : 4);
            continue;
        }
        lastGoodMs = now;
        if (gPen) {
            baldur_pen::Reports out;
            const bool lit = !baldur_screen_lit || baldur_screen_lit();
            const auto kind = pen.feed(raw + baldur_pen::kAt, now, baldur_hold::shown(turn, desktop), lit, out);
            if (!lit && pen.pressed && penDevice && baldur_screen_touch) (void)baldur_screen_touch();     // lights the screen as a finger does
            if (penDevice && out.count) {
                if (baldur_scan_wake) baldur_scan_wake();
                if (baldur_idle_touched) baldur_idle_touched();
                if (iceland_gpu_input_boost) iceland_gpu_input_boost(200);
            }
            sendPen(out);
            penNote(kind, now);
        }
        pianotouch::GestureContact contacts[NVT_MAX_FINGERS];
        bool seen[NVT_MAX_FINGERS + 1] = {};
        unsigned n = 0;
        for (unsigned i = 0; i < count; ++i) {
            const nvt_finger &f = fingers[i];
            if (f.x > TB_PANEL_X_MAX || f.y > TB_PANEL_Y_MAX || seen[f.id]) continue;
            seen[f.id] = true;
            int32_t x = int32_t(uint32_t(f.x) * uint32_t(kPanelW - 1) / TB_PANEL_X_MAX);
            int32_t y = int32_t(uint32_t(f.y) * uint32_t(kPanelH - 1) / TB_PANEL_Y_MAX);
            baldur_turn::point(turn, kPanelW, kPanelH, x, y);
            contacts[n++] = {f.id, false, x, y, ++slotFrames[f.id]};
        }
        // A tap nobody made, to measure what macOS does with it (baldur_touch_test); a real finger ends it.
        static uint64_t testUntil = 0, testFrom = 0;
        static int32_t testX = 0, testY = 0, testAt[4] = {};
        if (const uint64_t tap = __atomic_load_n(&gTestTap, __ATOMIC_ACQUIRE)) {
            const uint32_t to = gTestTo;
            testAt[0] = int32_t(tap & 0xffff), testAt[1] = int32_t((tap >> 16) & 0xffff), testAt[2] = int32_t(to & 0xffff), testAt[3] = int32_t(to >> 16);
            testFrom = now, testUntil = now + (tap >> 32);
            __atomic_store_n(&gTestTap, 0ull, __ATOMIC_RELEASE);
        }
        if (now < testUntil) {                                      // it rests for 0.1 s, then each way takes 0.7 s
            constexpr uint64_t kWay = 700;
            const uint64_t t = now - testFrom < 100 ? 0 : (now - testFrom - 100) % (2 * kWay);
            const int32_t part = int32_t(t < kWay ? t : 2 * kWay - t);
            testX = testAt[0] + (testAt[2] - testAt[0]) * part / int32_t(kWay), testY = testAt[1] + (testAt[3] - testAt[1]) * part / int32_t(kWay);
        }
        testing = now < testUntil;
        if (n || now >= testUntil) testUntil = 0;
        else if (testX < deskW && testY < deskH) seen[1] = true, contacts[n++] = {1, false, testX, testY, ++slotFrames[1]};
        for (unsigned i = 0; i <= NVT_MAX_FINGERS; ++i)
            if (!seen[i]) slotFrames[i] = 0;
        // The first finger after ten seconds without one (work/drivers/touch-wake): the turn before it, which it may have waited for, and
        // how long it took to deal with it. Times only.
        const uint64_t restMs = now - lastFingerMs;
        const bool fingerCame = n && restMs >= 10000u;
        if (n) lastFingerMs = now;
        auto wakeNote = [&](const char *what) {
            if (!fingerCame || wakeTold >= 8u) return;
            ++wakeTold;
            IOLog("BALDUR Touch: finger after %llu s of rest: the turn before took %llu us (%s), %s %llu us after this one began\n", restMs / 1000u,
                  lastTurnUs ? turnBeganUs - lastTurnUs : 0ull, gLatch.believed ? "announcements believed" : "read every turn", what,
                  nowUs() - turnBeganUs);
        };
        // The hand that holds the pen: its touches count neither while the pen is near nor afterwards, until all of them are up.
        if (n && penDevice && pen.keepsFingersOut(now)) palm = true;
        else if (!n) palm = false;
        if (palm) {
            if (down || keysDown) release();
            IOSleep(1);
            continue;
        }
        // On a dark screen a touch means nothing to macOS, and one that began there stays so until all fingers are up.
        if (n && baldur_screen_touch && !baldur_screen_touch()) dark = true;
        else if (!n) dark = false;
        if (dark) {
            if (down || keysDown) release();
            wakeNote("swallowed on a dark screen");
            IOSleep(baldur_screen_lit && !baldur_screen_lit() ? 40 : 8);
            continue;
        }
        // Everything the next picture needs wakes up while macOS is still being told: the panel's full rate, the GPU's clock and memory.
        if (n && baldur_scan_wake) baldur_scan_wake();
        if (n && baldur_idle_touched) baldur_idle_touched();
        if (n && baldur_light_touched) baldur_light_touched();
        // From here on n are the fingers that macOS gets to see.
        const unsigned all = n;
        pianotouch::NativeContact onKeys[NVT_MAX_FINGERS];
        unsigned keys = 0;
        if (lifts) {
            const baldur_lift::Zone zone = baldur_lift::unpacked(baldur_panel_lift_zone());
            n = 0;
            for (unsigned i = 0; i < all; ++i) {
                pianotouch::GestureContact c = contacts[i];
                if (gT->lifted.place(c.id, c.y, uint32_t(deskH), zone)) onKeys[keys++] = {c.id, false, c.x, c.y, c.x, c.y};
                else contacts[n++] = c;
            }
            gT->lifted.frame(seen, NVT_MAX_FINGERS + 1);
        }
        static uint32_t boost = 1, turns = 0;                       // baldur-boost: 0 never, 1 always, 2 every other touch, to compare
        static bool asked = false;
        if (!asked) asked = true, (void)PE_parse_boot_argn("baldur-boost", &boost, sizeof boost);
        if (n && !down) ++turns;
        const bool raise = boost == 1 || (boost == 2 && (turns & 1));
        if (n && raise && iceland_gpu_input_boost) iceland_gpu_input_boost(200);
        if (n && !down && baldur_scan_touched) baldur_scan_touched(raise);
        // Five fingers held: the other kind of input, once per hold.
        if (all < 5u) fiveSinceMs = 0;
        else if (!fiveSinceMs) fiveSinceMs = now;
        if (!all) toggled = false;
        if (fiveSinceMs && !toggled && screen && now - fiveSinceMs >= 1500u) {
            release();
            direct = !direct;
            toggled = true;
            IOLog("BALDUR Touch: five fingers: now %s\n", direct ? "direct touch" : "pointer");
        }
        if (toggled) {
            down = false;   // nothing more until every finger is up
            IOSleep(4);
            continue;
        }
        bool later = false;                                 // a finger on the keyboard has moved and that is still to be told
        if (keys || keysDown) {
            uint32_t on = 0;
            bool went = false;
            for (unsigned i = 0; i < keys; ++i) {
                on |= 1u << onKeys[i].id;
                went = went || onKeys[i].x != keysX[onKeys[i].id] || onKeys[i].y != keysY[onKeys[i].id];
            }
            if (on != keysBefore || !keysDown || now - lastKeysMs >= (went ? 3u : 16u)) {
                for (unsigned i = 0; i < keys; ++i) keysX[onKeys[i].id] = onKeys[i].x, keysY[onKeys[i].id] = onKeys[i].y;
                pianotouch::nativeUpdate(gT->keysRouter, onKeys, keys, deskW, deskH, deskW, deskH, gT->keysOut);
                sendKeys();
                keysBefore = on;
                lastKeysMs = now;
            } else later = went;
            keysDown = keys != 0;
        }
        // A finger that comes or goes is sent at once, a moving one up to 300 times a second, a resting
        // one 60 times.
        uint32_t held = 0;
        bool moved = false;
        for (unsigned i = 0; i < n; ++i) {
            held |= 1u << contacts[i].id;
            moved = moved || contacts[i].x != sentX[contacts[i].id] || contacts[i].y != sentY[contacts[i].id];
        }
        // How often the controller has something new: times only, no positions.
        static uint32_t steps = 0, stepUs = 0, told = 0;
        static uint64_t changedAt = 0;
        if (n && moved) {
            uint64_t us = 0;
            const uint64_t at = mach_absolute_time();
            absolutetime_to_nanoseconds(at - changedAt, &us);
            us /= 1000;
            changedAt = at;
            if (down && us < 20000) ++steps, stepUs += uint32_t(us);
            if (steps == 1000) {
                if (told++ < 10) IOLog("BALDUR Touch: a moving finger is new every %u us\n", stepUs / steps);
                steps = stepUs = 0;
            }
        }
        if (direct && n && down && held == heldBefore && now - lastTouchMs < (moved ? 3u : 16u)) {
            again = moved || later;
            IOSleep(2);
            continue;
        }
        heldBefore = held;
        for (unsigned i = 0; i < n; ++i) sentX[contacts[i].id] = contacts[i].x, sentY[contacts[i].id] = contacts[i].y;
        if ((n || down) && direct) {
            pianotouch::NativeContact touching[NVT_MAX_FINGERS];
            for (unsigned i = 0; i < n; ++i)
                touching[i] = {contacts[i].id, false, contacts[i].x, contacts[i].y, contacts[i].x, contacts[i].y};
            pianotouch::nativeUpdate(router, touching, n, deskW, deskH, deskW, deskH, screenOut);
            sendScreen();
            lastTouchMs = now;
        } else if (n || down) {
            pianotouch::GestureOut out;
            for (unsigned i = 0; i < n; ++i) baldur_hold::point(desktop, deskW, deskH, contacts[i].x, contacts[i].y);
            pianotouch::gestureUpdate(gesture, contacts, n, now, out);
            send(out);
            lastTouchMs = now;
        }
        wakeNote("macOS told");
        down = n != 0;
        again = again || later;
        pace = all || pen.here ? 1 : now - (lastTouchMs > lastKeysMs ? lastTouchMs : lastKeysMs) < 10000u ? 2 : 4;     // a finger must not wait to be seen
        IOSleep(pace);
    }
}

}  // namespace

// A finger that goes down at this place of the glass, in pixels (while nothing is lifted: of macOS's picture), moves to the other one and back while there
// is time, and goes up again. For the one who measures (PanelPace.cpp): only with baldur-pace=1 is there anybody who calls it. False: the last one has
// not begun yet.
extern "C" bool baldur_touch_test(uint32_t x, uint32_t y, uint32_t toX, uint32_t toY, uint32_t ms)
{
    if (x > 0xffff || y > 0xffff || toX > 0xffff || toY > 0xffff || !ms || ms > 8000 || !__atomic_load_n(&gStarted, __ATOMIC_ACQUIRE)) return false;
    if (__atomic_load_n(&gTestTap, __ATOMIC_ACQUIRE)) return false;     // one writer: the tool that measures
    gTestTo = toY << 16 | toX;
    __atomic_store_n(&gTestTap, uint64_t(ms) << 32 | y << 16 | x, __ATOMIC_RELEASE);
    return true;
}

extern "C" void baldur_touch_start(void)
{
    (void)PE_parse_boot_argn("baldur-touch", &gMode, sizeof(gMode));
    (void)PE_parse_boot_argn("baldur-pen", &gPen, sizeof(gPen));
    (void)PE_parse_boot_argn("baldur-touch-latch", &gLatchOn, sizeof(gLatchOn));
    (void)PE_parse_boot_argn("baldur-touch-chunk", &gChunk, sizeof(gChunk));
    if (gChunk > 4096u) gChunk = 4096u;   // and its command byte: one GPI DMA transfer (BaldurGpiSpi.cpp)
    if (!gMode || __atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
    thread_t thread = nullptr;
    const kern_return_t kr = kernel_thread_start(worker, nullptr, &thread);
    if (kr == KERN_SUCCESS) thread_deallocate(thread);
    IOLog("BALDUR Touch: worker start %d (mode %u)\n", kr, gMode);
}

// From the panel's thread (PanelScan.cpp): the glass is about to sleep, or shows pictures again. Going down it waits until the controller has been told.
extern "C" void baldur_touch_rest(bool on)
{
    __atomic_store_n(&gRest, uint32_t(on), __ATOMIC_RELEASE);
    thread_wakeup(const_cast<uint32_t *>(&gRest));
    for (unsigned n = 0; on && gRunning && n < 100u && !__atomic_load_n(&gResting, __ATOMIC_ACQUIRE); ++n) IOSleep(5);
}
