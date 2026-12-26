// SPDX-License-Identifier: BSD-2-Clause-Patent
// What an export and a player need, for a test nobody watches (package/BaldurDesktop/lab.sh, baldur-lab-video=1). One line per result.
//   --long OUT SECONDS CLIP                    the clip again and again until it is that long, without decoding or encoding anything
//   --encode hardware|software SRC OUT [MBIT]  decodes SRC and encodes it as HEVC (10 bit stays 10 bit), with that kind of encoder and no other
//   --compare SRC NEW [DB]                     reads both back with macOS's software decoder: codec, size, count and times of the pictures, and how far
//                                              each picture is from its source (PSNR of the luma); right if none is below DB (default 30). With DB 0 the
//                                              size may be another one, and only the pictures' count, times and that they can be decoded matter
//   --meter COMMAND ...                        the watts for 5 s before and while the command runs, how long it took, its exit status
//   --layers                                   Metal's formats 540 and 543 (both planes of a picture in one texture), and a movie layer beside a plain one
// Exit status 0: right, 1: wrong, 2: could not be tried.
// The movie layer's test is after olivezane/UniXNU-caihong scripts/tablet/hdr_layer_check.m (ef9ea1e, BSD-2-Clause-Patent).
#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <VideoToolbox/VideoToolbox.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

static double now(void) {return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;}
static int fail(const char *what, NSError *error, OSStatus status)
{
    printf("FAILED: %s%s%s", what, error ? ": " : "", error ? error.localizedDescription.UTF8String : "");
    if (status) printf(" (%d)", (int)status);
    printf("\n");
    return 1;
}

static AVAssetTrack *trackOf(AVAsset *asset)
{
    __block AVAssetTrack *track = nil;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *error) {
        (void)error;
        track = tracks.firstObject;
        dispatch_semaphore_signal(done);
    }];
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * (int64_t)NSEC_PER_SEC));
    return track;
}
static AVAssetReaderTrackOutput *readerOf(AVAsset *asset, AVAssetTrack *track, NSDictionary *how, AVAssetReader *__strong *keep)
{
    AVAssetReader *reader = track ? [AVAssetReader assetReaderWithAsset:asset error:NULL] : nil;
    AVAssetReaderTrackOutput *output = reader ? [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:how] : nil;
    output.alwaysCopiesSampleData = NO;
    if (!output || ![reader canAddOutput:output]) return nil;
    [reader addOutput:output];
    *keep = reader;
    return [reader startReading] ? output : nil;
}
static bool isDeep(CMFormatDescriptionRef about)
{
    return [(__bridge NSNumber *)CMFormatDescriptionGetExtension(about, kCMFormatDescriptionExtension_BitsPerComponent) intValue] > 8;
}

// ------------------------------------------------------------------------------------------------------------------- a longer film
static int makeLong(NSString *out, double seconds, NSString *clip)
{
    AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:clip] options:nil];
    AVAssetTrack *track = trackOf(asset);
    if (!track) return fail("the clip has no picture track", nil, 0);
    AVMutableComposition *film = [AVMutableComposition composition];
    AVMutableCompositionTrack *into = [film addMutableTrackWithMediaType:AVMediaTypeVideo preferredTrackID:kCMPersistentTrackID_Invalid];
    const CMTimeRange whole = track.timeRange;
    NSError *error = nil;
    for (CMTime at = kCMTimeZero; CMTimeGetSeconds(at) < seconds; at = CMTimeAdd(at, whole.duration))
        if (![into insertTimeRange:whole ofTrack:track atTime:at error:&error]) return fail("putting the clips together", error, 0);
    [NSFileManager.defaultManager removeItemAtPath:out error:NULL];
    AVAssetExportSession *job = [AVAssetExportSession exportSessionWithAsset:film presetName:AVAssetExportPresetPassthrough];
    job.outputURL = [NSURL fileURLWithPath:out], job.outputFileType = AVFileTypeQuickTimeMovie;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [job exportAsynchronouslyWithCompletionHandler:^{dispatch_semaphore_signal(done);}];
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    if (job.status != AVAssetExportSessionStatusCompleted) return fail("writing the long film", job.error, 0);
    printf("long film: %.1f s from %s, %llu bytes\n", CMTimeGetSeconds(film.duration), clip.lastPathComponent.UTF8String,
           [NSFileManager.defaultManager attributesOfItemAtPath:out error:NULL].fileSize);
    return 0;
}

