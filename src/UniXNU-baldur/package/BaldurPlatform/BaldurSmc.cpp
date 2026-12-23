// SPDX-License-Identifier: BSD-2-Clause-Patent
// A service of class AppleSMC with nothing but the charge limit, so that System Settings, Battery, "Charge Limit" works: powerd writes the key
// CHLS (SmcKeys.h), BaldurBattery.cpp hands the limit to the charger firmware. Only with baldur-charge=2.
// From yzddmr6/onepluspad-2pro-macos f28ed30f854d, drivers/soc/power/AppleSMCBridge.cpp (Copyright (c) 2026 yzddMr6 and contributors): who may open
// it is unchanged (a platform binary with both of Apple's entitlements, as on a Mac).
//
// The classes have Apple's names, so this file's constructors run late and only when no class of these names exists.
#include "BaldurPlatform.h"
#include "SmcKeys.h"
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOUserClient.h>
#include <kern/task.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>

extern "C" void baldur_platform_smc_classes(void) __asm__("__GLOBAL__sub_I_BaldurSmc.cpp");

namespace {

SInt32 gOpens, gRefused;

bool entitled(task_t task, const char *name)
{
    OSObject *value = IOUserClient::copyClientEntitlement(task, name);
    const bool yes = value == kOSBooleanTrue;
    OSSafeReleaseNULL(value);
    return yes;
}

}  // namespace

class AppleSMC : public IOService {
    OSDeclareDefaultStructors(AppleSMC)
};
OSDefineMetaClassAndStructors(AppleSMC, IOService)

class AppleSMCClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleSMCClient)

public:
    bool initWithTask(task_t task, void *security, UInt32 type) override
    {
        if (type <= 1 && task && entitled(task, "com.apple.private.iokit.soc-limit") &&
            entitled(task, "com.apple.private.applesmc.user-access") && task_get_platform_binary(task))
            return IOUserClient::initWithTask(task, security, type);
        if (OSIncrementAtomic(&gRefused) < 5) BP_LOG("smc: a client of type %u was refused", unsigned(type));
        return false;
    }
    bool start(IOService *provider) override
    {
        if (!OSDynamicCast(AppleSMC, provider) || !IOUserClient::start(provider)) return false;
        setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
        if (OSIncrementAtomic(&gOpens) < 3) BP_LOG("smc: client opened");
        return true;
    }
    IOReturn clientClose() override
    {
        (void)terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
    {
        if (!args || args->scalarInputCount || args->scalarOutputCount || args->structureInputDescriptor || args->structureOutputDescriptor)
            return kIOReturnBadArgument;
        if (selector < 2) return args->structureInputSize || args->structureOutputSize ? kIOReturnBadArgument : kIOReturnSuccess;
        if (selector > 2) return kIOReturnUnsupported;
        uint8_t limit = 0, policy = 0, asked[2] = {};
        baldur_charge_asked(&limit, &policy);
        if (args->structureInput && args->structureInputSize >= baldur_smc::kBytes)
            memcpy(asked, static_cast<const uint8_t *>(args->structureInput) + __builtin_offsetof(baldur_smc::Data, bytes), sizeof asked);
        switch (baldur_smc::call(args->structureInput, args->structureInputSize, args->structureOutput, args->structureOutputSize, limit, policy)) {
        case baldur_smc::Answer::Store:
            return baldur_charge_ask(asked[0], asked[1], "macOS") ? kIOReturnSuccess : kIOReturnBadArgument;
        case baldur_smc::Answer::Done: return kIOReturnSuccess;
        case baldur_smc::Answer::Unsupported: return kIOReturnUnsupported;
        default: return kIOReturnBadArgument;
        }
    }
};
OSDefineMetaClassAndStructors(AppleSMCClient, IOUserClient)

bool baldur_platform_smc_publish(void)
{
    const char *const names[] = {"AppleSMC", "AppleSMCClient"};
    IOService *platform = IOService::getPlatform();
    AppleSMC *service = platform && baldur_platform_late_classes(names, 2, baldur_platform_smc_classes) ? OSTypeAlloc(AppleSMC) : nullptr;
    bool done = false;
    if (service && service->init() && service->setProperty("IOUserClientClass", "AppleSMCClient") && service->attach(platform)) {
        if (service->start(platform)) {
            service->registerService();
            done = true;
        } else {
            service->detach(platform);
        }
    }
    OSSafeReleaseNULL(service);
    return done;
}
