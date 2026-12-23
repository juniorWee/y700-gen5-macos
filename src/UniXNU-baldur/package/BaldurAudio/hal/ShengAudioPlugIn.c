// SPDX-License-Identifier: BSD-2-Clause-Patent
// The built-in speakers as a device of macOS's audio server: one device with a stereo output stream. Samples move through a ring shared
// with the kernel service ShengAudio (package/ShengAudioAbi.h); the service feeds the audio DSP. Objects: the plug-in (1), the device (2),
// the output stream (3), the output volume (5) and the output mute (7).
//
// UniXNU-sheng's hal/ShengAudioPlugIn.c (sheng is a Xiaomi tablet; "i5xx" and "run32" are its test runs), reduced to what this tablet's
// macOS uses: no microphone stream in this device (4, 6: the microphones are a device of their own, Microphone.h, and so is a monitor on
// the USB-C connector, Monitor.h), no iOS code (setting CoreAudio's clock constant, watching VirtualAudio.plugin). New: sheng's service
// exists before the audio server starts; this tablet's comes when the speakers can play, up to minutes later or never. So the plug-in waits
// for it, and there is no device until then.
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <math.h>
#include <stddef.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <os/log.h>
#include "ShengAudioAbi.h"
#include "ShengAudioVolume.h"
#include "SpeakerEffect.h"

enum {kPlugIn = kAudioObjectPlugInObject, kDevice = 2, kOutStream = 3, kVolume = 5, kMute = 7};
enum {kShengAudioOutputMuted = 1u << 4};   // in ShengAudioControl::state
#define kPlugInBundleID "org.unixnu.sheng.audio"
#define kDeviceUID "ShengAudioDevice"
#define kModelUID "ShengAudioModel"
static const Float64 kRate = SHENG_AUDIO_RATE;
// The time stamp period must exceed the safety offset plus an IO cycle, or the audio server never runs IO (i543: 8192, no writes).
// Latched once in connectService() from gControl->zero_period_frames so GetZeroTimeStamp() never jumps period mid-stream.
static UInt32 gZeroPeriod = SHENG_AUDIO_RING_FRAMES;
// The time stamps start at the frame IO started on, as in Apple's sample driver, not on a grid from boot: the audio server took the first
// stamp, up to a period old, for the start, and wrote that much late (least write-ahead -734 frames with a 16384 period, i539; about
// -9700 with 65536, i540 to i542). Sample times stay those of the shared timeline. Playback is smooth this way (i544); i545 went back to
// the grid with a 32768 period and SimpleIIR, and both directions stuttered.
static uint64_t gZeroOrigin, gZeroSeed;

static AudioServerPlugInHostRef gHost;
static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint gRefs = 1;
static io_connect_t gConnect;
static ShengAudioControl *gControl;
static int16_t *gOut;
static UInt32 gIoUsers;
static _Atomic(Float32) gVolume = 1.0f;   // the volume control's scalar (slider position)
static _Atomic(UInt32) gMuted = 0;   // output mute control (0 = unmuted, 1 = muted)

static void syncMutedState(void) {
    if (!gControl) return;
    if (atomic_load_explicit(&gMuted, memory_order_acquire))
        __atomic_or_fetch(&gControl->state, kShengAudioOutputMuted, __ATOMIC_ACQ_REL);
    else
        __atomic_and_fetch(&gControl->state, ~kShengAudioOutputMuted, __ATOMIC_ACQ_REL);
}

static Float64 gHostTicksPerFrame;

// ---- Kernel service ------------------------------------------------------------------------------------------------------------
static int mapType(uint32_t type, void **out) {
    mach_vm_address_t address = 0;
    mach_vm_size_t size = 0;
    if (IOConnectMapMemory64(gConnect, type, mach_task_self(), &address, &size, kIOMapAnywhere) != kIOReturnSuccess) return -1;
    *out = (void *)(uintptr_t)address;
    return 0;
}
static void micExpect(void);
static void monitorExpect(void);
static int connectService(void) {
    if (gControl) {
        syncMutedState();
        return 0;
    }
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(SHENG_AUDIO_CLASS));
    if (!service) return -1;
    kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &gConnect);
    IOObjectRelease(service);
    if (kr != KERN_SUCCESS) {
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: the service does not open: %{public}#x", kr);
        return -1;
    }
    void *control = NULL, *out = NULL;
    if (mapType(ShengAudioMemoryControl, &control) || mapType(ShengAudioMemoryOutput, &out)) {
        IOServiceClose(gConnect); gConnect = 0; return -1;
    }
    ShengAudioControl *c = control;
    if (c->magic != SHENG_AUDIO_MAGIC || c->version != SHENG_AUDIO_VERSION) {IOServiceClose(gConnect); gConnect = 0; return -1;}
    gOut = out;
    gZeroPeriod = c->zero_period_frames ? c->zero_period_frames : SHENG_AUDIO_RING_FRAMES;
    gHostTicksPerFrame = (Float64)c->ticks_per_frame_q32 / 4294967296.0;
    ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)c + SHENG_AUDIO_DIAG_OFFSET);
    diag->loads += 1;
    diag->volume_milli = (UInt32)(gVolume * 1000.0f);
    __atomic_store_n(&gControl, c, __ATOMIC_RELEASE);   // last: from here on there is a device
    syncMutedState();
    micExpect();
    monitorExpect();
    return 0;
}
static Boolean haveDevice(void) {return __atomic_load_n(&gControl, __ATOMIC_ACQUIRE) != NULL;}
static kern_return_t call(uint32_t selector) {return gConnect ? IOConnectCallScalarMethod(gConnect, selector, NULL, 0, NULL, NULL) : KERN_FAILURE;}

