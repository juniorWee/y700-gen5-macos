// SPDX-License-Identifier: BSD-2-Clause-Patent
// The rear camera's flash LED of the TB323FU as a torch.
//
// Boot argument baldur-torch:
//   0 or absent  nothing at all
//   1            look only: whose the block is, what it is, what its registers say. Nothing is written to the PMIC, and there is no switch
//   2            the same, then the switch: sysctl debug.baldur_torch = 0..3 (off, low, middle, high), for root and the user logged in at the screen
// baldur-torch-test=1: with level 2, each of the block's four outputs alone for a second at 10 mA. Outputs 1 and 4 should light the LED; the log
// says what the block itself finds at each.
//
// What keeps the LED safe: at most 250 mA, half of what the device tree allows for a torch, as a value and as the block's own limit; never the
// flash's current steps, timer or pins; off after 10 minutes, with a dark panel, before sleep, restart and power off, when the block is too
// hot, its supply too low or an output shorted, and when a register no longer holds what was written. After a short circuit it stays off until
// the next start. The LED's own temperature is not read: that needs the PMIC's converter, which other firmware uses too.
// What no driver can do: put the torch out after a panic. The next start finds it and does.
#include "BaldurTorch.h"
#include "TorchCore.h"
#include "TorchSpmi.h"
#include <IOKit/IOKitKeysPrivate.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

extern "C" bool baldur_screen_lit(void) __attribute__((weak_import));           // package/BaldurPlatform

namespace {

using namespace baldur_torch;

constexpr uint64_t kLongestS = 600;
constexpr uint32_t kLookMs = 250, kTestSteps = 2, kTestMs = 1000;
constexpr unsigned kDeafLooks = 2, kStatusLines = 20;
const char *const kName[] = {"off", "low", "middle", "high"};

IOLock *gLock;                                  // everything below
Bus gBus;
Torch<Bus> gTorch(gBus);
struct sysctl_oid gOid;
uint32_t gLevel, gShows, gTimes;                // boot argument; what the switch says; how often it was on
uint64_t gSince, gUntil;                        // of this time, in seconds of the kernel's clock
unsigned gDeaf, gOwedTries, gStatusLines;
Status gTold;                                   // as last logged
bool gAsleep, gClosing, gShorted;

uint64_t nowS()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000000ull;
}
bool panelLit() {return !baldur_screen_lit || baldur_screen_lit();}

// Status1, 2, 3 and Live in one line, and in words what they say of outputs.
void tellStatus(const char *when)
{
    const Status &s = gTorch.status;
    gTold = s;
    BT_LOG("%s: status %02x %02x %02x, live %02x: short %x, open %x%s%s%s", when, s.one, s.two, s.three, s.live, s.shorted(), s.open(),
           s.two & kHot ? ", TOO HOT" : "", s.two & kLowSupply ? ", SUPPLY TOO LOW" : "", s.two & 0x0e ? ", at a current limit" : "");
}

// What stands behind a "no": the register that did not do as told, or what the block says of itself.
void tellWhy(Why why, uint8_t failed, uint8_t got)
{
    if (why == Why::Changed || why == Why::NotTaken) BT_LOG("register %02x says %02x (last error %d)", failed, got, gBus.last);
    if (why == Why::NoAnswer) BT_LOG("last error %d, %u in all", gBus.last, gBus.errors);
    if (why == Why::Hot || why == Why::LowSupply || why == Why::Short) tellStatus("at that moment");
}

void off(Why why)
{
    if (!gTorch.lit()) return;
    const uint8_t failed = gTorch.failed, got = gTorch.got;
    if (why == Why::Short) gShorted = true;
    const bool done = gTorch.dark();
    gShows = 0;
    gOwedTries = 0;
    BT_LOG("off after %llu s: %s%s", nowS() - gSince, text(why), done ? "; every register is back" : "");
    tellWhy(why, failed, got);
    if (!done) BT_LOG("NOT ALL OF IT IS BACK, THE LED MAY STILL BE ON: register %02x says %02x. Trying again", gTorch.failed, gTorch.got);
}

