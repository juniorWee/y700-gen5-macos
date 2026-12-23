/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The monitor on the USB-C connector as a third device of the plug-in, named after it (22), with a stereo output stream (23), its volume (25)
 * and mute (27). Part of ShengAudioPlugIn.c, which hands every call for these objects to a function here.
 *
 * It is there while a monitor that takes sound is plugged in (ShengAudioMonitor.plugged) and gone within a second after it left: macOS then
 * plays to the speakers again by itself, and to the monitor again when it is back, for its name for macOS (the UID) is made of the maker's
 * letters and the product number. The kernel cannot call, so the plug-in looks once a second, and only when the kernel says there is such a
 * path (ShengAudioMonitorPath).
 *
 * The speakers' effect is not applied, and nothing of theirs is written: this device has its own page and ring. */
enum {kMonitorDevice = 22, kMonitorStream = 23, kMonitorVolume = 25, kMonitorMute = 27};

static ShengAudioMonitor *gMonitor;                         // the page; set once
static int16_t *gMonitorRing;
static _Atomic(UInt32) gMonitorPlug;                        // the plug's number while there is a device
static CFStringRef gMonitorName, gMonitorUID, gMonitorModelUID;     // with the lock held
static UInt32 gMonitorUsers, gMonitorLead;
static uint64_t gMonitorOrigin, gMonitorSeed;
static _Atomic(Float32) gMonitorLevel = 1.0f;               // the monitor has a volume of its own, too
static _Atomic(UInt32) gMonitorMuted = 0;

static Boolean haveMonitor(void) {return atomic_load_explicit(&gMonitorPlug, memory_order_acquire) != 0;}

// With the lock held. True when the device has come or gone.
static Boolean monitorChange(void) {
    if (!gMonitor) {
        void *page = NULL, *ring = NULL;
        if (mapType(ShengAudioMemoryMonitor, &page) || ((ShengAudioMonitor *)page)->magic != SHENG_AUDIO_MONITOR_MAGIC ||
            ((ShengAudioMonitor *)page)->rate != SHENG_AUDIO_RATE || ((ShengAudioMonitor *)page)->ring_frames != SHENG_AUDIO_RING_FRAMES ||
            mapType(ShengAudioMemoryMonitorOutput, &ring)) return false;
        gMonitorRing = ring;
        gMonitor = page;
    }
    const UInt32 plug = __atomic_load_n(&gMonitor->plugged, __ATOMIC_ACQUIRE), have = atomic_load(&gMonitorPlug);
    if (plug == have) return false;
    if (have) {                                             // gone, or another one already: that one comes with the next look
        atomic_store_explicit(&gMonitorPlug, 0, memory_order_release);
        if (gMonitorUsers) (void)call(ShengAudioStopMonitor);
        gMonitorUsers = 0;
        return true;
    }
    char name[sizeof gMonitor->name], maker[sizeof gMonitor->maker];
    memcpy(name, (const void *)gMonitor->name, sizeof name);
    memcpy(maker, (const void *)gMonitor->maker, sizeof maker);
    name[sizeof name - 1] = maker[sizeof maker - 1] = 0;
    const UInt32 product = gMonitor->product;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (gMonitor->plugged != plug) return false;            // changed while it was read
    if (gMonitorName) {CFRelease(gMonitorName); CFRelease(gMonitorUID); CFRelease(gMonitorModelUID);}
    gMonitorName = CFStringCreateWithCString(NULL, name[0] ? name : "DisplayPort", kCFStringEncodingISOLatin1);
    gMonitorUID = CFStringCreateWithFormat(NULL, NULL, CFSTR("BaldurMonitor-%s-%04x"), maker, (unsigned)product);
    gMonitorModelUID = CFStringCreateWithFormat(NULL, NULL, CFSTR("BaldurMonitorModel-%s-%04x"), maker, (unsigned)product);
    gMonitorLead = gMonitor->lead_frames;
    atomic_store_explicit(&gMonitorPlug, plug, memory_order_release);
    return true;
}
static void monitorLook(void *context) {
    pthread_mutex_lock(&gLock);
    const Boolean changed = monitorChange();
    pthread_mutex_unlock(&gLock);
    if (changed) {
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: monitor %{public}s", haveMonitor() ? "came, device announced" : "left, device taken away");
        const AudioObjectPropertyAddress lists[2] = {
            {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
            {kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
        gHost->PropertiesChanged(gHost, kPlugIn, 2, lists);
    }
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), context, monitorLook);
}
// The service has just been connected, with the lock held.
static void monitorExpect(void) {
    if (!(__atomic_load_n(&gControl->state, __ATOMIC_ACQUIRE) & ShengAudioMonitorPath)) return;
    (void)monitorChange();
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, monitorLook);
}

