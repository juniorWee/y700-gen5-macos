// SPDX-License-Identifier: BSD-2-Clause-Patent
// Battery and charger readings from the battery manager in the SOCCP, the always-on processor that charges this tablet by itself
// (Android's device tree: remoteproc-soccp@a3380000; pmic-glink with battery-charger on the GLINK channel PMIC_RTR_SOCCP_APPS).
//
// READ ONLY unless baldur-charge=2 or baldur-charge-heat=2. The messages this file can build are "get battery property" (0x30), "get USB property" (0x32) and "tell me
// about changes" (0x04), with baldur-battery-ending=1 at the end "the system goes" (0x47), all to the battery manager (owner 32778), and with baldur-charge=2 the two of BaldurCharge.h, which set the charge limit
// and nothing else, and with baldur-charge-heat=2 the one of BaldurChargeHeat.h, which lowers the charge current of a warm battery as Android does. Nothing goes to UCSI (32779): voltages, currents and the USB-PD contract stay what the firmware makes of them. The DisplayPort driver (package/BaldurDp, baldur-dp=1 or 2) uses the same channel for
// its owner, PAN (32780): its messages are passed on, unread, and its "tell me" and "understood" are sent for it.
// The one exception to "nothing goes to UCSI", off unless asked for: with baldur-typec=1 the two connectors are asked what they hold through UCSI
// (BaldurTypec.h): SET_NOTIFICATION_ENABLE, GET_CONNECTOR_STATUS and ACK_CC_CI only, no reset, no role and no contract; the USB driver
// (package/BaldurUsb) hears the answers through baldur_usb_plug.
//
// The boot loader starts the SOCCP; like Android, this file only attaches to it: no firmware, no reset, no TrustZone call. The order is
// Android's and the one that worked on the sibling tablet TB324ZC (wuji): our SMP2P item, a ping, then GLINK. No interrupt: the thread
// looks at the FIFO, every 10 ms while an answer is due and four times a second otherwise.
//
// Level 1 maps the shared memory and logs what is there. Level 2 attaches, reads every 20 s and publishes (BaldurSmartBattery.cpp).
//
// The charge limit (BaldurCharge.h, with baldur-charge=2): macOS's own setting, Battery > Charge Limit, arrives as the SMC key CHLS (BaldurSmc.cpp)
// and has the first claim. While macOS asks for none, baldur-charge-limit=55..100 on the boot line (0: none, the default) or the sysctl
// debug.baldur_charge_limit (root; 0 takes it away) stands in; baldur-charge-limit alone means baldur-charge=2. The sysctl is also where a bridge
// that reads macOS 27's own preference (UniXNU's power-bridge, PR 427: --charge-limit-sysctl debug.baldur_charge_limit) can write.
//
// From iceland's package/power/IcelandBatteryProbe.cpp (requests, publishing) and wuji's package/WujiSoccp.cpp (attaching to a running
// SOCCP); the message layouts and property numbers were checked against this tablet's own qti_battery_charger.ko.
#include "BaldurCharge.h"
#include "BaldurChargeHeat.h"
#include "BaldurPlatform.h"
#include "BaldurTypec.h"
#ifdef KERNEL
#include <sys/errno.h>
#include <sys/sysctl.h>
#endif
extern "C" {
#include "QcomGlink.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
}

// package/BaldurDp/BaldurDp.cpp; stand-ins in package/BaldurDrivers/BaldurDriverDefaults.c. All called from the link thread.
extern "C" void baldur_dp_pan_state(int up);
extern "C" void baldur_dp_pan_receive(const uint8_t *message, uint32_t bytes);
extern "C" int baldur_dp_pan_next(uint32_t message[6]);
extern "C" void baldur_dp_pan_sent(int ok);
extern "C" uint32_t baldur_dp_pan_pace(uint32_t ms);
// package/BaldurUsb (BaldurUsb.cpp): what is plugged into a connector; stand-in in package/BaldurDrivers/BaldurDriverDefaults.c.
extern "C" void baldur_ring_battery(void);         // package/BaldurRing
extern "C" void baldur_usb_plug(unsigned connector, unsigned source, int present, int monitor);

