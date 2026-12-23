// SPDX-License-Identifier: BSD-2-Clause-Patent
// The TB323FU's cameras for macOS: a CoreMediaIO camera extension. It takes raw frames from the kernel's BaldurCamera service, makes pictures of
// them (BaldurCameraIsp.h) and hands them to CoreMediaIO, which gives them to FaceTime, Photo Booth, QuickTime and browsers and asks the user's
// permission for each of them. A sensor has power only between startStream and stopStream, that is while some program shows its picture.
//
// Form and lessons (a daemon instead of an activated system extension, 24 buffers, the discontinuity flags, the provider that must be held):
// yzddmr6's OnePlus Pad 2 Pro port, userland/camera-extension.
#import <CoreMedia/CoreMedia.h>
#import <CoreMediaIO/CoreMediaIO.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <mach/mach_time.h>
#import <os/log.h>
#import <stdatomic.h>

#include "BaldurCameraAbi.h"
#include "BaldurCameraIsp.h"

#if __has_include("BaldurCameraTuning.h")
#include "BaldurCameraTuning.h"                                     // made at build time: kTuning, kTuned = 1
#else
enum { kTuned = 0 };
#define kPlainMatrix {1.6f, -0.4f, -0.2f, -0.3f, 1.5f, -0.2f, -0.2f, -0.6f, 1.8f}
static const IspTuning kTuning[kBaldurCameraCount] = {              // neutral guesses, no lens shading
    {{2, 1.5f}, {kPlainMatrix, kPlainMatrix, kPlainMatrix, kPlainMatrix}, {{0}}},
    {{1.6f, 1.5f}, {kPlainMatrix, kPlainMatrix, kPlainMatrix, kPlainMatrix}, {{0}}},
};
#endif

enum { kFps = 30, kPoolBuffers = 24, kStrips = 6 };

static os_log_t gLog;

static const struct {uint32_t width, height; OSType format;} kFormats[] = {
    {1280, 720, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange}, {1920, 1080, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange},
    {1280, 960, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange}, {640, 480, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange},
    {1280, 720, kCVPixelFormatType_32BGRA},                       {640, 480, kCVPixelFormatType_32BGRA},
};
enum { kFormatCount = sizeof kFormats / sizeof kFormats[0] };

static NSError *failure(OSStatus status) {return [NSError errorWithDomain:NSOSStatusErrorDomain code:status userInfo:nil];}

static uint64_t nanoseconds(uint64_t ticks)
{
    mach_timebase_info_data_t base = {0, 0};
    mach_timebase_info(&base);
    return base.denom ? (uint64_t)((__uint128_t)ticks * base.numer / base.denom) : ticks;
}

// ---- kernel ---------------------------------------------------------------------------------------------------------------------------
static io_connect_t openCamera(void)
{
    io_connect_t connection = IO_OBJECT_NULL;
    const io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(kBaldurCameraService));
    if (!service) return IO_OBJECT_NULL;
    const kern_return_t result = IOServiceOpen(service, mach_task_self(), 0, &connection);
    IOObjectRelease(service);
    if (result) os_log_error(gLog, "the kernel's camera service refuses: %#x", result);
    return result ? IO_OBJECT_NULL : connection;
}

static BOOL sound(const BaldurCameraFrame *f, size_t size, mach_vm_size_t mapped, uint32_t slotBytes)
{
    return size == sizeof *f && f->abi == kBaldurCameraAbi && f->slot < kBaldurCameraSlots && f->width >= 64 && f->height >= 64 && !(f->width & 7) && !(f->height & 3) &&
           f->bayer < 4 && f->black < 1000 && f->stride >= f->width / 4 * 5 && (uint64_t)f->stride * f->height == f->bytes && (uint64_t)f->bytes + kIspMargin <= slotBytes &&
           ((uint64_t)f->slot + 1) * slotBytes <= mapped;
}

