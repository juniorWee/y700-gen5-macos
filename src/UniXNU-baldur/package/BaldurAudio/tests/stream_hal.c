/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The real plug-in, with its kernel calls led to the simulated driver and its clock to virtual time, and a small audio server that asks
 * for every property. */
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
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
/* The plug-in's timers, in virtual time: the look for the microphones and the one for a monitor. */
static struct {uint64_t at; void *context; dispatch_function_t f;} timers[2];
static void simAfter(uint64_t due, dispatch_queue_t q, void *context, dispatch_function_t f)
{
    (void)q;
    const int i = timers[0].f != NULL;
    if (timers[i].f) sim_wrong("more timers than looks", 0);
    timers[i].at = due; timers[i].context = context; timers[i].f = f;
}
void sim_hal_timer(void)
{
    for (int i = 0; i < 2; ++i) {
        if (!timers[i].f || sim_ticks() < timers[i].at) continue;
        const dispatch_function_t f = timers[i].f;
        timers[i].f = NULL;
        f(timers[i].context);
    }
}
#define dispatch_after_f(when, queue, context, f) simAfter(when, queue, context, f)
#define dispatch_time(base, delta) (sim_ticks() + (uint64_t)(delta) * 3 / 125)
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
static int microphones, monitor;
static unsigned monitorOffset;

