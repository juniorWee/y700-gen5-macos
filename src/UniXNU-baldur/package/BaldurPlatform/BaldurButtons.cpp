// SPDX-License-Identifier: BSD-2-Clause-Patent
// The power key and the two volume keys as one HID consumer-control device.
//   Power        PMK8850's power-on block (PMIC bus 0, address 0, 0x1300), status bit 7
//   Volume down  the same block's "resin" input, status bit 6 (on iceland's tablet this is volume up)
//   Volume up    TLMM gpio101, low while pressed (iceland: a PMIC gpio, volume down)
// hwinfo/live.dts: qcom,pmk8850@0/pon_hlos@1300 with pwrkey (code 0x74) and resin (code 0x72); soc/gpio_keys/vol_up (code 0x73,
// gpio 101 active low) with its pin state "input-enable, bias-pull-up".
//
// The keys are looked at 20 times a second, 50 times while in use. No interrupt: the PMIC arbiter's is one line for every peripheral of
// that bus. The PMIC is only read, through the arbiter's observer channel of that one block; no PMIC register is ever written.
//
// Level 1 checks the hardware and publishes nothing. Level 2 publishes the device (package/BaldurTouch/BaldurHidDevice.cpp), and a short press of
// the power key switches the screen (PowerKey.h, BaldurScreen.cpp).
// Power and volume down together, on a lit screen: bit 3 of the report, a usage of our own that macOS has no meaning for. baldur-osk reads it and types
// Shift-Command-3 (KeyCombo.h; baldur-power-shot=0: off). debug.baldur_press: how often that was; writing 2, 4 or 5 presses volume up, volume down or
// the two for a test.
// The PMIC's own long-press reset stays as the firmware set it.
// baldur-power-report=<ms>: how long macOS sees a long press at least (PowerKey.h; 420 without it). For tests baldur_platform_press() holds the
// power key down without a finger; the PMIC knows nothing of that, so it cannot force the power off.
//
// Register use and the 420 ms press from iceland's package/power/IcelandButtonsProbe.cpp.
#include "BaldurPlatform.h"
#include "BaldurHidDevice.h"
#include "KeyCombo.h"
#include "Patience.h"
#include "PmicBus.h"
#include "PowerKey.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <sys/sysctl.h>

namespace {

// spmi@c400000 (arbiter version 8): core, channel map, channel owners, observer channels (0x20 bytes each for execution environment 0).
constexpr uint64_t kCore = 0x0c400000, kMap = 0x0c403000, kOwners = 0x0c42a000, kObservers = 0x0c4c0000, kPin = 0x0f165000;
constexpr uint32_t kChannels = 0x2000, kPonBlock = 0x013;                      // PMIC address 0, peripheral 0x13
constexpr uint8_t kRegType = 0x04, kRegSubtype = 0x05, kRegLevels = 0x10;
constexpr uint8_t kPonPower = 1u << 7, kPonResin = 1u << 6;
constexpr uint8_t kPower = baldur_buttons::kKeyPower, kVolumeUp = baldur_buttons::kKeyVolumeUp, kVolumeDown = baldur_buttons::kKeyVolumeDown;   // the report's bits
constexpr uint8_t kShot = 1u << 3;

// Consumer control: three keys, the vendor page's usage 1 for the two together, four bits of padding.
const uint8_t kDescriptor[] = {0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03, 0x09, 0x30,
                               0x09, 0xe9, 0x09, 0xea, 0x81, 0x02, 0x06, 0x00, 0xff, 0x09, 0x01, 0x95, 0x01, 0x81, 0x02,
                               0x95, 0x04, 0x81, 0x01, 0xc0};

BaldurPlatformWindow gPon, gVolume;
uint32_t gLevel;
baldur::Patience gPonPatience(100, 1000, 1000);       // no other key wakes the screen
bool gUsePon, gUsePin;
uint64_t gPressedUntil;     // ms; by baldur_platform_press
uint64_t gTestUntil;        // ms; by debug.baldur_press, for gTestKeys
uint8_t gTestKeys;
uint32_t gShots;
struct sysctl_oid gPressOid;

int pressSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int value = int(__atomic_load_n(&gShots, __ATOMIC_RELAXED));
    const int error = sysctl_io_number(request, value, sizeof value, &value, nullptr);
    if (error || !request->newptr) return error;
    if (value != kVolumeUp && value != kVolumeDown && value != baldur_buttons::kChord) return EINVAL;      // not the power key alone
    __atomic_store_n(&gTestKeys, uint8_t(value), __ATOMIC_RELAXED);
    __atomic_store_n(&gTestUntil, baldur_platform_ms() + 100, __ATOMIC_RELEASE);
    return 0;
}