// ---- stream ---------------------------------------------------------------------------------------------------------------------------
@interface BaldurStream : NSObject <CMIOExtensionStreamSource>
@property(nonatomic, strong) CMIOExtensionStream *stream;
- (instancetype)initWithName:(NSString *)name identifier:(NSUUID *)identifier camera:(uint32_t)camera;
@end

@implementation BaldurStream {
    uint32_t _camera;
    NSArray<CMIOExtensionStreamFormat *> *_formats;
    CMFormatDescriptionRef _description[kFormatCount];
    CVPixelBufferPoolRef _pool[kFormatCount];
    _Atomic(uint32_t) _format;
    _Atomic(uint64_t) _run;                                         // the running loop's number, 0: none
    uint64_t _lastRun;
    dispatch_queue_t _queue, _strips;
    dispatch_group_t _busy;
}

- (instancetype)initWithName:(NSString *)name identifier:(NSUUID *)identifier camera:(uint32_t)camera
{
    self = [super init];
    if (!self) return nil;
    _camera = camera;
    _queue = dispatch_queue_create("org.baldur.camera.frames", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
    _strips = dispatch_queue_create("org.baldur.camera.strips", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_CONCURRENT, QOS_CLASS_USER_INITIATED, 0));
    _busy = dispatch_group_create();
    NSDictionary *colours = @{
        (__bridge NSString *)kCMFormatDescriptionExtension_ColorPrimaries : (__bridge NSString *)kCMFormatDescriptionColorPrimaries_ITU_R_709_2,
        (__bridge NSString *)kCMFormatDescriptionExtension_TransferFunction : (__bridge NSString *)kCMFormatDescriptionTransferFunction_ITU_R_709_2,
        (__bridge NSString *)kCMFormatDescriptionExtension_YCbCrMatrix : (__bridge NSString *)kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2,
    };
    NSMutableArray<CMIOExtensionStreamFormat *> *formats = [NSMutableArray array];
    const CMTime frame = CMTimeMake(1, kFps);
    for (unsigned i = 0; i < kFormatCount; ++i) {
        const BOOL bgra = kFormats[i].format == kCVPixelFormatType_32BGRA;
        if (CMVideoFormatDescriptionCreate(kCFAllocatorDefault, kFormats[i].format, (int32_t)kFormats[i].width, (int32_t)kFormats[i].height,
                                           bgra ? NULL : (__bridge CFDictionaryRef)colours, &_description[i])) return nil;
        NSDictionary *buffers = @{(__bridge NSString *)kCVPixelBufferPoolMinimumBufferCountKey : @(kPoolBuffers)};
        NSDictionary *each = @{
            (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey : @(kFormats[i].format),
            (__bridge NSString *)kCVPixelBufferWidthKey : @(kFormats[i].width),
            (__bridge NSString *)kCVPixelBufferHeightKey : @(kFormats[i].height),
            (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey : @{},
        };
        if (CVPixelBufferPoolCreate(kCFAllocatorDefault, (__bridge CFDictionaryRef)buffers, (__bridge CFDictionaryRef)each, &_pool[i])) return nil;
        [formats addObject:[CMIOExtensionStreamFormat streamFormatWithFormatDescription:_description[i] maxFrameDuration:frame minFrameDuration:frame validFrameDurations:nil]];
    }
    _formats = formats;
    _stream = [CMIOExtensionStream streamWithLocalizedName:name streamID:identifier direction:CMIOExtensionStreamDirectionSource
                                                 clockType:CMIOExtensionStreamClockTypeHostTime source:self];
    return self;
}

- (void)dealloc
{
    for (unsigned i = 0; i < kFormatCount; ++i) {
        if (_description[i]) CFRelease(_description[i]);
        if (_pool[i]) CVPixelBufferPoolRelease(_pool[i]);
    }
}

- (NSArray<CMIOExtensionStreamFormat *> *)formats {return _formats;}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:CMIOExtensionPropertyStreamActiveFormatIndex, CMIOExtensionPropertyStreamFrameDuration, CMIOExtensionPropertyStreamMaxFrameDuration, nil];
}