// ------------------------------------------------------------------------------------------------------------------------ encoding
@interface Queue : NSObject
@property (nonatomic, strong) NSMutableArray *samples;
@property (nonatomic, strong) NSCondition *lock;
@property (nonatomic) OSStatus status;
@property (nonatomic) size_t dropped;
@end
@implementation Queue
@end

static void encoded(void *context, void *frame, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample)
{
    (void)frame;
    Queue *queue = (__bridge Queue *)context;
    [queue.lock lock];
    if (status && !queue.status) queue.status = status;
    if (!sample || (flags & kVTEncodeInfo_FrameDropped)) ++queue.dropped;
    else [queue.samples addObject:(__bridge id)sample];
    [queue.lock signal];
    [queue.lock unlock];
}

static int encode(bool hardware, NSString *from, NSString *to, double megabits)
{
    AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:from] options:nil];
    AVAssetTrack *track = trackOf(asset);
    if (!track) return fail("the film has no picture track", nil, 0);
    CMFormatDescriptionRef about = (__bridge CMFormatDescriptionRef)track.formatDescriptions.firstObject;
    const bool deep = isDeep(about);
    const CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(about);
    const uint32_t format = deep ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    AVAssetReader *keep = nil;
    AVAssetReaderTrackOutput *pictures = readerOf(asset, track, @{(id)kCVPixelBufferPixelFormatTypeKey: @(format), (id)kCVPixelBufferIOSurfacePropertiesKey: @{}}, &keep);
    if (!pictures) return fail("reading the film", keep.error, 0);
    Queue *queue = [Queue new];
    queue.samples = [NSMutableArray array], queue.lock = [NSCondition new];
    NSDictionary *which = hardware ? @{(id)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder: @YES}
                                   : @{(id)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: @NO};
    VTCompressionSessionRef session = NULL;
    OSStatus status = VTCompressionSessionCreate(NULL, size.width, size.height, kCMVideoCodecType_HEVC, (__bridge CFDictionaryRef)which,
        (__bridge CFDictionaryRef)@{(id)kCVPixelBufferPixelFormatTypeKey: @(format)}, NULL, encoded, (__bridge void *)queue, &session);
    if (status) return fail(hardware ? "macOS gives no hardware encoder" : "macOS gives no software encoder", nil, status);
    const float rate = track.nominalFrameRate > 0 ? track.nominalFrameRate : 30;
    const struct {CFStringRef key; CFTypeRef value;} settings[] = {
        {kVTCompressionPropertyKey_ProfileLevel, deep ? kVTProfileLevel_HEVC_Main10_AutoLevel : kVTProfileLevel_HEVC_Main_AutoLevel},
        {kVTCompressionPropertyKey_AverageBitRate, (__bridge CFTypeRef)@(megabits * 1e6)}, {kVTCompressionPropertyKey_ExpectedFrameRate, (__bridge CFTypeRef)@(rate)},
        {kVTCompressionPropertyKey_MaxKeyFrameInterval, (__bridge CFTypeRef)@60}, {kVTCompressionPropertyKey_RealTime, kCFBooleanFalse},
        {kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse}};
    for (size_t i = 0; i < sizeof settings / sizeof *settings; ++i)
        if ((status = VTSessionSetProperty(session, settings[i].key, settings[i].value)))
            printf("  the encoder does not take %s (%d)\n", [(__bridge NSString *)settings[i].key UTF8String], (int)status);
    CFTypeRef name = NULL, real = NULL;
    VTSessionCopyProperty(session, kVTCompressionPropertyKey_EncoderID, NULL, &name);
    VTSessionCopyProperty(session, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder, NULL, &real);

    [NSFileManager.defaultManager removeItemAtPath:to error:NULL];
    NSError *error = nil;
    AVAssetWriter *writer = [AVAssetWriter assetWriterWithURL:[NSURL fileURLWithPath:to] fileType:AVFileTypeQuickTimeMovie error:&error];
    AVAssetWriterInput *input = nil;
    const char *trouble = NULL;
    size_t in = 0, out = 0, bytes = 0;
    const double start = now();
    for (bool more = true, finished = false; !trouble && (more || !finished || queue.samples.count);) @autoreleasepool {
        if (more) {
            CMSampleBufferRef sample = [pictures copyNextSampleBuffer];
            CVPixelBufferRef image = sample ? CMSampleBufferGetImageBuffer(sample) : NULL;
            if (image) {
                const CMTime at = CMSampleBufferGetPresentationTimeStamp(sample);
                if ((status = VTCompressionSessionEncodeFrame(session, image, at, CMTimeMakeWithSeconds(1 / rate, 90000), NULL, NULL, NULL))) trouble = "the encoder refuses a picture";
                else ++in;
            }
            if (sample) CFRelease(sample);
            more = sample != NULL;
        } else if (!finished) {
            finished = true;
            if ((status = VTCompressionSessionCompleteFrames(session, kCMTimeInvalid))) trouble = "the encoder does not finish";
        }
        [queue.lock lock];
        NSArray *ready = queue.samples.copy;
        [queue.samples removeAllObjects];
        if (queue.status && !trouble) status = queue.status, trouble = "the encoder reports an error";
        [queue.lock unlock];
        for (id one in ready) {
            CMSampleBufferRef sample = (__bridge CMSampleBufferRef)one;
            if (!input) {
                input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:nil sourceFormatHint:CMSampleBufferGetFormatDescription(sample)];
                if (!writer || ![writer canAddInput:input]) {trouble = "the pictures do not fit into a film"; break;}
                [writer addInput:input];
                [writer startWriting];
                [writer startSessionAtSourceTime:CMSampleBufferGetPresentationTimeStamp(sample)];
            }
            for (int wait = 0; !input.readyForMoreMediaData && wait < 10000; ++wait) usleep(1000);
            if (![input appendSampleBuffer:sample]) {trouble = "writing the film", error = writer.error; break;}
            ++out, bytes += CMSampleBufferGetTotalSampleSize(sample);
        }
    }
    const double took = now() - start;
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
    if (input && !trouble) {
        [input markAsFinished];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [writer finishWritingWithCompletionHandler:^{dispatch_semaphore_signal(done);}];
        dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 30 * (int64_t)NSEC_PER_SEC));
        if (writer.status != AVAssetWriterStatusCompleted) trouble = "finishing the film", error = writer.error;
    }
    printf("encode %s: %s, hardware %d, %dx%d %d bit: %zu pictures in, %zu out, %zu dropped, %.2f s, %.0f pictures/s, %.1f Mbit/s of %.1f asked\n", hardware ? "hardware" : "software",
           name ? [(__bridge id)name description].UTF8String : "no name", real == kCFBooleanTrue, size.width, size.height, deep ? 10 : 8, in, out, queue.dropped, took, (double)in / took,
           out ? (double)bytes * 8 / ((double)out / rate) / 1e6 : 0, megabits);
    if (name) CFRelease(name);
    if (real) CFRelease(real);
    if (trouble) return fail(trouble, error, status);
    return in && in == out && !queue.dropped ? 0 : fail("pictures are missing", nil, 0);
}

