/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The real plug-in, with its kernel calls led to the simulated driver and its clock to virtual time, and a small audio server that asks
 * for every property. */
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <sys/mman.h>
#include "stream_sim.h"

static uint64_t simNow(void) {return sim_ticks();}
static kern_return_t simTimebase(mach_timebase_info_t t) {t->numer = 125; t->denom = 3; return 0;}
static io_service_t simMatching(mach_port_t p, CFDictionaryRef d) {(void)p; if (d) CFRelease(d); return sim_service_there() ? 7 : 0;}
static IOServiceMatchingCallback cameCallback;
static int delivered;
static kern_return_t simNotify(IONotificationPortRef p, const io_name_t type, CFDictionaryRef d, IOServiceMatchingCallback f, void *c, io_iterator_t *i)
{
    (void)p; (void)type; (void)c;
    if (d) CFRelease(d);
    cameCallback = f; *i = 5;
    return 0;
}
static io_object_t simNext(io_iterator_t i) {(void)i; return sim_service_there() && !delivered++ ? 7 : 0;}
void sim_hal_service_came(void) {if (cameCallback) cameCallback(NULL, 5);}
static kern_return_t simOpen(io_service_t s, task_port_t t, uint32_t type, io_connect_t *c) {(void)s; (void)t; (void)type; *c = 9; return 0;}
static kern_return_t simMap(io_connect_t c, uint32_t type, task_port_t t, mach_vm_address_t *at, mach_vm_size_t *size, IOOptionBits o)
{
    (void)c; (void)t; (void)o;
    *at = (mach_vm_address_t)(uintptr_t)sim_service_memory(type); *size = 0;
    return *at ? 0 : -1;
}
static kern_return_t simCall(io_connect_t c, uint32_t s, const uint64_t *in, uint32_t n, uint64_t *out, uint32_t *m)
{
    (void)c; (void)in; (void)n; (void)out; (void)m;
    return sim_service_request(s);
}
#define mach_absolute_time() simNow()
#define mach_timebase_info(t) simTimebase(t)
#define IOServiceGetMatchingService simMatching
#define IONotificationPortCreate(p) ((IONotificationPortRef)1)
#define IONotificationPortSetDispatchQueue(p, q) ((void)0)
#define IOServiceAddMatchingNotification simNotify
#define IOIteratorNext simNext
#define IOServiceOpen simOpen
#define IOServiceClose(c) ((void)(c))
#define IOObjectRelease(o) ((void)(o))
#define IOConnectMapMemory64 simMap
#define IOConnectCallScalarMethod simCall
#define mlock(a, b) 0
#define os_log_error(...) ((void)0)
#include "../hal/ShengAudioPlugIn.c"

static OSStatus hostChanged(AudioServerPlugInHostRef h, AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a)
{
    (void)h;
    for (UInt32 i = 0; i < n; ++i) if (o == kPlugIn && a[i].mSelector == kAudioPlugInPropertyDeviceList) sim_devices_changed();
    return 0;
}
static AudioServerPlugInHostInterface host = {.PropertiesChanged = hostChanged};
static AudioServerPlugInDriverRef plugIn;
static unsigned offset;