// The plug-in's own lists: the devices there are.
static UInt32 devices(AudioObjectID *list) {
    UInt32 n = 0;
    list[n++] = kDevice;
    if (haveMic()) list[n++] = kMicDevice;
    if (haveMonitor()) list[n++] = kMonitorDevice;
    return n;
}
// For the plug-in's kAudioPlugInPropertyTranslateUIDToDevice.
static Boolean monitorIs(CFStringRef uid) {
    pthread_mutex_lock(&gLock);
    const Boolean same = haveMonitor() && uid && gMonitorUID && CFStringCompare(uid, gMonitorUID, 0) == kCFCompareEqualTo;
    pthread_mutex_unlock(&gLock);
    return same;
}
// These answers are retained for the caller; GetPropertyDataSize() lets go of them again.
static Boolean monitorString(AudioObjectID o, AudioObjectPropertySelector s) {
    return o == kMonitorDevice && (s == kAudioObjectPropertyName || s == kAudioObjectPropertyModelName || s == kAudioDevicePropertyDeviceUID || s == kAudioDevicePropertyModelUID);
}

static Boolean monitorSettable(AudioObjectID o, AudioObjectPropertySelector s) {
    return (o == kMonitorVolume && (s == kAudioLevelControlPropertyScalarValue || s == kAudioLevelControlPropertyDecibelValue)) ||
           (o == kMonitorMute && s == kAudioBooleanControlPropertyValue) ||
           (o == kMonitorStream && (s == kAudioStreamPropertyVirtualFormat || s == kAudioStreamPropertyPhysicalFormat || s == kAudioStreamPropertyIsActive)) ||
           (o == kMonitorDevice && s == kAudioDevicePropertyNominalSampleRate);
}