namespace {

// hwinfo/live.dts: smem_region@81d00000 with hwlocks <&tcsr_mutex 3>, qcom,ipcc@1106000, remoteproc-soccp@a3380000/glink-edge with
// remote-pid 19 and mboxes <&ipcc 13 0>, qcom,smp2p-soccp with qcom,smem = <617 616> and mboxes <&ipcc 13 2>, qcom,smem-states "ping"
// master-kernel bit 8, interrupts "fatal" 0, "ready" 1, "pong" 9 of slave-kernel. Items 478 to 480 are GLINK's on every edge.
constexpr uint64_t kSmem = 0x81d00000, kSmemBytes = 0x200000, kMutex = 0x1f40000 + 3 * 0x1000, kIpcc = 0x1106000;
constexpr uint32_t kIpccSend = 0x0c, kGlinkBell = 13u << 16 | 0u, kStateBell = 13u << 16 | 2u;
constexpr uint16_t kSoccp = 19, kItemState = 617, kItemOurState = 616, kItemIndices = 478, kItemOurFifo = 479, kItemTheirFifo = 480,
                   kItemCrash = 656;
constexpr uint32_t kFifoBytes = 0x4000, kFatal = 1u << 0, kReady = 1u << 1, kPing = 1u << 8, kPong = 1u << 9;
const char kChannel[] = "PMIC_RTR_SOCCP_APPS";
constexpr uint32_t kIntentBytes = 1024, kIntents = 4;

constexpr uint32_t kOwner = 32778, kOwnerDisplayPort = 32780, kRequest = 1, kNotify = 2, kOpSubscribe = 0x04, kOpChanged = 0x07, kOpBattery = 0x30, kOpUsb = 0x32, kOpEnding = 0x47;
constexpr uint32_t kAnswerMs = 1000, kRefreshMs = 20000, kOpenByMs = 5000, kSlowEvery = 10;

enum Field : unsigned {
    Capacity, Status, Voltage, Current, Temperature, Counter, ToFull, ToEmpty,   // battery, every time
    Online, UsbVoltage, UsbCurrent, UsbCurrentMax, UsbType, AdapterType,         // charger, every time
    Present, HealthPercent, Cycles, Design, Full,                                // battery, every tenth time
    Fields
};
struct Property {uint32_t opcode, id; const char *name;};
const Property kProperty[Fields] = {
    {kOpBattery, 4, "capacity"}, {kOpBattery, 0, "status"}, {kOpBattery, 7, "voltage"}, {kOpBattery, 9, "current"},
    {kOpBattery, 12, "temperature"}, {kOpBattery, 14, "charge"}, {kOpBattery, 19, "time to full"}, {kOpBattery, 20, "time to empty"},
    {kOpUsb, 0, "online"}, {kOpUsb, 1, "usb voltage"}, {kOpUsb, 3, "usb current"}, {kOpUsb, 4, "usb current max"}, {kOpUsb, 6, "usb type"},
    {kOpUsb, 7, "adapter type"},
    {kOpBattery, 2, "present"}, {kOpBattery, 5, "health"}, {kOpBattery, 15, "cycles"}, {kOpBattery, 16, "design"}, {kOpBattery, 17, "full"},
};
constexpr unsigned kFirstSlow = Present;

struct Battery {
    BaldurPlatformWindow smemWindow, mutexWindow, ipccWindow;
    QcomSmem smem;
    QcomSmemPartition partition;
    QcomSmp2p smp2p;
    int entry;                                    // "master-kernel" in our SMP2P item
    QcomGlink glink;
    QcomGlinkChannel *channel;
    uint32_t scratch[2];                          // where qcom_glink_init may write its zeroes
    alignas(8) uint8_t storage[kIntentBytes * kIntents];
    int32_t value[Fields];
    uint32_t known;                               // a bit per field
    unsigned at;                                  // the field being asked, Fields: none
    bool up, sent, subscribed, changed, complete;
    uint64_t sentMs, refreshMs, blockedMs, completeMs;
    uint32_t rounds, timeouts, refusals, strange, published;
    uint32_t weighing;                            // gWeighAsked when this round of readings began
    uint32_t lost;                                // requests without an answer in a row
    baldur_charge::Limiter limiter;
    baldur_charge::Request limitRequest;
    bool limiting, undoing;
    bool ending = false;             // the SOCCP has answered that the system goes                       // the request under way is the limiter's; macOS is about to go
    uint32_t limitFailures;
    baldur_charge_heat::Keeper heat;
    bool heating;                                 // the request under way (limitRequest) is the heat keeper's
    uint32_t heatFailures;
    baldur_typec::Reader typec;                   // baldur-typec=1: the connectors through UCSI
};
Battery *gBattery;
int32_t gTemperature = -1000, gOnline = -1, gChargeNow = -1;      // gChargeNow: baldur_platform_battery_charge
int32_t gDraw;                                    // mW, see baldur_battery_draw
uint32_t gEnding;                                 // baldur-battery-ending: tell the SOCCP that the system goes
uint32_t gCharge;                                 // baldur-charge: 0 nothing, 1 look, 2 work
uint32_t gAsked, gFallback;                       // from powerd or a test: percent, and powerd's policy bits << 8; from the boot argument or the sysctl
uint32_t gHold;                                   // from Y700.app
uint32_t gSlept;                                  // the tablet has slept since the last round of readings began
uint32_t gWeighAsked, gWeighGiven;                // baldur_battery_weigh: rounds of readings asked for, and the last one that is complete
BaldurBatteryWeight gWeight;                      // written before gWeighGiven
bool gTalks;                                      // the link thread runs its conversation
uint32_t gHeat;                                   // baldur-charge-heat: 0 nothing, 1 look, 2 work
uint32_t gTypec;                                  // baldur-typec: 0 nothing, 1 the connectors through UCSI, told to the USB driver

volatile uint32_t *item(uint16_t id, uint32_t *size)
{
    uint32_t at = 0, bytes = 0;
    if (qcom_smem_find(&gBattery->smem, &gBattery->partition, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return reinterpret_cast<volatile uint32_t *>(gBattery->smemWindow.va + at);
}

// Reads only. False: the SOCCP is not there or not in a state to talk to.
bool survey()
{
    Battery &b = *gBattery;
    if (!b.smemWindow.open(kSmem, kSmemBytes)) {
        BP_LOG("battery: shared memory not mapped");
        return false;
    }
    b.smem = {b.smemWindow.va, uint32_t(kSmemBytes)};
    const int rc = qcom_smem_partition(&b.smem, QCOM_SMEM_HOST_APPS, kSoccp, &b.partition);
    if (rc) {
        BP_LOG("battery: no shared memory partition with the SOCCP (%d, first word %#x)", rc, b.smemWindow.rd(0));
        return false;
    }
    uint32_t sizes[5] = {};
    const uint16_t ids[5] = {kItemState, kItemOurState, kItemIndices, kItemOurFifo, kItemTheirFifo};
    for (unsigned n = 0; n < 5; ++n) (void)item(ids[n], &sizes[n]);
    BP_LOG("battery: partition %#x+%#x, item sizes: state %#x/%#x, GLINK indices %#x, FIFOs %#x/%#x", b.partition.offset, b.partition.size,
           sizes[0], sizes[1], sizes[2], sizes[3], sizes[4]);

    uint32_t state = 0;
    int entry = -1, check = -1;
    if (volatile uint32_t *in = sizes[0] >= QCOM_SMP2P_ITEM_BYTES ? item(kItemState, nullptr) : nullptr) {
        QcomSmp2p view = {};
        view.in = in;
        view.local_pid = QCOM_SMEM_HOST_APPS;
        view.remote_pid = kSoccp;
        check = qcom_smp2p_check_in(in, QCOM_SMEM_HOST_APPS, kSoccp);
        entry = check ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
        if (entry >= 0) state = qcom_smp2p_in_value(&view, entry);
    }
    BP_LOG("battery: SOCCP state %#x (%s%s), check %d, entry %d", state, state & kReady ? "ready" : "not ready",
           state & kFatal ? ", CRASHED" : "", check, entry);
    if (sizes[2] >= 16) {
        volatile uint32_t *d = item(kItemIndices, nullptr);
        BP_LOG("battery: GLINK indices as the boot loader left them: ours %#x/%#x, theirs %#x/%#x (read/written)", d[0], d[1], d[2], d[3]);
    }
    QcomSmemPartition common;
    uint32_t at = 0, size = 0;
    if (!qcom_smem_partition(&b.smem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &common) &&
        !qcom_smem_find(&b.smem, &common, kItemCrash, &at, &size) && size >= 4) {
        char text[81] = {};
        for (uint32_t n = 0; n + 4 <= size && n + 4 < sizeof text; n += 4) {
            const uint32_t word = b.smemWindow.rd(at + n);
            for (unsigned k = 0; k < 4; ++k) {
                const char c = char(word >> (8 * k));
                text[n + k] = c && (c < 32 || c > 126) ? '.' : c;
            }
        }
        if (text[0]) BP_LOG("battery: SOCCP crash note \"%s\"", text);
    }
    if (state & kFatal) return false;
    return true;   // "not ready" is only reported: the bit cannot be trusted as long as nothing but the version exchange was tried
}

// What was written to the shared memory has to be there before the SOCCP is told to look.
void ring(uint32_t bell)
{
    __asm__ volatile("dsb sy" ::: "memory");
    gBattery->ipccWindow.wr(kIpccSend, bell);
}

void ringGlink(void *)
{
    ring(kGlinkBell);
}

// One of our items: the boot loader's if it made one of at least that size, else made here. The hardware mutex is held for the few
// writes that takes only.
bool ensureItem(uint16_t id, uint32_t least, uint32_t bytes)
{
    Battery &b = *gBattery;
    uint32_t size = 0;
    if (item(id, &size)) {
        if (size < least) BP_LOG("battery: item %u has %u bytes, %u needed", id, size, least);
        return size >= least;
    }
    if (!b.mutexWindow.va && !b.mutexWindow.open(kMutex, 0x1000)) return false;
    unsigned tries = 0;
    for (; tries < 1000; ++tries) {
        b.mutexWindow.wr(0, 1);   // 1: the application processor's number, as Linux's qcom_hwspinlock
        if (b.mutexWindow.rd(0) == 1) break;
        IODelay(10);
    }
    if (tries == 1000) {
        BP_LOG("battery: shared memory mutex held by %u", b.mutexWindow.rd(0));
        return false;
    }
    const int rc = qcom_smem_alloc(&b.smem, &b.partition, id, bytes);
    b.mutexWindow.wr(0, 0);
    BP_LOG("battery: item %u made: %d", id, rc);
    return (!rc || rc == QcomSmemExists) && item(id, &size) && size >= least;
}

// The SOCCP's state bits. Answers what the SMP2P protocol asks of us on the way.
uint32_t soccpState()
{
    Battery &b = *gBattery;
    uint32_t size = 0, value = 0, changed = 0;
    volatile uint32_t *in = item(kItemState, &size);
    b.smp2p.in = size >= QCOM_SMP2P_ITEM_BYTES ? in : nullptr;
    if (b.smp2p.out && b.smp2p.in && qcom_smp2p_service(&b.smp2p, "slave-kernel", &value, &changed)) ring(kStateBell);
    return value;
}

// Our SMP2P item (made fresh, as Linux does) and one ping. Android gives up without an answer; here GLINK is tried all the same.
void greet()
{
    Battery &b = *gBattery;
    if (!ensureItem(kItemOurState, QCOM_SMP2P_ITEM_BYTES, QCOM_SMP2P_ITEM_BYTES)) {
        BP_LOG("battery: no SMP2P item of ours, going on without it");
        return;
    }
    qcom_smp2p_init_out(&b.smp2p, item(kItemOurState, nullptr), QCOM_SMEM_HOST_APPS, kSoccp);
    b.entry = qcom_smp2p_add_entry(&b.smp2p, "master-kernel");
    ring(kStateBell);
    uint32_t before = soccpState(), now = 0;
    for (unsigned waited = 0; waited < 500 && !(before & kReady); waited += 10) {   // it may add its entry only after ours
        IOSleep(10);
        before = soccpState();
    }
    const uint64_t began = baldur_platform_ms();
    (void)qcom_smp2p_update(&b.smp2p, b.entry, ~0u, kPing);
    ring(kStateBell);
    do {
        IOSleep(5);
        now = soccpState();
    } while (!((now ^ before) & kPong) && baldur_platform_ms() - began < 1500);
    BP_LOG("battery: SOCCP state %#x, then %#x; ping %s after %llu ms", before, now, (now ^ before) & kPong ? "answered" : "NOT answered",
           baldur_platform_ms() - began);
    (void)qcom_smp2p_update(&b.smp2p, b.entry, kPing, 0);
    ring(kStateBell);
}

void linkState(void *, QcomGlinkChannel *, int up)
{
    Battery &b = *gBattery;
    b.up = up != 0;
    baldur_dp_pan_state(up);
    b.typec.state(up != 0, baldur_platform_ms());
    b.sent = b.subscribed = b.limiting = b.heating = false;
    b.limiter.restart();
    b.heat.restart();
    b.blockedMs = 0;
    b.at = b.up ? 0 : unsigned(Fields);
    b.refreshMs = baldur_platform_ms();
    BP_LOG("battery: channel %s %s", kChannel, up ? "open" : "closed");
}

uint32_t word(const uint8_t *p)
{
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

void limitEvent(baldur_charge::Event event)
{
    using baldur_charge::Event;
    Battery &b = *gBattery;
    const baldur_charge::Limiter &l = b.limiter;
    switch (event) {
    case Event::None: return;
    case Event::Surveyed:
        BP_LOG("charge: the firmware's limit is %s (start %d, end %d)%s", l.enabled ? "ON" : "off", l.start, l.end,
               !l.enabled || l.end >= baldur_charge::kHighest ? "" : gCharge >= 2 ? ", left over: taken back" : ", left over: baldur-charge=2 takes it back");
        break;
    case Event::NoLimitHere: BP_LOG("charge: this firmware has no charge limit (property %u refused)", baldur_charge::kIdEnable); return;
    case Event::Applied: BP_LOG("charge: limit %d%% set, charges again at %d%% (flag %d)", l.end, l.start, l.enabled); break;
    case Event::Normal: BP_LOG("charge: normal charging, no limit (flag %d, end %d)", l.enabled, l.end); break;
    case Event::Nudged: BP_LOG("charge: the charger had stalled at %d%%, limit moved below and back to %d%%", l.now.percent, l.told); break;
    case Event::Paused: BP_LOG("charge: %d%% and not charging on a cable: limit lifted until it has charged", l.now.percent); break;
    case Event::Resumed: BP_LOG("charge: limit counts again at %d%%", l.now.percent); break;
    case Event::Failed:
    case Event::GivenUp:
        if (++b.limitFailures <= 10)
            BP_LOG("charge: limit NOT taken (flag %d, start %d, end %d)%s", l.enabled, l.start, l.end, event == Event::GivenUp ? ", given up: back to normal charging" : "");
        if (event == Event::GivenUp) {
            __atomic_store_n(&gAsked, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&gHold, 0u, __ATOMIC_RELEASE);
        }
        break;
    }
    b.changed = true;                                   // macOS is to see it soon
}

void heatEvent(baldur_charge_heat::Event event)
{
    using baldur_charge_heat::Event;
    Battery &b = *gBattery;
    const baldur_charge_heat::Keeper &k = b.heat;
    switch (event) {
    case Event::None: return;
    case Event::Surveyed: BP_LOG("charge: the firmware allows the battery %d mA, at most %d mA", k.now, k.maximum); return;
    case Event::NotHere: BP_LOG("charge: this firmware tells no charge current (properties %u, %u)", baldur_charge_heat::kIdLimit, baldur_charge_heat::kIdMaximum); return;
    case Event::Changed: BP_LOG("charge: the firmware now allows the battery %d mA (battery %d tenths of a degree)", k.now, k.deci); return;
    case Event::Applied: BP_LOG("charge: at most %d mA into the battery (%d tenths of a degree)", k.now, k.deci); return;
    case Event::Failed:
        if (++b.heatFailures <= 10) BP_LOG("charge: %d mA NOT taken, the firmware says %d mA (battery %d tenths of a degree)", k.goal, k.now, k.deci);
        return;
    }
}

void next()
{
    Battery &b = *gBattery;
    b.sent = false;
    ++b.at;
    if (b.at == kFirstSlow && b.rounds % kSlowEvery) b.at = Fields;
    if (b.at < Fields) return;
    ++b.rounds;
    b.complete = true;
}

void receive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t length)
{
    Battery &b = *gBattery;
    if (length >= 12 && word(data) == kOwnerDisplayPort) baldur_dp_pan_receive(data, length);
    if (length >= 12 && word(data) == baldur_typec::kOwner) b.typec.receive(data, length, baldur_platform_ms());
    if (length < 12 || word(data) != kOwner) return;   // USB-PD messages come on the same channel: not ours to answer
    const uint32_t opcode = word(data + 8);
    if (opcode == kOpChanged) {
        b.changed = true;
        return;
    }
    if (opcode == kOpEnding) {
        b.ending = true;
        return;
    }
    if (opcode == kOpSubscribe) {
        if (b.sent && !b.subscribed) {
            b.subscribed = true;
            b.sent = false;
        }
        return;
    }
    if (b.sent && b.limiting && opcode == b.limitRequest.opcode) {
        const bool bare = opcode == baldur_charge::kOpLimit;                    // answered with the header alone
        if (bare || (length >= 24 && word(data + 12) == b.limitRequest.word[1])) {
            b.sent = b.limiting = false;
            b.lost = 0;
            if (b.undoing) return;
            limitEvent(b.limiter.answered(bare || !word(data + 20), bare ? 0 : int32_t(word(data + 16)), baldur_platform_ms()));
            return;
        }
    }
    if (b.sent && b.heating && opcode == b.limitRequest.opcode && length >= 24 && word(data + 12) == b.limitRequest.word[1]) {
        b.sent = b.heating = false;
        b.lost = 0;
        heatEvent(b.heat.answered(!word(data + 20), int32_t(word(data + 16)), baldur_platform_ms()));
        return;
    }
    if (length < 24 || !b.sent || b.limiting || b.heating || !b.subscribed || b.at >= Fields || opcode != kProperty[b.at].opcode || word(data + 12) != kProperty[b.at].id) {
        if (++b.strange <= 5) BP_LOG("battery: unexpected answer, opcode %#x, %u bytes", opcode, length);
        return;
    }
    const uint32_t result = word(data + 20);
    b.lost = 0;
    if (result) {
        b.known &= ~(1u << b.at);
        if (++b.refusals <= 10) BP_LOG("battery: %s not available (%#x)", kProperty[b.at].name, result);
    } else {
        b.value[b.at] = int32_t(word(data + 16));
        b.known |= 1u << b.at;
    }
    next();
}

// Sends the request that is due, at most one at a time.
void ask()
{
    Battery &b = *gBattery;
    if (!b.up) return;
    const uint64_t now = baldur_platform_ms();
    if (b.sent) {
        if (now - b.sentMs < kAnswerMs) return;
        if (b.limiting) {
            if (++b.timeouts <= 5) BP_LOG("charge: no answer to %#x", b.limitRequest.opcode);
            b.sent = b.limiting = false;
            limitEvent(b.limiter.answered(false, 0, now));
            return;
        }
        if (b.heating) {
            if (++b.timeouts <= 5) BP_LOG("charge: no answer to %#x, property %u", b.limitRequest.opcode, b.limitRequest.word[1]);
            b.sent = b.heating = false;
            heatEvent(b.heat.answered(false, 0, now));
            return;
        }
        if (++b.timeouts <= 5) BP_LOG("battery: no answer to \"%s\"", b.subscribed ? kProperty[b.at].name : "tell me about changes");
        b.sent = false;
        if (!b.subscribed) {
            b.subscribed = true;   // it works without: the readings are repeated anyway
            return;
        }
        b.known &= ~(1u << b.at);
        if (++b.lost < 2) next();  // a property this firmware ignores must not cost the others
        else b.at = Fields;        // it answers nothing at all: wait for the next round
        return;
    }
    // The limiter's messages go between the readings, once there are some: "rest at this charge" has to know it.
    if (b.subscribed && gCharge && b.rounds) {
        const uint32_t asked = __atomic_load_n(&gAsked, __ATOMIC_ACQUIRE) & 0xffu;
        b.limiter.asked = int32_t(asked);
        b.limiter.fallback = int32_t(__atomic_load_n(&gFallback, __ATOMIC_ACQUIRE));
        b.limiter.hold(__atomic_load_n(&gHold, __ATOMIC_ACQUIRE) != 0);
        if (b.limiter.next(now, gCharge >= 2, &b.limitRequest)) {
            const uint32_t message[6] = {kOwner, kRequest, b.limitRequest.opcode, b.limitRequest.word[0], b.limitRequest.word[1], b.limitRequest.word[2]};
            const int rc = qcom_glink_send(&b.glink, b.channel, message, sizeof message);
            if (rc == QcomGlinkAgain) {
                if (!b.blockedMs) b.blockedMs = now;
                return;
            }
            b.blockedMs = 0;
            b.sent = b.limiting = true;                 // a send that failed ends as an answer that never came
            b.sentMs = now;
            return;
        }
    }
    // The current of a warm battery, in the same way and after the limiter.
    if (b.subscribed && gHeat && b.rounds && b.heat.next(now, gHeat >= 2, &b.limitRequest)) {
        const uint32_t message[6] = {kOwner, kRequest, b.limitRequest.opcode, b.limitRequest.word[0], b.limitRequest.word[1], b.limitRequest.word[2]};
        if (qcom_glink_send(&b.glink, b.channel, message, sizeof message) == QcomGlinkAgain) {
            if (!b.blockedMs) b.blockedMs = now;
            return;
        }
        b.blockedMs = 0;
        b.sent = b.heating = true;
        b.sentMs = now;
        return;
    }
    if (b.subscribed && b.at >= Fields) {
        if (__atomic_exchange_n(&gSlept, 0u, __ATOMIC_ACQ_REL)) b.changed = true;
        const uint32_t weigh = __atomic_load_n(&gWeighAsked, __ATOMIC_ACQUIRE);
        if (!b.changed && weigh == b.weighing && now - b.refreshMs < kRefreshMs) return;
        if (now - b.refreshMs < 1000) return;   // however often the SOCCP reports changes
        b.changed = false;
        b.refreshMs = now;
        b.weighing = weigh;
        b.lost = 0;
        b.at = 0;
    }
    uint32_t message[7] = {kOwner, kNotify, kOpSubscribe, 0, 0, 0, 0}, bytes = 28;
    if (b.subscribed) {
        const Property &p = kProperty[b.at];
        const uint32_t get[6] = {kOwner, kRequest, p.opcode, 0 /* the first battery or port */, p.id, 0};
        memcpy(message, get, sizeof get);
        bytes = sizeof get;
    }
    const int rc = qcom_glink_send(&b.glink, b.channel, message, bytes);
    if (rc == QcomGlinkAgain) {                 // no receive buffer offered yet: the next pass tries again
        if (!b.blockedMs) b.blockedMs = now;
        return;
    }
    b.blockedMs = 0;
    if (rc && ++b.strange <= 5) BP_LOG("battery: send %d", rc);
    b.sent = true;
    b.sentMs = now;
}

// What the DisplayPort driver has to say; after ask(), which has the first claim on the receive buffers.
void tellForDisplayPort()
{
    Battery &b = *gBattery;
    uint32_t message[6];
    for (unsigned n = 0; n < 4 && b.up && baldur_dp_pan_next(message); ++n) {
        const int rc = qcom_glink_send(&b.glink, b.channel, message, sizeof message);
        baldur_dp_pan_sent(rc == QcomGlinkOk);
        if (rc != QcomGlinkOk) return;          // no buffer: the next pass tries again
    }
}

// The UCSI reader's turn (baldur-typec=1): after the others, one message at a time.
void tellForTypec()
{
    Battery &b = *gBattery;
    const uint64_t now = baldur_platform_ms();
    b.typec.step(now);
    uint8_t message[baldur_typec::kMessage];
    uint32_t bytes = 0;
    if (!b.up || !b.typec.next(message, &bytes)) return;
    b.typec.sent(qcom_glink_send(&b.glink, b.channel, message, bytes) == QcomGlinkOk, now);
}

// known false: the reader withdraws what it said (the channel went, it gave up, the connector's status fails): the connector is unknown again
// to the USB driver. So is a "nothing" before the firmware has shown that it reports that connector's changes (log 164: it said "nothing" once
// and never again): a weak report. baldur_typec::usbPresent, so that tests/typec_look.cpp checks the same mapping.
void plugSeen(void *, const baldur_typec::Report &r) {baldur_usb_plug(r.connector, 1, baldur_typec::usbPresent(r), r.monitor);}

bool attach()
{
    Battery &b = *gBattery;
    if (!b.ipccWindow.open(kIpcc, 0x1000)) {
        BP_LOG("battery: doorbell not mapped");
        return false;
    }
    greet();
    uint32_t was[4] = {}, size = 0, ourBytes = 0, theirBytes = 0;
    volatile uint32_t *d = item(kItemIndices, &size);
    const bool used = d && size >= 16;
    for (unsigned n = 0; used && n < 4; ++n) was[n] = d[n];
    if (!ensureItem(kItemIndices, 16, 32) || !ensureItem(kItemOurFifo, 256, kFifoBytes)) return false;
    d = item(kItemIndices, nullptr);
    volatile uint8_t *fifo = reinterpret_cast<volatile uint8_t *>(item(kItemOurFifo, &ourBytes));
    (void)item(kItemTheirFifo, &theirBytes);
    if (!d || !fifo || ourBytes & 7) return false;
    if (was[0] >= ourBytes || was[0] & 7) {
        BP_LOG("battery: the SOCCP's read index %#x is no position in our %#x bytes, left alone", was[0], ourBytes);
        return false;
    }
    // Four indices: our FIFO's read (the SOCCP's) and written (ours), its FIFO's read (ours) and written (its). The SOCCP keeps its two
    // from the boot loader's session, so ours must go on from there: a fresh start at 0, which qcom_glink_init makes, would look like a
    // FIFO full of old messages. What the boot loader wrote and nobody read is dropped, what the SOCCP wrote meanwhile is read.
    const QcomGlinkFifo ours = {&b.scratch[0], &d[0], fifo, ourBytes}, theirs = {&d[3], &b.scratch[1], nullptr, 0};
    qcom_glink_init(&b.glink, ours, theirs, ringGlink, nullptr);
    d[1] = was[0];
    d[2] = !used ? 0 : was[2] < theirBytes && !(was[2] & 7) ? was[2] : d[3];
    __asm__ volatile("dsb sy" ::: "memory");
    b.glink.tx.head = &d[1];
    b.glink.rx.tail = &d[2];
    static const QcomGlinkClient client = {linkState, receive};
    b.channel = qcom_glink_channel(&b.glink, kChannel, kIntentBytes, kIntents, b.storage, &client, nullptr, 0);
    BP_LOG("battery: GLINK %s, ours %#x/%#x, theirs %#x/%#x", used ? "resumed" : "started", d[0], d[1], d[2], d[3]);
    return b.channel != nullptr;
}

bool has(unsigned field) { return gBattery->known >> field & 1u; }
int32_t get(unsigned field, int32_t otherwise = 0) { return has(field) ? gBattery->value[field] : otherwise; }

// Linux's POWER_SUPPLY_USB_TYPE numbers to IOPS's adapter families (USB error space 0xe0004000 + n).
uint32_t family(int32_t type)
{
    switch (type) {
    case 1: return 0xe0004000u;                     // a computer's port
    case 2: return 0xe0004004u;                     // dedicated charger
    case 3: return 0xe0004005u;                     // charging port of a computer
    case 5: return 0xe0004009u;                     // Type-C current
    case 6: case 7: case 8: return 0xe000400au;     // USB-PD
    default: return 0xe0004007u;
    }
}

BaldurBatterySnapshot snapshot()
{
    BaldurBatterySnapshot s = {};
    s.present = get(Present, 1) != 0;
    s.externalKnown = has(Online);
    s.statusKnown = has(Status);
    const int32_t status = get(Status);             // Linux's POWER_SUPPLY_STATUS: 1 charging, 2 discharging, 3 not charging, 4 full
    s.external = get(Online) != 0 || status == 1;   // a battery that charges has a charger, whichever of the two ports it is on
    s.percent = (get(Capacity) + 50) / 100;
    s.percent = s.percent < 0 ? 0 : s.percent > 100 ? 100 : s.percent;
    s.charging = s.external && status == 1;
    s.full = s.external && (status == 4 || s.percent == 100);
    s.critical = s.externalKnown && !s.external && s.percent <= 2;
    s.voltageMv = get(Voltage) / 1000;
    s.currentMa = -(get(Current) / 1000);           // the firmware counts discharge as positive
    s.temperatureKnown = has(Temperature) && get(Temperature) >= -4000 && get(Temperature) <= 9000;
    s.temperatureCenti = s.temperatureKnown ? get(Temperature) : 0;
    s.cycles = get(Cycles) > 0 ? get(Cycles) : 0;
    auto sane = [](int32_t uah, int32_t otherwise) { return uah >= 5000000 && uah <= 20000000 ? uah / 1000 : otherwise; };
    s.designMah = sane(get(Design), 9000);
    s.fullMah = sane(get(Full), s.designMah);
    s.healthPercent = get(HealthPercent) > 0 && get(HealthPercent) <= 100 ? get(HealthPercent) : (s.fullMah * 100 + s.designMah / 2) / s.designMah;
    if (s.healthPercent > 100) s.healthPercent = 100;
    s.remainingMah = get(Counter) > 0 ? get(Counter) / 1000 : s.fullMah * s.percent / 100;
    if (s.remainingMah > s.fullMah) s.remainingMah = s.fullMah;
    auto minutes = [](int32_t seconds) { return seconds > 0 && seconds < 100 * 3600 ? seconds / 60 : -1; };
    s.toEmptyMin = minutes(get(ToEmpty));
    s.toFullMin = minutes(get(ToFull));
    if (s.external) {
        s.adapterFamily = family(get(AdapterType) > 0 ? get(AdapterType) : get(UsbType));
        s.inputMv = get(UsbVoltage) > 0 ? get(UsbVoltage) / 1000 : 0;
        s.inputMa = get(UsbCurrent) > 0 ? get(UsbCurrent) / 1000 : 0;
        s.adapterMv = baldur_charge::nominalMv(s.inputMv);
        s.adapterMa = (get(UsbCurrentMax) > 0 ? get(UsbCurrentMax) : get(UsbCurrent) > 0 ? get(UsbCurrent) : 0) / 1000;
        s.adapterWatts = int32_t((int64_t(s.adapterMv) * s.adapterMa + 500000) / 1000000);
    }
    const baldur_charge::Limiter &l = gBattery->limiter;
    s.limitKnown = gCharge >= 2 && l.surveyed;
    if (s.limitKnown) {
        s.limit = l.told > 0 ? l.told : 0;
        s.holdWanted = l.holdWanted;
        s.held = l.held();
        s.limitState = l.unsupported ? "not supported" : l.paused ? "lifted, the battery was not charging" : s.held ? "holding" : s.limit ? "set" : "none";
        if (s.held) s.charging = s.full = false;    // the firmware goes on saying "charging" while the battery rests
    }
    // Up to the limit, not to 100 %; and when the firmware has no answer, from the current.
    if (s.charging && s.currentMa > baldur_charge::kIdleMa && (s.toFullMin < 0 || s.limit))
        s.toFullMin = baldur_charge::minutesFor(s.remainingMah, s.fullMah * (s.limit ? s.limit : 100) / 100, s.currentMa);
    if (!s.external && s.toEmptyMin < 0) s.toEmptyMin = baldur_charge::minutesFor(0, s.remainingMah, -s.currentMa);
    return s;
}

void publish()
{
    Battery &b = *gBattery;
    static BaldurBatterySnapshot last;
    static uint64_t lastMs;
    b.complete = false;
    b.completeMs = baldur_platform_ms();
    __atomic_store_n(&gTemperature, has(Temperature) && get(Temperature) >= -4000 && get(Temperature) <= 9000 ? get(Temperature) / 10 : -1000,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&gOnline, has(Online) ? get(Online) != 0 : -1, __ATOMIC_RELEASE);
    if (gWeighGiven != b.weighing) {
        gWeight = {get(Counter), get(Voltage) / 1000, get(Current) / 1000, has(Full) ? get(Full) : 0};
        __atomic_store_n(&gWeighGiven, b.weighing, __ATOMIC_RELEASE);
    }
    b.heat.reading(gTemperature);
    if (!has(Capacity)) return;                     // never invent a charge
    if (gCharge >= 2) {
        const BaldurBatterySnapshot raw = snapshot();
        limitEvent(b.limiter.reading({raw.percent, get(Status), raw.currentMa, raw.external}, b.completeMs));
    }
    const BaldurBatterySnapshot s = snapshot();
    __atomic_store_n(&gDraw, int32_t((int64_t(s.inputMv) * s.inputMa - int64_t(s.voltageMv) * s.currentMa) / 1000), __ATOMIC_RELEASE);
    const bool ok = baldur_platform_smart_battery_publish(s);
    __atomic_store_n(&gChargeNow, s.percent | (s.charging && !s.full ? 0x100 : 0) | (s.external ? 0x200 : 0), __ATOMIC_RELEASE);
    baldur_ring_battery();
    const uint64_t now = baldur_platform_ms();
    const bool same = b.published > 5 && s.percent == last.percent && s.external == last.external && s.charging == last.charging &&
                      s.full == last.full && s.held == last.held && s.limit == last.limit && now - lastMs < 600000;
    ++b.published;
    if (same) return;
    last = s;
    lastMs = now;
    BP_LOG("battery: %d%% %s%s%s, %d mV %d mA %d.%d C, %d of %d mAh (design %d, %d cycles, health %d%%), charger %d mV %d mA family %#x, "
           "%d mV %d mA in, minutes to empty %d to full %d, %s",
           s.percent, s.external ? "charger attached" : "on battery", s.full ? ", full" : s.charging ? ", charging" : "",
           s.held ? ", held at the limit" : s.limit ? ", limited" : "", s.voltageMv, s.currentMa,
           s.temperatureCenti / 100, s.temperatureCenti >= 0 ? s.temperatureCenti / 10 % 10 : -(s.temperatureCenti / 10 % 10), s.remainingMah,
           s.fullMah, s.designMah, s.cycles, s.healthPercent, s.adapterMv, s.adapterMa, s.adapterFamily, s.inputMv, s.inputMa, s.toEmptyMin, s.toFullMin,
           ok ? "published" : "NOT published");
}

void finish()
{
    Battery *b = gBattery;
    __atomic_store_n(&gTemperature, -1000, __ATOMIC_RELEASE);
    __atomic_store_n(&gOnline, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&gChargeNow, -1, __ATOMIC_RELEASE);
    baldur_ring_battery();
    __atomic_store_n(&gCharge, 0u, __ATOMIC_RELEASE);
    b->smemWindow.close();
    b->mutexWindow.close();
    b->ipccWindow.close();
    gBattery = nullptr;
    IOFree(b, sizeof(Battery));
}

// One request on the way out, at most 300 ms. True: it was answered.
bool settle(const baldur_charge::Request &r)
{
    Battery &b = *gBattery;
    const uint32_t message[6] = {kOwner, kRequest, r.opcode, r.word[0], r.word[1], r.word[2]};
    const uint64_t sentAt = baldur_platform_ms();
    b.undoing = true;
    b.limitRequest = r;
    int sent = QcomGlinkAgain;
    while (baldur_platform_ms() - sentAt < 300) {
        if (sent == QcomGlinkAgain && (sent = qcom_glink_send(&b.glink, b.channel, message, sizeof message)) == QcomGlinkOk)
            b.sent = b.limiting = true;
        if (qcom_glink_poll(&b.glink) < 0 || (sent == QcomGlinkOk && !b.sent)) break;
        IOSleep(5);
    }
    const bool taken = sent == QcomGlinkOk && !b.sent;
    b.sent = b.limiting = false;
    return taken;
}

void linkThread(void *, wait_result_t)
{
    Battery &b = *gBattery;
    b.at = Fields;
    b.limiter = baldur_charge::Limiter();
    b.heat = baldur_charge_heat::Keeper();
    if (!attach()) {
        BP_LOG("battery: off");
        finish();
        (void)thread_terminate(current_thread());
        return;
    }
    __atomic_store_n(&gTalks, true, __ATOMIC_RELEASE);
    const uint64_t began = baldur_platform_ms();
    bool agreed = false, silent = false, blocked = false, stale = false;
    for (;;) {
        if (!b.glink.rx.data) {
            uint32_t bytes = 0;
            volatile uint8_t *fifo = reinterpret_cast<volatile uint8_t *>(item(kItemTheirFifo, &bytes));
            if (fifo && bytes >= 64) qcom_glink_set_rx(&b.glink, fifo, bytes);
        }
        const int handled = qcom_glink_poll(&b.glink);
        if (b.glink.broken) {
            BP_LOG("battery: the SOCCP's FIFO holds no valid message (%d), stopped; %u in, %u out", handled, b.glink.rx_messages,
                   b.glink.tx_messages);
            break;
        }
        if (const uint32_t state = soccpState(); state & kFatal) {
            BP_LOG("battery: the SOCCP reports a crash (%#x), stopped", state);
            break;
        }
        const uint64_t age = baldur_platform_ms() - began;
        if (b.glink.version_agreed && !agreed) {
            agreed = true;
            BP_LOG("battery: GLINK version agreed after %llu ms", age);
        }
        // The SOCCP opened its channels to the boot loader and may not open them again: then we do.
        if (agreed && age > kOpenByMs && !b.channel->initiator && !b.channel->remote_open && !b.up) {
            BP_LOG("battery: the SOCCP did not open %s, opening it", kChannel);
            b.channel->initiator = 1;
            b.channel->open_sent = 0;
        }
        if (!silent && !b.up && age > 30000) {
            silent = true;
            BP_LOG("battery: no channel after 30 s: version %s, FIFO %s, %u in, %u out, others open: %s", agreed ? "agreed" : "not agreed",
                   b.glink.rx.data ? "there" : "missing", b.glink.rx_messages, b.glink.tx_messages, b.glink.unknown_names);
        }
        // The SOCCP goes on running while everything else restarts. Left in the middle of a conversation (test 26 and 27, with a hub on the port and
        // so more to tell), it did not answer the next system: Android waited for its battery for ever. So it is told before we go.
        if (baldur_platform_leaving()) {
            const uint64_t from = baldur_platform_ms();
            tellForDisplayPort();
            while (b.sent && baldur_platform_ms() - from < 300) (void)qcom_glink_poll(&b.glink), IOSleep(5);
            const bool answered = !b.sent;
            // The firmware would keep the limit: it goes back to normal charging first. Both messages say so, either is enough.
            if (b.up && gCharge >= 2 && b.limiter.mustUndo()) {
                unsigned taken = settle(baldur_charge::kRaise);     // this one first, see BaldurCharge.h
                taken += settle(baldur_charge::kDisable);
                BP_LOG("charge: limit taken back before the end: %u of 2 messages answered", taken);
            }
            b.heating = false;
            if (b.up && gHeat >= 2 && b.heat.mustUndo())
                BP_LOG("charge: %d mA allowed again before the end: %s", b.heat.ceiling(), settle(b.heat.undo()) ? "answered" : "NOT answered");
            // What Android's driver says at every restart and power off (battery_chg_reboot_notify in qti_battery_charger.ko: a notice, 16 bytes).
            // Only with baldur-battery-ending=1: after this notice the power chips lose their supply right behind the reset (UVLO, then SMPL starts,
            // up to three times), after a reset without it they do not; the first restart of macOS that sent it ended in the charging screen.
            const uint32_t ending[4] = {kOwner, kNotify, kOpEnding, 0};
            const uint64_t toldAt = baldur_platform_ms();
            int told = gEnding && b.up ? int(QcomGlinkAgain) : -1;
            while (gEnding && b.up && !b.ending && baldur_platform_ms() - toldAt < 300) {
                if (told == QcomGlinkAgain) told = qcom_glink_send(&b.glink, b.channel, ending, sizeof ending);
                if (qcom_glink_poll(&b.glink) < 0 || (told != QcomGlinkAgain && told != QcomGlinkOk)) break;
                IOSleep(5);
            }
            if (gEnding) BP_LOG("battery: the SOCCP was told that the system goes: %s", b.ending ? "answered" : told == QcomGlinkOk ? "sent, no answer" : "NOT sent");
            const uint64_t closing = baldur_platform_ms();
            int rc = QcomGlinkAgain;
            while (!qcom_glink_closed(b.channel) && baldur_platform_ms() - closing < 900) {
                if (rc == QcomGlinkAgain) rc = qcom_glink_close(&b.glink, b.channel);
                if (qcom_glink_poll(&b.glink) < 0) break;
                IOSleep(5);
            }
            BP_LOG("battery: goodbye to the SOCCP: last request %s, channel %s after %llu ms", answered ? "answered" : "NOT answered",
                   qcom_glink_closed(b.channel) ? "closed by both" : "NOT closed by it", baldur_platform_ms() - from);
            break;
        }
        ask();
        tellForDisplayPort();
        tellForTypec();
        if (b.complete) publish();
        const uint64_t now = baldur_platform_ms();
        if (!blocked && b.blockedMs && now - b.blockedMs > 5000) {
            blocked = true;
            BP_LOG("battery: the SOCCP offers no receive buffer, nothing can be asked");
        }
        const bool old = b.completeMs && now - b.completeMs > 5 * kRefreshMs;
        if (old && !stale) {                    // macOS keeps the last readings; the thermal levels must not
            BP_LOG("battery: no complete readings for %u s (%u requests unanswered)", 5 * kRefreshMs / 1000, b.timeouts);
            __atomic_store_n(&gTemperature, -1000, __ATOMIC_RELEASE);
            __atomic_store_n(&gOnline, -1, __ATOMIC_RELEASE);
            __atomic_store_n(&gChargeNow, -1, __ATOMIC_RELEASE);
            baldur_ring_battery();
        }
        stale = old;
        const bool waiting = b.sent || b.limiter.busy() || b.heat.busy() || b.typec.busy() || (b.up && b.at < Fields && !blocked) || (!b.up && age < 60000);
        IOSleep(baldur_dp_pan_pace(waiting ? 10 : 250));
    }
    __atomic_store_n(&gTalks, false, __ATOMIC_RELEASE);
    finish();
    (void)thread_terminate(current_thread());
}

}  // namespace

// Milliwatts the whole tablet takes: out of the charger, less what goes into the battery (or more, what comes out of it). 0: not known.
extern "C" int32_t baldur_battery_draw(void) { return __atomic_load_n(&gDraw, __ATOMIC_ACQUIRE); }
extern "C" int32_t baldur_platform_battery_temp_deci(void) { return __atomic_load_n(&gTemperature, __ATOMIC_ACQUIRE); }
extern "C" int baldur_platform_battery_charge(void) { return __atomic_load_n(&gChargeNow, __ATOMIC_ACQUIRE); }
extern "C" int baldur_platform_usb_online(void) { return __atomic_load_n(&gOnline, __ATOMIC_ACQUIRE); }

// A sleep is over. The thread's clock stood still in it, so its readings look young and are not: read again now. In a night the tablet is awake for less than
// a minute in all, and the charge that the owner sees in the morning would be hours old.
extern "C" void baldur_battery_slept(void) { __atomic_store_n(&gSlept, 1u, __ATOMIC_RELEASE); }
// The battery's own counter, read for this call: what is left in it. For one caller at a time, which waits at most WAIT_MS. False: no such reading.
extern "C" bool baldur_battery_weigh(uint32_t wait_ms, BaldurBatteryWeight *out)
{
    if (!__atomic_load_n(&gTalks, __ATOMIC_ACQUIRE)) return false;
    const uint32_t mine = __atomic_add_fetch(&gWeighAsked, 1, __ATOMIC_ACQ_REL);
    for (uint32_t waited = 0; waited < wait_ms; waited += 20) {
        if (int32_t(__atomic_load_n(&gWeighGiven, __ATOMIC_ACQUIRE) - mine) >= 0) {
            *out = gWeight;
            return out->uah > 0 && out->mv > 0;
        }
        IOSleep(20);
    }
    return false;
}

bool baldur_charge_ask(uint32_t percent, uint8_t policy, const char *who)
{
    if (__atomic_load_n(&gCharge, __ATOMIC_ACQUIRE) < 2 || !baldur_charge::valid(percent)) return false;
    static SInt32 told;
    const uint32_t before = __atomic_exchange_n(&gAsked, percent | uint32_t(policy) << 8, __ATOMIC_ACQ_REL);
    if (before != (percent | uint32_t(policy) << 8) && OSIncrementAtomic(&told) < 40)
        BP_LOG("charge: %s asks for a limit of %u%% (policy %#x)", who, percent, policy);
    return true;
}

void baldur_charge_asked(uint8_t *percent, uint8_t *policy)
{
    const uint32_t asked = __atomic_load_n(&gAsked, __ATOMIC_ACQUIRE);
    *percent = uint8_t(asked);
    *policy = uint8_t(asked >> 8);
}

bool baldur_charge_hold(bool on)
{
    if (__atomic_load_n(&gCharge, __ATOMIC_ACQUIRE) < 2) return false;
    if (__atomic_exchange_n(&gHold, on ? 1u : 0u, __ATOMIC_ACQ_REL) != (on ? 1u : 0u)) BP_LOG("charge: rest at this charge: %s", on ? "on" : "off");
    return true;
}

// The limit while macOS asks for none: the boot argument's, or what root writes to the sysctl. 0 takes it away; macOS's own wish (CHLS) comes
// first whatever this says. False: not with this boot argument, or not 0 and not 55..100. The battery's thread acts on it, as on every wish.
bool baldur_charge_fallback(uint32_t percent, const char *who)
{
    if (__atomic_load_n(&gCharge, __ATOMIC_ACQUIRE) < 2 || !baldur_charge::valid(percent)) return false;
    static SInt32 told;
    if (__atomic_exchange_n(&gFallback, percent, __ATOMIC_ACQ_REL) != percent && OSIncrementAtomic(&told) < 40)
        BP_LOG("charge: %s asks for a limit of %u%% while macOS asks for none", who, percent);
    return true;
}

#ifdef KERNEL
namespace {

// sysctl debug.baldur_charge_limit: read, the stand-in limit; written (root), a new one. As package/adreno840/GpuFree.cpp registers its own.
struct sysctl_oid gLimitOid;

int limitSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int value = int(__atomic_load_n(&gFallback, __ATOMIC_ACQUIRE)), changed = 0;
    const int error = sysctl_io_number(request, value, sizeof value, &value, &changed);
    if (error || !changed) return error;
    return value >= 0 && baldur_charge_fallback(uint32_t(value), "sysctl") ? 0 : EINVAL;
}

void publishLimitSysctl()
{
    gLimitOid.oid_parent = &sysctl__debug_children;
    gLimitOid.oid_number = OID_AUTO;
    gLimitOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gLimitOid.oid_arg1 = nullptr;
    gLimitOid.oid_name = "baldur_charge_limit";
    gLimitOid.oid_handler = limitSysctl;
    gLimitOid.oid_fmt = "I";
    gLimitOid.oid_descr = "charge limit in percent while macOS asks for none: 0 none, 55..100 (package/BaldurPlatform/BaldurBattery.cpp)";
    gLimitOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gLimitOid);
}

}  // namespace
#endif

