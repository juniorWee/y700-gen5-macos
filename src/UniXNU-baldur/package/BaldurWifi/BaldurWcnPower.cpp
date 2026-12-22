// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared power sequencer of the WCN7860 "Peach" chip (Wi-Fi 7 + Bluetooth) for the Lenovo Legion Y700 Gen 5 (TB323FU, SM8850P),
// plus the other rails and bus votes that iceland kept in the same file (USB, video, PCIe 0 PHY).
//
// Origin: iceland package/power/IcelandWcnPower.cpp (OnePlus Pad 3 Pro, same SoC); the exported names are upstream's, so that code
// ported from there calls it unchanged. What is different here is listed in UPSTREAM and in docs/baldur-wifi.md. In short: rails, order
// and votes are those of this tablet's device tree (L3K_E1 and, for Bluetooth, L6K_E1 are extra), the RPMh code is one session helper
// on TCS 2 that waits for an idle slot, the PCIe bus vote goes to SN4 (QPC0 is not on the PCIe path), and the pin that is a sleep
// clock on the OnePlus (pmk8850 gpio3, the LCM thermistor here) is never written.
//
// Every number was compared with hwinfo/live.dts: qcom,cnss-peach@b0000000, wcn786x, rsc@18900000, arbiter@c400000.
// Thread context only: the functions take a mutex and sleep.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "QcomRpmh.h"
}
#include "BaldurWcnPower.h"

namespace {

void plog(const char *format, ...) __attribute__((format(printf, 1, 2)));
void plog(const char *format, ...)
{
    char line[320];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    IOLog("BALDUR Wcn: %s\n", line);
}

// ---------------------------------------------------------------- mapping, lock

struct Window {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *va = nullptr;
    bool open(uint64_t base, uint64_t size)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        va = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
        return va != nullptr;
    }
    ~Window()
    {
        if (map) map->release();
    }
};

IOLock *gLock;

