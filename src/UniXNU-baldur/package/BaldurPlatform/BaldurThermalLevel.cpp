// SPDX-License-Identifier: BSD-2-Clause-Patent
// The thermal pressure macOS shows and acts on, from the hottest CPU sensor (BaldurPower/BaldurCpuFreq.cpp) and the battery's
// temperature (BaldurBattery.cpp). It only reports: the clocks are the CPU driver's own business.
//   1. AppleSMCSensorDispatcher with the key 'mTPL' (0 nominal, 1 moderate, 2 heavy, 3 trapping): thermalmonitord turns it into
//      com.apple.system.thermalpressurelevel. Only clients with Apple's entitlement get in. Boot argument icethermal=0: off.
//   2. The power domain's Thermal_Level_Warning, 0, 5 or 10 (never 100 or 110, which put a Mac to sleep). icethermal_iopm=0: off.
//   3. The other way round: Low Power Mode (System Settings, Battery; Control Center) sets iceland_pm_lpm, which the CPU's and the GPU's
//      clock policies read. icepm_lpm=0: off.
// From iceland's package/power/IcelandThermalLevel.cpp. Left out: the GPU's sensor, whose reader is not in our drivers. Trips: iceland's (the same chip; 41, 45 and 51 C for the battery).
//
// The classes have Apple's names, so this file's constructors run late and only when no class of these names exists.
#include "BaldurPlatform.h"
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>

extern "C" {
void baldur_platform_thermal_classes(void) __asm__("__GLOBAL__sub_I_BaldurThermalLevel.cpp");
int32_t iceland_soc_max_temp_deci(void);   // BaldurCpuFreq.cpp: the hottest CPU sensor, -1000 before its first reading
extern volatile uint32_t iceland_pm_lpm;   // read by BaldurCpuFreq.cpp and adreno840/IcelandGpuPower.cpp
volatile uint32_t iceland_pm_lpm;
}

namespace {

constexpr unsigned kSlots = 15, kArrayBytes = 4 * kSlots, kWriteBytes = 88, kSelectors = 4;
constexpr uint32_t kKey = 0x6d54504c;   // 'mTPL'
const char kEntitlement[] = "com.apple.private.smcsensor.user-access";
const char *const kLevelName[] = {"nominal", "moderate", "heavy", "trapping"};

struct Trips {int32_t at[3], back;};    // tenths of a degree; a level is left again only this much below
constexpr Trips kDie = {{900, 1050, 1120}, 50}, kCell = {{410, 450, 510}, 10};

IOLock *gLock;
uint32_t gDie, gCell, gPressure, gChanges, gOpens, gRefused;
uint64_t gLookedMs;

uint32_t judge(int32_t deci, const Trips &trips, uint32_t before)
{
    uint32_t level = 0;
    if (deci > -1000 && deci < 1500)
        while (level < 3 && deci >= trips.at[level] - (before > level ? trips.back : 0)) ++level;
    return level;
}

uint32_t pressure()
{
    IOLockLock(gLock);
    const uint64_t now = baldur_platform_ms();
    if (!gLookedMs || now - gLookedMs >= 500) {
        gLookedMs = now;
        int32_t die = iceland_soc_max_temp_deci();
        const int32_t cell = baldur_platform_battery_temp_deci();
        if (die <= 0) die = -1000;       // no sensor read yet, or the GPU archive's stand-in
        gDie = judge(die, kDie, gDie);
        gCell = judge(cell, kCell, gCell);
        const uint32_t level = gDie > gCell ? gDie : gCell;
        if (level != gPressure && ++gChanges <= 50)
            BP_LOG("thermal: %s (CPU %d, battery %d tenths of a degree)", kLevelName[level], die, cell);
        gPressure = level;
    }
    const uint32_t level = gPressure;
    IOLockUnlock(gLock);
    return level;
}

void warnThread(void *, wait_result_t)
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    const OSSymbol *warning = OSSymbol::withCString(kIOPMThermalLevelWarningKey), *limits = OSSymbol::withCString(kIOPMCPUPowerLimitsKey);
    if (OSDictionary *full = root && limits ? OSDictionary::withCapacity(2) : nullptr) {   // "pmset -g therm" wants these once
        OSNumber *all = OSNumber::withNumber(100ull, 32);
        if (all && full->setObject(kIOPMCPUPowerLimitProcessorSpeedKey, all) && full->setObject(kIOPMCPUPowerLimitSchedulerTimeKey, all))
            (void)root->systemPowerEventOccurred(limits, full);
        OSSafeReleaseNULL(all);
        full->release();
    }
    uint32_t told = ~0u;
    while (root && warning) {
        const uint32_t level = pressure(), value = level >= 2 ? 10 : level ? 5 : 0;
        if (value != told && root->systemPowerEventOccurred(warning, value) == kIOReturnSuccess) told = value;
        IOSleep(5000);
    }
    (void)thread_terminate(current_thread());
}

IOReturn lowPowerChanged(OSObject *, const OSSymbol *, OSObject *value, uintptr_t)
{
    const OSNumber *number = OSDynamicCast(OSNumber, value);
    const uint32_t on = value == kOSBooleanTrue || (number && number->unsigned32BitValue());
    if (__atomic_exchange_n(&iceland_pm_lpm, on, __ATOMIC_ACQ_REL) != on) BP_LOG("low power mode %s", on ? "on" : "off");
    return kIOReturnSuccess;
}