int set(uint32_t level)
{
    if (!level) {
        off(Why::Asked);
        return gTorch.owed() ? EIO : 0;
    }
    if (gClosing || gAsleep || !panelLit()) return EAGAIN;
    if (gShorted) {
        BT_LOG("%s refused: an output was shorted; not before the next start", kName[level]);
        return EIO;
    }
    const bool lit = gTorch.lit();
    const Why why = lit ? gTorch.change(kSteps[level]) : gTorch.light(kFitted, kSteps[level]);
    if (why != Why::None) {
        if (lit) {
            off(why);
            return EIO;
        }
        if (why == Why::Short) gShorted = true;
        BT_LOG("%s refused: %s", kName[level], text(why));
        tellWhy(why, gTorch.failed, gTorch.got);
        if (gTorch.owed()) IOLockWakeup(gLock, &gShows, true);
        return why == Why::Taken ? EBUSY : EIO;
    }
    gShows = level;
    gUntil = nowS() + kLongestS;
    gDeaf = 0;
    if (!lit) {
        gSince = nowS();
        ++gTimes;
    }
    BT_LOG("%s, %u mA at outputs 1 and 4 together (time %u)", kName[level], milliamps(level), gTimes);
    if (!lit) tellStatus("lit");
    IOLockWakeup(gLock, &gShows, true);
    return 0;
}

int torchSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    // Root, and the user whose desktop is on the screen (from any of that user's programs, one started over the network too).
    if (request->newptr && IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess &&
        IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeConsoleUser) != kIOReturnSuccess)
        return EPERM;
    int changed = 0;
    IOLockLock(gLock);
    uint32_t wanted = gShows;
    IOLockUnlock(gLock);
    int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
    if (error || !changed) return error;
    if (wanted > kHighest) return EINVAL;
    IOLockLock(gLock);
    error = set(wanted);
    IOLockUnlock(gLock);
    return error;
}

// On the thread of power management, which waits: the LED is off when this returns, or the log says why not.
IOReturn powerMessage(void *, void *, UInt32 message, IOService *, void *, vm_size_t)
{
    const bool leaving = message == kIOMessageSystemWillPowerOff || message == kIOMessageSystemWillRestart || message == kIOMessageSystemPagingOff;
    if (!leaving && message != kIOMessageSystemWillSleep && message != kIOMessageSystemWillNotSleep && message != kIOMessageSystemHasPoweredOn)
        return kIOReturnSuccess;
    IOLockLock(gLock);
    if (leaving) gClosing = true;
    else gAsleep = message == kIOMessageSystemWillSleep;
    if (leaving || gAsleep) {
        off(leaving ? Why::Leaving : Why::Sleep);
        if (gTorch.owed()) (void)gTorch.dark();
    }
    IOLockWakeup(gLock, &gShows, true);
    IOLockUnlock(gLock);
    return kIOReturnSuccess;
}

void watch()
{
    if (nowS() >= gUntil) return off(Why::TimeUp);
    if (!panelLit()) return off(Why::Dark);
    const Why why = gTorch.look();
    if (why == Why::NoAnswer && ++gDeaf < kDeafLooks) return;
    if (why != Why::None) return off(why);
    gDeaf = 0;
    if (gTorch.status.same(gTold) || gStatusLines >= kStatusLines) return;
    ++gStatusLines;
    tellStatus("changed while lit");
}

void repay()
{
    ++gOwedTries;
    if (gTorch.dark()) BT_LOG("off for certain and every register back, at try %u", gOwedTries);
    else if (gOwedTries == 1 || gOwedTries % 60 == 0) BT_LOG("STILL NOT OFF FOR CERTAIN after %u tries: register %02x says %02x, last error %d", gOwedTries, gTorch.failed, gTorch.got, gBus.last);
}

[[noreturn]] void serve()
{
    IOLockLock(gLock);
    for (;;) {
        if (gTorch.lit() || gTorch.owed()) {
            uint64_t until = 0;
            clock_interval_to_deadline(gTorch.lit() ? kLookMs : gOwedTries < 60 ? 1000 : 10000, 1000000, &until);
            (void)IOLockSleepDeadline(gLock, &gShows, until, THREAD_UNINT);
        } else {
            (void)IOLockSleep(gLock, &gShows, THREAD_UNINT);
        }
        if (gTorch.lit()) watch();
        else if (gTorch.owed()) repay();
    }
}

