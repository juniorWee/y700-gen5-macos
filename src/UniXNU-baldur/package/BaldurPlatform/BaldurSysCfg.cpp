// SPDX-License-Identifier: BSD-2-Clause-Patent
// AppleDiagnosticDataAccessReadOnly, the service MobileGestalt asks for the "SysCfg" (a Mac's factory data): without it every sandboxed
// process that uses MobileGestalt waits 5 s for it, Safari's web pages among them. This tablet has no such data: the service carries
// what the device tree gives (/chosen syscfg-v2-data) or 24 bytes 0xff, which means "nothing recorded". It has no user client and no
// way to any flash. From iceland's package/power/IcelandSysCfg.cpp; its boot argument icesyscfg=0 still switches it off.
//
// The class has Apple's name, so this file's constructor runs late and only when no class of that name exists.
#include "BaldurPlatform.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>

extern "C" void baldur_platform_syscfg_classes(void) __asm__("__GLOBAL__sub_I_BaldurSysCfg.cpp");

class AppleDiagnosticDataAccessReadOnly : public IOService {
    OSDeclareDefaultStructors(AppleDiagnosticDataAccessReadOnly)
};
OSDefineMetaClassAndStructors(AppleDiagnosticDataAccessReadOnly, IOService)

void baldur_platform_syscfg(uint32_t level)
{
    uint32_t wanted = 1;
    (void)PE_parse_boot_argn("icesyscfg", &wanted, sizeof wanted);
    if (!wanted) return;

    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    IOService *provider = OSDynamicCast(IOService, chosen);
    if (!provider) provider = IOService::getPlatform();
    OSObject *found = chosen ? chosen->copyProperty("syscfg-v2-data") : nullptr;
    OSData *data = OSDynamicCast(OSData, found);
    if (data) {
        data->retain();
    } else {
        uint8_t nothing[24];
        memset(nothing, 0xff, sizeof nothing);
        data = OSData::withBytes(nothing, sizeof nothing);
    }
    const char *const source = OSDynamicCast(OSData, found) ? "from the device tree" : "0xff, nothing recorded";
    OSSafeReleaseNULL(found);

    const char *const names[] = {"AppleDiagnosticDataAccessReadOnly"};
    AppleDiagnosticDataAccessReadOnly *service = nullptr;
    const char *done = "level 1, not published";
    if (level >= 2) {
        done = "NOT published";
        if (provider && data && baldur_platform_late_classes(names, 1, baldur_platform_syscfg_classes))
            service = OSTypeAlloc(AppleDiagnosticDataAccessReadOnly);
        if (service && service->init() && service->setProperty("AppleDiagnosticDataSysCfg", data) && service->attach(provider)) {
            if (service->start(provider)) {
                service->registerService();
                done = "published";
            } else {
                service->detach(provider);
            }
        }
    }
    BP_LOG("syscfg: %u bytes (%s) on %s, %s", data ? data->getLength() : 0, source, provider ? provider->getName() : "nothing", done);
    OSSafeReleaseNULL(service);   // the registry keeps it
    OSSafeReleaseNULL(data);
    OSSafeReleaseNULL(chosen);
}