// ----------------------------------------------------------------------------------------------------------------------- comparing
// One film's pictures in the order they are shown, by the software decoder: the test must not judge the hardware by the hardware.
@interface Film : NSObject
@property (nonatomic, strong) AVAssetReader *reader;
@property (nonatomic, strong) AVAssetReaderTrackOutput *samples;
@property (nonatomic) VTDecompressionSessionRef session;
@property (nonatomic, strong) NSMutableArray<NSArray *> *waiting;      // [time, picture], the earliest first
@property (nonatomic) OSStatus status;
@property (nonatomic) bool ended, deep, hardware;
@property (nonatomic) uint32_t codec;
@property (nonatomic) CMVideoDimensions size;
@property (nonatomic) size_t errors;
@end
@implementation Film
@end

static void shown(void *context, void *frame, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime at, CMTime length)
{
    (void)frame, (void)flags, (void)length;
    Film *film = (__bridge Film *)context;
    if (status || !image) {
        film.status = status ?: -1;
        ++film.errors;
        return;
    }
    NSUInteger place = film.waiting.count;
    const double time = CMTimeGetSeconds(at);
    while (place && [film.waiting[place - 1][0] doubleValue] > time) --place;
    [film.waiting insertObject:@[@(time), (__bridge id)image] atIndex:place];
}

