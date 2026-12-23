// SPDX-License-Identifier: BSD-2-Clause-Patent
// The audio service the audio server's plug-in opens (hal/ShengAudioPlugIn.c, interface in ../ShengAudioAbi.h). The service maps the
// control page and the sample ring that BaldurAudio.cpp owns and passes start and stop requests to its thread; the samples themselves
// never pass through here. BaldurAudio.cpp registers this file's classes (the build takes the static initializer out of
// __mod_init_func) and starts the service.
//
// UniXNU-sheng's package/ShengAudioService.cpp without setHostClock: that wrote CoreAudio's clock constant into a page of the shared
// cache, for boards whose timer runs at 19.2 MHz; this kernel already counts at Apple's 24 MHz. The file keeps its name because the
// build and BaldurAudio.cpp find the initializer by it.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "ShengAudioAbi.h"
#include "ShengAudioClient.h"

extern "C" IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t type);   // retained; null when absent
extern "C" int sheng_audio_request(uint32_t selector);                     // 0 accepted
// [0] service state (1 published; negative: the step that failed), [1] opens, [2] closes, [3] requests, [4] refused requests,
// [5] memory maps
extern "C" {volatile int32_t native_audio_service[8];}
// [audio-clock] of the boot log: unused here, stays 0.
extern "C" {volatile uint64_t native_audio_clock[4];}

class ShengAudio : public IOService {
    OSDeclareDefaultStructors(ShengAudio)
    IOLock *requestLock = nullptr;
    ShengAudioUsers users = {};
public:
    void free() override {
        if (requestLock) IOLockFree(requestLock);
        IOService::free();
    }
    IOReturn request(ShengAudioClient &client, uint32_t selector) {
        IOLockLock(requestLock);
        const int result = sheng_audio_client_request(&users, &client, selector, sheng_audio_request);
        IOLockUnlock(requestLock);
        return result ? kIOReturnNotReady : kIOReturnSuccess;
    }
    void close(ShengAudioClient &client) {
        IOLockLock(requestLock);
        sheng_audio_client_close(&users, &client, sheng_audio_request);
        IOLockUnlock(requestLock);
    }
    bool startAudio() {
        requestLock = IOLockAlloc();
        if (!requestLock) return false;
        // The audio server runs drivers of /Library/Audio/Plug-Ins/HAL in its driver service helper, which is sandboxed against unknown
        // user clients; the kernel lets these processes open this service (names compared by their first 16 characters).
        setProperty("NativeSandboxGrantProcess", "coreaudiod,com.apple.audio.Core-Audio-Driver-Service.helper");
        setProperty("IOUserClientClass", "ShengAudioUserClient");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(ShengAudio, IOService)

class ShengAudioUserClient : public IOUserClient {
    OSDeclareDefaultStructors(ShengAudioUserClient)
    ShengAudio *audio = nullptr;
    ShengAudioClient client = {};
public:
    bool start(IOService *provider) override {
        audio = OSDynamicCast(ShengAudio, provider);
        if (!audio || !IOUserClient::start(provider)) {audio = nullptr; return false;}
        native_audio_service[1] = native_audio_service[1] + 1;
        return true;
    }
    IOReturn clientClose() override {
        // A diagnostic reader has no playback ownership. Release only this
        // connection's references; other active connections keep their stream.
        if (audio) audio->close(client);
        native_audio_service[2] = native_audio_service[2] + 1;
        terminate();
        return kIOReturnSuccess;
    }
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override {
        IOBufferMemoryDescriptor *m = sheng_audio_memory(type);
        if (!m) return kIOReturnBadArgument;
        *options = 0;
        *memory = m;   // the caller consumes the reference
        native_audio_service[5] = native_audio_service[5] + 1;
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch, OSObject *target,
                            void *reference) override {
        if (!args || !audio) return kIOReturnBadArgument;
        if (selector == ShengAudioSetHostClock) return kIOReturnUnsupported;
        const bool known = selector <= ShengAudioStopInput || selector == ShengAudioStartMonitor || selector == ShengAudioStopMonitor;
        if (!known || args->scalarInputCount || args->structureInputSize) return kIOReturnBadArgument;
        native_audio_service[3] = native_audio_service[3] + 1;
        const IOReturn result = audio->request(client, selector);
        if (result != kIOReturnSuccess) native_audio_service[4] = native_audio_service[4] + 1;
        return result;
    }
};
OSDefineMetaClassAndStructors(ShengAudioUserClient, IOUserClient)

// Called by BaldurAudio.cpp once this file's classes are registered.
extern "C" void sheng_audio_service_start(void) {
    ShengAudio *audio = OSTypeAlloc(ShengAudio);
    if (!audio || !audio->init() || !audio->attach(IOService::getPlatform())) {
        if (audio) audio->release();
        native_audio_service[0] = -1;
        return;
    }
    if (!audio->start(IOService::getPlatform()) || !audio->startAudio()) {
        native_audio_service[0] = -2;
        audio->detach(IOService::getPlatform());
        audio->release();
        return;
    }
    native_audio_service[0] = 1;
    audio->release();   // the platform's attachment keeps it
}