// ---- Helpers ---------------------------------------------------------------------------------------------------------------------
static AudioStreamBasicDescription format(UInt32 channels) {
    AudioStreamBasicDescription f = {0};
    f.mSampleRate = kRate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket = 4 * channels; f.mFramesPerPacket = 1; f.mBytesPerFrame = 4 * channels;
    f.mChannelsPerFrame = channels; f.mBitsPerChannel = 32;
    return f;
}
#define REPLY(type, value) do { if (inDataSize < sizeof(type)) return kAudioHardwareBadPropertySizeError; *(type *)outData = (value); *outDataSize = sizeof(type); return 0; } while (0)
#define REPLY_STR(text) REPLY(CFStringRef, CFSTR(text))
static UInt32 periodFrames(void) {return gControl && gControl->period_frames ? gControl->period_frames : SHENG_AUDIO_PERIOD_FRAMES;}
// lead_frames is how far ahead of the play position the ring has to be written (the safety offset); the latency is only what comes after
// the play position: DSP, I2S, amplifier.
static UInt32 outputLatencyFrames(void) {return periodFrames();}
static UInt32 outputSafetyOffsetFrames(void) {return gControl && gControl->lead_frames ? gControl->lead_frames : 3 * periodFrames();}

#include "Microphone.h"
#include "Monitor.h"

// ---- IUnknown --------------------------------------------------------------------------------------------------------------------
static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out);
static ULONG AddRef(void *self) {(void)self; return atomic_fetch_add(&gRefs, 1) + 1;}
static ULONG Release(void *self) {(void)self; UInt32 r = atomic_load(&gRefs); if (r) r = atomic_fetch_sub(&gRefs, 1) - 1; return r;}

// The I/O thread runs this image's code and data every cycle. Under memory pressure a page of them that was paged out costs the
// cycle a page-in (the audio server counts it as an overload with "PageFaultsOnIOThread"), so the image's segments stay resident.
// A refused mlock (a sandbox or a limit) changes nothing.
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <sys/mman.h>
static void keepImageResident(void) {
    Dl_info info;
    if (!dladdr((const void *)&keepImageResident, &info) || !info.dli_fbase) return;
    const struct mach_header_64 *header = info.dli_fbase;
    if (header->magic != MH_MAGIC_64) return;
    intptr_t slide = 0;
    const struct load_command *command = (const struct load_command *)(header + 1);
    const struct load_command *first = command;
    for (uint32_t i = 0; i < header->ncmds; ++i, command = (const struct load_command *)((const uint8_t *)command + command->cmdsize)) {
        const struct segment_command_64 *segment = (const struct segment_command_64 *)command;
        if (command->cmd == LC_SEGMENT_64 && !strcmp(segment->segname, "__TEXT")) slide = (intptr_t)header - (intptr_t)segment->vmaddr;
    }
    command = first;
    for (uint32_t i = 0; i < header->ncmds; ++i, command = (const struct load_command *)((const uint8_t *)command + command->cmdsize)) {
        const struct segment_command_64 *segment = (const struct segment_command_64 *)command;
        if (command->cmd != LC_SEGMENT_64 || !segment->vmsize || !strcmp(segment->segname, "__LINKEDIT")) continue;
        (void)mlock((const void *)(uintptr_t)(segment->vmaddr + (uint64_t)slide), (size_t)segment->vmsize);
    }
}
// Empties the iterator, which also arms the notification again. True when this connected the plug-in to the service.
static Boolean takeService(io_iterator_t found) {
    io_service_t service;
    while ((service = IOIteratorNext(found))) IOObjectRelease(service);
    if (haveDevice()) return false;
    pthread_mutex_lock(&gLock);
    const int failed = connectService();
    pthread_mutex_unlock(&gLock);
    return !failed;
}
static void serviceCame(void *context, io_iterator_t found) {
    (void)context;
    if (!takeService(found)) return;
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: service came, device announced");
    const AudioObjectPropertyAddress changed[2] = {
        {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
        {kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
    gHost->PropertiesChanged(gHost, kPlugIn, 2, changed);
}
static OSStatus Initialize(AudioServerPlugInDriverRef d, AudioServerPlugInHostRef host) {
    keepImageResident();
    (void)d;
    gHost = host;
    io_iterator_t found = 0;
    IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
    if (port) IONotificationPortSetDispatchQueue(port, dispatch_queue_create("ShengAudio.service", DISPATCH_QUEUE_SERIAL));
    // Nothing is announced from here: the host asks for the devices when this returns.
    if (port && IOServiceAddMatchingNotification(port, kIOMatchedNotification, IOServiceMatching(SHENG_AUDIO_CLASS), serviceCame, NULL, &found) == KERN_SUCCESS)
        (void)takeService(found);
    else
        (void)connectService();
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: loaded, service %{public}s", haveDevice() ? "connected" : "not there yet");
    return 0;
}
static OSStatus CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo *c, AudioObjectID *o) {(void)d; (void)desc; (void)c; (void)o; return kAudioHardwareUnsupportedOperationError;}
static OSStatus DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID o) {(void)d; (void)o; return kAudioHardwareUnsupportedOperationError;}
static OSStatus AddDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) {(void)d; (void)o; (void)c; return 0;}
static OSStatus RemoveDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) {(void)d; (void)o; (void)c; return 0;}
static OSStatus PerformDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 a, void *i) {(void)d; (void)o; (void)a; (void)i; return 0;}
static OSStatus AbortDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 a, void *i) {(void)d; (void)o; (void)a; (void)i; return 0;}