static OSStatus monitorSet(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 size, const void *data) {
    const AudioObjectPropertySelector s = a->mSelector;
    if (!haveMonitor()) return kAudioHardwareBadObjectError;
    if (!monitorSettable(o, s)) return kAudioHardwareUnknownPropertyError;
    if (o == kMonitorVolume) {
        if (size < sizeof(Float32) || !data) return kAudioHardwareBadPropertySizeError;
        Float32 v = *(const Float32 *)data;
        if (!isfinite(v)) return kAudioHardwareIllegalOperationError;
        if (s == kAudioLevelControlPropertyDecibelValue) v = sheng_volume_to_scalar(v);
        atomic_store(&gMonitorLevel, v < 0 ? 0 : v > 1 ? 1 : v);
        const AudioObjectPropertyAddress changed[2] = {
            {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
            {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
        gHost->PropertiesChanged(gHost, kMonitorVolume, 2, changed);
        return 0;
    }
    if (o == kMonitorMute) {
        if (size < sizeof(UInt32) || !data) return kAudioHardwareBadPropertySizeError;
        const UInt32 muted = *(const UInt32 *)data ? 1u : 0u;
        if (atomic_exchange(&gMonitorMuted, muted) != muted) {
            __atomic_store_n(&gMonitor->muted, muted, __ATOMIC_RELEASE);
            const AudioObjectPropertyAddress changed = {kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            gHost->PropertiesChanged(gHost, kMonitorMute, 1, &changed);
        }
        return 0;
    }
    if (!data) return kAudioHardwareBadPropertySizeError;
    if (s == kAudioStreamPropertyIsActive) return size >= sizeof(UInt32) ? 0 : kAudioHardwareBadPropertySizeError;
    if (o == kMonitorStream) {
        const AudioStreamBasicDescription *f = data;
        return size >= sizeof *f && f->mSampleRate == kRate && f->mChannelsPerFrame == 2 ? 0 : kAudioDeviceUnsupportedFormatError;
    }
    return size >= sizeof(Float64) && *(const Float64 *)data == kRate ? 0 : kAudioDeviceUnsupportedFormatError;
}

static OSStatus monitorProperty(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 inDataSize, UInt32 *outDataSize, void *outData) {
    const AudioObjectPropertySelector s = a->mSelector;
    const Boolean input = a->mScope == kAudioObjectPropertyScopeInput;
    if (!haveMonitor() || (o != kMonitorDevice && o != kMonitorStream && o != kMonitorVolume && o != kMonitorMute)) return kAudioHardwareBadObjectError;
    if (s == kAudioObjectPropertyCustomPropertyInfoList || (s == 'taps' && o == kMonitorStream) || (s == kAudioObjectPropertyOwnedObjects && o != kMonitorDevice)) {
        *outDataSize = 0;                                   // asked of every object, as for the microphones
        return 0;
    }
    if (monitorString(o, s)) {
        if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
        pthread_mutex_lock(&gLock);
        const CFStringRef text = s == kAudioDevicePropertyDeviceUID ? gMonitorUID : s == kAudioDevicePropertyModelUID ? gMonitorModelUID : gMonitorName;
        *(CFStringRef *)outData = text ? CFRetain(text) : NULL;
        pthread_mutex_unlock(&gLock);
        *outDataSize = sizeof(CFStringRef);
        return *(CFStringRef *)outData ? 0 : kAudioHardwareUnspecifiedError;
    }
    if (s == kAudioObjectPropertyBaseClass)
        REPLY(AudioClassID, o == kMonitorVolume ? kAudioLevelControlClassID : o == kMonitorMute ? kAudioBooleanControlClassID : kAudioObjectClassID);
    if (s == kAudioObjectPropertyClass)
        REPLY(AudioClassID, o == kMonitorDevice ? kAudioDeviceClassID : o == kMonitorStream ? kAudioStreamClassID : o == kMonitorVolume ? kAudioVolumeControlClassID : kAudioMuteControlClassID);
    if (s == kAudioObjectPropertyOwner) REPLY(AudioObjectID, o == kMonitorDevice ? kPlugIn : kMonitorDevice);
    switch (o) {
    case kMonitorDevice:
        switch (s) {
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioObjectPropertySerialNumber: REPLY_STR("0003");       // never the monitor's own
        case kAudioObjectPropertyFirmwareVersion: REPLY_STR("1.0");
        case kAudioObjectPropertyElementName: REPLY_STR("");
        case kAudioObjectPropertyIdentify: REPLY(UInt32, 0);
        case 'accs': REPLY(UInt32, 0);
        case 'auto': REPLY(UInt32, 0);
        case kAudioDevicePropertyConfigurationApplication: REPLY_STR("com.apple.Preferences");
        case kAudioDevicePropertyTransportType: REPLY(UInt32, kAudioDeviceTransportTypeDisplayPort);
        case kAudioDevicePropertyRelatedDevices: REPLY(AudioObjectID, kMonitorDevice);
        case kAudioDevicePropertyClockDomain: REPLY(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive: REPLY(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning: REPLY(UInt32, gMonitorUsers > 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice: REPLY(UInt32, !input);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: REPLY(UInt32, !input);
        case kAudioDevicePropertyLatency: REPLY(UInt32, input ? 0 : periodFrames());        // DSP and monitor: an estimate
        case kAudioDevicePropertySafetyOffset: REPLY(UInt32, input ? 0 : gMonitorLead);     // as it was when the device came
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
        case kAudioObjectPropertyOwnedObjects:
            return micList((const AudioObjectID[]){kMonitorStream, kMonitorVolume, kMonitorMute}, input ? 0 : 3, inDataSize, outDataSize, outData);
        case kAudioDevicePropertyStreams: return micList((const AudioObjectID[]){kMonitorStream}, input ? 0 : 1, inDataSize, outDataSize, outData);
        case kAudioObjectPropertyControlList: return micList((const AudioObjectID[]){kMonitorVolume, kMonitorMute}, input ? 0 : 2, inDataSize, outDataSize, outData);
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kMonitorStream:
        switch (s) {
        case kAudioObjectPropertyName: REPLY_STR("DisplayPort");
        case kAudioStreamPropertyIsActive: REPLY(UInt32, 1);
        case kAudioStreamPropertyDirection: REPLY(UInt32, 0);
        case kAudioStreamPropertyTerminalType: REPLY(UInt32, kAudioStreamTerminalTypeDisplayPort);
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
        if (s == kAudioControlPropertyScope) REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeOutput);
        if (s == kAudioControlPropertyElement) REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        if (o == kMonitorMute) {
            if (s == kAudioBooleanControlPropertyValue) REPLY(UInt32, atomic_load(&gMonitorMuted));
            return kAudioHardwareUnknownPropertyError;
        }
        switch (s) {
        case kAudioLevelControlPropertyScalarValue: REPLY(Float32, atomic_load(&gMonitorLevel));
        case kAudioLevelControlPropertyDecibelValue: REPLY(Float32, sheng_volume_to_db(atomic_load(&gMonitorLevel)));
        case kAudioLevelControlPropertyDecibelRange: REPLY(AudioValueRange, ((AudioValueRange){SHENG_VOLUME_MIN_DB, 0.0}));
        case kAudioLevelControlPropertyConvertScalarToDecibels:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = sheng_volume_to_db(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = sheng_volume_to_scalar(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        default: return kAudioHardwareUnknownPropertyError;
        }
    }
}

// As the microphones: the time line of the speakers, stamps from the frame IO started on.
static OSStatus monitorStart(void) {
    OSStatus r = 0;
    pthread_mutex_lock(&gLock);
    if (!haveMonitor()) r = kAudioHardwareNotRunningError;
    else if (!gMonitorUsers) {
        if (call(ShengAudioStartMonitor) != KERN_SUCCESS) r = kAudioHardwareNotRunningError;
        else {
            const uint64_t host = mach_absolute_time(), anchor = gMonitor->anchor_host;
            gMonitorOrigin = host > anchor ? (uint64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
            gMonitorSeed++;
        }
    }
    if (!r) gMonitorUsers++;
    pthread_mutex_unlock(&gLock);
    return r;
}
static OSStatus monitorStop(void) {
    pthread_mutex_lock(&gLock);
    if (gMonitorUsers && --gMonitorUsers == 0) (void)call(ShengAudioStopMonitor);
    pthread_mutex_unlock(&gLock);
    return 0;
}
static OSStatus monitorZero(Float64 *sampleTime, UInt64 *hostTime, UInt64 *seed) {
    if (!haveMonitor()) return kAudioHardwareNotRunningError;
    const uint64_t now = mach_absolute_time();
    const Float64 period = gHostTicksPerFrame * gZeroPeriod;
    const uint64_t origin = gMonitor->anchor_host + (uint64_t)((Float64)gMonitorOrigin * gHostTicksPerFrame);
    const uint64_t wraps = now > origin ? (uint64_t)((Float64)(now - origin) / period) : 0;
    *sampleTime = (Float64)(gMonitorOrigin + wraps * gZeroPeriod);
    *hostTime = origin + (uint64_t)((Float64)wraps * period);
    *seed = 1 + gMonitorSeed;
    return 0;
}
// Added to what the ring holds, like the speakers' writes: the audio server may run several IO contexts. What the kernel has already taken is
// left alone, or it would be heard one turn of the ring later.
static void monitorWrite(UInt32 client, UInt32 frames, const AudioServerPlugInIOCycleInfo *info, const Float32 *src) {
    static _Thread_local Float32 from = -1.0f;
    const Float32 level = atomic_load(&gMonitorLevel);
    const Float32 to = level <= 0 || atomic_load(&gMonitorMuted) ? 0 : powf(10.0f, sheng_volume_to_db(level) / 20.0f);
    if (from < 0) from = to;
    const Float32 start = from;
    from = frames >= 480 ? to : start + (to - start) * (Float32)frames / 480.0f;
    uint64_t t = (uint64_t)info->mOutputTime.mSampleTime;
    const uint64_t consumed = __atomic_load_n(&gMonitor->consumed, __ATOMIC_ACQUIRE);
    uint32_t dropped = 0;
    for (UInt32 i = 0; i < frames; ++i, ++t) {
        if (t < consumed) {++dropped; continue;}
        int16_t *dst = gMonitorRing + 2 * (t % SHENG_AUDIO_RING_FRAMES);
        const Float32 ramp = (Float32)(i + 1) / 480.0f, g = ramp >= 1 ? to : start + (to - start) * ramp;
        const uint32_t seed = sheng_audio_hash((uint32_t)t ^ (uint32_t)(t >> 32) ^ client);
        dst[0] = sheng_audio_quantize(dst[0] / 32767.0f + src[2 * i] * g, seed, src[2 * i] != 0 && g > 0);
        dst[1] = sheng_audio_quantize(dst[1] / 32767.0f + src[2 * i + 1] * g, seed ^ 0x9e3779b9u, src[2 * i + 1] != 0 && g > 0);
    }
    if (dropped) gMonitor->late_drops = gMonitor->late_drops + dropped;
    if (t > gMonitor->written) __atomic_store_n(&gMonitor->written, t, __ATOMIC_RELEASE);
    gMonitor->written_host = mach_absolute_time();
}