bool readPon(uint8_t reg, uint8_t *value)
{
    const baldur_pmic::Answer answer = baldur_pmic::exchange(BaldurPmicChannel{gPon, 0}, baldur_pmic::read(reg));
    if (answer.ok()) *value = uint8_t(answer.data);
    return answer.ok();
}

void findPon()
{
    BaldurPlatformWindow core, map, owners;
    uint32_t version = 0, channels = 0, owner = 0;
    int channel = -1;
    if (core.open(kCore, 0x3000) && map.open(kMap, 4 * kChannels) && owners.open(kOwners, 4 * kChannels)) {
        version = core.rd(0);
        channels = core.rd(4) & 0x1fff;
        if (version >= 0x80000000u && version < 0x90000000u)
            for (uint32_t n = 0; n < channels; ++n) {
                const uint32_t word = map.rd(4 * n);
                if ((word & 0x1fff) != kPonBlock) continue;
                const uint32_t who = owners.rd(4 * n) & 7;
                if (channel >= 0 && (who || !owner)) continue;   // the first one, unless a later one is ours
                channel = int(n);
                owner = who;
            }
    }
    core.close();
    map.close();
    owners.close();
    uint8_t type = 0, subtype = 0, levels = 0;
    const bool read = channel >= 0 && gPon.open(kObservers + 0x20 * uint64_t(channel), 0x20) && readPon(kRegType, &type) &&
                      readPon(kRegSubtype, &subtype) && readPon(kRegLevels, &levels);
    gUsePon = read && type == 0x01 && subtype == 0x09;
    BP_LOG("buttons: PMIC arbiter %#x with %u channels, power-on block on channel %d (owner %u): type %#x/%#x%s", version, channels,
           channel, owner, type, subtype, gUsePon ? "" : "; power and volume down are OFF");
}

void findPin()
{
    if (!gVolume.open(kPin, 0x1000)) {
        BP_LOG("buttons: gpio101 not mapped");
        return;
    }
    const uint32_t before = gVolume.rd(0);
    gUsePin = !(before & 0x3c) && !(before & 1u << 9);   // plain gpio, not driven
    if (gUsePin && gLevel >= 2 && (before & 3) != 3) gVolume.wr(0, before | 3);   // the pull-up of its pin state, nothing else
    BP_LOG("buttons: gpio101 setting %#x -> %#x%s", before, gVolume.rd(0), gUsePin ? "" : "; volume up is OFF");
}

uint8_t look()
{
    uint8_t keys = gUsePin && !(gVolume.rd(4) & 1) ? kVolumeUp : 0, levels = 0;
    const uint64_t now = baldur_platform_ms();
    if (now < __atomic_load_n(&gPressedUntil, __ATOMIC_ACQUIRE)) keys |= kPower;
    if (now < __atomic_load_n(&gTestUntil, __ATOMIC_ACQUIRE)) keys |= __atomic_load_n(&gTestKeys, __ATOMIC_RELAXED);
    if (!gUsePon || !gPonPatience.ask(now)) return keys;
    const bool answered = readPon(kRegLevels, &levels);
    if (answered && levels & kPonPower) keys |= kPower;
    if (answered && levels & kPonResin) keys |= kVolumeDown;
    switch (gPonPatience.heard(answered, now)) {
    case baldur::Patience::News::Silent: BP_LOG("buttons: the PMIC does not answer, power and volume down do nothing; asked once a second"); break;
    case baldur::Patience::News::Back: BP_LOG("buttons: the PMIC answers again"); break;
    default: break;
    }
    return keys;
}

// The class is made by the touch driver as well, and making it twice at the same moment is not possible: give it the time it needs.
void waitForClass()
{
    const OSSymbol *name = OSSymbol::withCString("BaldurHidDevice");
    for (unsigned waited = 0; name && waited < 30000 && !OSMetaClass::getMetaClassWithName(name); waited += 250) IOSleep(250);
    OSSafeReleaseNULL(name);
    IOSleep(250);
}