// ---- Properties ------------------------------------------------------------------------------------------------------------------
static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a);
static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a,
                                    UInt32 qs, const void *q, UInt32 *size);
static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 inDataSize, UInt32 *outDataSize, void *outData);

static void trace(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 kind, OSStatus r) {
    if (!gControl) return;
    ShengAudioTrace *tr = (ShengAudioTrace *)((uint8_t *)gControl + SHENG_AUDIO_TRACE_OFFSET);
    const UInt32 info = (UInt32)o << 24 | (a->mScope >> 24) << 16 | kind | (r ? 2u : 0u);
    const UInt32 n = tr->count < SHENG_AUDIO_TRACE_SLOTS ? tr->count : SHENG_AUDIO_TRACE_SLOTS;
    for (UInt32 i = 0; i < n; ++i) if (tr->entry[i][0] == a->mSelector && tr->entry[i][1] == info) return;
    if (n < SHENG_AUDIO_TRACE_SLOTS) {tr->entry[n][0] = a->mSelector; tr->entry[n][1] = info; tr->count = n + 1;}
}

static OSStatus IsPropertySettable(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, Boolean *out) {
    (void)d; (void)pid;
    *out = micSettable(o, a->mSelector) || monitorSettable(o, a->mSelector) || (o == kVolume && (a->mSelector == kAudioLevelControlPropertyScalarValue || a->mSelector == kAudioLevelControlPropertyDecibelValue)) ||
           (o == kMute && a->mSelector == kAudioBooleanControlPropertyValue) ||
           (o == kOutStream && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat ||
                                a->mSelector == kAudioStreamPropertyIsActive)) ||
           (o == kDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate);
    return HasProperty(d, o, pid, a) ? 0 : kAudioHardwareUnknownPropertyError;
}

// Board-specific quiet range and the normalized stock speaker curve. Scalar zero mutes.
static const Float32 kMinDb = SHENG_VOLUME_MIN_DB;
static Float32 toDb(Float32 scalar) { return sheng_volume_to_db(scalar); }
static Float32 toScalar(Float32 db) { return sheng_volume_to_scalar(db); }
static Float32 gain(void) {
    if (atomic_load_explicit(&gMuted, memory_order_acquire)) return 0.0f;
    Float32 v = atomic_load(&gVolume);
    return v <= 0 ? 0 : powf(10.0f, toDb(v) / 20.0f);
}