int sim_hal_load(void)
{
    plugIn = ShengAudio_Create(NULL, kAudioServerPlugInTypeUUID);
    return !plugIn || (*plugIn)->Initialize(plugIn, &host) ? -1 : 0;
}
int sim_hal_devices(void)
{
    AudioObjectPropertyAddress a = {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, 0};
    UInt32 v = 0, got = 0, list[4] = {0};
    if ((*plugIn)->GetPropertyData(plugIn, kPlugIn, 0, &a, 0, NULL, sizeof list, &got, list)) return -1;
    if (!got) return 0;
    const int named = list[got / 4 - 1] == kMonitorDevice, others = (int)(got / 4) - named;
    if (list[0] != kDevice || others < 1 || others > 2 || (others == 2 && list[1] != kMicDevice)) return -1;
    microphones = others == 2;
    monitor = named;
    if (named) {
        a.mSelector = kAudioDevicePropertySafetyOffset; a.mScope = kAudioObjectPropertyScopeOutput;
        if ((*plugIn)->GetPropertyData(plugIn, kMonitorDevice, 0, &a, 0, NULL, sizeof v, &got, &v) || got != 4) return -1;
        monitorOffset = v;
    }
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
int sim_hal_mic(void) {return microphones;}
unsigned sim_hal_mic_offset(void)
{
    const AudioObjectPropertyAddress a = {kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeInput, 0};
    UInt32 v = 0, got = 0;
    return (*plugIn)->GetPropertyData(plugIn, kMicDevice, 0, &a, 0, NULL, sizeof v, &got, &v) ? 0 : v;
}
int sim_hal_mic_start(void) {return (*plugIn)->StartIO(plugIn, kMicDevice, 2);}
int sim_hal_mic_stop(void) {return (*plugIn)->StopIO(plugIn, kMicDevice, 2);}
void sim_hal_mic_time(double *sample, uint64_t *at, uint64_t *seed) {UInt64 h = 0, s = 0; (*plugIn)->GetZeroTimeStamp(plugIn, kMicDevice, 2, sample, &h, &s); *at = h; *seed = s;}
void sim_hal_mic_read(double sample, unsigned frames, float *to)
{
    AudioServerPlugInIOCycleInfo info;
    memset(&info, 0, sizeof info);
    info.mInputTime.mSampleTime = sample;
    (*plugIn)->DoIOOperation(plugIn, kMicDevice, kInStream, 2, kAudioServerPlugInIOOperationReadInput, frames, &info, to, NULL);
}
void sim_hal_mic_level(float v, int muted)
{
    AudioObjectPropertyAddress a = {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, 0};
    const UInt32 m = muted ? 1 : 0;
    (*plugIn)->SetPropertyData(plugIn, kInVolume, 0, &a, 0, NULL, sizeof v, &v);
    a.mSelector = kAudioBooleanControlPropertyValue;
    (*plugIn)->SetPropertyData(plugIn, kInMute, 0, &a, 0, NULL, sizeof m, &m);
}
unsigned sim_hal_mic_misses(void) {return gControl ? ((ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET))->in_misses : 0;}
unsigned sim_hal_period(void) {return gZeroPeriod;}
int sim_hal_monitor(void) {return monitor;}
unsigned sim_hal_monitor_offset(void) {return monitorOffset;}
int sim_hal_monitor_start(void) {return (*plugIn)->StartIO(plugIn, kMonitorDevice, 3);}
int sim_hal_monitor_stop(void) {return (*plugIn)->StopIO(plugIn, kMonitorDevice, 3);}
void sim_hal_monitor_time(double *sample, uint64_t *at, uint64_t *seed)
{
    UInt64 h = 0, s = 0;
    if ((*plugIn)->GetZeroTimeStamp(plugIn, kMonitorDevice, 3, sample, &h, &s)) return;
    *at = h; *seed = s;
}
void sim_hal_monitor_write(double sample, unsigned frames, const float *mix)
{
    AudioServerPlugInIOCycleInfo info;
    memset(&info, 0, sizeof info);
    info.mOutputTime.mSampleTime = sample;
    (*plugIn)->DoIOOperation(plugIn, kMonitorDevice, kMonitorStream, 3, kAudioServerPlugInIOOperationWriteMix, frames, &info, (void *)(uintptr_t)mix, NULL);
}
int16_t sim_hal_monitor_sample(uint64_t t, int channel, float value)
{
    const uint32_t seed = sheng_audio_hash((uint32_t)t ^ (uint32_t)(t >> 32) ^ 3u);
    return sheng_audio_quantize(value, channel ? seed ^ 0x9e3779b9u : seed, value != 0);
}
void sim_hal_monitor_level(float v, int muted)
{
    AudioObjectPropertyAddress a = {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, 0};
    const UInt32 m = muted ? 1 : 0;
    (*plugIn)->SetPropertyData(plugIn, kMonitorVolume, 0, &a, 0, NULL, sizeof v, &v);
    a.mSelector = kAudioBooleanControlPropertyValue;
    (*plugIn)->SetPropertyData(plugIn, kMonitorMute, 0, &a, 0, NULL, sizeof m, &m);
}
int sim_hal_monitor_named(const char *name, const char *uid)
{
    static const AudioObjectPropertySelector ask[2] = {kAudioObjectPropertyName, kAudioDevicePropertyDeviceUID};
    int same = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const AudioObjectPropertyAddress a = {ask[i], kAudioObjectPropertyScopeGlobal, 0};
        CFStringRef s = NULL;
        UInt32 got = 0;
        char text[64] = "";
        if ((*plugIn)->GetPropertyData(plugIn, kMonitorDevice, 0, &a, 0, NULL, sizeof s, &got, &s) || !s) return 0;
        (void)CFStringGetCString(s, text, sizeof text, kCFStringEncodingISOLatin1);
        CFRelease(s);
        same += !strcmp(text, i ? uid : name);
    }
    return same == 2;
}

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
    for (AudioObjectID o = 1; o < 30; ++o) {
        const int real = o == kPlugIn || (gControl && (o == kDevice || o == kOutStream || o == kVolume || o == kMute)) ||
                         (gIn && (o == kMicDevice || o == kInStream || o == kInVolume || o == kInMute)) ||
                         (monitor && (o == kMonitorDevice || o == kMonitorStream || o == kMonitorVolume || o == kMonitorMute));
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
        (*plugIn)->WillDoIOOperation(plugIn, kMonitorDevice, 3, ops[op], &will, &inPlace);
        if (will != (ops[op] == kAudioServerPlugInIOOperationWriteMix)) {printf("monitor operation %#x: %d\n", ops[op], will); ++wrong;}
        if (!gIn) continue;
        (*plugIn)->WillDoIOOperation(plugIn, kMicDevice, 2, ops[op], &will, &inPlace);
        if (will != (ops[op] == kAudioServerPlugInIOOperationReadInput)) {printf("microphone operation %#x: %d\n", ops[op], will); ++wrong;}
    }
    if (monitor) {                              /* a device that only plays, known by its name */
        static const struct {AudioObjectPropertySelector s; AudioObjectPropertyScope scope; UInt32 bytes; AudioObjectID first;} lists[] = {
            {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, 0, 0}, {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, 4, kMonitorStream},
            {kAudioObjectPropertyControlList, kAudioObjectPropertyScopeGlobal, 8, kMonitorVolume}, {kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, 12, kMonitorStream},
            {kAudioDevicePropertyTransportType, kAudioObjectPropertyScopeGlobal, 4, kAudioDeviceTransportTypeDisplayPort},
            {kAudioDevicePropertyDeviceCanBeDefaultDevice, kAudioObjectPropertyScopeOutput, 4, 1}, {kAudioDevicePropertyDeviceCanBeDefaultDevice, kAudioObjectPropertyScopeInput, 4, 0}};
        for (unsigned i = 0; i < sizeof lists / sizeof *lists; ++i) {
            const AudioObjectPropertyAddress q = {lists[i].s, lists[i].scope, 0};
            memset(list, 0, sizeof list);
            (*plugIn)->GetPropertyData(plugIn, kMonitorDevice, 0, &q, 0, NULL, sizeof list, &got, list);
            if (got != lists[i].bytes || list[0] != lists[i].first) {printf("monitor list %u: %u bytes, first %u\n", i, got, list[0]); ++wrong;}
        }
        AudioObjectPropertyAddress q = {kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, 0};
        CFStringRef uid = NULL;
        (*plugIn)->GetPropertyData(plugIn, kMonitorDevice, 0, &q, 0, NULL, sizeof uid, &got, &uid);
        q.mSelector = kAudioPlugInPropertyTranslateUIDToDevice;
        list[0] = 0;
        if (uid) {(*plugIn)->GetPropertyData(plugIn, kPlugIn, 0, &q, sizeof uid, &uid, sizeof list, &got, list); CFRelease(uid);}
        if (list[0] != kMonitorDevice) {printf("the monitor's name leads to %u\n", list[0]); ++wrong;}
        q.mSelector = kAudioStreamPropertyVirtualFormat;
        AudioStreamBasicDescription f = format(2);
        if ((*plugIn)->SetPropertyData(plugIn, kMonitorStream, 0, &q, 0, NULL, sizeof f, &f)) {printf("the monitor refuses its own format\n"); ++wrong;}
        f.mSampleRate = 44100;
        if (!(*plugIn)->SetPropertyData(plugIn, kMonitorStream, 0, &q, 0, NULL, sizeof f, &f)) {printf("the monitor accepts another rate\n"); ++wrong;}
    }
    if (!gIn) return wrong;
    /* The microphones: a device that only takes. */
    static const struct {AudioObjectPropertySelector s; AudioObjectPropertyScope scope; UInt32 bytes; AudioObjectID first;} lists[] = {
        {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, 4, kInStream}, {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, 0, 0},
        {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeGlobal, 4, kInStream}, {kAudioObjectPropertyControlList, kAudioObjectPropertyScopeInput, 8, kInVolume},
        {kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, 12, kInStream},
        {kAudioDevicePropertyDeviceCanBeDefaultDevice, kAudioObjectPropertyScopeInput, 4, 1}, {kAudioDevicePropertyDeviceCanBeDefaultDevice, kAudioObjectPropertyScopeOutput, 4, 0},
        {kAudioDevicePropertyDeviceCanBeDefaultSystemDevice, kAudioObjectPropertyScopeInput, 4, 0}};
    for (unsigned i = 0; i < sizeof lists / sizeof *lists; ++i) {
        const AudioObjectPropertyAddress q = {lists[i].s, lists[i].scope, 0};
        memset(list, 0, sizeof list);
        (*plugIn)->GetPropertyData(plugIn, kMicDevice, 0, &q, 0, NULL, sizeof list, &got, list);
        if (got != lists[i].bytes || list[0] != lists[i].first) {printf("microphone list %u: %u bytes, first %u\n", i, got, list[0]); ++wrong;}
    }
    const CFStringRef uids[3] = {CFSTR(kMicUID), CFSTR(kDeviceUID), CFSTR("nobody")};
    static const AudioObjectID named[3] = {kMicDevice, kDevice, kAudioObjectUnknown};
    for (unsigned i = 0; i < 3; ++i) {
        const AudioObjectPropertyAddress q = {kAudioPlugInPropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal, 0};
        (*plugIn)->GetPropertyData(plugIn, kPlugIn, 0, &q, sizeof uids[i], &uids[i], sizeof list, &got, list);
        if (got != 4 || list[0] != named[i]) {printf("name %u leads to %u\n", i, list[0]); ++wrong;}
    }
    /* Settings: refused where they make no sense, kept where they do. */
    AudioObjectPropertyAddress q = {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, 0};
    const Float32 before = gInVolume, twelve = 12, crazy = NAN;
    Float32 now = 0;
    if ((*plugIn)->SetPropertyData(plugIn, kInVolume, 0, &q, 0, NULL, 4, &twelve) || (*plugIn)->GetPropertyData(plugIn, kInVolume, 0, &q, 0, NULL, 4, &got, &now) ||
        fabsf(now - 12) > 0.01f || !(*plugIn)->SetPropertyData(plugIn, kInVolume, 0, &q, 0, NULL, 4, &crazy) || !(*plugIn)->SetPropertyData(plugIn, kInVolume, 0, &q, 0, NULL, 2, &twelve)) {
        printf("the input level does not take 12 dB (%f)\n", now); ++wrong;}
    gInVolume = before;
    AudioStreamBasicDescription f = format(2);
    q.mSelector = kAudioStreamPropertyVirtualFormat;
    if ((*plugIn)->SetPropertyData(plugIn, kInStream, 0, &q, 0, NULL, sizeof f, &f)) {printf("its own format is refused\n"); ++wrong;}
    f.mSampleRate = 44100;
    if (!(*plugIn)->SetPropertyData(plugIn, kInStream, 0, &q, 0, NULL, sizeof f, &f)) {printf("another rate is accepted\n"); ++wrong;}
    return wrong;
}
