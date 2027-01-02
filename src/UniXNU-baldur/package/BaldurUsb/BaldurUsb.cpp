// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB323FU (baldur, SM8850P): keyboards, pointers, hubs and sticks in macOS 27.3. The one USB controller is taken over from whatever state it
// is in, put into its host role and given to Apple's own USB stack (BaldurUsbHost.cpp).
//
//   baldur-usb=0        nothing at all, not even a line in the log (default)
//   baldur-usb=1        look only: clocks, supplies, SMMU, data line switch; nothing is written except the PMIC's read command
//   baldur-usb=2        host, USB 2 (480 Mbit/s and slower)
//   baldur-usb=3        host, and USB 3 on the bottom connector
//   baldur-usb-port=N   where the USB 2 lines go: 0 bottom, 1 side, 2 to the newest plug (default: 1 at level 2, 0 at 3). With 2 the lines
//                       follow what the power firmware reports about the connectors (BaldurUsbPorts.h, Connector; BaldurUsbPlugs.h, the
//                       reports): a plug at the other connector gets them for 3 s and keeps them when a device answers; a recognised
//                       DisplayPort monitor's hub never takes them from a plug at the other connector, and is left for a look at a
//                       connector nobody reports on now and then (0.8 s, 3 s after the lines came, then at growing intervals up to 10 s)
//                       unless something macOS drives hangs on it; a storage device is never left. The reports come from the DisplayPort
//                       driver (the bottom connector, with baldur-dp=1 or 2) and from the battery driver's UCSI reader (both, with
//                       baldur-typec=1); a connector no source reports on is looked at in turn with the other every 2 s until a device
//                       answers, as the first versions did.
//   baldur-usb-rails=0  no supply votes
//   baldur-usb-rails=2  and in a sleep of macOS nothing of the port stays on: neither the controller's clocks, which the boot loader left running, nor the
//                       two supplies that only the PHYs and the repeater live on (default 1: they stay)
//
// 5 V for a device comes from the tablet's Type-C firmware or from a powered hub, never from here: this driver knows no charger and no VBUS
// register, so it cannot switch 5 V onto a connector that a charger feeds.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "BaldurUsbBoard.h"
#include "BaldurUsbCore.h"
#include "BaldurUsbHost.h"
#include "BaldurUsbPlugs.h"
#include "BaldurUsbPorts.h"
#include "BaldurUsbRails.h"
#include "BaldurUsbSmmu.h"

// osfmk/arm64/arm_vm_init.c: the memory this kernel manages, and what baldur-more-memory gives it below that (nothing without the word)
extern "C" {
extern unsigned long gPhysBase, gPhysSize;
extern bool baldur_more_memory_given(unsigned index, uint64_t *base, uint64_t *end);
}

namespace {

uint32_t gStarted, gLevel, gPort, gVotes = 1;
volatile bool gUsed;                              // a device is plugged in
PlugBoard gPlugs;                                 // what the other drivers report about the connectors (baldur_usb_plug, below)
Controller gController;
Stream gStream;
SwitchPin gSwitch;
Connector gConnector;
RootPorts gPorts;
PmicLook gPmic;
SupplyVotes gSupplies;
bool gHostUp;

uint64_t milliseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}

// Before the first access to something that may be without clock: when the machine stops there, this is the last line of the log.
void next(const char *what)
{
    usb_log("next: %s", what);
    usb_flush();
}

uint64_t streamTable()              // for the life of the system
{
    static uint64_t pa;
    if (pa) return pa;
    IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), 0x4000, 0xfffffc000ull);
    if (!memory) return 0;
    uint64_t *table = static_cast<uint64_t *>(memory->getBytesNoCopy());
    const uint64_t at = memory->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    const MemoryRange owned[] = {{gPhysBase, gPhysBase + gPhysSize}};
    if (!table || !at || (at & 0xfff) || at < owned[0].begin || at >= owned[0].end || owned[0].end > 64ull << 30) return 0;
    for (uint32_t i = 0; i < kStreamTableWords; ++i) table[i] = streamTableEntry(i, owned, 1);
    usb_log("SMMU: the controller may reach %#llx to %#llx", owned[0].begin, owned[0].end);
    StreamTables tables = {table, at, kStreamTablePages, 1};
    MemoryRange more;
    for (unsigned i = 0; i < 2; ++i) {
        if (!baldur_more_memory_given(i, &more.begin, &more.end)) continue;
        if (!tables.add(more)) return 0;
        usb_log("SMMU: and %#llx to %#llx", more.begin, more.end);
    }
    for (uint32_t i = 0; i < kStreamTablePages * kStreamTableWords; i += 8) __asm__ volatile("dc cvac, %0" : : "r"(table + i) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    return pa = at;
}