// baldur-charge: 0 nothing, 1 look, 2 work. Not given: 2 when baldur-charge-limit asks for a limit, else 0. *limit: the boot argument's, 0 or 55..100.
static uint32_t chargeLevel(uint32_t *limit)
{
    uint32_t charge = 0, wanted = 0;
    const bool given = PE_parse_boot_argn("baldur-charge", &charge, sizeof charge) != 0;
    (void)PE_parse_boot_argn("baldur-charge-limit", &wanted, sizeof wanted);
    *limit = baldur_charge::valid(wanted) ? wanted : 0;
    if (!given && *limit) charge = 2;
    return charge;
}

// The battery's own driver starts 45 s after macOS (package/BaldurDrivers), powerd long before: it writes the limit it remembers once and to
// whoever is there. So the SMC service and the sysctl come early and keep the wish until the battery manager can be told. The boot argument's
// limit is read here, once, so that a sysctl written before the driver runs is not overwritten by it. No hardware is touched here.
extern "C" void baldur_charge_early(void)
{
    static uint32_t done;
    uint32_t battery = 0, limit = 0;
    const uint32_t charge = chargeLevel(&limit);
    (void)PE_parse_boot_argn("baldur-battery", &battery, sizeof battery);
    if (charge < 2 || battery < 2 || __atomic_exchange_n(&done, 1u, __ATOMIC_ACQ_REL)) return;
    __atomic_store_n(&gCharge, 2u, __ATOMIC_RELEASE);
    if (limit) {
        __atomic_store_n(&gFallback, limit, __ATOMIC_RELEASE);
        BP_LOG("charge: limit of %u%% from the boot argument while macOS asks for none", limit);
    }
    BP_LOG("charge: SMC for macOS's setting %s", baldur_platform_smc_publish() ? "published" : "NOT published");
#ifdef KERNEL
    publishLimitSysctl();
#endif
}