int sim_hal_load(void)
{
    plugIn = ShengAudio_Create(NULL, kAudioServerPlugInTypeUUID);
    return !plugIn || (*plugIn)->Initialize(plugIn, &host) ? -1 : 0;
}
int sim_hal_devices(void)
{
    AudioObjectPropertyAddress a = {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, 0};
    UInt32 v = 0, got = 0;
    if ((*plugIn)->GetPropertyData(plugIn, kPlugIn, 0, &a, 0, NULL, sizeof v, &got, &v)) return -1;
    if (!got) return 0;
    if (got != 4 || v != kDevice) return -1;
    a.mSelector = kAudioDevicePropertySafetyOffset; a.mScope = kAudioObjectPropertyScopeOutput;
    if ((*plugIn)->GetPropertyData(plugIn, kDevice, 0, &a, 0, NULL, sizeof v, &got, &v) || got != 4) return -1;
    offset = v;                                 /* read once, when the device appears */
    return 1;
}
int sim_hal_start(void) {return (*plugIn)->StartIO(plugIn, kDevice, 1);}
int sim_hal_stop(void) {return (*plugIn)->StopIO(plugIn, kDevice, 1);}
void sim_hal_time(double *sample, uint64_t *at, uint64_t *seed) {UInt64 h = 0, s = 0; (*plugIn)->GetZeroTimeStamp(plugIn, kDevice, 1, sample, &h, &s); *at = h; *seed = s;}
void sim_hal_write(double sample, unsigned frames, const float *mix)
{
    AudioServerPlugInIOCycleInfo info;
    memset(&info, 0, sizeof info);
    info.mOutputTime.mSampleTime = sample;
    info.mCurrentTime.mSampleTime = sample - offset - frames;
    (*plugIn)->DoIOOperation(plugIn, kDevice, kOutStream, 1, kAudioServerPlugInIOOperationWriteMix, frames, &info, (void *)(uintptr_t)mix, NULL);
}
int16_t sim_hal_sample(uint64_t t, int channel, float value)
{
    const uint32_t seed = sheng_audio_hash((uint32_t)t ^ (uint32_t)(t >> 32) ^ 1u);
    return sheng_audio_quantize(value, channel ? seed ^ 0x9e3779b9u : seed, value != 0);
}
void sim_hal_volume(float v)
{
    AudioObjectPropertyAddress a = {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, 0};
    (*plugIn)->SetPropertyData(plugIn, kVolume, 0, &a, 0, NULL, sizeof v, &v);
}
unsigned sim_hal_offset(void) {return offset;}
unsigned sim_hal_period(void) {return gZeroPeriod;}

/* Everything a new device is asked, for every object, in every scope: an answer has the size that was announced, fits, and each object
 * that is listed answers what its class must answer. */