IOLock *powerLock()
{
    IOLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);
    if (lock) return lock;
    IOLock *candidate = IOLockAlloc();
    if (!candidate) return nullptr;
    if (__atomic_compare_exchange_n(&gLock, &lock, candidate, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return candidate;
    IOLockFree(candidate);
    return lock;
}

struct Locked {
    IOLock *lock;
    Locked() : lock(powerLock()) {if (lock) IOLockLock(lock);}
    ~Locked() {if (lock) IOLockUnlock(lock);}
    explicit operator bool() const {return lock != nullptr;}
};

inline void barrier() {__asm__ volatile("dsb sy" ::: "memory");}

// ---------------------------------------------------------------- RPMh (all under gLock)

constexpr uint64_t kCmdDbBase = 0x81c60000ull;      // reserved-memory/cmd-db@81c60000
constexpr size_t kCmdDbSize = 0x20000;
constexpr uint64_t kRscDrv = 0x18920000ull;         // rsc@18900000, "drv-2"
constexpr uint64_t kRscDrvSize = 0x10000;
constexpr uint32_t kRscTcsOffset = 0xd00;           // qcom,tcs-offset
constexpr unsigned kTcs = 2;                        // the third and last of the active slots (qcom,tcs-config)

uint8_t *gCmdDb;                                    // private copy, kept: 128 KiB

bool loadCmdDb()
{
    if (gCmdDb) return true;
    Window window;
    if (!window.open(kCmdDbBase, kCmdDbSize)) return false;
    if (window.va[1] != QCOM_CMD_DB_MAGIC) {
        plog("command database: magic %08x, not %08x", window.va[1], QCOM_CMD_DB_MAGIC);
        return false;
    }
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    if (!copy) return false;
    for (size_t at = 0; at < kCmdDbSize; at += 4) {
        const uint32_t word = window.va[at / 4];
        memcpy(copy + at, &word, 4);
    }
    gCmdDb = copy;
    return true;
}

bool findResource(const char *name, QcomRpmhResource *out)
{
    memset(out, 0, sizeof *out);
    return gCmdDb && qcom_cmd_db_find(gCmdDb, kCmdDbSize, name, out) == QcomRpmhOk;
}

class Rpmh {
    Window window_;
    QcomRscLayout layout_ = {};
    volatile uint32_t *tcs_ = nullptr;
    uint32_t reg(uint32_t offset) const {return tcs_[offset / 4];}
    uint32_t slot(uint32_t offset) const {return reg(layout_.tcs_stride * kTcs + offset);}
    void apply(const QcomRpmhWrite *writes, unsigned count)
    {
        for (unsigned i = 0; i < count; ++i) tcs_[writes[i].offset / 4] = writes[i].value;
        barrier();
    }

public:
    uint32_t id = 0;
    unsigned acknowledged = 0, failed = 0;

    int open()
    {
        if (!loadCmdDb() || !window_.open(kRscDrv, kRscDrvSize)) return -12;
        id = window_.va[0];
        layout_ = qcom_rsc_layout(id);
        tcs_ = window_.va + kRscTcsOffset / 4;
        return 0;
    }

    // One command, acknowledged by the resource (a VRM answers when the rail has settled). Completion is polled from the slot itself
    // (its status 1 = idle, the command's status = issued and completed; the same on the other SM8850P/SM8750 ports) with the slot's
    // interrupt masked: the RSC has one interrupt line, and a handler another driver may put there does not know this slot.
    bool send(uint32_t address, uint32_t value)
    {
        constexpr uint32_t issuedAndDone = 1u << 8 | 1u << 16;
        const uint32_t bit = 1u << kTcs;
        for (unsigned i = 0; !(slot(layout_.status) & 1u); ++i) {
            if (i == 200) {                                             // 10 ms: a request that never ended; it must not be overwritten
                ++failed;
                plog("rpmh: slot %u is not idle (status %x), %08x=%x not sent", kTcs, slot(layout_.status), address, value);
                return false;
            }
            IODelay(50);
        }
        if (tcs_[0] & bit) {
            tcs_[0] &= ~bit;                                            // offset 0: interrupt enable, shared by all slots
            barrier();
        }
        QcomRpmhWrite writes[16];
        const unsigned count = qcom_rpmh_active_request(&layout_, kTcs, &address, &value, 1, writes, 16);
        if (!count) {
            ++failed;
            return false;
        }
        apply(writes, count);
        bool done = false;
        uint32_t command = 0;
        for (unsigned i = 0; i < 1000 && !done; ++i) {                  // 20 ms
            IODelay(i ? 20 : 5);
            command = slot(layout_.cmd_msgid + 12);
            done = (slot(layout_.status) & 1u) && command != 0xffffffffu && (command & issuedAndDone) == issuedAndDone;
        }
        if (!done) {
            ++failed;                                                   // still the hardware's: left as it is
            plog("rpmh: %08x=%x timed out, slot status %x, command status %x", address, value, slot(layout_.status), command);
            return false;
        }
        apply(writes, qcom_rpmh_finish(&layout_, kTcs, writes, 16));
        ++acknowledged;
        return true;
    }
};

struct Rail {
    const char *name;
    uint16_t millivolts, high;  // what Android asks for at power-up; upstream's value (boot argument wcn-hv=1), never above Android's maximum
    uint8_t mode;               // VRM mode: 5 = LDO automatic (OPM), 6 = buck automatic, 7 = high power
};

bool voteRail(Rpmh &rpmh, const Rail &rail, bool high, uint32_t *address)
{
    QcomRpmhResource resource;
    if (!findResource(rail.name, &resource)) {
        plog("rail %s is not in the command database", rail.name);
        return false;
    }
    *address = resource.address;
    const bool mode = rpmh.send(resource.address + 8, high ? 7u : rail.mode);
    const bool level = rpmh.send(resource.address, high ? rail.high : rail.millivolts);
    const bool enable = rpmh.send(resource.address + 4, 1);
    return mode && level && enable;
}

// A bus vote (BCM) for bytes/s through a node of the given width: Linux bcm-voter.c, icc-rpmh aux data = unit, width.
uint32_t busVote(const QcomRpmhResource &resource, uint64_t kiloBytes, unsigned nodeWidth)
{
    const uint64_t unit = resource.level_count >= 3 ? static_cast<uint64_t>(resource.levels[0]) | static_cast<uint64_t>(resource.levels[1]) << 16 : 0;
    uint64_t vote = 0x400;
    if (unit && resource.levels[2]) vote = ((kiloBytes * resource.levels[2] + nodeWidth - 1) / nodeWidth * 1000 + unit - 1) / unit;
    if (!vote) vote = 1;
    if (vote > 0x3fff) vote = 0x3fff;
    return 1u << 30 | 1u << 29 | static_cast<uint32_t>(vote) << 14 | static_cast<uint32_t>(vote);
}

// The chip's rails, Android's names in the comments (qcom,cnss-peach vdd-wlan-*-config: the minimum is what it votes).
// S7F and S8F also feed LDOs of the rest of the board: high power mode, so that this vote can never be weaker than the firmware's.
const Rail kChipRails[] = {
    {"L2G_E0", 1800, 1800, 5},  // aon / BT vdd18-aon
    {"L3G_E0", 1200, 1200, 5},  // io12 / BT vdd12-io
    {"L3K_E1", 1200, 1200, 7},  // ant-share; not on the OnePlus
    {"S2J_E1", 892, 1000, 6},   // dig (AON, WLMX, RFA 0.9 V)
    {"S1J_E1", 892, 1000, 6},   // cx (WLCX)
    {"S7F_E0", 1328, 1340, 7},  // rfa2 (RFA 1.3 V)
    {"S8F_E0", 1876, 1960, 7},  // rfa1 (RFA 1.9 V)
};
constexpr unsigned kChipRailCount = sizeof kChipRails / sizeof kChipRails[0];
const Rail kBluetoothRail = {"L6K_E1", 1800, 1800, 7};   // wcn786x qcom,bt-ant-ldo, 1800..1860 mV

bool gChipUp, gBluetoothRailUp, gPhyUp, gUsbUp, gVideoUp;
bool gBluetoothOwnsPin, gBluetoothPinHigh, gPinLoweredForWifi;

int voteChip()
{
    Rpmh rpmh;
    int result = rpmh.open();
    if (result) {
        plog("chip rails: RPMh is not reachable (%d)", result);
        return result;
    }
    uint32_t high = 0;
    (void)PE_parse_boot_argn("wcn-hv", &high, sizeof high);
    uint32_t address[kChipRailCount] = {}, good = 0;
    for (unsigned i = 0; i < kChipRailCount; ++i) {
        if (voteRail(rpmh, kChipRails[i], high == 1, &address[i])) good |= 1u << i;
        IOSleep(2);
    }
    // The chip's 38.4 MHz reference: RPMH_RF_CLK1.
    QcomRpmhResource clock, bus;
    const bool clockFound = findResource("C1A_E0", &clock), clockOn = clockFound && rpmh.send(clock.address + 4, 1);
    // PCIe 0 -> memory: SN4 (qns_pcie_gemnoc, 16 bytes wide) for 8 GT/s x2. SH1, SH0, MC0 and CN0 on both paths are held by the CPUs.
    const bool busFound = findResource("SN4", &bus);
    const uint32_t vote = busFound ? busVote(bus, 1969000, 16) : 0;
    const bool busOn = busFound && rpmh.send(bus.address, vote);
    plog("chip rails %02x of %02x%s, rf clock %08x %s, SN4 %08x=%08x %s; rpmh id %08x slot %u: %u ok, %u failed", good,
         (1u << kChipRailCount) - 1, high == 1 ? " (high)" : "", clock.address, clockOn ? "on" : "FAILED", bus.address, vote,
         busOn ? "ok" : "FAILED", rpmh.id, kTcs, rpmh.acknowledged, rpmh.failed);
    plog("rail addresses L2G %x L3G %x L3K %x S2J %x S1J %x S7F %x S8F %x", address[0], address[1], address[2], address[3], address[4],
         address[5], address[6]);
    return good == (1u << kChipRailCount) - 1 && clockOn ? 0 : -5;
}

// ---------------------------------------------------------------- PMIC pins (all under gLock)

constexpr uint64_t kSpmiCore = 0x0c400000ull, kSpmiCoreSize = 0x3000;           // arbiter@c400000 "core"
constexpr uint64_t kSpmiChannels = 0x0c900000ull, kSpmiChannelsSize = 0x400000; // "chnls": the only place that writes
constexpr uint64_t kSpmiObserver = 0x0c4c0000ull, kSpmiObserverSize = 0x400000; // "obsrvr": reads only
constexpr uint64_t kSpmiMap = 0x0c403000ull, kSpmiMapSize = 0x8000;             // "chnl_map"
constexpr uint64_t kSpmiOwner1 = 0x0c43b000ull, kSpmiOwner1Size = 0x8000;       // spmi@c437000 "chnl_owner"
constexpr uint32_t kBtEnablePpid = 0x98c;                                       // SID 9 pmh0104, 0x8800 + 0x400: gpio5
constexpr uint32_t kChannelStride = 0x200, kObserverStride = 0x20;

int spmiWait(volatile uint32_t *channel)
{
    for (unsigned i = 0; i < 20000; ++i) {                              // about 20 ms at most
        const uint32_t status = channel[2];
        if (status & 1u) return status & 0xeu ? -5 : 0;                 // 1 done, 2 failure, 4 denied, 8 dropped
        IODelay(1);
    }
    return -110;
}
int spmiWrite(const Window &channels, unsigned apid, uint8_t offset, uint8_t value)
{
    volatile uint32_t *channel = channels.va + apid * kChannelStride / 4;
    channel[4] = value;
    channel[0] = static_cast<uint32_t>(offset) << 4;                    // extended long write, one byte
    barrier();
    return spmiWait(channel);
}
int spmiRead(const Window &window, uint32_t stride, unsigned apid, uint8_t offset, uint8_t *value)
{
    volatile uint32_t *channel = window.va + apid * stride / 4;
    channel[0] = 1u << 27 | static_cast<uint32_t>(offset) << 4;         // extended long read, one byte
    barrier();
    const int result = spmiWait(channel);
    if (!result) *value = static_cast<uint8_t>(channel[6]);
    return result;
}

struct Arbiter {
    Window core, map, owner1, observer;
    uint32_t version = 0, first = 0, end = 0;                           // the channel numbers of bus 1
    int open()
    {
        if (!core.open(kSpmiCore, kSpmiCoreSize) || !map.open(kSpmiMap, kSpmiMapSize) || !owner1.open(kSpmiOwner1, kSpmiOwner1Size) ||
            !observer.open(kSpmiObserver, kSpmiObserverSize)) return -12;
        version = core.va[0];
        first = core.va[1] & 0x1fff;                                    // periphs of bus 0 come first
        end = first + (core.va[2] & 0x1fff);
        if (version < 0x80000000u || !first || end > kSpmiMapSize / 4) {
            plog("PMIC arbiter version %08x, bus 0 %u, bus 1 up to %u: not the expected v8 layout", version, first, end);
            return -13;
        }
        return 0;
    }
    // Channel of a peripheral on bus 1 (ppid = SID << 8 | address >> 8); one that the application processor owns is preferred.
    int find1(uint32_t ppid, unsigned *owner) const
    {
        int found = -1;
        for (uint32_t i = first; i < end; ++i) {
            if (!map.va[i] || (map.va[i] & 0x1fff) != ppid) continue;
            const unsigned ee = owner1.va[i - first] & 7;
            if (found < 0 || !ee) {
                found = static_cast<int>(i);
                *owner = ee;
            }
        }
        return found;
    }
    int find0(uint32_t ppid) const
    {
        for (uint32_t i = 0; i < first; ++i)
            if (map.va[i] && (map.va[i] & 0x1fff) == ppid) return static_cast<int>(i);
        return -1;
    }
    uint8_t read(int apid, uint8_t offset) const
    {
        uint8_t value = 0xff;
        (void)spmiRead(observer, kObserverStride, static_cast<unsigned>(apid), offset, &value);
        return value;
    }
};

// BT_EN. The pin is written only after the block at the other end has said twice (observer and own channel) that it is a PMIC GPIO.
int setBluetoothPin(bool high, const char *who)
{
    Arbiter arbiter;
    int result = arbiter.open();
    if (result) {
        plog("BT_EN: PMIC arbiter not usable (%d)", result);
        return result;
    }
    unsigned owner = 0xff;
    const int apid = arbiter.find1(kBtEnablePpid, &owner);
    if (apid < 0 || owner) {
        plog("BT_EN: peripheral %x: channel %d, owner %u", kBtEnablePpid, apid, owner);
        return -13;
    }
    Window channels;
    if (!channels.open(kSpmiChannels, kSpmiChannelsSize)) return -12;
    const unsigned at = static_cast<unsigned>(apid);
    uint8_t seenType = 0, seenSub = 0, type = 0, sub = 0;
    result = spmiRead(arbiter.observer, kObserverStride, at, 0x04, &seenType);
    if (!result) result = spmiRead(arbiter.observer, kObserverStride, at, 0x05, &seenSub);
    if (!result) result = spmiRead(channels, kChannelStride, at, 0x04, &type);
    if (!result) result = spmiRead(channels, kChannelStride, at, 0x05, &sub);
    if (result || seenType != 0x10 || type != 0x10 || seenSub != sub) {
        plog("BT_EN: channel %d is not a PMIC GPIO (%d; %02x/%02x, %02x/%02x), nothing written", apid, result, seenType, seenSub, type, sub);
        return result == -110 ? -110 : -14;
    }
    const uint8_t before[3] = {arbiter.read(apid, 0x40), arbiter.read(apid, 0x44), arbiter.read(apid, 0x46)};
    // bt_en state of the device tree: no pull, power source 1, push-pull, output. The level comes before the enable.
    const struct {uint8_t offset, value;} writes[] = {
        {0x42, 5}, {0x41, 1}, {0x45, 3}, {0x44, static_cast<uint8_t>(high ? 0x80 : 0)}, {0x40, 1}, {0x46, 0x80},
    };
    for (unsigned i = 0; i < sizeof writes / sizeof writes[0] && !result; ++i) result = spmiWrite(channels, at, writes[i].offset, writes[i].value);
    plog("BT_EN %s for %s: channel %d type %02x/%02x, mode/out/enable %02x %02x %02x -> %02x %02x %02x, input %02x (%d)", high ? "high" : "low", who,
         apid, type, sub, before[0], before[1], before[2], arbiter.read(apid, 0x40), arbiter.read(apid, 0x44), arbiter.read(apid, 0x46),
         arbiter.read(apid, 0x08), result);
    return result;
}

}  // namespace