void keyThread(void *, wait_result_t)
{
    IOService *device = nullptr;
    IOBufferMemoryDescriptor *report = nullptr;
    if (gLevel >= 2) {
        waitForClass();
        BaldurHidConfig config = {};
        config.transport = "SPMI";
        config.manufacturer = "BALDUR";      // not Apple's name: Apple's own drivers would take the device
        config.product = "TB323FU Buttons";
        config.vendorId = 0x1af4;
        config.productId = 0x5042;
        config.locationId = 0x42544e53;
        config.primaryUsagePage = 0x0c;
        config.primaryUsage = 0x01;
        config.reportDescriptor = kDescriptor;
        config.reportDescriptorLen = sizeof kDescriptor;
        IOService *platform = IOService::getPlatform();
        device = platform ? baldur_hid_create_device(platform, &config) : nullptr;
        report = IOBufferMemoryDescriptor::withCapacity(1, kIODirectionOut, false);
        BP_LOG("buttons: HID device %s", device && report ? "published" : "FAILED, only watching");
        // The keyboard that package/BaldurDesktop/osk/BaldurLock.m makes for the lock screen: like these buttons it needs to be told to the event driver,
        // or its reports go nowhere.
        (void)baldur_hid_register_event_driver_match(0x1209, 0x0700, false);
        if (report) report->setLength(1);
    }
    uint8_t seen = look(), sent = 0, pulses = 0, ignored = seen;   // a key that is down from the start counts after it was released once
    uint64_t usedMs = baldur_platform_ms();
    baldur_buttons::PowerKey power;
    (void)PE_parse_boot_argn("baldur-power-report", &power.reportMs, sizeof power.reportMs);
    if (power.reportMs < baldur_buttons::kReportMs || power.reportMs > baldur_buttons::kReportMost) power.reportMs = baldur_buttons::kReportMs;
    BP_LOG("buttons: a power key held for %u ms is macOS's, for %u ms at least", baldur_buttons::kLongPressMs, power.reportMs);
    baldur_buttons::KeyCombo combo;
    uint32_t errors = 0, shots = 1;
    (void)PE_parse_boot_argn("baldur-power-shot", &shots, sizeof shots);
    if (gLevel >= 2 && shots) {
        gPressOid.oid_parent = &sysctl__debug_children;
        gPressOid.oid_number = OID_AUTO;
        gPressOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;
        gPressOid.oid_name = "baldur_press";
        gPressOid.oid_handler = pressSysctl;
        gPressOid.oid_fmt = "I";
        gPressOid.oid_descr = "power and volume down together, how often";
        gPressOid.oid_version = SYSCTL_OID_VERSION;
        sysctl_register_oid(&gPressOid);
    }
    for (;;) {
        IOSleep(sent || power.busy() || combo.busy() || baldur_platform_ms() - usedMs < 10000 ? 20 : 50);
        uint8_t raw = look();
        if (raw != seen) {
            IOSleep(10);
            if (look() != raw) continue;   // still bouncing
            seen = raw;
        }
        const uint64_t now = baldur_platform_ms();
        if (seen) usedMs = now;
        ignored &= seen;
        uint8_t keys = seen & ~ignored;
        if (gLevel >= 2) {
            using Act = baldur_buttons::PowerKey::Act;
            baldur_buttons::ComboStep step = {keys, false, false};
            if (shots) step = combo.update(keys, baldur_screen_lit(), now);
            if (step.shot) {
                power.forget();
                (void)__atomic_add_fetch(&gShots, 1u, __ATOMIC_RELAXED);
            }
            pulses |= uint8_t((step.pulse ? kVolumeDown : 0) | (step.shot ? kShot : 0));      // down until a report has taken them
            keys = step.keys;
            const Act act = power.update(keys & kPower, now);
            if (act == Act::Long) baldur_platform_screen_on();
            if ((act == Act::Short && baldur_platform_screen_key()) || baldur_platform_screen_wake_asked()) power.tap(now);
            keys = uint8_t((keys & ~kPower) | pulses | (power.reported() ? kPower : 0));
        }
        if (keys == sent) {
            pulses = 0;                 // macOS still has that key down from before (a release that failed): let it go first
            continue;
        }
        if (device && report) {
            *static_cast<uint8_t *>(report->getBytesNoCopy()) = keys;
            const IOReturn rc = baldur_hid_handle_report(device, report, 0, 0);
            if (rc != kIOReturnSuccess) {   // tried again on the next look: a key must not stay down in macOS
                if (++errors <= 5) BP_LOG("buttons: report error %#x", rc);
                continue;
            }
        }
        sent = keys;
        pulses = 0;
    }
}

}  // namespace

extern "C" bool baldur_platform_press(uint32_t ms)
{
    if (gLevel < 2 || !ms || ms > 5000) return false;
    BP_LOG("buttons: the power key as if held for %u ms", ms);
    __atomic_store_n(&gPressedUntil, baldur_platform_ms() + ms, __ATOMIC_RELEASE);
    return true;
}

void baldur_platform_buttons(uint32_t level)
{
    gLevel = level;
    findPon();
    findPin();
    if (gUsePon || gUsePin) (void)baldur_platform_thread(keyThread, "baldur-buttons");
    if (level >= 2) baldur_platform_lid();
}