// What the block is and says, in three lines. False: it is not the one this driver knows.
bool look()
{
    uint8_t type = 0, subtype = 0, revision = 0;
    if (!gBus.read(Type, &type) || !gBus.read(Subtype, &subtype) || !gBus.read(Revision, &revision)) {
        BT_LOG("the block cannot be read (%d)", gBus.last);
        return false;
    }
    const bool known = type == kType && subtype == kSubtype;
    BT_LOG("PMIC block %03x: type %02x.%02x revision %u: %s", kPeripheral, type, subtype, revision, known ? "a flash LED block with four outputs" : "NOT THE EXPECTED 18.07");
    if (!known) return false;
    if (gTorch.readStatus()) tellStatus("at the start");
    uint8_t v[kFieldCount] = {}, warm[2] = {};
    for (unsigned i = 0; i < kFieldCount; ++i)
        if (!gBus.read(kFields[i].reg, &v[i])) return false;
    (void)gBus.read(Threshold1, &warm[0]), (void)gBus.read(Threshold2, &warm[1]);
    BT_LOG("outputs %02x, block %02x, timers %02x %02x %02x %02x, strobes %02x %02x %02x %02x, currents %02x %02x %02x %02x, limit %02x, steps %02x, warnings at %02x %02x",
           v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15], warm[0], warm[1]);
    return true;
}

void test()
{
    BT_LOG("test: outputs 1 to 4, each alone for a second at %u mA", kTestSteps * kStepUa / 1000);
    for (unsigned n = 0; n < kOutputs; ++n) {
        IOLockLock(gLock);
        Why why = gClosing || gAsleep ? Why::Leaving : gTorch.light(uint8_t(1u << n), kTestSteps);
        gSince = nowS();
        IOLockUnlock(gLock);
        if (why == Why::None) IOSleep(kTestMs);
        IOLockLock(gLock);
        if (why == Why::None && gTorch.lit()) why = gTorch.look();
        const Status s = gTorch.status;
        BT_LOG("test: output %u: status %02x %02x %02x, live %02x: %s", n + 1, s.one, s.two, s.three, s.live,
               s.shorted() & 1u << n ? "SHORTED" : why != Why::None ? text(why) : s.open() & 1u << n ? "open, no LED here" : "an LED is here");
        const bool out = gTorch.dark();
        IOLockUnlock(gLock);
        if (!out) {
            BT_LOG("test: NOT OFF FOR CERTAIN, the rest is left out");
            return;
        }
        IOSleep(500);
    }
}

void work()
{
    bool ours = false;
    if (!gBus.find(&ours) || !look()) return;
    if (!ours) BT_LOG("the block belongs to somebody else: only looked at, no switch");
    if (gLevel < 2 || !ours) return;
    if (!gBus.openOwn()) return;
    IONotifier *notifier = IOService::getPMRootDomain() ? registerPrioritySleepWakeInterest(powerMessage, nullptr) : nullptr;
    if (!notifier) {
        BT_LOG("would not be told of sleep and restart: no switch");
        return;
    }
    uint8_t on = 0;
    IOLockLock(gLock);
    const bool clean = gTorch.leftover(&on);
    IOLockUnlock(gLock);
    if (on || !clean) BT_LOG("outputs %x were on from before this start: %s", on, clean ? "switched off" : "THEY DO NOT GO OFF OR CANNOT BE READ, no switch");
    if (!clean) return;
    uint32_t wish = 0;
    if (PE_parse_boot_argn("baldur-torch-test", &wish, sizeof wish) && wish) test();
    gOid.oid_parent = &sysctl__debug_children;
    gOid.oid_number = OID_AUTO;
    gOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;         // torchSysctl decides who may
    gOid.oid_name = "baldur_torch";
    gOid.oid_handler = torchSysctl;
    gOid.oid_fmt = "IU";
    gOid.oid_descr = "BaldurTorch: 0 off, 1 low, 2 middle, 3 high";
    gOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gOid);
    BT_LOG("ready: debug.baldur_torch 0 to %u: %u, %u, %u mA of %u, off by itself after %llu s", kHighest, milliamps(1), milliamps(2), milliamps(3), kLimitUa / 1000, kLongestS);
    serve();
}

void run(void *, wait_result_t)
{
    work();
    (void)thread_terminate(current_thread());
}

}  // namespace

void baldur_torch_start(void)
{
    if (!PE_parse_boot_argn("baldur-torch", &gLevel, sizeof gLevel) || !gLevel) return;
    BT_LOG("level %u", gLevel);
    gLock = IOLockAlloc();
    thread_t thread = nullptr;
    if (gLock && kernel_thread_start(run, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else BT_LOG("no thread");
}