int sim_hal_properties(void)
{
    static const AudioObjectPropertySelector ask[] = {
        kAudioObjectPropertyBaseClass, kAudioObjectPropertyClass, kAudioObjectPropertyOwner, kAudioObjectPropertyName, kAudioObjectPropertyManufacturer,
        kAudioObjectPropertyOwnedObjects, kAudioPlugInPropertyDeviceList, kAudioPlugInPropertyTranslateUIDToDevice, kAudioPlugInPropertyResourceBundle,
        kAudioPlugInPropertyBoxList, kAudioObjectPropertyCustomPropertyInfoList, kAudioDevicePropertyDeviceUID, kAudioDevicePropertyModelUID,
        kAudioDevicePropertyTransportType, kAudioDevicePropertyRelatedDevices, kAudioDevicePropertyClockDomain, kAudioDevicePropertyDeviceIsAlive,
        kAudioDevicePropertyDeviceIsRunning, kAudioDevicePropertyDeviceCanBeDefaultDevice, kAudioDevicePropertyDeviceCanBeDefaultSystemDevice,
        kAudioDevicePropertyLatency, kAudioDevicePropertyStreams, kAudioObjectPropertyControlList, kAudioDevicePropertySafetyOffset,
        kAudioDevicePropertyNominalSampleRate, kAudioDevicePropertyAvailableNominalSampleRates, kAudioDevicePropertyIsHidden,
        kAudioDevicePropertyPreferredChannelsForStereo, kAudioDevicePropertyPreferredChannelLayout, kAudioDevicePropertyZeroTimeStampPeriod,
        kAudioDevicePropertyClockAlgorithm, kAudioDevicePropertyClockIsStable, kAudioStreamPropertyIsActive, kAudioStreamPropertyDirection,
        kAudioStreamPropertyTerminalType, kAudioStreamPropertyStartingChannel, kAudioStreamPropertyVirtualFormat, kAudioStreamPropertyPhysicalFormat,
        kAudioStreamPropertyAvailableVirtualFormats, kAudioStreamPropertyAvailablePhysicalFormats, kAudioControlPropertyScope,
        kAudioControlPropertyElement, kAudioLevelControlPropertyScalarValue, kAudioLevelControlPropertyDecibelValue,
        kAudioLevelControlPropertyDecibelRange, kAudioBooleanControlPropertyValue};
    static const AudioObjectPropertyScope scopes[] = {kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyScopeInput};
    int wrong = 0;
    for (AudioObjectID o = 1; o < 10; ++o) {
        const int real = o == kPlugIn || (gControl && (o == kDevice || o == kOutStream || o == kVolume || o == kMute));
        int answered = 0;
        for (unsigned s = 0; s < 3; ++s)
            for (unsigned k = 0; k < sizeof ask / sizeof *ask; ++k) {
                const AudioObjectPropertyAddress a = {ask[k], scopes[s], 0};
                UInt32 size = 0, got = 0;
                UInt8 data[1024];
                const Boolean has = (*plugIn)->HasProperty(plugIn, o, 0, &a);
                const OSStatus r = (*plugIn)->GetPropertyDataSize(plugIn, o, 0, &a, 0, NULL, &size);
                if (has != (r == 0)) {printf("property %u/%#x: has %d, size says %d\n", o, ask[k], has, (int)r); ++wrong;}
                if (r) continue;
                ++answered;
                if ((*plugIn)->GetPropertyData(plugIn, o, 0, &a, 0, NULL, size, &got, data) || got != size) {printf("property %u/%#x: %u of %u bytes\n", o, ask[k], got, size); ++wrong;}
                if (size && ask[k] != kAudioObjectPropertyOwnedObjects && ask[k] != kAudioPlugInPropertyDeviceList && ask[k] != kAudioDevicePropertyStreams &&
                    ask[k] != kAudioObjectPropertyControlList && !(*plugIn)->GetPropertyData(plugIn, o, 0, &a, 0, NULL, size - 1, &got, data)) {
                    printf("property %u/%#x: writes %u bytes into %u\n", o, ask[k], got, size - 1); ++wrong;}
            }
        if (!!answered != real) {printf("object %u answers %d\n", o, answered); ++wrong;}
    }
    if (!gControl) return wrong;
    /* The lists name exactly the objects there are. */
    AudioObjectID list[8];
    UInt32 got = 0;
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, 0};
    (*plugIn)->GetPropertyData(plugIn, kDevice, 0, &a, 0, NULL, sizeof list, &got, list);
    if (got) {printf("an input stream is listed\n"); ++wrong;}
    a.mScope = kAudioObjectPropertyScopeOutput;
    (*plugIn)->GetPropertyData(plugIn, kDevice, 0, &a, 0, NULL, sizeof list, &got, list);
    if (got != 4 || list[0] != kOutStream) {printf("output streams: %u bytes\n", got); ++wrong;}
    a.mSelector = kAudioObjectPropertyControlList; a.mScope = kAudioObjectPropertyScopeGlobal;
    (*plugIn)->GetPropertyData(plugIn, kDevice, 0, &a, 0, NULL, sizeof list, &got, list);
    if (got != 8 || list[0] != kVolume || list[1] != kMute) {printf("controls: %u bytes\n", got); ++wrong;}
    Boolean will = false, inPlace = false;
    for (UInt32 op = 0; op < 12; ++op) {
        static const UInt32 ops[] = {kAudioServerPlugInIOOperationThread, kAudioServerPlugInIOOperationCycle, kAudioServerPlugInIOOperationReadInput,
            kAudioServerPlugInIOOperationConvertInput, kAudioServerPlugInIOOperationProcessInput, kAudioServerPlugInIOOperationProcessOutput,
            kAudioServerPlugInIOOperationMixOutput, kAudioServerPlugInIOOperationProcessMix, kAudioServerPlugInIOOperationConvertMix, kAudioServerPlugInIOOperationWriteMix};
        if (op >= sizeof ops / sizeof *ops) break;
        (*plugIn)->WillDoIOOperation(plugIn, kDevice, 1, ops[op], &will, &inPlace);
        if (will != (ops[op] == kAudioServerPlugInIOOperationWriteMix)) {printf("operation %#x: %d\n", ops[op], will); ++wrong;}
    }
    return wrong;
}
