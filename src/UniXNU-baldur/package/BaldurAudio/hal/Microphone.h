/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The built-in microphones as a second device of the plug-in: "Microphone" (12) with a stereo input stream (13), its level (15) and mute
 * (17). Part of ShengAudioPlugIn.c, which hands every call for these objects to a function here.
 *
 * A device of its own, as on a Mac: the speakers' device stays as it is, input alone does not start the speakers, and macOS shows its
 * orange dot exactly while this device runs. The kernel starts the microphones with StartInput and switches them off after StopInput.
 *
 * It exists once the kernel has found the codec (ShengAudioInputReady), a second or two after the speakers. The kernel cannot call, so the
 * plug-in looks once a second, for two minutes at most, and only when the kernel says there may be microphones (in_channels). */
#include "MicrophoneLevel.h"

enum {kMicDevice = 12, kInStream = 13, kInVolume = 15, kInMute = 17};
#define kMicUID "BaldurMicrophoneDevice"
#define kMicModelUID "BaldurMicrophoneModel"
#define kMicLooks 120

static int16_t *gIn;                                        // the capture ring; set once: from then on there is a device
static UInt32 gInUsers;
static uint64_t gInOrigin, gInSeed;
static _Atomic(Float32) gInVolume = MIC_DEFAULT;
static _Atomic(UInt32) gInMuted = 0;

static Boolean haveMic(void) {return __atomic_load_n(&gIn, __ATOMIC_ACQUIRE) != NULL;}

// With the lock held. True when the device has just come into being.
static Boolean micConnect(void) {
    if (!gControl || haveMic() || !gControl->in_channels) return false;
    if (!(__atomic_load_n(&gControl->state, __ATOMIC_ACQUIRE) & ShengAudioInputReady)) return false;
    void *in = NULL;
    if (mapType(ShengAudioMemoryInput, &in)) return false;
    __atomic_store_n(&gIn, in, __ATOMIC_RELEASE);
    return true;
}
static void micLook(void *looks) {
    pthread_mutex_lock(&gLock);
    const Boolean came = micConnect(), wait = !haveMic();
    pthread_mutex_unlock(&gLock);
    if (came) {
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: microphones came, device announced");
        const AudioObjectPropertyAddress changed[2] = {
            {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
            {kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
        gHost->PropertiesChanged(gHost, kPlugIn, 2, changed);
    } else if (wait && (uintptr_t)looks < kMicLooks) {
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0),
                         (void *)((uintptr_t)looks + 1), micLook);
    }
}
// The service has just been connected, with the lock held.
static void micExpect(void) {
    if (gControl->in_channels && !micConnect())
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), (void *)1, micLook);
}

static Boolean micSettable(AudioObjectID o, AudioObjectPropertySelector s) {
    return (o == kInVolume && (s == kAudioLevelControlPropertyScalarValue || s == kAudioLevelControlPropertyDecibelValue)) ||
           (o == kInMute && s == kAudioBooleanControlPropertyValue) ||
           (o == kInStream && (s == kAudioStreamPropertyVirtualFormat || s == kAudioStreamPropertyPhysicalFormat || s == kAudioStreamPropertyIsActive)) ||
           (o == kMicDevice && s == kAudioDevicePropertyNominalSampleRate);
}