static Film *openFilm(NSString *path)
{
    AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path] options:nil];
    AVAssetTrack *track = trackOf(asset);
    AVAssetReader *keep = nil;
    Film *film = [Film new];
    film.samples = readerOf(asset, track, nil, &keep);
    film.reader = keep, film.waiting = [NSMutableArray array];
    if (!film.samples) return nil;
    CMFormatDescriptionRef about = (__bridge CMFormatDescriptionRef)track.formatDescriptions.firstObject;
    film.codec = CMFormatDescriptionGetMediaSubType(about), film.size = CMVideoFormatDescriptionGetDimensions(about), film.deep = isDeep(about);
    return film;
}
static bool startFilm(Film *film, CMFormatDescriptionRef about, bool deep)
{
    if (film.session && VTDecompressionSessionCanAcceptFormatDescription(film.session, about)) return true;
    if (film.session) VTDecompressionSessionInvalidate(film.session), CFRelease(film.session), film.session = NULL;
    const uint32_t format = deep ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    const VTDecompressionOutputCallbackRecord callback = {shown, (__bridge void *)film};
    VTDecompressionSessionRef session = NULL;
    film.status = VTDecompressionSessionCreate(NULL, about, (__bridge CFDictionaryRef)@{(id)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @NO},
                                               (__bridge CFDictionaryRef)@{(id)kCVPixelBufferPixelFormatTypeKey: @(format)}, &callback, &session);
    film.session = session;
    CFTypeRef real = NULL;
    if (session) VTSessionCopyProperty(session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, NULL, &real);
    film.hardware = film.hardware || real == kCFBooleanTrue;
    if (real) CFRelease(real);
    return session != NULL;
}
static NSArray *nextPicture(Film *film, bool deep)
{
    while (!film.ended && film.waiting.count <= 6) @autoreleasepool {        // more than any of these films holds back
        CMSampleBufferRef sample = [film.samples copyNextSampleBuffer];
        if (!sample) film.ended = true;
        else if (CMSampleBufferGetNumSamples(sample) && CMSampleBufferGetDataBuffer(sample)) {
            if (!startFilm(film, CMSampleBufferGetFormatDescription(sample), deep)) film.ended = true;
            else VTDecompressionSessionDecodeFrame(film.session, sample, 0, NULL, NULL);
        }
        if (sample) CFRelease(sample);
    }
    NSArray *first = film.waiting.firstObject;
    if (first) [film.waiting removeObjectAtIndex:0];
    return first;
}
static double psnr(CVPixelBufferRef a, CVPixelBufferRef b, bool deep)
{
    CVPixelBufferLockBaseAddress(a, kCVPixelBufferLock_ReadOnly), CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    const uint8_t *p = CVPixelBufferGetBaseAddressOfPlane(a, 0), *q = CVPixelBufferGetBaseAddressOfPlane(b, 0);
    const size_t stepP = CVPixelBufferGetBytesPerRowOfPlane(a, 0), stepQ = CVPixelBufferGetBytesPerRowOfPlane(b, 0);
    const size_t width = MIN(CVPixelBufferGetWidth(a), CVPixelBufferGetWidth(b)), height = MIN(CVPixelBufferGetHeight(a), CVPixelBufferGetHeight(b));
    uint64_t squares = 0;
    for (size_t y = 0; y < height; ++y, p += stepP, q += stepQ) {
        uint64_t row = 0;
        if (deep) for (size_t x = 0; x < width; ++x) {const int d = (((const uint16_t *)p)[x] >> 6) - (((const uint16_t *)q)[x] >> 6); row += (uint64_t)(d * d);}
        else for (size_t x = 0; x < width; ++x) {const int d = p[x] - q[x]; row += (uint64_t)(d * d);}
        squares += row;
    }
    CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly), CVPixelBufferUnlockBaseAddress(a, kCVPixelBufferLock_ReadOnly);
    const double top = deep ? 1023 : 255;
    return squares ? MIN(99, 10 * log10(top * top * (double)(width * height) / (double)squares)) : 99;
}
static int compare(NSString *from, NSString *to, double least)
{
    Film *a = openFilm(from), *b = openFilm(to);
    if (!a || !b) return fail(a ? "the new film cannot be read" : "the source cannot be read", (a ? b : a).reader.error, 0);
    const bool deep = a.deep && b.deep;
    size_t both = 0, onlyA = 0, onlyB = 0, late = 0, low = 0, worstAt = 0;
    double sum = 0, worst = 99, begin[2] = {0, 0};
    for (;;) @autoreleasepool {
        NSArray *x = nextPicture(a, deep), *y = nextPicture(b, deep);
        if (!x && !y) break;
        if (!x || !y) {
            onlyA += x != nil, onlyB += y != nil;
            continue;
        }
        if (!both) begin[0] = [x[0] doubleValue], begin[1] = [y[0] doubleValue];
        late += fabs(([x[0] doubleValue] - begin[0]) - ([y[0] doubleValue] - begin[1])) > 0.004;
        const double value = psnr((__bridge CVPixelBufferRef)x[1], (__bridge CVPixelBufferRef)y[1], deep);
        if (value < worst) worst = value, worstAt = both;
        low += value < least;
        sum += value;
        ++both;
    }
    const bool same = !least || (a.size.width == b.size.width && a.size.height == b.size.height);
    const bool copied = both && worst >= 99 && ![from isEqual:to];        // avconvert copies a film that has the wanted codec and size already
    const bool ok = both && !copied && !onlyA && !onlyB && !late && !low && same && !a.errors && !b.errors && !a.hardware && !b.hardware;
    printf("compare: %s: %c%c%c%c %dx%d %d bit -> %c%c%c%c %dx%d %d bit; %zu pictures in both, %zu only in the source, %zu only in the new film, %zu at another time; %zu and %zu "
           "not decodable (%d, %d); %.1f dB on average, %.1f at the worst (picture %zu), %zu below %.0f%s%s\n", ok ? "ok" : "FAILED",
           a.codec >> 24, a.codec >> 16 & 255, a.codec >> 8 & 255, a.codec & 255, a.size.width, a.size.height, a.deep ? 10 : 8,
           b.codec >> 24, b.codec >> 16 & 255, b.codec >> 8 & 255, b.codec & 255, b.size.width, b.size.height, b.deep ? 10 : 8, both, onlyA, onlyB, late, a.errors, b.errors,
           (int)a.status, (int)b.status, both ? sum / (double)both : 0, both ? worst : 0, worstAt, low, least, a.hardware || b.hardware ? "; NOT the software decoder" : "",
           copied ? "; EVERY PICTURE THE SAME: copied, not encoded" : "");
    return ok ? 0 : 1;
}