- (CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties error:(NSError **)error
{
    (void)error;
    CMIOExtensionStreamProperties *answer = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
    NSDictionary *frame = CFBridgingRelease(CMTimeCopyAsDictionary(CMTimeMake(1, kFps), kCFAllocatorDefault));
    if ([properties containsObject:CMIOExtensionPropertyStreamActiveFormatIndex]) answer.activeFormatIndex = @(atomic_load(&_format));
    if ([properties containsObject:CMIOExtensionPropertyStreamFrameDuration]) answer.frameDuration = frame;
    if ([properties containsObject:CMIOExtensionPropertyStreamMaxFrameDuration]) answer.maxFrameDuration = frame;
    return answer;
}

// The sensors send 30 pictures a second, whatever is asked for; other durations are accepted and stay without effect.
- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)properties error:(NSError **)error
{
    if (!properties.activeFormatIndex) return YES;
    const NSInteger wanted = properties.activeFormatIndex.integerValue;
    if (wanted < 0 || wanted >= kFormatCount) {
        if (error) *error = failure(paramErr);
        return NO;
    }
    atomic_store(&_format, (uint32_t)wanted);
    [self.stream notifyPropertiesChanged:@{CMIOExtensionPropertyStreamActiveFormatIndex : [CMIOExtensionPropertyState propertyStateWithValue:@(wanted)]}];
    return YES;
}

// Whether the program may see pictures at all is asked and decided by CoreMediaIO before this.
- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client
{
    (void)client;
    return YES;
}

- (BOOL)runs:(uint64_t)run {return atomic_load(&_run) == run;}

- (BOOL)rest:(uint32_t)ms run:(uint64_t)run
{
    for (; ms && [self runs:run]; ms -= ms < 50 ? ms : 50) usleep(50000);
    return [self runs:run];
}