// powerd hands the switch to whoever registered for this setting; nobody else does on this board.
bool followLowPowerMode()
{
    static OSObject *handle;
    uint32_t wanted = 1;
    (void)PE_parse_boot_argn("icepm_lpm", &wanted, sizeof wanted);
    IOPMrootDomain *root = IOService::getPMRootDomain();
    const OSSymbol *name = wanted && root ? OSSymbol::withCString("LowPowerMode") : nullptr;
    if (!name) return false;
    const OSSymbol *settings[] = {name, nullptr};
    const bool done = root->registerPMSettingController(settings, lowPowerChanged, nullptr, 0, &handle) == kIOReturnSuccess && handle;
    if (OSObject *now = done ? root->copyPMSetting(const_cast<OSSymbol *>(name)) : nullptr) {
        (void)lowPowerChanged(nullptr, name, now, 0);
        now->release();
    }
    name->release();
    return done;
}

}  // namespace

class AppleSMCSensorDispatcher : public IOService {
    OSDeclareDefaultStructors(AppleSMCSensorDispatcher)
};
OSDefineMetaClassAndStructors(AppleSMCSensorDispatcher, IOService)

class AppleSMCSensorDispatcherUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleSMCSensorDispatcherUserClient)

    static IOReturn count(OSObject *, void *, IOExternalMethodArguments *args)
    {
        args->scalarOutput[0] = 1;
        return kIOReturnSuccess;
    }
    static IOReturn list(IOExternalMethodArguments *args, uint32_t first)
    {
        if (!args->structureOutput) return kIOReturnBadArgument;
        uint32_t values[kSlots] = {first};
        memcpy(args->structureOutput, values, sizeof values);
        return kIOReturnSuccess;
    }
    static IOReturn keys(OSObject *, void *, IOExternalMethodArguments *args) { return list(args, kKey); }
    static IOReturn values(OSObject *, void *, IOExternalMethodArguments *args) { return list(args, pressure()); }
    static IOReturn write(OSObject *, void *, IOExternalMethodArguments *args)   // accepted and ignored, as upstream
    {
        const uint8_t *in = static_cast<const uint8_t *>(args->structureInput);
        return in && in[0] <= 5 ? kIOReturnSuccess : kIOReturnBadArgument;
    }

public:
    bool initWithTask(task_t task, void *security, UInt32 type) override
    {
        OSObject *entitlement = copyClientEntitlement(task, kEntitlement);
        const bool entitled = entitlement == kOSBooleanTrue;
        OSSafeReleaseNULL(entitlement);
        if (entitled) return IOUserClient::initWithTask(task, security, type);
        if (OSIncrementAtomic(&gRefused) < 5) BP_LOG("thermal: a client without the entitlement was refused");
        return false;
    }
    bool start(IOService *provider) override
    {
        if (!OSDynamicCast(AppleSMCSensorDispatcher, provider) || !IOUserClient::start(provider)) return false;
        setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
        if (OSIncrementAtomic(&gOpens) < 3) BP_LOG("thermal: client opened, %s", kLevelName[pressure()]);
        return true;
    }
    IOReturn clientClose() override
    {
        (void)terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
    {
        static const IOExternalMethodDispatch methods[kSelectors] = {
            {&AppleSMCSensorDispatcherUserClient::count, 0, 0, 1, 0},
            {&AppleSMCSensorDispatcherUserClient::keys, 0, 0, 0, kArrayBytes},
            {&AppleSMCSensorDispatcherUserClient::values, 0, 0, 0, kArrayBytes},
            {&AppleSMCSensorDispatcherUserClient::write, 0, kWriteBytes, 0, 0},
        };
        if (selector >= kSelectors) return kIOReturnUnsupported;
        return IOUserClient::externalMethod(selector, args, const_cast<IOExternalMethodDispatch *>(&methods[selector]), this, nullptr);
    }
};
OSDefineMetaClassAndStructors(AppleSMCSensorDispatcherUserClient, IOUserClient)

void baldur_platform_thermal(uint32_t level)
{
    uint32_t sensor = 1, warnings = 1;
    (void)PE_parse_boot_argn("icethermal", &sensor, sizeof sensor);
    (void)PE_parse_boot_argn("icethermal_iopm", &warnings, sizeof warnings);
    if (level < 2) {
        BP_LOG("thermal: level 1, CPU %d, battery %d tenths of a degree, nothing published", iceland_soc_max_temp_deci(),
               baldur_platform_battery_temp_deci());
        return;
    }
    gLock = IOLockAlloc();
    IOService *platform = IOService::getPlatform();
    if (!gLock || !platform) return;
    const char *done = "off";
    if (sensor) {
        const char *const names[] = {"AppleSMCSensorDispatcher", "AppleSMCSensorDispatcherUserClient"};
        AppleSMCSensorDispatcher *service =
            baldur_platform_late_classes(names, 2, baldur_platform_thermal_classes) ? OSTypeAlloc(AppleSMCSensorDispatcher) : nullptr;
        done = "NOT published";
        if (service && service->init() && service->setProperty("IOUserClientClass", "AppleSMCSensorDispatcherUserClient") &&
            service->attach(platform)) {
            if (service->start(platform)) {
                service->registerService();
                done = "published";
            } else {
                service->detach(platform);
            }
        }
        OSSafeReleaseNULL(service);
    }
    const bool warning = warnings && baldur_platform_thread(warnThread, "baldur-thermal");
    const bool saving = followLowPowerMode();
    BP_LOG("thermal: %s now, sensor service %s, warnings %s, Low Power Mode %s", kLevelName[pressure()], done, warning ? "on" : "off",
           saving ? "followed" : "not followed");
}