static OSStatus micSet(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 size, const void *data) {
    const AudioObjectPropertySelector s = a->mSelector;
    if (!haveMic()) return kAudioHardwareBadObjectError;
    if (!micSettable(o, s)) return kAudioHardwareUnknownPropertyError;
    if (o == kInVolume) {
        if (size < sizeof(Float32) || !data) return kAudioHardwareBadPropertySizeError;
        Float32 v = *(const Float32 *)data;
        if (!isfinite(v)) return kAudioHardwareIllegalOperationError;
        if (s == kAudioLevelControlPropertyDecibelValue) v = mic_to_scalar(v);
        atomic_store(&gInVolume, v < 0 ? 0 : v > 1 ? 1 : v);
        const AudioObjectPropertyAddress changed[2] = {
            {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
            {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
        gHost->PropertiesChanged(gHost, kInVolume, 2, changed);
        return 0;
    }
    if (o == kInMute) {
        if (size < sizeof(UInt32) || !data) return kAudioHardwareBadPropertySizeError;
        const UInt32 muted = *(const UInt32 *)data ? 1u : 0u;
        if (atomic_exchange(&gInMuted, muted) != muted) {
            const AudioObjectPropertyAddress changed = {kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            gHost->PropertiesChanged(gHost, kInMute, 1, &changed);
        }
        return 0;
    }
    if (s == kAudioStreamPropertyIsActive) return size >= sizeof(UInt32) ? 0 : kAudioHardwareBadPropertySizeError;
    if (o == kInStream) {
        const AudioStreamBasicDescription *f = data;
        return size >= sizeof *f && f->mSampleRate == kRate && f->mChannelsPerFrame == 2 ? 0 : kAudioDeviceUnsupportedFormatError;
    }
    return size >= sizeof(Float64) && *(const Float64 *)data == kRate ? 0 : kAudioDeviceUnsupportedFormatError;
}

static OSStatus micList(const AudioObjectID *list, UInt32 n, UInt32 inDataSize, UInt32 *outDataSize, void *outData) {
    if (n > inDataSize / sizeof(AudioObjectID)) n = inDataSize / sizeof(AudioObjectID);
    memcpy(outData, list, n * sizeof(AudioObjectID));
    *outDataSize = n * (UInt32)sizeof(AudioObjectID);
    return 0;
}

static OSStatus micProperty(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 inDataSize, UInt32 *outDataSize, void *outData) {
    const AudioObjectPropertySelector s = a->mSelector;
    const Boolean output = a->mScope == kAudioObjectPropertyScopeOutput;
    if (!haveMic() || (o != kMicDevice && o != kInStream && o != kInVolume && o != kInMute)) return kAudioHardwareBadObjectError;
    if (s == kAudioObjectPropertyCustomPropertyInfoList || (s == 'taps' && o == kInStream) || (s == kAudioObjectPropertyOwnedObjects && o != kMicDevice)) {
        *outDataSize = 0;                                   // asked of every object; an unknown-property error would drop the device (i525)
        return 0;
    }
    if (s == kAudioObjectPropertyBaseClass)
        REPLY(AudioClassID, o == kInVolume ? kAudioLevelControlClassID : o == kInMute ? kAudioBooleanControlClassID : kAudioObjectClassID);
    if (s == kAudioObjectPropertyClass)
        REPLY(AudioClassID, o == kMicDevice ? kAudioDeviceClassID : o == kInStream ? kAudioStreamClassID : o == kInVolume ? kAudioVolumeControlClassID : kAudioMuteControlClassID);
    if (s == kAudioObjectPropertyOwner) REPLY(AudioObjectID, o == kMicDevice ? kPlugIn : kMicDevice);
    switch (o) {
    case kMicDevice:
        switch (s) {
        case kAudioObjectPropertyName: REPLY_STR("Microphone");
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioDevicePropertyDeviceUID: REPLY_STR(kMicUID);
        case kAudioDevicePropertyModelUID: REPLY_STR(kMicModelUID);
        case kAudioObjectPropertyModelName: REPLY_STR("Microphone");
        case kAudioObjectPropertySerialNumber: REPLY_STR("0002");
        case kAudioObjectPropertyFirmwareVersion: REPLY_STR("1.0");
        case kAudioObjectPropertyElementName: REPLY_STR("");
        case kAudioObjectPropertyIdentify: REPLY(UInt32, 0);
        case 'accs': REPLY(UInt32, 0);
        case 'auto': REPLY(UInt32, 0);
        case kAudioDevicePropertyConfigurationApplication: REPLY_STR("com.apple.Preferences");
        case kAudioDevicePropertyTransportType: REPLY(UInt32, kAudioDeviceTransportTypeThunderbolt);    // as the speakers, see there
        case kAudioDevicePropertyRelatedDevices: REPLY(AudioObjectID, kMicDevice);
        case kAudioDevicePropertyClockDomain: REPLY(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive: REPLY(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning: REPLY(UInt32, gInUsers > 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice: REPLY(UInt32, !output);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: REPLY(UInt32, 0);
        case kAudioDevicePropertyLatency: REPLY(UInt32, output ? 0 : periodFrames());       // codec, decimators, DSP: an estimate
        // The DSP delivers 40 ms at a time: that far behind now, plus the time to fetch it, everything is in the ring.
        case kAudioDevicePropertySafetyOffset: REPLY(UInt32, output ? 0 : gControl->in_lead_frames ? gControl->in_lead_frames : 6 * periodFrames());
        case kAudioDevicePropertyNominalSampleRate: REPLY(Float64, kRate);
        case kAudioDevicePropertyAvailableNominalSampleRates: REPLY(AudioValueRange, ((AudioValueRange){kRate, kRate}));
        case kAudioDevicePropertyIsHidden: REPLY(UInt32, 0);
        case kAudioDevicePropertyZeroTimeStampPeriod: REPLY(UInt32, gZeroPeriod);
        case kAudioDevicePropertyClockIsStable: REPLY(UInt32, 1);
        case kAudioDevicePropertyClockAlgorithm: REPLY(UInt32, kAudioDeviceClockAlgorithmRaw);
        case kAudioDevicePropertyPreferredChannelsForStereo:
            if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            ((UInt32 *)outData)[0] = 1; ((UInt32 *)outData)[1] = 2;
            *outDataSize = 2 * sizeof(UInt32); return 0;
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
        case kAudioObjectPropertyOwnedObjects: return micList((const AudioObjectID[]){kInStream, kInVolume, kInMute}, output ? 0 : 3, inDataSize, outDataSize, outData);
        case kAudioDevicePropertyStreams: return micList((const AudioObjectID[]){kInStream}, output ? 0 : 1, inDataSize, outDataSize, outData);
        case kAudioObjectPropertyControlList: return micList((const AudioObjectID[]){kInVolume, kInMute}, output ? 0 : 2, inDataSize, outDataSize, outData);
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kInStream:
        switch (s) {
        case kAudioObjectPropertyName: REPLY_STR("Microphone");
        case kAudioStreamPropertyIsActive: REPLY(UInt32, 1);
        case kAudioStreamPropertyDirection: REPLY(UInt32, 1);
        case kAudioStreamPropertyTerminalType: REPLY(UInt32, kAudioStreamTerminalTypeMicrophone);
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
    default:                                                // the two controls
        if (s == kAudioControlPropertyScope) REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeInput);
        if (s == kAudioControlPropertyElement) REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        if (o == kInMute) {
            if (s == kAudioBooleanControlPropertyValue) REPLY(UInt32, atomic_load(&gInMuted));
            return kAudioHardwareUnknownPropertyError;
        }
        switch (s) {
        case kAudioLevelControlPropertyScalarValue: REPLY(Float32, atomic_load(&gInVolume));
        case kAudioLevelControlPropertyDecibelValue: REPLY(Float32, mic_to_db(atomic_load(&gInVolume)));
        case kAudioLevelControlPropertyDecibelRange: REPLY(AudioValueRange, ((AudioValueRange){MIC_MIN_DB, MIC_MAX_DB}));
        case kAudioLevelControlPropertyConvertScalarToDecibels:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = mic_to_db(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = mic_to_scalar(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        default: return kAudioHardwareUnknownPropertyError;
        }
    }
}

// The time line of the speakers; the stamps begin where the recording does (see gZeroOrigin).
static OSStatus micStart(void) {
    OSStatus r = 0;
    pthread_mutex_lock(&gLock);
    if (!haveMic()) r = kAudioHardwareNotRunningError;
    else if (!gInUsers) {
        if (call(ShengAudioStartInput) != KERN_SUCCESS) r = kAudioHardwareNotRunningError;
        else {
            const uint64_t host = mach_absolute_time(), anchor = gControl->in_anchor_host;
            gInOrigin = host > anchor ? (uint64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
            gInSeed++;
        }
    }
    if (!r) gInUsers++;
    pthread_mutex_unlock(&gLock);
    return r;
}
static OSStatus micStop(void) {
    pthread_mutex_lock(&gLock);
    if (gInUsers && --gInUsers == 0) (void)call(ShengAudioStopInput);
    pthread_mutex_unlock(&gLock);
    return 0;
}
static OSStatus micZero(Float64 *sampleTime, UInt64 *hostTime, UInt64 *seed) {
    if (!haveMic()) return kAudioHardwareNotRunningError;
    const uint64_t now = mach_absolute_time();
    const Float64 period = gHostTicksPerFrame * gZeroPeriod;
    const uint64_t origin = gControl->in_anchor_host + (uint64_t)((Float64)gInOrigin * gHostTicksPerFrame);
    const uint64_t wraps = now > origin ? (uint64_t)((Float64)(now - origin) / period) : 0;
    *sampleTime = (Float64)(gInOrigin + wraps * gZeroPeriod);
    *hostTime = origin + (uint64_t)((Float64)wraps * period);
    *seed = 1 + gInSeed;
    return 0;
}
static void micRead(UInt32 frames, const AudioServerPlugInIOCycleInfo *info, void *buffer) {
    static _Thread_local Float32 from = -1.0f;
    const Float32 to = mic_gain(atomic_load(&gInVolume), atomic_load(&gInMuted) != 0);
    if (from < 0) from = to;
    const uint64_t host = mach_absolute_time(), anchor = gControl->in_anchor_host, t = (uint64_t)info->mInputTime.mSampleTime;
    const int64_t nowFrames = host > anchor ? (int64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
    const uint64_t written = __atomic_load_n(&gControl->in_written, __ATOMIC_ACQUIRE);
    const uint32_t missing = mic_read(gIn, SHENG_AUDIO_RING_FRAMES, written, t, buffer, frames, &from, to);
    ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
    // Before the first buffer has come there is nothing to miss.
    if (missing && t >= written && written + SHENG_AUDIO_RATE > t) diag->in_misses += 1;
    const int32_t behind = (int32_t)(nowFrames - (int64_t)(t + frames));
    if (!diag->behind_max || behind < diag->behind_min) diag->behind_min = behind;
    if (!diag->behind_max || behind > diag->behind_max) diag->behind_max = behind;
}