// ---------------------------------------------------------------- exported (upstream's names)

extern "C" void iceland_wcn_power_dump(const char *tag)
{
    // Read-only, through the observer channels. Peripherals: pmh0110_f SID 5, pmh0110_g SID 6 (bus 0), pmh0104 SID 9 (bus 1).
    static const struct {const char *name; uint32_t ppid; bool bus1;} rails[] = {
        {"S7F", 0x5ad, false}, {"S8F", 0x5b0, false}, {"L2G", 0x6c2, false}, {"L3G", 0x6c3, false}, {"S1J", 0x99b, true}, {"S2J", 0x99e, true},
    };
    Arbiter arbiter;
    if (arbiter.open()) {
        plog("dump %s: PMIC arbiter not usable", tag ? tag : "");
        return;
    }
    char line[256];
    size_t used = 0;
    line[0] = 0;
    unsigned owner = 0xff;
    for (unsigned i = 0; i < sizeof rails / sizeof rails[0]; ++i) {
        const int apid = rails[i].bus1 ? arbiter.find1(rails[i].ppid, &owner) : arbiter.find0(rails[i].ppid);
        if (apid < 0) continue;
        const int count = snprintf(line + used, sizeof line - used, " %s %u mV m%02x e%02x s%02x", rails[i].name,
                                   arbiter.read(apid, 0x40) | static_cast<unsigned>(arbiter.read(apid, 0x41)) << 8, arbiter.read(apid, 0x45),
                                   arbiter.read(apid, 0x46), arbiter.read(apid, 0x08));
        if (count <= 0 || static_cast<size_t>(count) >= sizeof line - used) break;
        used += static_cast<size_t>(count);
    }
    const int pin = arbiter.find1(kBtEnablePpid, &owner);
    plog("dump %s:%s | BT_EN out %02x enable %02x input %02x", tag ? tag : "", line, pin < 0 ? 0xff : arbiter.read(pin, 0x44),
         pin < 0 ? 0xff : arbiter.read(pin, 0x46), pin < 0 ? 0xff : arbiter.read(pin, 0x08));
}