static OSStatus setProperty(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 size, const void *data) {
    if (o != kPlugIn && !haveDevice()) return kAudioHardwareBadObjectError;
    if (o >= kMonitorDevice) return monitorSet(o, a, size, data);
    if (o >= kMicDevice) return micSet(o, a, size, data);
    if (o == kDevice && a->mSelector == SHENG_AUDIO_EFFECTS_PROPERTY) {
        if(size != sizeof(CFPropertyListRef) || !data) return kAudioHardwareBadPropertySizeError;
        CFPropertyListRef value=*(CFPropertyListRef const *)data;
        Float64 raw=-1;
        if(!value || CFGetTypeID(value)!=CFNumberGetTypeID() || !CFNumberGetValue((CFNumberRef)value,kCFNumberFloat64Type,&raw) || raw!=0)
            return kAudioHardwareIllegalOperationError;
        // Advertised read-only; direct legacy zero writes are harmless compatibility no-ops.
        // No storage, notifications or effect activation (including Dolby) is implied.
        return 0;
    }
    if (o == kVolume && size >= sizeof(Float32)) {
        Float32 v = *(const Float32 *)data;
        if (!isfinite(v)) return kAudioHardwareIllegalOperationError;
        if (a->mSelector == kAudioLevelControlPropertyDecibelValue) v = toScalar(v);
        else if (a->mSelector != kAudioLevelControlPropertyScalarValue) return kAudioHardwareUnknownPropertyError;
        gVolume = v < 0 ? 0 : v > 1 ? 1 : v;
        if (gControl) {
            ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
            diag->volume_milli = (UInt32)(gVolume * 1000.0f);
            diag->volume_sets += 1;
        }
        AudioObjectPropertyAddress changed[2] = {{kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                                                 {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
        gHost->PropertiesChanged(gHost, kVolume, 2, changed);
        return 0;
    }
    if (o == kMute) {
        if (a->mSelector != kAudioBooleanControlPropertyValue) return kAudioHardwareUnknownPropertyError;
        if (size < sizeof(UInt32) || !data) return kAudioHardwareBadPropertySizeError;
        const UInt32 muted = (*(const UInt32 *)data) ? 1u : 0u;
        const UInt32 prev = atomic_exchange_explicit(&gMuted, muted, memory_order_acq_rel);
        syncMutedState();
        if (prev != muted && gHost) {
            AudioObjectPropertyAddress changed = {kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            gHost->PropertiesChanged(gHost, kMute, 1, &changed);
        }
        return 0;
    }
    if (o == kOutStream && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        const AudioStreamBasicDescription *f = data;
        return size >= sizeof *f && f->mSampleRate == kRate && f->mChannelsPerFrame == 2 ? 0 : kAudioDeviceUnsupportedFormatError;
    }
    if (o == kDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate)
        return size >= sizeof(Float64) && *(const Float64 *)data == kRate ? 0 : kAudioDeviceUnsupportedFormatError;
    // The audio server turns streams it does not use off and on (i530); the stream stays running, so this only acknowledges it.
    if (o == kOutStream && a->mSelector == kAudioStreamPropertyIsActive) return size >= sizeof(UInt32) ? 0 : kAudioHardwareBadPropertySizeError;
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus SetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 size, const void *data) {
    (void)d; (void)pid; (void)qs; (void)q;
    const OSStatus r = setProperty(o, a, size, data);
    trace(o, a, 1, r);
    return r;
}

static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a) {
    UInt32 size = 0;
    return GetPropertyDataSize(d, o, pid, a, 0, NULL, &size) == 0;
}

static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a,
                                    UInt32 qs, const void *q, UInt32 *size) {
    if(o==kDevice && a->mSelector==SHENG_AUDIO_EFFECTS_PROPERTY) {*size=sizeof(CFPropertyListRef);return 0;}
    UInt8 scratch[1024];
    UInt32 written = 0;
    OSStatus r = GetPropertyData(d, o, pid, a, qs, q, sizeof scratch, &written, scratch);
    if (r == 0) *size = written;
    if (r == 0 && monitorString(o, a->mSelector)) CFRelease(*(CFStringRef *)scratch);
    return r;
}

static UInt32 objects(AudioObjectID o, AudioObjectPropertyScope scope, AudioObjectID *list) {
    UInt32 n = 0;
    if (o == kPlugIn) list[n++] = kDevice;
    else if (o == kDevice) {
        if (scope != kAudioObjectPropertyScopeInput) {list[n++] = kOutStream; list[n++] = kVolume; list[n++] = kMute;}
    }
    return n;
}

static OSStatus propertyData(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 inDataSize,
                             UInt32 *outDataSize, void *outData) {
    const AudioObjectPropertySelector s = a->mSelector;
    if (o != kPlugIn && !haveDevice()) return kAudioHardwareBadObjectError;
    if (o >= kMonitorDevice) return monitorProperty(o, a, inDataSize, outDataSize, outData);
    if (o >= kMicDevice) return micProperty(o, a, inDataSize, outDataSize, outData);
    if(o==kDevice && s==SHENG_AUDIO_EFFECTS_PROPERTY) {
        if(inDataSize<sizeof(CFPropertyListRef))return kAudioHardwareBadPropertySizeError;
        int mode=0; // Only the retired generic effects' bypass state; no Dolby capability claim.
        CFNumberRef value=CFNumberCreate(NULL,kCFNumberIntType,&mode);
        if(!value)return kAudioHardwareUnspecifiedError;
        *(CFPropertyListRef *)outData=value;*outDataSize=sizeof value;return 0;
    }
    if(o==kDevice && s==kAudioObjectPropertyCustomPropertyInfoList) {
        if(inDataSize < sizeof(AudioServerPlugInCustomPropertyInfo))return kAudioHardwareBadPropertySizeError;
        *(AudioServerPlugInCustomPropertyInfo *)outData=(AudioServerPlugInCustomPropertyInfo){SHENG_AUDIO_EFFECTS_PROPERTY,kAudioServerPlugInCustomPropertyDataTypeCFPropertyList,kAudioServerPlugInCustomPropertyDataTypeNone};
        *outDataSize=sizeof(AudioServerPlugInCustomPropertyInfo);return 0;
    }
    // Lists every object answers, empty here: custom properties ('cust'), and on the plug-in its boxes and clock devices. The audio
    // server's device manager reads them for each new device and drops a device whose answer is an unknown-property error (i525).
    const Boolean real = o == kPlugIn || o == kDevice || o == kOutStream || o == kVolume || o == kMute;
    if (real && (s == kAudioObjectPropertyCustomPropertyInfoList || ((s == kAudioPlugInPropertyBoxList ||
        s == kAudioPlugInPropertyClockDeviceList) && o == kPlugIn) || (s == 'taps' && o == kOutStream))) {
        *outDataSize = 0;
        return 0;
    }
    switch (o) {
    case kPlugIn:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kAudioObjectUnknown);
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: {
            if (inDataSize < sizeof(AudioObjectID) || !haveDevice()) {*outDataSize = 0; return 0;}
            AudioObjectID list[3];
            const UInt32 n = devices(list);
            return micList(list, n, inDataSize, outDataSize, outData);
        }
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            CFStringRef uid = qs >= sizeof(CFStringRef) ? *(const CFStringRef *)q : NULL;
            if (haveMic() && uid && CFStringCompare(uid, CFSTR(kMicUID), 0) == kCFCompareEqualTo) REPLY(AudioObjectID, kMicDevice);
            if (monitorIs(uid)) REPLY(AudioObjectID, kMonitorDevice);
            REPLY(AudioObjectID, haveDevice() && uid && CFStringCompare(uid, CFSTR(kDeviceUID), 0) == kCFCompareEqualTo ? kDevice : kAudioObjectUnknown);
        }
        case kAudioPlugInPropertyResourceBundle: REPLY_STR("");
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kDevice:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kPlugIn);
        case kAudioObjectPropertyName: REPLY_STR("Speaker");
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioDevicePropertyDeviceUID: REPLY_STR(kDeviceUID);
        case kAudioDevicePropertyModelUID: REPLY_STR(kModelUID);
        case kAudioObjectPropertyModelName: REPLY_STR("Speaker");
        case kAudioObjectPropertySerialNumber: REPLY_STR("0001");
        case kAudioObjectPropertyFirmwareVersion: REPLY_STR("1.0");
        case kAudioObjectPropertyIdentify: REPLY(UInt32, 0);
        // Private device properties the audio server reads for each new device (i526: 'accs' and 'auto' were its last unanswered ones).
        case 'accs': REPLY(UInt32, 0);
        case 'auto': REPLY(UInt32, 0);
        case kAudioObjectPropertyElementName: REPLY_STR("");
        case kAudioDevicePropertyConfigurationApplication: REPLY_STR("com.apple.Preferences");
        // Thunderbolt: the audio server's routing layer makes a device of this transport a driver device with one output and one input
        // port of its own. Built-in devices are only used through Apple's port descriptions, and a USB device must carry a USB location
        // ('lcID') that the HAL does not take from a plug-in (i529).
        case kAudioDevicePropertyTransportType: REPLY(UInt32, kAudioDeviceTransportTypeThunderbolt);
        case kAudioDevicePropertyRelatedDevices: REPLY(AudioObjectID, kDevice);
        case kAudioDevicePropertyClockDomain: REPLY(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive: REPLY(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning: REPLY(UInt32, gIoUsers > 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice: REPLY(UInt32, 1);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: REPLY(UInt32, 1);
        case kAudioDevicePropertyLatency:
            REPLY(UInt32, a->mScope == kAudioObjectPropertyScopeInput ? 0 : outputLatencyFrames());
        // SafetyOffset is the ring-buffer lead the audio server has to keep on the shared timeline; it is not latency too.
        case kAudioDevicePropertySafetyOffset:
            REPLY(UInt32, a->mScope == kAudioObjectPropertyScopeInput ? 0 : outputSafetyOffsetFrames());
        case kAudioDevicePropertyNominalSampleRate: REPLY(Float64, kRate);
        case kAudioDevicePropertyAvailableNominalSampleRates: REPLY(AudioValueRange, ((AudioValueRange){kRate, kRate}));
        case kAudioDevicePropertyIsHidden: REPLY(UInt32, 0);
        case kAudioDevicePropertyZeroTimeStampPeriod: REPLY(UInt32, gZeroPeriod);
        case kAudioDevicePropertyClockIsStable: REPLY(UInt32, 1);
        // Raw: the zero time stamps are exact (one host clock), so smoothing only delays the audio server's view of them.
        case kAudioDevicePropertyClockAlgorithm: REPLY(UInt32, kAudioDeviceClockAlgorithmRaw);
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            ((UInt32 *)outData)[0] = 1; ((UInt32 *)outData)[1] = 2;
            *outDataSize = 2 * sizeof(UInt32); return 0;
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            const UInt32 bytes = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + 2 * sizeof(AudioChannelDescription));
            if (inDataSize < bytes) return kAudioHardwareBadPropertySizeError;
            AudioChannelLayout *l = outData;
            memset(l, 0, bytes);
            l->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            l->mNumberChannelDescriptions = 2;
            l->mChannelDescriptions[0].mChannelLabel = kAudioChannelLabel_Left;
            l->mChannelDescriptions[1].mChannelLabel = kAudioChannelLabel_Right;
            *outDataSize = bytes; return 0;
        }
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList: {
            AudioObjectID list[5];
            UInt32 n = objects(kDevice, a->mScope, list), out = 0;
            for (UInt32 i = 0; i < n; ++i) {
                const Boolean isControl = list[i] == kVolume || list[i] == kMute;
                if (s == kAudioDevicePropertyStreams && isControl) continue;
                if (s == kAudioObjectPropertyControlList && !isControl) continue;
                if ((out + 1) * sizeof(AudioObjectID) > inDataSize) break;
                ((AudioObjectID *)outData)[out++] = list[i];
            }
            *outDataSize = out * (UInt32)sizeof(AudioObjectID); return 0;
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kOutStream:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioStreamClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyName: REPLY_STR("Speaker");
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioStreamPropertyIsActive: REPLY(UInt32, 1);
        case kAudioStreamPropertyDirection: REPLY(UInt32, 0);
        case kAudioStreamPropertyTerminalType: REPLY(UInt32, kAudioStreamTerminalTypeSpeaker);
        case kAudioStreamPropertyStartingChannel: REPLY(UInt32, 1);
        case kAudioStreamPropertyLatency: REPLY(UInt32, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: REPLY(AudioStreamBasicDescription, format(2));
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            AudioStreamRangedDescription r = {format(2), {kRate, kRate}};
            REPLY(AudioStreamRangedDescription, r);
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kVolume:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioLevelControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioVolumeControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeOutput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kAudioLevelControlPropertyScalarValue: REPLY(Float32, gVolume);
        case kAudioLevelControlPropertyDecibelValue: REPLY(Float32, toDb(gVolume));
        case kAudioLevelControlPropertyDecibelRange: REPLY(AudioValueRange, ((AudioValueRange){kMinDb, 0.0}));
        case kAudioLevelControlPropertyConvertScalarToDecibels:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = toDb(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = toScalar(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kMute:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioBooleanControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioMuteControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeOutput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kAudioBooleanControlPropertyValue: REPLY(UInt32, atomic_load_explicit(&gMuted, memory_order_acquire));
        default: return kAudioHardwareUnknownPropertyError;
        }
    default:
        return kAudioHardwareBadObjectError;
    }
}

// Every property the audio server asks for and the plug-in does not answer is logged once (object, selector, scope), so a client that
// drops the device after an unknown-property error names what it wanted.
static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 inDataSize, UInt32 *outDataSize, void *outData) {
    (void)d;
    const OSStatus r = propertyData(o, a, qs, q, inDataSize, outDataSize, outData);
    trace(o, a, 0, r);
    if (r == kAudioHardwareUnknownPropertyError) {
        static UInt64 seen[128];
        static atomic_uint count;
        const UInt64 key = (UInt64)o << 56 ^ (UInt64)a->mSelector << 24 ^ a->mScope;
        unsigned n = atomic_load(&count);
        for (unsigned i = 0; i < n && i < 128; ++i) if (seen[i] == key) return r;
        n = atomic_fetch_add(&count, 1);
        if (n < 128) seen[n] = key;
        const UInt32 v = a->mSelector, sc = a->mScope;
        if (gControl && n < SHENG_AUDIO_DIAG_SLOTS) {
            ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
            diag->selector[n] = v;
            diag->where[n] = (UInt32)o << 24 | (sc >> 24);
            diag->count = n + 1;
        }
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: unknown property object %u selector '%c%c%c%c' scope '%c%c%c%c' element %u pid %d", o,
               (char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v, (char)(sc >> 24), (char)(sc >> 16), (char)(sc >> 8), (char)sc,
               a->mElement, pid);
    }
    return r;
}

// ---- IO ----------------------------------------------------------------------------------------------------------------------------
static OSStatus StartIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client) {
    (void)d; (void)client;
    if (o == kMicDevice) return micStart();
    if (o == kMonitorDevice) return monitorStart();
    if (o != kDevice) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    OSStatus r = 0;
    if (gIoUsers == 0) {
        if (connectService()) r = kAudioHardwareNotRunningError;
        else if (!gControl) r = kAudioHardwareNotRunningError;
        else {
            if (call(ShengAudioStartOutput) != KERN_SUCCESS) r = kAudioHardwareNotRunningError;
            else {
                const uint64_t host = mach_absolute_time(), anchor = gControl->out_anchor_host;
                gZeroOrigin = host > anchor ? (uint64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
                gZeroSeed++;
            }
        }
    }
    if (!r) gIoUsers++;
    pthread_mutex_unlock(&gLock);
    return r;
}
static OSStatus StopIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client) {
    (void)d; (void)client;
    if (o == kMicDevice) return micStop();
    if (o == kMonitorDevice) return monitorStop();
    if (o != kDevice) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    if (gIoUsers && --gIoUsers == 0) (void)call(ShengAudioStopOutput);
    pthread_mutex_unlock(&gLock);
    return 0;
}
static OSStatus GetZeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, Float64 *sampleTime, UInt64 *hostTime, UInt64 *seed) {
    (void)d; (void)client;
    if (o == kMicDevice) return micZero(sampleTime, hostTime, seed);
    if (o == kMonitorDevice) return monitorZero(sampleTime, hostTime, seed);
    if (!gControl) return kAudioHardwareNotRunningError;
    uint32_t seq;
    uint64_t anchor;
    do {seq = gControl->out_seq; anchor = gControl->out_anchor_host;} while ((seq & 1) || seq != gControl->out_seq);
    const uint64_t now = mach_absolute_time();
    const Float64 period = gHostTicksPerFrame * gZeroPeriod;
    const uint64_t origin = anchor + (uint64_t)((Float64)gZeroOrigin * gHostTicksPerFrame);
    const uint64_t wraps = now > origin ? (uint64_t)((Float64)(now - origin) / period) : 0;
    *sampleTime = (Float64)(gZeroOrigin + wraps * gZeroPeriod);
    *hostTime = origin + (uint64_t)((Float64)wraps * period);
    *seed = 1 + seq / 2 + gZeroSeed;
    return 0;
}
static OSStatus WillDoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, Boolean *will, Boolean *inPlace) {
    (void)d; (void)client;
    *will = op == (o == kMicDevice ? kAudioServerPlugInIOOperationReadInput : kAudioServerPlugInIOOperationWriteMix);
    *inPlace = true;
    return 0;
}
static OSStatus BeginIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info) {
    (void)d; (void)o; (void)client; (void)op; (void)frames; (void)info; return 0;
}
// Records how the audio server schedules its IO thread (i545: 98 gaps of more than 160 ms between IO cycles).
static void noteThread(ShengAudioDiag *diag) {
    const thread_act_t self = mach_thread_self();
    thread_extended_info_data_t info;
    mach_msg_type_number_t count = THREAD_EXTENDED_INFO_COUNT;
    if (thread_info(self, THREAD_EXTENDED_INFO, (thread_info_t)&info, &count) == KERN_SUCCESS) {
        diag->io_pri = info.pth_curpri;
        diag->io_base = info.pth_priority;
        diag->io_policy = info.pth_policy;
        if (!diag->io_pri_min || info.pth_curpri < diag->io_pri_min) diag->io_pri_min = info.pth_curpri;
    }
    thread_time_constraint_policy_data_t tc;
    count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t def = false;
    if (thread_policy_get(self, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&tc, &count, &def) == KERN_SUCCESS) {
        diag->io_tc = def ? 0 : 1;
        diag->io_period = tc.period;
        diag->io_computation = tc.computation;
        diag->io_constraint = tc.constraint;
    } else diag->io_tc = -1;
    mach_port_deallocate(mach_task_self(), self);
}
// The effect remembers what it heard, and the audio server may run several IO contexts: one memory per IO thread, taken for good. A fifth thread
// goes without the effect.
static SpeakerEffect gEffects[4];
static _Atomic(uint64_t) gEffectOwner[4];
static _Thread_local Float32 gShaped[2 * 512];
static SpeakerEffect *effect(void) {
    static _Thread_local SpeakerEffect *mine;
    if (mine) return mine;
    for (unsigned i = 0; i < 4 && !mine; ++i) {
        uint64_t nobody = 0;
        if (atomic_compare_exchange_strong(&gEffectOwner[i], &nobody, 1)) mine = &gEffects[i];
    }
    return mine;
}
// Quantization uses a deterministic per-frame seed; IO contexts share no PRNG state.
static OSStatus DoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, AudioObjectID stream, UInt32 client, UInt32 op, UInt32 frames,
                              const AudioServerPlugInIOCycleInfo *info, void *main, void *secondary) {
    (void)d; (void)client; (void)secondary;
    if (!gControl) return 0;
    if (o == kMicDevice) {
        if (op == kAudioServerPlugInIOOperationReadInput && stream == kInStream && haveMic()) micRead(frames, info, main);
        return 0;
    }
    if (o == kMonitorDevice) {
        if (op == kAudioServerPlugInIOOperationWriteMix && stream == kMonitorStream && haveMonitor()) monitorWrite(client, frames, info, main);
        return 0;
    }
    // The play position now, on the timeline GetZeroTimeStamp gives the audio server.
    const uint64_t host = mach_absolute_time(), anchor = gControl->out_anchor_host;
    const int64_t nowFrames = host > anchor ? (int64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
    ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
    if (op == kAudioServerPlugInIOOperationWriteMix && stream == kOutStream) {
        const int32_t ahead = (int32_t)((int64_t)info->mOutputTime.mSampleTime - nowFrames);
        // Where the audio server places now, against the timeline.
        const int32_t skew = (int32_t)((int64_t)info->mCurrentTime.mSampleTime - nowFrames);
        if (!diag->writes || skew < diag->skew_min) diag->skew_min = skew;
        if (!diag->writes || skew > diag->skew_max) diag->skew_max = skew;
        if (!diag->writes || ahead < diag->ahead_min) diag->ahead_min = ahead;
        if (!diag->writes || ahead > diag->ahead_max) diag->ahead_max = ahead;
        diag->io_frames = frames;
        if (diag->writes % 256 == 0) noteThread(diag);
        diag->writes += 1;
        const Float32 *src = main;
        uint64_t t = (uint64_t)info->mOutputTime.mSampleTime;
        const Float32 targetGain = gain();
        __atomic_store_n(&gControl->volume_gain_q24,(uint32_t)(targetGain*(1u<<24)),__ATOMIC_RELEASE);
        static _Thread_local Float32 previousGain = -1.0f;
        if(previousGain < 0) previousGain=targetGain;
        const Float32 startGain=previousGain;
        previousGain=frames>=480?targetGain:startGain+(targetGain-startGain)*(Float32)frames/480.0f;
        Float32 peak = 0;
        for (UInt32 i = 0; i < 2 * frames; ++i) {const Float32 v = fabsf(src[i]); if (v > peak) peak = v;}
        const UInt32 p = (UInt32)(fminf(peak, 1.0f) * 32767.0f);
        if (p > diag->mix_peak) diag->mix_peak = p;
        // The audio server runs more than one IO context on the device (i539: 65291 writes of 1024 frames in a 600 s run, 2.3 times the
        // frames that played), each with its own mix. Each is added to what the ring holds, so a context writing silence does not replace
        // another one's sound; the service clears every period it takes.
        if (diag->last_host) {
            const Float64 ms = (Float64)(host - diag->last_host) / gHostTicksPerFrame / (kRate / 1000.0);
            diag->interval[ms < 15 ? 0 : ms < 25 ? 1 : ms < 40 ? 2 : ms < 80 ? 3 : ms < 160 ? 4 : 5] += 1;
            if (ms < 160 && t > diag->last_end) {diag->gaps += 1; diag->gap_frames += (uint32_t)(t - diag->last_end);}
        }
        diag->last_host = host;
        diag->last_end = t + frames;
        diag->frames_total += frames;
        const uint64_t written = gControl->out_written;
        if (t < written) {
            diag->overlaps += 1;
            if (written - t > diag->overlap_max) diag->overlap_max = (uint32_t)(written - t);
        }
        // Never write into ring slots the kernel service already consumed & cleared: doing so would leave stale samples
        // in the ring that play back one full ring wrap (1.37 s) later as a ghost echo.
        const uint64_t consumed = __atomic_load_n(&gControl->out_consumed, __ATOMIC_ACQUIRE);
        uint32_t dropped = 0;
        const uint32_t mode = __atomic_load_n(&gControl->effects_mode, __ATOMIC_ACQUIRE);
        SpeakerEffect *fx = mode >= SpeakerMusic || gEffectOwner[0] ? effect() : NULL;
        int shaped = 0;
        for (UInt32 i = 0; i < frames; ++i, ++t) {
            if (fx && i % 512 == 0) {
                const UInt32 n = frames - i < 512 ? frames - i : 512;
                shaped = speaker_effect(fx, mode, (const Float32 *)main + 2 * i, gShaped, n);
                src = gShaped - 2 * (ptrdiff_t)i;
            }
            if (t < consumed) {dropped++; continue;}
            int16_t *dst = gOut + 2 * (t % SHENG_AUDIO_RING_FRAMES);
            const Float32 ramp=(Float32)(i+1)/480.0f;
            const Float32 g=ramp>=1?targetGain:startGain+(targetGain-startGain)*ramp;
            const uint32_t seed=sheng_audio_hash((uint32_t)t ^ (uint32_t)(t>>32) ^ client);
            dst[0]=sheng_audio_quantize(dst[0]/32767.0f+src[2*i]*g,seed,src[2*i]!=0 && g>0);
            dst[1]=sheng_audio_quantize(dst[1]/32767.0f+src[2*i+1]*g,seed^0x9e3779b9u,src[2*i+1]!=0 && g>0);
        }
        if (shaped) __atomic_or_fetch(&gControl->state, ShengAudioOutputShaped, __ATOMIC_ACQ_REL);
        else if (peak > 0) __atomic_and_fetch(&gControl->state, ~(uint32_t)ShengAudioOutputShaped, __ATOMIC_ACQ_REL);
        if (dropped) gControl->late_drops = gControl->late_drops + dropped;
        if (t > gControl->out_written) gControl->out_written = t;
        gControl->out_written_host = host;
    }
    return 0;
}
static OSStatus EndIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info) {
    (void)d; (void)o; (void)client; (void)op; (void)frames; (void)info; return 0;
}