// ---------------------------------------------------------------------------------------------------------------------- the watts
static double watts(double *celsius)       // from AppleSmartBattery (package/BaldurPlatform), as baldur-workbench reads them
{
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"));
    if (!service) return NAN;
    NSNumber *warm = CFBridgingRelease(IORegistryEntryCreateCFProperty(service, CFSTR("Temperature"), NULL, 0));
    NSDictionary *more = CFBridgingRelease(IORegistryEntryCreateCFProperty(service, CFSTR("PowerTelemetryData"), NULL, 0));
    IOObjectRelease(service);
    if ([warm isKindOfClass:NSNumber.class] && warm.intValue) *celsius = warm.intValue / 100.0;
    NSNumber *load = [more isKindOfClass:NSDictionary.class] ? more[@"SystemLoad"] : nil;
    return [load isKindOfClass:NSNumber.class] && load.intValue > 0 ? load.intValue / 1000.0 : NAN;
}
extern char **environ;
static int meter(char **command)
{
    double before = 0, during = 0, top = 0, celsius = NAN;
    int countBefore = 0, countDuring = 0, status = 0;
    for (int i = 0; i < 5; ++i, sleep(1)) {
        const double w = watts(&celsius);
        if (!isnan(w)) before += w, ++countBefore;
    }
    const double start = now();
    pid_t child = 0;
    const int error = posix_spawnp(&child, command[0], NULL, NULL, command, environ);
    if (error) return printf("FAILED: %s does not start: %s\n", command[0], strerror(error)), 2;
    double last = start;
    while (!waitpid(child, &status, WNOHANG)) {
        usleep(20000);
        if (now() - last < 1) continue;
        last = now();
        const double w = watts(&celsius);
        if (!isnan(w)) during += w, ++countDuring, top = MAX(top, w);
    }
    const double took = now() - start, mean = countDuring ? during / countDuring : NAN;
    printf("meter: %s: %.2f s, status %d%s; %.2f W before, %.2f W during (%.2f at the most, %d readings), %.0f J in all; battery %.1f C\n", command[0], took,
           WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status), WIFEXITED(status) ? "" : " by a signal", countBefore ? before / countBefore : NAN, mean, top, countDuring, mean * took, celsius);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

