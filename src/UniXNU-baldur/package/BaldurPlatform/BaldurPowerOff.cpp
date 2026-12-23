// SPDX-License-Identifier: BSD-2-Clause-Patent
// Restart and shut-down: what macOS does with "Restart" and "Shut Down" ends in PSCI SYSTEM_RESET (the tablet starts Android) and
// SYSTEM_OFF, after the flash has written its cache and the log is stored, and no step on the way there can hold the tablet for ever.
//
// XNU's own path stays: launchd ends the processes, reboot_kernel() writes and unmounts the file systems, IOPlatformExpert stops the
// devices and calls PE_halt_restart. package/BootReset.c installed that hook; this file puts itself in front of it (level 2):
//   - restart and power off: flash cache, memory card and log written (12 s at most), then PSCI. If PSCI answers instead of acting: the other reset,
//     then no more watchdog pings, so that the hypervisor resets the tablet within its 30 s.
//   - everything else, and everything while a panic is active, goes to BootReset.c unchanged: panic-hold=1 keeps a panic on the screen.
//   - a thread watches the stages. Each has a limit; past it the thread goes on by itself: processes that do not end -> reboot_kernel(),
//     file systems or devices that do not finish -> flash cache, log, PSCI. baldur-poweroff-wait=<s> sets the limit of the file system
//     stage, 0 switches all these limits off.
// Level 1 changes nothing: it only logs the stages and how long they took.
#include "BaldurPlatform.h"
#include <IOKit/IOMessage.h>
#include <IOKit/IONotifier.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/pwr_mgt/RootDomain.h>

extern "C" {
unsigned panic_active(void);
int get_system_inshutdown(void);
int get_system_inuserspacereboot(void);
int reboot_kernel(int howto, char *message);
int native_ufs_store_sync(void);         // 1: the flash confirmed that its cache is written
void boot_log_flush_now(void);           // BootLog.c: the log so far, to flash
void boot_reset_watchdog_stop(void);     // BootReset.c: no more pings, the hypervisor resets the tablet
}

extern "C" bool baldur_sd_shutdown(void);      // package/BaldurSd, or its stand-in