extern "C" int iceland_wcn_bt_reset(bool high)
{
    Locked locked;
    if (!locked) return -12;
    gBluetoothOwnsPin = true;
    const int result = setBluetoothPin(high, "Bluetooth");
    if (!result) gBluetoothPinHigh = high;
    return result;
}

// Wi-Fi only: the PMIC pin keeps its level over a warm reboot, and Android's and Linux's sequencers lower it before the first power-up.
// Not once Bluetooth has touched it.
extern "C" int baldur_wifi_bluetooth_pin_low_once(void)
{
    Locked locked;
    if (!locked) return -12;
    if (gBluetoothOwnsPin || gPinLoweredForWifi) return 0;
    const int result = setBluetoothPin(false, "Wi-Fi");
    if (!result) gPinLoweredForWifi = true;
    return result;
}

extern "C" int iceland_wcn_power_get(unsigned radio)
{
    Locked locked;
    if (!locked) return -12;
    int result = 0;
    if (!gChipUp) {
        result = voteChip();
        if (!result) {
            gChipUp = true;
            IOSleep(20);
        }
    }
    if (radio != ICELAND_WCN_BT || result) return result;       // BT_EN is not raised on a chip without its rails
    gBluetoothOwnsPin = true;
    if (!gBluetoothRailUp) {
        Rpmh rpmh;
        uint32_t address = 0;
        if (!rpmh.open()) gBluetoothRailUp = voteRail(rpmh, kBluetoothRail, false, &address);
        plog("Bluetooth antenna rail L6K %x: %s", address, gBluetoothRailUp ? "1800 mV" : "FAILED");
    }
    if (gBluetoothPinHigh) return 0;
    int pin = setBluetoothPin(false, "Bluetooth");
    IOSleep(100);
    if (!pin) pin = setBluetoothPin(true, "Bluetooth");
    if (!pin) {
        gBluetoothPinHigh = true;
        IOSleep(100);
    }
    return pin;
}