void stop(const char *why, bool everything = false)
{
    usb_log("stopping: %s", why);
    gUsed = false;
    if (gHostUp) baldur_usb_host_leave();
    gHostUp = false;
    gController.shutDown(everything);       // no DMA after this
    gStream.off();
    gSwitch.giveBack();
    usb_flush();
}

bool start()
{
    gSupplies.back();
    next("power domain and clocks");
    if (!gController.powerUp()) return false;
    next("the controller's registers");
    gController.look("powered");
    next("PHY setup and core reset");
    if (!gController.initialise()) return false;
    gSwitch.select(gConnector.now());
    (void)baldur_usb_hid_rules();
    next(gLevel >= 3 ? "USB 3 PHY and host role" : "host role");
    if (!gController.enterHost(gLevel >= 3)) return false;
    gController.look("host");
    if (!gPorts.find(gController.registers())) {
        usb_log("the xHCI's ports are not where they should be");
        return false;
    }
    next("SMMU");
    const uint64_t table = streamTable();
    if (!table) usb_log("no translation table for the memory at %#lx, %#lx bytes", gPhysBase, gPhysSize);
    if (!table || !gStream.on(table)) return false;
    next("AppleUSBXHCI");
    const int step = baldur_usb_host_enter();
    if (step) {
        usb_log("AppleUSBXHCI does not start (step %d)", step);
        return false;
    }
    gHostUp = true;
    baldur_usb_host_tend(0);
    usb_log("host is up: %u root ports (USB 3: %#x), %s connector%s", gPorts.count, gPorts.usb3, connectorName(gConnector.now()),
            gConnector.automatic() ? ", following the plugs" : "");
    usb_flush();
    return true;
}

// ---------------------------------------------------------------- a sleep of macOS
// Apple's driver has the controller save its state before a sleep and resets it afterwards. This one can do neither without its PHYs being set
// up again, and would come back dead (seen by MiaM1ku on this tablet). So the host goes first, as if a card had been pulled out, and a new one
// is started once macOS is awake. The message comes on the thread that power management itself needs for taking the host down: it only notes the
// wish and asks for time.

volatile uint32_t gRest;            // macOS sleeps, or is about to
void *volatile gOwed;               // the answer power management waits for
volatile bool gTending;             // the host is up or being started: a sleep has to wait for it

IOReturn sleepMessage(void *, void *, UInt32 message, IOService *, void *argument, vm_size_t size)
{
    if (message == kIOMessageSystemWillSleep) {
        __atomic_store_n(&gRest, 1u, __ATOMIC_SEQ_CST);     // before the debt: the thread that pays it starts nothing afterwards
        IOPowerStateChangeNotification *note = static_cast<IOPowerStateChangeNotification *>(argument);
        if (note && size >= sizeof *note && gTending && !gOwed) {
            __atomic_store_n(&gOwed, note->powerRef, __ATOMIC_RELEASE);     // whoever sees it sees gRest as well
            note->returnValue = 10 * 1000 * 1000;       // us, at most; it goes on without the answer then
        }
    } else if (message == kIOMessageSystemWillNotSleep || message == kIOMessageSystemHasPoweredOn) {
        __atomic_store_n(&gRest, 0u, __ATOMIC_RELEASE);
    } else {
        return kIOReturnUnsupported;
    }
    return kIOReturnSuccess;
}

void answer()                       // only while no host runs: whoever waits for that hears of it
{
    if (void *owed = __atomic_exchange_n(&gOwed, nullptr, __ATOMIC_ACQ_REL)) (void)acknowledgeSleepWakeNotification(owed);
}

void rest()
{
    stop("macOS goes to sleep", gVotes >= 2);
    if (gVotes >= 2) gSupplies.leave();
    for (answer(); __atomic_load_n(&gRest, __ATOMIC_ACQUIRE); answer()) IOSleep(100);       // again and again: it can sleep anew before this thread saw it awake
    usb_log("macOS is awake: starting the host again");
}

// ---------------------------------------------------------------- while the host runs

unsigned gLines;
bool mayLog()                       // the log is small and everything here can repeat
{
    constexpr unsigned most = 400;
    if (gLines == most) usb_log("no more lines about ports and devices");
    return ++gLines <= most;
}

