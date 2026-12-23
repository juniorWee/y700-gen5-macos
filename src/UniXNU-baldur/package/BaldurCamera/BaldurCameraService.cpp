// SPDX-License-Identifier: BSD-2-Clause-Patent
// The service the camera extension opens (extension/BaldurCameraExtension.m, interface in BaldurCameraAbi.h). A connection can start one
// camera, wait for frames and see the frame buffers, read only. When it goes away, whatever the reason, its camera goes off.
// The privacy question ("... would like to access the camera") is macOS's own and is asked before a program gets the extension's pictures.
// Here only a program with the entitlement kBaldurCameraEntitlement comes in, so that no other can go around that question.
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include "BaldurCameraService.h"

extern "C" int proc_selfpid(void);
extern "C" void proc_selfname(char *name, int bytes);

class BaldurCamera : public IOService {
    OSDeclareDefaultStructors(BaldurCamera)
};
OSDefineMetaClassAndStructors(BaldurCamera, IOService)

class BaldurCameraUserClient : public IOUserClient {
    OSDeclareDefaultStructors(BaldurCameraUserClient)

    static IOReturn begin(OSObject *target, void *, IOExternalMethodArguments *a)
    {
        if (static_cast<IOService *>(target)->isInactive()) return kIOReturnNotOpen;
        return a->scalarInput[0] < kBaldurCameraCount ? baldur_camera_begin(target, uint32_t(a->scalarInput[0])) : kIOReturnBadArgument;
    }
    static IOReturn end(OSObject *target, void *, IOExternalMethodArguments *) {return baldur_camera_end(target);}
    static IOReturn next(OSObject *target, void *, IOExternalMethodArguments *a)
    {
        const uint64_t ms = a->scalarInput[1];
        return baldur_camera_next(target, uint32_t(a->scalarInput[0]), ms > 2000 ? 2000 : uint32_t(ms), static_cast<BaldurCameraFrame *>(a->structureOutput));
    }
    static IOReturn info(OSObject *, void *, IOExternalMethodArguments *a)
    {
        baldur_camera_info(static_cast<BaldurCameraInfoReply *>(a->structureOutput));
        return kIOReturnSuccess;
    }

public:
    bool initWithTask(task_t task, void *security, UInt32 type) override
    {
        OSObject *right = IOUserClient::copyClientEntitlement(task, kBaldurCameraEntitlement);
        const bool allowed = right == kOSBooleanTrue;
        if (right) right->release();
        if (!allowed) {
            char name[32] = {};
            proc_selfname(name, sizeof name);
            IOLog("BALDUR Camera: %s (%d) has no right to open the camera\n", name, proc_selfpid());
            return false;
        }
        return IOUserClient::initWithTask(task, security, type);
    }
    bool start(IOService *provider) override {return OSDynamicCast(BaldurCamera, provider) && IOUserClient::start(provider);}
    IOReturn clientClose() override
    {
        (void)baldur_camera_end(this);
        if (!isInactive()) terminate();
        return kIOReturnSuccess;
    }
    void stop(IOService *provider) override
    {
        (void)baldur_camera_end(this);
        IOUserClient::stop(provider);
    }
    void free() override
    {
        (void)baldur_camera_end(this);
        IOUserClient::free();
    }
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override
    {
        if (type) return kIOReturnBadArgument;
        IOMemoryDescriptor *frames = baldur_camera_frames();        // the caller takes over the reference
        if (!frames) return kIOReturnNotReady;
        *options = kIOMapReadOnly;
        *memory = frames;
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
    {
        static const IOExternalMethodDispatch methods[kBaldurCameraMethods] = {
            {begin, 1, 0, 0, 0}, {end, 0, 0, 0, 0}, {next, 2, 0, 0, sizeof(BaldurCameraFrame)}, {info, 0, 0, 0, sizeof(BaldurCameraInfoReply)},
        };
        if (selector >= kBaldurCameraMethods) return kIOReturnBadArgument;
        return IOUserClient::externalMethod(selector, args, const_cast<IOExternalMethodDispatch *>(&methods[selector]), this, nullptr);
    }
};
OSDefineMetaClassAndStructors(BaldurCameraUserClient, IOUserClient)

extern "C" bool baldur_camera_service_start(void)
{
    BaldurCamera *camera = OSTypeAlloc(BaldurCamera);
    IOService *platform = IOService::getPlatform();
    if (!camera) return false;
    bool ok = camera->init() && camera->attach(platform);
    if (ok && !camera->start(platform)) {
        camera->detach(platform);
        ok = false;
    }
    if (ok) {
        camera->setProperty("IOUserClientClass", "BaldurCameraUserClient");
        camera->setProperty("BaldurCameraAbi", kBaldurCameraAbi, 32);
        // The camera extension is sandboxed against unknown user clients; the kernel lets this process open the service (first 16 characters).
        camera->setProperty("NativeSandboxGrantProcess", "BaldurCameraExtension");
        camera->registerService();
    }
    camera->release();
    return ok;
}