void baldur_platform_battery(uint32_t level)
{
    gBattery = static_cast<Battery *>(IOMallocZero(sizeof(Battery)));   // 10 KB: not in the kernel's own data
    if (!gBattery) return;
    const bool there = survey();
    uint32_t limit = 0;
    const uint32_t charge = chargeLevel(&limit);
    (void)PE_parse_boot_argn("baldur-battery-ending", &gEnding, sizeof gEnding);
    (void)PE_parse_boot_argn("baldur-charge-heat", &gHeat, sizeof gHeat);
    (void)PE_parse_boot_argn("baldur-typec", &gTypec, sizeof gTypec);
    gBattery->typec.enabled = gTypec == 1;
    gBattery->typec.report = plugSeen;
    if (gTypec == 1) BP_LOG("typec: the connectors are asked through UCSI (baldur-typec=1)");
    else if (gTypec) BP_LOG("typec: baldur-typec=%u is not a value this driver knows; nothing goes to UCSI", gTypec);
    if (there && level >= 2 && charge) {
        baldur_charge_early();                          // when package/BaldurDrivers has not done it
        __atomic_store_n(&gCharge, charge > 2 ? 2u : charge, __ATOMIC_RELEASE);
        BP_LOG("charge: level %u, macOS has asked for %u%% so far, the boot argument or the sysctl for %u%%", gCharge,
               __atomic_load_n(&gAsked, __ATOMIC_ACQUIRE) & 0xffu, __atomic_load_n(&gFallback, __ATOMIC_ACQUIRE));
    }
    if (there && level >= 2 && baldur_platform_thread(linkThread, "baldur-battery")) return;
    __atomic_store_n(&gCharge, 0u, __ATOMIC_RELEASE);
    BP_LOG("battery: %s", level < 2 ? "level 1, only looked" : "off");
    finish();
}