static AudioServerPlugInDriverInterface gInterface = {
    NULL, QueryInterface, AddRef, Release, Initialize, CreateDevice, DestroyDevice, AddDeviceClient, RemoveDeviceClient,
    PerformDeviceConfigurationChange, AbortDeviceConfigurationChange, HasProperty, IsPropertySettable, GetPropertyDataSize,
    GetPropertyData, SetPropertyData, StartIO, StopIO, GetZeroTimeStamp, WillDoIOOperation, BeginIOOperation, DoIOOperation, EndIOOperation};
static AudioServerPlugInDriverInterface *gInterfacePtr = &gInterface;

static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out) {
    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, uuid);
    HRESULT r = E_NOINTERFACE;
    if (CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID)) {
        AddRef(self);
        *out = &gInterfacePtr;
        r = S_OK;
    }
    CFRelease(requested);
    return r;
}

__attribute__((visibility("default"))) void *ShengAudio_Create(CFAllocatorRef allocator, CFUUIDRef type) {
    (void)allocator;
    if (!CFEqual(type, kAudioServerPlugInTypeUUID)) return NULL;
    if (!gHostTicksPerFrame) {
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        gHostTicksPerFrame = 1e9 / kRate * tb.denom / tb.numer;
    }
    return &gInterfacePtr;
}