// --------------------------------------------------------------------------------------------------------------------- the layers
enum {Sdr, Pq, Hlg, Colours = 6};
static const int kColour[Colours][3] = {{500, 512, 512}, {420, 440, 640}, {420, 440, 400}, {330, 660, 480}, {600, 470, 530}, {200, 512, 512}};   // Y, Cb, Cr in 10 bit

static CVPixelBufferRef bars(bool deep, int kind, size_t width, size_t height)
{
    CVPixelBufferRef made = NULL;
    CVPixelBufferCreate(NULL, width, height, deep ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
        (__bridge CFDictionaryRef)@{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}, (id)kCVPixelBufferMetalCompatibilityKey: @YES}, &made);
    if (!made) return NULL;
    CVPixelBufferLockBaseAddress(made, 0);
    for (size_t plane = 0; plane < 2; ++plane) {
        uint8_t *row = CVPixelBufferGetBaseAddressOfPlane(made, plane);
        const size_t rows = CVPixelBufferGetHeightOfPlane(made, plane);
        for (size_t y = 0; y < rows; ++y, row += CVPixelBufferGetBytesPerRowOfPlane(made, plane))
            for (size_t x = 0; x < width; ++x) {
                const int value = kColour[y * Colours / rows][plane ? 1 + (x & 1) : 0];
                if (deep) ((uint16_t *)row)[x] = (uint16_t)(value << 6);
                else row[x] = (uint8_t)(value >> 2);
            }
    }
    CVPixelBufferUnlockBaseAddress(made, 0);
    CFStringRef primaries = kind ? kCVImageBufferColorPrimaries_ITU_R_2020 : kCVImageBufferColorPrimaries_ITU_R_709_2;
    CFStringRef matrix = kind ? kCVImageBufferYCbCrMatrix_ITU_R_2020 : kCVImageBufferYCbCrMatrix_ITU_R_709_2;
    CFStringRef curve = kind == Pq ? kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ : kind == Hlg ? kCVImageBufferTransferFunction_ITU_R_2100_HLG : kCVImageBufferTransferFunction_ITU_R_709_2;
    CVBufferSetAttachment(made, kCVImageBufferColorPrimariesKey, primaries, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(made, kCVImageBufferYCbCrMatrixKey, matrix, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(made, kCVImageBufferTransferFunctionKey, curve, kCVAttachmentMode_ShouldPropagate);
    return made;
}

// HDRProcessing reads a picture through one texture of a private format: red is Cr, green is Y, blue is Cb (as an Apple GPU gives them).
static bool oneTexture(id<MTLDevice> device, bool deep)
{
    static NSString *const source = @"#include <metal_stdlib>\nusing namespace metal; kernel void look(texture2d<float> t [[texture(0)]], device float4 *out [[buffer(0)]],"
        "uint n [[thread_position_in_grid]]) {constexpr sampler s(coord::normalized, filter::nearest); const float y = (float(n) + 0.5) / 6; out[2 * n] = t.sample(s, float2(0.5, y));"
        "out[2 * n + 1] = t.read(uint2(t.get_width() / 2, uint(y * t.get_height())));}";
    NSError *error = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:&error];
    id<MTLFunction> look = [library newFunctionWithName:@"look"];
    id<MTLComputePipelineState> pipeline = look ? [device newComputePipelineStateWithFunction:look error:&error] : nil;
    if (!pipeline) return fail("the shader", error, 0), false;
    const int format = deep ? 543 : 540;
    CVPixelBufferRef image = bars(deep, Sdr, 1280, 720);
    MTLTextureDescriptor *how = [MTLTextureDescriptor new];
    how.width = 1280, how.height = 720, how.usage = MTLTextureUsageShaderRead, how.pixelFormat = (MTLPixelFormat)format;
    id<MTLTexture> texture = [device newTextureWithDescriptor:how iosurface:CVPixelBufferGetIOSurface(image) plane:0];
    if (!texture) {
        printf("format %d: FAILED: no texture (an HDR film would be black)\n", format);
        CVPixelBufferRelease(image);
        return false;
    }
    id<MTLBuffer> out = [device newBufferWithLength:Colours * 32 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> buffer = [[device newCommandQueue] commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [buffer computeCommandEncoder];
    [encoder setComputePipelineState:pipeline];
    [encoder setTexture:texture atIndex:0];
    [encoder setBuffer:out offset:0 atIndex:0];
    [encoder dispatchThreads:MTLSizeMake(Colours, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [encoder endEncoding];
    [buffer commit];
    [buffer waitUntilCompleted];
    const float *got = out.contents;
    double worst = 0;
    for (int i = 0; i < 2 * Colours; ++i) {
        const int *want = kColour[i / 2], order[3] = {2, 0, 1};
        for (int c = 0; c < 3; ++c) worst = MAX(worst, fabs(got[4 * i + c] - want[order[c]] / 1023.0));
    }
    const bool ok = !buffer.error && worst < 0.01;
    printf("format %d: %s: farthest value %.3f away%s%s\n", format, ok ? "ok" : "FAILED", worst, buffer.error ? ", " : "", buffer.error ? buffer.error.localizedDescription.UTF8String : "");
    if (!ok) printf("  first colour: red %.3f green %.3f blue %.3f, expected Cr %.3f Y %.3f Cb %.3f\n", got[0], got[1], got[2], kColour[0][2] / 1023.0, kColour[0][0] / 1023.0, kColour[0][1] / 1023.0);
    CVPixelBufferRelease(image);
    return ok;
}

static bool layer(id<MTLDevice> device, int kind, bool deep, size_t width, size_t height)
{
    MTLTextureDescriptor *how = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:400 height:200 mipmapped:NO];
    how.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead, how.storageMode = MTLStorageModeShared;
    id<MTLTexture> into = [device newTextureWithDescriptor:how];
    id<MTLCommandQueue> queue = [device newCommandQueue];
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CARenderer *renderer = [CARenderer rendererWithMTLTexture:into options:@{kCARendererColorSpace: (__bridge id)space, kCARendererMetalCommandQueue: queue}];
    CGColorSpaceRelease(space);
    CALayer *root = [CALayer layer], *plain = [CALayer layer];
    root.anchorPoint = CGPointZero, root.bounds = CGRectMake(0, 0, 400, 200);
    CVPixelBufferRef image = bars(deep, kind, width, height);
    plain.frame = CGRectMake(10, 10, 180, 180), plain.contents = (__bridge id)CVPixelBufferGetIOSurface(image);
    [root addSublayer:plain];
    AVSampleBufferDisplayLayer *movie = [AVSampleBufferDisplayLayer layer];
    movie.frame = CGRectMake(210, 10, 180, 180), movie.videoGravity = AVLayerVideoGravityResize;
    [root addSublayer:movie];
    renderer.layer = root, renderer.bounds = root.bounds;
    [CATransaction flush];
    CMVideoFormatDescriptionRef about = NULL;
    CMSampleBufferRef sample = NULL;
    const CMSampleTimingInfo when = {kCMTimeInvalid, kCMTimeZero, kCMTimeInvalid};
    CMVideoFormatDescriptionCreateForImageBuffer(NULL, image, &about);
    CMSampleBufferCreateReadyWithImageBuffer(NULL, image, about, &when, &sample);
    CFDictionarySetValue((CFMutableDictionaryRef)CFArrayGetValueAtIndex(CMSampleBufferGetSampleAttachmentsArray(sample, true), 0), kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);
    [movie enqueueSampleBuffer:sample];
    for (int i = 0; i < 16; ++i) {
        [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.03]];
        [CATransaction flush];
        [renderer beginFrameAtTime:CACurrentMediaTime() timeStamp:NULL];
        [renderer addUpdateRect:renderer.bounds];
        [renderer render];
        [renderer endFrame];
        id<MTLCommandBuffer> wait = [queue commandBuffer];
        [wait commit];
        [wait waitUntilCompleted];
    }
    static uint8_t pixels[200 * 400 * 4];
    [into getBytes:pixels bytesPerRow:1600 fromRegion:MTLRegionMake2D(0, 0, 400, 200) mipmapLevel:0];
    int worst = 0, brightest = 0;
    char text[2][160] = {"", ""};
    for (int k = 0; k < Colours; ++k) {
        const uint8_t *a = pixels + ((25 + 30 * k) * 400 + 100) * 4, *m = a + 200 * 4;
        for (int c = 0; c < 3; ++c) worst = MAX(worst, abs(a[c] - m[c])), brightest = MAX(brightest, m[c]);
        snprintf(text[0] + strlen(text[0]), 20, " %d,%d,%d", a[2], a[1], a[0]);
        snprintf(text[1] + strlen(text[1]), 20, " %d,%d,%d", m[2], m[1], m[0]);
    }
    const bool ok = worst <= 25 && brightest > 40;        // HDRProcessing's tone mapping is a little brighter than the plain layer's
    printf("layer %s %zux%zu %2d bit: %s: difference %d of 255%s\n", (const char *[]){"SDR", "PQ ", "HLG"}[kind], width, height, deep ? 10 : 8, ok ? "ok" : "FAILED", worst, brightest > 40 ? "" : ", BLACK");
    if (!ok) printf("  plain%s\n  movie%s\n", text[0], text[1]);
    CFRelease(sample), CFRelease(about), CVPixelBufferRelease(image);
    return ok;
}
static int layers(void)
{
    [NSApplication sharedApplication];
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return printf("FAILED: no Metal device\n"), 2;
    bool ok = oneTexture(device, false);
    ok &= oneTexture(device, true);
    for (int kind = Sdr; kind <= Hlg; ++kind)
        for (int deep = 0; deep < 2; ++deep) @autoreleasepool {ok &= layer(device, kind, deep, 1280, 720);}
    @autoreleasepool {ok &= layer(device, Pq, true, 3840, 2160);}
    printf("layers: %s\n", ok ? "all ok" : "FAILED");
    return !ok;
}

static void tooLong(int signal)
{
    (void)signal;
    static const char text[] = "FAILED: gave up, the time is over (a call that does not return)\n";
    (void)write(STDOUT_FILENO, text, sizeof text - 1);
    _exit(1);
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        NSMutableArray<NSString *> *words = [NSMutableArray array];
        for (int i = 1; i < argc; ++i) [words addObject:@(argv[i])];
        NSString *what = words.firstObject;
        const NSUInteger n = words.count;
        if ([what isEqual:@"--long"] && n == 4) return makeLong(words[1], words[2].doubleValue, words[3]);
        signal(SIGALRM, tooLong);
        if ([what isEqual:@"--encode"]) alarm(85);           // a call of the encoder that never returns must not outlive its test
        if ([what isEqual:@"--encode"] && (n == 4 || n == 5)) return encode([words[1] isEqual:@"hardware"], words[2], words[3], n == 5 ? words[4].doubleValue : 12);
        if ([what isEqual:@"--compare"] && (n == 3 || n == 4)) return compare(words[1], words[2], n == 4 ? words[3].doubleValue : 30);
        if ([what isEqual:@"--meter"] && n >= 2) return meter(argv + 2);
        if ([what isEqual:@"--layers"]) return layers();
        puts("usage: baldur-film-test --long OUT SECONDS CLIP | --encode hardware|software SRC OUT [MBIT] | --compare SRC NEW [DB] | --meter COMMAND ... | --layers");
        return 2;
    }
}