void portNews(uint32_t (&seen)[RootPorts::kMost], Connector::Look *look)
{
    static const char *const links[] = {"U0", "U1", "U2", "U3", "disabled", "waiting", "inactive", "polling", "recovery", "hot reset",
                                        "compliance", "test", "?", "?", "?", "resume"};
    look->usb2 = look->usb3 = look->enabled = false;
    for (unsigned i = 0; i < gPorts.count; ++i) {
        const uint32_t status = gPorts.status(gController.registers(), i);
        if (connected(status)) *(gPorts.isUsb3(i) ? &look->usb3 : &look->usb2) = true;
        if (connected(status) && (status & 2) && !gPorts.isUsb3(i)) look->enabled = true;
        if (!((status ^ seen[i]) & kPortNews)) continue;
        seen[i] = status;
        if (!mayLog()) continue;
        usb_log("root port %u (USB %u): %s, %s, %s, link %s%s%s (%08x)", i + 1, gPorts.isUsb3(i) ? 3 : 2, connected(status) ? "connected" : "empty",
                speedName(status), status & 2 ? "enabled" : "not enabled", links[(status >> 5) & 0xf], status & 0x10 ? ", in reset" : "",
                status & 8 ? ", OVER-CURRENT" : "", status);
    }
}

// Every move of the lines with its reason, and the two things that happen without one. Looking around is only worth a line when something
// hangs on the connector left behind.
void logMove(const Connector &c, bool moved, bool usb2)
{
    const char *to = connectorName(c.now()), *from = connectorName(c.from()), *here = connectorName(c.now());
    if (c.why() == Connector::Stayed || (c.why() == Connector::Looking && !usb2) || !mayLog()) return;
    if (!moved) {
        if (c.why() == Connector::Held) usb_log("a plug at the %s connector waits: a storage device is on the %s one", connectorName(c.now() ^ 1u), here);
        else if (c.why() == Connector::NothingAnswered) usb_log("nothing answered in %u s on the %s connector, and nothing asks for the lines", static_cast<unsigned>(Connector::kAnswer / 1000), here);
        return;
    }
    switch (c.why()) {
    case Connector::Looking: usb_log("nothing answers on the %s connector, the %s one is next", from, to); break;
    case Connector::Usb3: usb_log("lines to the %s connector: a USB 3 device", to); break;
    case Connector::PlugThere: usb_log("lines to the %s connector: a plug there", to); break;
    case Connector::MonitorThere: usb_log("lines to the %s connector: a monitor there, for its hub", to); break;
    case Connector::NothingAnswered:
        usb_log("back to the %s connector: nothing answered in %u s", to, static_cast<unsigned>(Connector::kAnswer / 1000));
        break;
    case Connector::PlugGone: usb_log("lines to the %s connector: the plug at the %s went", to, from); break;
    case Connector::Monitor: usb_log("back to the %s connector: the plug at the %s is a monitor", to, from); break;
    case Connector::Peek: usb_log("lines to the %s connector: a look there, nobody reports on it", to); break;
    case Connector::NothingThere: usb_log("back to the %s connector: nothing at the %s one", to, from); break;
    case Connector::EmptyHere: usb_log("lines to the %s connector: the %s one is reported empty", to, from); break;
    default: break;
    }
    usb_flush();
}

void watch()
{
    constexpr uint32_t tick = 50;                                                                   // ms
    constexpr uint64_t devicesEvery = 250, reportEvery = 2000, countersEvery = 60000;
    uint32_t seen[RootPorts::kMost] = {}, stateSeen = 0;
    char report[256] = "", reported[256] = "";
    BaldurUsbCounts counts = {};
    uint64_t countAt = 0, reportAt = 0, countersAt = milliseconds() + 10000;
    while (!__atomic_load_n(&gRest, __ATOMIC_ACQUIRE)) {
        baldur_usb_host_tend(tick);
        const uint64_t now = milliseconds();
        Connector::Look look = {};
        portNews(seen, &look);
        gUsed = look.usb2 || look.usb3;
        if (now >= countAt) {
            baldur_usb_host_counts(&counts);
            countAt = now + devicesEvery;
        }
        look.answered = counts.devices != 0;
        look.storage = counts.storage != 0;
        look.busy = counts.busy != 0;
        gPlugs.merge(&look, now, mayLog);
        const unsigned before = gConnector.now(), wanted = gConnector.next(now, look);
        if (wanted != before) gSwitch.select(wanted);
        logMove(gConnector, wanted != before, look.usb2);
        if (now >= reportAt) {
            reportAt = now + reportEvery;
            baldur_usb_host_report(report, sizeof report);
            if (strcmp(report, reported)) {
                strlcpy(reported, report, sizeof reported);
                if (mayLog()) {
                    usb_log("%s; lines to the %s connector", report, connectorName(gConnector.now()));
                    usb_flush();
                }
            }
            // USBSTS: halted, host system error, host controller error
            const uint32_t state = gController.registers().get(gPorts.operational + 4) & (1u << 0 | 1u << 2 | 1u << 12);
            if (state != stateSeen && mayLog()) {
                usb_log("the controller %s%s%s", state & 1 ? "is stopped" : "runs", state & 1u << 2 ? ", BUS ERROR" : "",
                        state & 1u << 12 ? ", INTERNAL ERROR" : "");
            }
            stateSeen = state;
            uint64_t address = 0;
            uint32_t status = 0, detail = 0;
            if (gStream.fault(&address, &status, &detail) && mayLog()) {
                usb_log("SMMU refused an access to %#llx (%08x, %08x)", static_cast<unsigned long long>(address), status, detail);
            }
        }
        if (now >= countersAt && mayLog()) {
            countersAt = now + countersEvery * (now > 600000 ? 10 : 1);
            usb_log("%u interrupts, %u stray; transfers served %u times, looked for %u times", counts.interrupts, counts.stray, counts.served,
                    counts.polls);
        }
    }
}