namespace {

constexpr uint32_t kPsciSystemOff = 0x84000008u, kPsciSystemReset = 0x84000009u;
constexpr int kHowtoRestart = 0, kHowtoHalt = 0x08;       // RB_AUTOBOOT, RB_HALT

enum Stage : uint32_t {Running, Processes, FileSystems, Devices, Final, Stages};
const char *const kStage[Stages] = {"running", "ending the processes", "writing the file systems", "stopping the devices", "last step"};
// launchd gives a job that will not end 20 s, twice at most (iceland cuts it off after 10 s); reboot_kernel() alone may take 10 + 26 + 30
// + 26 s in its own worst case; XNU panics 30 s after the device stage began.
constexpr uint32_t kProcessesMs = 60000, kFileSystemsMs = 120000, kDevicesMs = 10000, kFinalMs = 15000, kFlushMs = 12000;

uint32_t gLevel, gStage, gFlushed;
uint64_t gStageMs;
int32_t gHalt = -1;                       // 1 power off, 0 restart, -1 not known yet
int (*gPrevious)(unsigned int);

template <typename T> T get(const T &v) { return __atomic_load_n(&v, __ATOMIC_ACQUIRE); }
template <typename T> void set(T &v, T to) { __atomic_store_n(&v, to, __ATOMIC_RELEASE); }

const char *kind()
{
    const int32_t halt = get(gHalt);
    return halt == 1 ? "power off" : halt == 0 ? "restart" : "restart or power off";
}

// Stages only go up. The time is stored first: who sees the new stage never sees an old time.
void enter(uint32_t stage)
{
    uint32_t was = get(gStage);
    while (was < stage) {
        const uint64_t now = baldur_platform_ms(), took = now - get(gStageMs);
        set(gStageMs, now);
        if (!__atomic_compare_exchange_n(&gStage, &was, stage, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        if (was == Running) BP_LOG("%s begins: %s", kind(), kStage[stage]);
        else BP_LOG("%s: %s (%s took %llu ms)", kind(), kStage[stage], kStage[was], took);
        return;
    }
}

int32_t psci(uint32_t function)
{
    register uint64_t x0 __asm__("x0") = function;
    register uint64_t x1 __asm__("x1") = 0;
    register uint64_t x2 __asm__("x2") = 0;
    register uint64_t x3 __asm__("x3") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
                     "x13", "x14", "x15", "x16", "x17");
    return int32_t(x0);
}

// On a thread of its own, so that a flash that no longer answers cannot stop the restart.
void flushThread(void *, wait_result_t)
{
    const int written = native_ufs_store_sync();
    BP_LOG("flash cache %s", written == 1 ? "written" : "NOT confirmed as written");
    if (!baldur_sd_shutdown()) BP_LOG("the memory card did not finish in time");
    boot_log_flush_now();
    set(gFlushed, 1u);
    (void)thread_terminate(current_thread());
}

void flush()
{
    set(gFlushed, 0u);
    if (!baldur_platform_thread(flushThread, "baldur-flush")) return;
    for (uint32_t waited = 0; waited < kFlushMs && !get(gFlushed); waited += 10) IOSleep(10);
    if (!get(gFlushed)) BP_LOG("flash or log did not finish in %u ms", kFlushMs);
}

// Returns only if the firmware refused.
void transition(bool off)
{
    BP_LOG("PSCI %s now", off ? "SYSTEM_OFF" : "SYSTEM_RESET");
    flush();
    if (off) BP_LOG("PSCI SYSTEM_OFF came back with %d, resetting instead", psci(kPsciSystemOff));
    const int32_t rc = psci(kPsciSystemReset);
    boot_reset_watchdog_stop();
    BP_LOG("PSCI SYSTEM_RESET came back with %d: the watchdog is no longer served, the tablet resets within 30 s", rc);
    flush();
}

int haltRestart(unsigned int type)
{
    const bool off = type == kPEHaltCPU || type == kPEUPSDelayHaltCPU;
    if (panic_active() || (!off && type != kPERestartCPU)) return gPrevious ? gPrevious(type) : -1;
    set(gHalt, off ? 1 : 0);
    enter(Final);
    transition(off);
    return -1;
}

IOReturn powerMessage(void *, void *, UInt32 message, IOService *, void *, vm_size_t)
{
    if (message == kIOMessageSystemPagingOff) {
        enter(FileSystems);
    } else if (message == kIOMessageSystemWillPowerOff || message == kIOMessageSystemWillRestart) {
        set(gHalt, message == kIOMessageSystemWillPowerOff ? 1 : 0);
        enter(Devices);
    }
    return kIOReturnSuccess;
}

void rebootThread(void *, wait_result_t)
{
    char why[] = "baldur-platform";
    BP_LOG("reboot_kernel: %d", reboot_kernel(get(gHalt) == 1 ? kHowtoHalt : kHowtoRestart, why));
    (void)thread_terminate(current_thread());
}

// XNU waits up to 30 s for this count to be 0 before it unmounts: worth knowing before the first restart.
void reportBusy()
{
    IOService *platform = IOService::getPlatform();
    const uint32_t busy = platform ? platform->getBusyState() : 0;
    BP_LOG("devices still starting: %u%s", busy, busy ? "; a restart waits up to 30 s for them" : "");
    IORegistryIterator *all = busy ? IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively) : nullptr;
    if (!all) return;
    unsigned told = 0;
    while (IORegistryEntry *entry = told < 5 ? all->getNextObject() : nullptr) {
        IOService *service = OSDynamicCast(IOService, entry);
        if (!service || !service->getBusyState()) continue;
        bool below = false;
        if (OSIterator *clients = service->getClientIterator()) {
            while (OSObject *object = below ? nullptr : clients->getNextObject()) {
                IOService *client = OSDynamicCast(IOService, object);
                below = client && client->getBusyState();
            }
            clients->release();
        }
        if (below) continue;
        ++told;
        BP_LOG("still starting: %s (%s)", service->getName(), service->getMetaClass()->getClassName());
    }
    all->release();
}

void guardThread(void *, wait_result_t)
{
    uint32_t seconds = kFileSystemsMs / 1000;
    (void)PE_parse_boot_argn("baldur-poweroff-wait", &seconds, sizeof seconds);
    const bool act = gLevel >= 2 && seconds;
    if (!seconds || seconds > 3600) seconds = kFileSystemsMs / 1000;
    const uint32_t limit[Stages] = {0, kProcessesMs, seconds * 1000, kDevicesMs, kFinalMs};
    const uint64_t began = baldur_platform_ms();
    bool busyTold = false, asked = false, lateTold = false;
    for (;;) {
        if (get_system_inshutdown()) enter(FileSystems);
        else if (IOPMRootDomainGetWillShutdown() && !get_system_inuserspacereboot()) enter(Processes);
        const uint32_t stage = get(gStage);
        if (stage == Running) {
            if (!busyTold && baldur_platform_ms() - began > 90000) {
                busyTold = true;
                reportBusy();
            }
            IOSleep(2000);
            continue;
        }
        IOSleep(500);
        if (get(gStage) != stage || baldur_platform_ms() - get(gStageMs) < limit[stage]) continue;
        if (!act) {
            if (!lateTold) BP_LOG("%s takes longer than %u s; only watching", kStage[stage], limit[stage] / 1000);
            lateTold = true;
            continue;
        }
        if (stage == Processes) {
            if (asked) continue;
            asked = true;
            BP_LOG("%s takes longer than %u s: restarting from the kernel", kStage[stage], limit[stage] / 1000);
            (void)baldur_platform_thread(rebootThread, "baldur-reboot");
            continue;
        }
        BP_LOG("%s takes longer than %u s: finishing the %s without it", kStage[stage], limit[stage] / 1000,
               get(gHalt) == 1 ? "power-off" : "restart");
        enter(Final);
        transition(get(gHalt) == 1);
        break;   // refused: nothing left to try, the watchdog resets the tablet
    }
    (void)thread_terminate(current_thread());
}

}  // namespace

// From reboot_kernel(), when the kernel has the optional patch 0114: the only early sign of which of the two it is.
extern "C" void baldur_platform_shutdown_begin(int halt)
{
    if (!gLevel) return;
    set(gHalt, halt ? 1 : 0);
    enter(FileSystems);
}

bool baldur_platform_leaving(void) { return get(gStage) >= FileSystems; }

void baldur_platform_poweroff(uint32_t level)
{
    gLevel = level;
    set(gStageMs, baldur_platform_ms());
    IONotifier *notifier = IOService::getPMRootDomain() ? registerPrioritySleepWakeInterest(powerMessage, nullptr) : nullptr;
    if (level >= 2) gPrevious = __atomic_exchange_n(&PE_halt_restart, haltRestart, __ATOMIC_ACQ_REL);
    BP_LOG("poweroff: level %u, handler %s, power messages %s", level,
           level < 2 ? "left as it was" : gPrevious ? "in front of BootReset's" : "installed (there was none)", notifier ? "on" : "OFF");
    (void)baldur_platform_thread(guardThread, "baldur-poweroff");
}