// PCIe 0 PHY: vdda-phy and vdda-pll as in the Linux port of this tablet (Android's tree does not name them). Both also feed blocks that
// are already running from the firmware (L1D: UFS and display PLLs), so the values are the firmware's own.
extern "C" int iceland_pcie0_phy_power_get(void)
{
    static const Rail rails[] = {{"L3I_E0", 880, 880, 5}, {"L1D_E0", 1200, 1200, 5}};
    Locked locked;
    if (!locked) return -12;
    if (gPhyUp) return 0;
    Rpmh rpmh;
    const int result = rpmh.open();
    if (result) return result;
    uint32_t address[2] = {};
    const bool first = voteRail(rpmh, rails[0], false, &address[0]), second = voteRail(rpmh, rails[1], false, &address[1]);
    IOSleep(2);
    plog("PCIe PHY rails L3I %x %s, L1D %x %s; %u ok, %u failed", address[0], first ? "880 mV" : "FAILED", address[1], second ? "1200 mV" : "FAILED",
         rpmh.acknowledged, rpmh.failed);
    gPhyUp = first && second;
    return gPhyUp ? 0 : -5;
}

// hsphy@88e3000 vdd/vdda12/vdd_refgen, ssphy@88e8000 vdd/core, repeater vdd18/vdd3.
extern "C" int iceland_usb_power_get(void)
{
    static const Rail rails[] = {
        {"L4F_E0", 880, 880, 5}, {"L1D_E0", 1200, 1200, 5}, {"L3D_E0", 880, 880, 5}, {"L15B_E0", 1800, 1800, 5}, {"L5B_E0", 3104, 3104, 5},
    };
    Locked locked;
    if (!locked) return -12;
    if (gUsbUp) return 0;
    Rpmh rpmh;
    const int result = rpmh.open();
    if (result) return result;
    uint32_t address[5] = {}, good = 0;
    for (unsigned i = 0; i < 5; ++i)
        if (voteRail(rpmh, rails[i], false, &address[i])) good |= 1u << i;
    IOSleep(2);
    QcomRpmhResource crystal, bus;
    const bool crystalOn = findResource("xo.lvl", &crystal) && rpmh.send(crystal.address, 3);
    const uint32_t vote = findResource("SN2", &bus) ? busVote(bus, 2500000, 16) : 0;    // usb-ddr: qnm_aggre1_noc
    const bool busOn = vote && rpmh.send(bus.address, vote);
    plog("USB rails %02x of 1f, xo %s, SN2 %08x %s; %u ok, %u failed", good, crystalOn ? "ok" : "FAILED", vote, busOn ? "ok" : "FAILED",
         rpmh.acknowledged, rpmh.failed);
    gUsbUp = good == 0x1f && crystalOn && busOn;
    return gUsbUp ? 0 : -5;
}