// One raw frame into a buffer of the pool. NULL: this one is left out (the pool is empty when programs hold on to too many).
- (CVPixelBufferRef)pictureOf:(const BaldurCameraFrame *)f at:(const uint8_t *)raw format:(uint32_t)format state:(IspState *)state CF_RETURNS_RETAINED
{
    CVPixelBufferRef buffer = NULL;
    NSDictionary *limit = @{(__bridge NSString *)kCVPixelBufferPoolAllocationThresholdKey : @(kPoolBuffers)};
    if (CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(kCFAllocatorDefault, _pool[format], (__bridge CFDictionaryRef)limit, &buffer) || !buffer) return NULL;
    if (CVPixelBufferLockBaseAddress(buffer, 0)) {
        CVPixelBufferRelease(buffer);
        return NULL;
    }
    const BOOL bgra = kFormats[format].format == kCVPixelFormatType_32BGRA;
    IspOut out = {{NULL, NULL}, {0, 0}, kFormats[format].width, kFormats[format].height, bgra};
    if (bgra) {
        out.plane[0] = CVPixelBufferGetBaseAddress(buffer);
        out.stride[0] = CVPixelBufferGetBytesPerRow(buffer);
    } else {
        for (unsigned i = 0; i < 2; ++i) {
            out.plane[i] = CVPixelBufferGetBaseAddressOfPlane(buffer, i);
            out.stride[i] = CVPixelBufferGetBytesPerRowOfPlane(buffer, i);
        }
        CVBufferSetAttachment(buffer, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(buffer, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(buffer, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    }
    const IspIn in = {raw, f->width, f->height, f->stride, f->black, (int)f->bayer, f->turn == 2, (f->flags & kBaldurCameraPattern) != 0, f->gain / 256.0f};
    IspJob job;
    BOOL good = !ispPrepare(&job, &kTuning[_camera], state, &in, &out);
    if (good) {
        const IspJob *shared = &job;
        _Atomic(int) bad = 0, *failed = &bad;
        const uint32_t rows = (out.height / kStrips + 15) & ~15u;
        dispatch_apply(kStrips, _strips, ^(size_t n) {
            const uint32_t from = (uint32_t)n * rows, to = from + rows;
            if (from < shared->out.height && ispRows(shared, from, to < shared->out.height ? to : shared->out.height)) atomic_store(failed, 1);
        });
        good = !atomic_load(&bad);
        if (good) ispDone(&job);
    }
    CVPixelBufferUnlockBaseAddress(buffer, 0);
    if (good) return buffer;
    CVPixelBufferRelease(buffer);
    return NULL;
}

// From one start of the sensor to its stop. YES: it ended by itself and may be tried again.
- (BOOL)session:(uint64_t)run last:(uint64_t *)last
{
    const io_connect_t camera = openCamera();
    if (!camera) return NO;
    BaldurCameraInfoReply info = {0};
    size_t size = sizeof info;
    kern_return_t result = IOConnectCallMethod(camera, kBaldurCameraInfo, NULL, 0, NULL, 0, NULL, NULL, &info, &size);
    const uint64_t which = _camera;
    // The other camera may be on its way down.
    if (!result) for (unsigned i = 0; i < 16; ++i) {
        result = IOConnectCallScalarMethod(camera, kBaldurCameraStart, &which, 1, NULL, NULL);
        if (result != kIOReturnBusy || ![self rest:250 run:run]) break;
    }
    mach_vm_address_t frames = 0;
    mach_vm_size_t mapped = 0;
    if (!result) result = IOConnectMapMemory64(camera, 0, mach_task_self(), &frames, &mapped, kIOMapAnywhere | kIOMapReadOnly);
    if (result) os_log_error(gLog, "camera %u does not start: %#x", _camera, result);
    else os_log(gLog, "camera %u is on", _camera);

    IspState state = {.begun = 0};
    uint32_t sequence = 0, sent = 0, left = 0;
    BOOL missing = NO, again = NO;
    while (!result && [self runs:run]) {
        @autoreleasepool {
            BaldurCameraFrame f = {0};
            const uint64_t ask[2] = {sequence, 250};
            size = sizeof f;
            const kern_return_t got = IOConnectCallMethod(camera, kBaldurCameraWait, ask, 2, NULL, 0, NULL, NULL, &f, &size);
            if (got == kIOReturnTimeout) continue;
            if (got) {
                os_log_error(gLog, "camera %u gives no more frames: %#x", _camera, got);
                again = YES;
                break;
            }
            if (!sound(&f, size, mapped, info.slotBytes)) {
                os_log_error(gLog, "camera %u gave a frame that makes no sense", _camera);
                break;
            }
            if (sequence && f.sequence != sequence + 1) missing = YES;
            sequence = f.sequence;
            const uint32_t format = atomic_load(&_format);
            CVPixelBufferRef buffer = [self pictureOf:&f at:(const uint8_t *)frames + (size_t)f.slot * info.slotBytes format:format state:&state];
            CMSampleBufferRef sample = NULL;
            uint64_t time = nanoseconds(f.start);
            if (time <= *last) time = *last + 1000;
            if (buffer) {
                const CMSampleTimingInfo timing = {CMTimeMake(1, kFps), CMTimeMake((int64_t)time, 1000000000), kCMTimeInvalid};
                (void)CMSampleBufferCreateForImageBuffer(kCFAllocatorDefault, buffer, true, NULL, NULL, _description[format], &timing, &sample);
                CVPixelBufferRelease(buffer);
            }
            if (!sample) {
                missing = YES;
                ++left;
                continue;
            }
            CMIOExtensionStreamDiscontinuityFlags flags = CMIOExtensionStreamDiscontinuityFlagNone;
            if (!sent) flags |= CMIOExtensionStreamDiscontinuityFlagTime;
            if (missing) flags |= CMIOExtensionStreamDiscontinuityFlagSampleDropped;
            [self.stream sendSampleBuffer:sample discontinuity:flags hostTimeInNanoseconds:time];
            CFRelease(sample);
            *last = time;
            missing = NO;
            ++sent;
        }
    }
    result = IOConnectCallScalarMethod(camera, kBaldurCameraStop, NULL, 0, NULL, NULL);
    if (frames) IOConnectUnmapMemory64(camera, 0, mach_task_self(), frames);
    IOServiceClose(camera);                                         // switches the sensor off even if the stop failed
    ispFree(&state);
    os_log(gLog, "camera %u is off (%#x): %u pictures, %u left out", _camera, result, sent, left);
    return again;
}

- (BOOL)startStreamAndReturnError:(NSError **)error
{
    (void)error;
    @synchronized(self) {
        if (atomic_load(&_run)) return YES;
        const uint64_t run = ++_lastRun;
        atomic_store(&_run, run);
        dispatch_group_async(_busy, _queue, ^{
            uint64_t last = 0;
            for (unsigned i = 0; i < 4 && [self session:run last:&last] && [self rest:500 run:run]; ++i) {}
            uint64_t mine = run;
            atomic_compare_exchange_strong(&self->_run, &mine, 0);
        });
    }
    return YES;
}

- (BOOL)stopStreamAndReturnError:(NSError **)error
{
    @synchronized(self) {
        atomic_store(&_run, 0);
        // A start that is under way takes a second, a stop half of one; the kernel gives up waiting after 15 and 5.
        if (!dispatch_group_wait(_busy, dispatch_time(DISPATCH_TIME_NOW, 9 * (int64_t)NSEC_PER_SEC))) return YES;
    }
    os_log_error(gLog, "camera %u does not stop in time", _camera);
    if (error) *error = failure(kIOReturnTimeout);
    return NO;
}
@end

// ---- device ---------------------------------------------------------------------------------------------------------------------------
@interface BaldurDevice : NSObject <CMIOExtensionDeviceSource>
@property(nonatomic, strong) CMIOExtensionDevice *device;
@property(nonatomic, strong) BaldurStream *source;
- (instancetype)initWithName:(NSString *)name device:(NSString *)device stream:(NSString *)stream camera:(uint32_t)camera;
@end

@implementation BaldurDevice
- (instancetype)initWithName:(NSString *)name device:(NSString *)device stream:(NSString *)stream camera:(uint32_t)camera
{
    self = [super init];
    if (!self) return nil;
    _device = [CMIOExtensionDevice deviceWithLocalizedName:name deviceID:[[NSUUID alloc] initWithUUIDString:device] legacyDeviceID:device source:self];
    _source = [[BaldurStream alloc] initWithName:name identifier:[[NSUUID alloc] initWithUUIDString:stream] camera:camera];
    NSError *error = nil;
    if (_source && [_device addStream:_source.stream error:&error]) return self;
    os_log_error(gLog, "camera %u has no stream: %{public}@", camera, error);
    return nil;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:CMIOExtensionPropertyDeviceModel, CMIOExtensionPropertyDeviceTransportType, CMIOExtensionPropertyDeviceIsSuspended, nil];
}

- (CMIOExtensionDeviceProperties *)devicePropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties error:(NSError **)error
{
    (void)error;
    CMIOExtensionDeviceProperties *answer = [CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyDeviceModel]) answer.model = @"Legion Y700";
    if ([properties containsObject:CMIOExtensionPropertyDeviceTransportType]) answer.transportType = @((uint32_t)'bltn');     // built in
    if ([properties containsObject:CMIOExtensionPropertyDeviceIsSuspended]) answer.suspended = @NO;
    return answer;
}

- (BOOL)setDeviceProperties:(CMIOExtensionDeviceProperties *)properties error:(NSError **)error
{
    (void)properties;
    (void)error;
    return YES;
}
@end

// ---- provider -------------------------------------------------------------------------------------------------------------------------
@interface BaldurProvider : NSObject <CMIOExtensionProviderSource>
@property(nonatomic, strong) CMIOExtensionProvider *provider;
- (void)look;
@end

@implementation BaldurProvider {
    NSMutableArray<BaldurDevice *> *_devices;
}

- (instancetype)init
{
    self = [super init];
    if (!self) return nil;
    _devices = [NSMutableArray array];
    _provider = [CMIOExtensionProvider providerWithSource:self clientQueue:nil];
    return self;
}

// The kernel's service is there: a device for every camera that answered.
- (void)look
{
    if (_devices.count) return;
    const io_connect_t camera = openCamera();
    if (!camera) return;
    BaldurCameraInfoReply info = {0};
    size_t size = sizeof info;
    const kern_return_t result = IOConnectCallMethod(camera, kBaldurCameraInfo, NULL, 0, NULL, 0, NULL, NULL, &info, &size);
    IOServiceClose(camera);
    if (result || size != sizeof info || info.abi != kBaldurCameraAbi || info.slots != kBaldurCameraSlots) {
        os_log_error(gLog, "the kernel's camera service is another version: %#x, %u", result, info.abi);
        return;
    }
    // A service has no user: this is the language of the whole system (tune.sh copies the owner's there when none is set).
    const bool chinese = [NSLocale.preferredLanguages.firstObject hasPrefix:@"zh"];
    NSString *const names[kBaldurCameraCount] = {chinese ? @"前置摄像头" : @"Front Camera", chinese ? @"后置摄像头" : @"Rear Camera"};
    static NSString *const devices[kBaldurCameraCount] = {@"6D0C5A10-7B43-4E0B-9A51-0B5E1A7D0001", @"6D0C5A10-7B43-4E0B-9A51-0B5E1A7D0002"};
    static NSString *const streams[kBaldurCameraCount] = {@"6D0C5A10-7B43-4E0B-9A51-0B5E1A7D0101", @"6D0C5A10-7B43-4E0B-9A51-0B5E1A7D0102"};
    for (uint32_t i = 0; i < kBaldurCameraCount; ++i) {
        if (!(info.cameras >> i & 1)) continue;
        BaldurDevice *device = [[BaldurDevice alloc] initWithName:names[i] device:devices[i] stream:streams[i] camera:i];
        NSError *error = nil;
        if (device && [_provider addDevice:device.device error:&error]) [_devices addObject:device];
        else os_log_error(gLog, "camera %u is not added: %{public}@", i, error);
    }
    os_log(gLog, "%lu cameras, %{public}s", (unsigned long)_devices.count, kTuned ? "with their colours" : "WITHOUT their colours");
}

- (BOOL)connectClient:(CMIOExtensionClient *)client error:(NSError **)error
{
    (void)client;
    (void)error;
    return YES;
}
- (void)disconnectClient:(CMIOExtensionClient *)client {(void)client;}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:CMIOExtensionPropertyProviderName, CMIOExtensionPropertyProviderManufacturer, nil];
}