void work(void *, wait_result_t)
{
    usb_log("level %u, %s connector%s", gLevel, connectorName(gPort), gVotes ? "" : ", no supply votes");
    if (gController.open() && gSwitch.open()) {
        next("clock controller");
        gController.look("as found");
        usb_log("as found: data line switch %08x, level %u: %s connector", gSwitch.config(), gSwitch.level(), connectorName(gSwitch.level()));
        next("PMIC arbiter");
        gPmic.open();
        gPmic.look("as found");
        next("SMMU");
        (void)gStream.look();
        if (gLevel == 1) {
            usb_log("look only: nothing was changed");
        } else {
            if (gVotes) {
                next("supply votes");
                if (gSupplies.vote() != kSupplyCount) usb_log("going on: fastboot leaves these supplies on");
            }
            next("the repeater's reset line");
            gPmic.releaseRepeater();
            gPmic.look("before the host");
            Connector::Look plugged = {};
            const uint64_t now = milliseconds();
            gPlugs.merge(&plugged, now, nullptr);        // what the sources said before the host was up, unlogged
            gConnector.begin(gPort, now, plugged);
            uint32_t sleep = 0;     // only then: without it macOS never sleeps
            if (PE_parse_boot_argn("baldur-sleep", &sleep, sizeof sleep) && sleep >= 2 && !registerSleepWakeInterest(sleepMessage, nullptr))
                usb_log("not told about sleep");
            gTending = true;
            while (start()) {
                watch();            // comes back when macOS goes to sleep
                rest();
            }
            stop("the step above failed");
            gTending = false;
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            answer();
        }
    } else {
        usb_log("the registers cannot be mapped");
    }
    usb_flush();
    (void)thread_terminate(current_thread());
}

}  // namespace

// For package/BaldurIdle (BaldurSleep.cpp): this driver takes its host down before macOS sleeps.
extern "C" _Bool baldur_usb_sleeps(void) {return true;}
// Also for it: something is connected that a sleep nobody told it about would cut off.
extern "C" _Bool baldur_usb_used(void) {return __atomic_load_n(&gUsed, __ATOMIC_ACQUIRE);}

// A plug at a connector, as a source sees it: connector 0 the bottom one, 1 the side one; source 0 the DisplayPort driver (the power firmware's
// alternate mode notices, which only come for the bottom connector), 1 the battery driver's UCSI reader (both connectors, baldur-typec=1);
// present < 0: the source withdraws what it said (its channel went, or it gave up). Called on their threads at any time, also before this
// driver runs; only noted here (BaldurUsbPlugs.h), the driver's thread acts on it (watch()).
extern "C" void baldur_usb_plug(unsigned connector, unsigned source, int present, int monitor)
{
    gPlugs.report(connector, source, present, monitor, milliseconds());
}

extern "C" void baldur_usb_start(void)
{
    if (!PE_parse_boot_argn("baldur-usb", &gLevel, sizeof gLevel) || !gLevel) return;
    if (__atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
    if (gLevel > 3) gLevel = 3;
    gPort = gLevel >= 3 ? unsigned(Bottom) : unsigned(Side);
    (void)PE_parse_boot_argn("baldur-usb-port", &gPort, sizeof gPort);
    if (gPort > Automatic) gPort = Side;
    (void)PE_parse_boot_argn("baldur-usb-rails", &gVotes, sizeof gVotes);
    thread_t thread = nullptr;
    if (kernel_thread_start(work, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