// On this board the USB PHY's repeater is an NXP PTN3222 on I2C (hsphy@88e3000 usb-repeater = eusb2_repeater@4f; Android binds
// eusb2-repeater-nxp to 5-004f). The PMIC repeater pmih010x@7 fd00 that upstream switches here is not in the path: only the rails, which
// both share, are voted and nothing is written to the PMIC.
extern "C" int iceland_eusb2_repeater_mode(bool host)
{
    const int result = iceland_usb_power_get();
    plog("USB repeater %s mode: external PTN3222 at i2c 0x4f, PMIC repeater left alone (rails %d)", host ? "host" : "device", result);
    return result;
}

extern "C" int iceland_video_rpmh_vote(uint32_t *foundMask)
{
    Locked locked;
    if (!locked) return -12;
    if (gVideoUp) {
        if (foundMask) *foundMask = 7;
        return 0;
    }
    Rpmh rpmh;
    const int result = rpmh.open();
    if (result) return result;
    constexpr uint32_t nominal = 256, enable = 1u << 30 | 1u << 29;     // commit and valid of a bus vote
    QcomRpmhResource mmcx, mxc, bus;
    uint32_t mmcxLevel = 0, mxcLevel = 0, mask = 0;
    if (findResource("mmcx.lvl", &mmcx) && !qcom_rpmh_level_index(&mmcx, nominal, &mmcxLevel)) mask |= 1;
    if (findResource("mxc.lvl", &mxc) && !qcom_rpmh_level_index(&mxc, nominal, &mxcLevel)) mask |= 2;
    if (mask & 2) rpmh.send(mxc.address, mxcLevel);
    if (mask & 1) rpmh.send(mmcx.address, mmcxLevel);
    if (findResource("CN0", &bus)) {mask |= 16; rpmh.send(bus.address, enable | 1);}
    if (findResource("SH1", &bus)) {mask |= 8; rpmh.send(bus.address, enable | 1);}
    if (findResource("MM1", &bus)) {mask |= 4; rpmh.send(bus.address, enable | 1);}
    if (findResource("MM0", &bus)) {mask |= 32; rpmh.send(bus.address, enable | 0x400u << 14 | 0x400);}
    IOSleep(5);
    plog("video votes %02x, mmcx index %u, mxc index %u; %u ok, %u failed", mask, mmcxLevel, mxcLevel, rpmh.acknowledged, rpmh.failed);
    if (foundMask) *foundMask = mask;
    gVideoUp = (mask & 7) == 7 && !rpmh.failed;
    return gVideoUp ? 0 : -5;
}

// Only MM1 is video's own. mmcx, mxc, MM0, SH1 and CN0 carry the picture that the firmware's display setup scans out: releasing them turns
// the screen black.
extern "C" int iceland_video_rpmh_unvote(void)
{
    Locked locked;
    if (!locked) return -12;
    if (!gVideoUp) return 0;
    Rpmh rpmh;
    const int result = rpmh.open();
    if (result) return result;
    QcomRpmhResource bus;
    if (findResource("MM1", &bus)) rpmh.send(bus.address, 1u << 30);
    gVideoUp = false;
    return rpmh.failed ? -5 : 0;
}