- (CMIOExtensionProviderProperties *)providerPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties error:(NSError **)error
{
    (void)error;
    CMIOExtensionProviderProperties *answer = [CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyProviderName]) answer.name = @"Built-in Cameras";
    if ([properties containsObject:CMIOExtensionPropertyProviderManufacturer]) answer.manufacturer = @"UniXNU";
    return answer;
}

- (BOOL)setProviderProperties:(CMIOExtensionProviderProperties *)properties error:(NSError **)error
{
    (void)properties;
    (void)error;
    return YES;
}
@end

static BaldurProvider *gProvider;                                   // CoreMediaIO holds it weakly only

static void appeared(void *context, io_iterator_t found)
{
    (void)context;
    BOOL any = NO;
    for (io_service_t service; (service = IOIteratorNext(found)); IOObjectRelease(service)) any = YES;
    if (any) [gProvider look];
}

int main(void)
{
    @autoreleasepool {
        gLog = os_log_create("org.baldur.camera", "extension");
        gProvider = [[BaldurProvider alloc] init];
        if (!gProvider.provider) {
            os_log_error(gLog, "no provider");
            return 1;
        }
        [CMIOExtensionProvider startServiceWithProvider:gProvider.provider];
        const IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
        IONotificationPortSetDispatchQueue(port, dispatch_get_main_queue());
        io_iterator_t found = IO_OBJECT_NULL;
        if (!IOServiceAddMatchingNotification(port, kIOFirstMatchNotification, IOServiceMatching(kBaldurCameraService), appeared, NULL, &found)) appeared(NULL, found);
        CFRunLoopRun();
    }
    return 0;
}
