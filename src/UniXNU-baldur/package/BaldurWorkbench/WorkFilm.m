// SPDX-License-Identifier: BSD-2-Clause-Patent
// The film: drawn in memory and encoded once; then in every round decoded, made half as large by the GPU, and encoded again, as an export does.
#import "Work.h"
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>

static NSString *const kHalfSource = @R"(
#include <metal_stdlib>
using namespace metal;

// Two by two pixels become one, in whole numbers: the processors get exactly the same.
kernel void half_size(texture2d<uint, access::read> from [[texture(0)]], texture2d<uint, access::write> to [[texture(1)]], uint2 at [[thread_position_in_grid]])
{
    const uint2 p = at * 2;
    to.write((from.read(p) + from.read(p + uint2(1, 0)) + from.read(p + uint2(0, 1)) + from.read(p + uint2(1, 1)) + 2) >> 2, at);
}
)";

@interface Film : NSObject
@property (nonatomic) size_t width, height, pictures;
@property (nonatomic, strong) NSURL *first, *second;
@property (nonatomic) uint64_t *decoded, *halved;       // checksums from the processors: the software decoder, and the halving in C
@property (nonatomic, strong) NSMutableArray *small;    // the halved pictures, until the second film has been compared with them once
@property (nonatomic, strong) id<MTLComputePipelineState> pipeline;
@property (nonatomic) CVMetalTextureCacheRef cache;
@property (nonatomic, strong) NSString *codec;
@property (nonatomic) double quality;
@end
@implementation Film
- (void)dealloc
{
    free(_decoded), free(_halved);
    if (_cache) CFRelease(_cache);
    for (NSURL *url in @[_first ?: NSNull.null, _second ?: NSNull.null])
        if ([url isKindOfClass:NSURL.class]) [NSFileManager.defaultManager removeItemAtURL:url error:NULL];
}
@end

static CVPixelBufferRef picture(size_t width, size_t height)
{
    CVPixelBufferRef made = NULL;
    NSDictionary *how = @{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}, (id)kCVPixelBufferMetalCompatibilityKey: @YES};
    CVPixelBufferCreate(NULL, width, height, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, (__bridge CFDictionaryRef)how, &made);
    return made;
}

static void draw(CVPixelBufferRef into, size_t number)      // slopes that move, a bright square that moves faster, some grain
{
    CVPixelBufferLockBaseAddress(into, 0);
    const size_t width = CVPixelBufferGetWidth(into), height = CVPixelBufferGetHeight(into);
    uint8_t *luma = CVPixelBufferGetBaseAddressOfPlane(into, 0), *chroma = CVPixelBufferGetBaseAddressOfPlane(into, 1);
    const size_t row0 = CVPixelBufferGetBytesPerRowOfPlane(into, 0), row1 = CVPixelBufferGetBytesPerRowOfPlane(into, 1);
    const size_t left = number * 24 % (width - 400), top = height / 3 + number * 5 % (height / 3);
    dispatch_apply(height, DISPATCH_APPLY_AUTO, ^(size_t y) {
        uint32_t grain = work_start((uint32_t)(y + number * 5000), 0);
        for (size_t x = 0; x < width; ++x) {
            grain ^= grain << 13, grain ^= grain >> 17, grain ^= grain << 5;
            const bool bright = x >= left && x < left + 300 && y >= top && y < top + 300;
            luma[y * row0 + x] = (uint8_t)(bright ? 200 : 40 + ((x + y + number * 8) >> 4 & 127) + (grain & 3));
        }
        if (y & 1) return;
        for (size_t x = 0; x < width; x += 2) {
            chroma[y / 2 * row1 + x] = (uint8_t)(90 + (x + number * 6) * 70 / (width + 600));
            chroma[y / 2 * row1 + x + 1] = (uint8_t)(100 + y * 60 / height);
        }
    });
    CVPixelBufferUnlockBaseAddress(into, 0);
}

static uint64_t hashOf(CVPixelBufferRef p)
{
    uint64_t hash = 0;
    CVPixelBufferLockBaseAddress(p, kCVPixelBufferLock_ReadOnly);
    for (size_t plane = 0; plane < 2; ++plane) {
        const uint8_t *at = CVPixelBufferGetBaseAddressOfPlane(p, plane);
        const size_t row = CVPixelBufferGetBytesPerRowOfPlane(p, plane), rows = CVPixelBufferGetHeightOfPlane(p, plane);
        const size_t bytes = CVPixelBufferGetWidthOfPlane(p, plane) << plane;
        for (size_t y = 0; at && y < rows; ++y) hash = work_hash(hash, at + y * row, bytes);
    }
    CVPixelBufferUnlockBaseAddress(p, kCVPixelBufferLock_ReadOnly);
    return hash;
}

static void halve(CVPixelBufferRef from, CVPixelBufferRef to)
{
    CVPixelBufferLockBaseAddress(from, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferLockBaseAddress(to, 0);
    for (size_t plane = 0; plane < 2; ++plane) {
        const uint8_t *a = CVPixelBufferGetBaseAddressOfPlane(from, plane);
        uint8_t *b = CVPixelBufferGetBaseAddressOfPlane(to, plane);
        const size_t rowA = CVPixelBufferGetBytesPerRowOfPlane(from, plane), rowB = CVPixelBufferGetBytesPerRowOfPlane(to, plane);
        const size_t width = CVPixelBufferGetWidthOfPlane(to, plane), parts = plane + 1;
        dispatch_apply(CVPixelBufferGetHeightOfPlane(to, plane), DISPATCH_APPLY_AUTO, ^(size_t y) {
            const uint8_t *p = a + 2 * y * rowA, *q = p + rowA;
            for (size_t x = 0; x < width; ++x)
                for (size_t c = 0; c < parts; ++c) {
                    const size_t at = 2 * x * parts + c;
                    b[y * rowB + x * parts + c] = (uint8_t)((p[at] + p[at + parts] + q[at] + q[at + parts] + 2) >> 2);
                }
        });
    }
    CVPixelBufferUnlockBaseAddress(to, 0);
    CVPixelBufferUnlockBaseAddress(from, kCVPixelBufferLock_ReadOnly);
}

static double quality(CVPixelBufferRef a, CVPixelBufferRef b)       // of the luma, in decibels
{
    CVPixelBufferLockBaseAddress(a, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    const uint8_t *p = CVPixelBufferGetBaseAddressOfPlane(a, 0), *q = CVPixelBufferGetBaseAddressOfPlane(b, 0);
    const size_t rowP = CVPixelBufferGetBytesPerRowOfPlane(a, 0), rowQ = CVPixelBufferGetBytesPerRowOfPlane(b, 0);
    const size_t width = MIN(CVPixelBufferGetWidth(a), CVPixelBufferGetWidth(b)), height = MIN(CVPixelBufferGetHeight(a), CVPixelBufferGetHeight(b));
    uint64_t squares = 0;
    for (size_t y = 0; y < height; ++y) {
        uint32_t row = 0;
        for (size_t x = 0; x < width; ++x) {
            const int d = p[y * rowP + x] - q[y * rowQ + x];
            row += (uint32_t)(d * d);
        }
        squares += row;
    }
    CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferUnlockBaseAddress(a, kCVPixelBufferLock_ReadOnly);
    return work_psnr(squares, width * height);
}

// ---- reading and writing ------------------------------------------------------------------------------------------------------------------

@interface Pen : NSObject
@property (nonatomic, strong) AVAssetWriter *writer;
@property (nonatomic, strong) AVAssetWriterInput *input;
@property (nonatomic, strong) AVAssetWriterInputPixelBufferAdaptor *adaptor;
@end
@implementation Pen
@end

static Pen *pen(NSURL *url, NSString *codec, size_t width, size_t height, double megabits, NSString **why)
{
    [NSFileManager.defaultManager removeItemAtURL:url error:NULL];
    NSError *error = nil;
    Pen *p = [Pen new];
    p.writer = [AVAssetWriter assetWriterWithURL:url fileType:AVFileTypeQuickTimeMovie error:&error];
    NSDictionary *how = @{AVVideoCodecKey: codec, AVVideoWidthKey: @(width), AVVideoHeightKey: @(height),
                          AVVideoCompressionPropertiesKey: @{AVVideoAverageBitRateKey: @(megabits * 1e6), AVVideoExpectedSourceFrameRateKey: @30}};
    if (!p.writer || ![p.writer canApplyOutputSettings:how forMediaType:AVMediaTypeVideo]) {
        *why = [NSString stringWithFormat:@"no encoder for %@: %@", codec, error.localizedDescription ?: @"refused"];
        return nil;
    }
    p.input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:how];
    p.input.expectsMediaDataInRealTime = NO;
    p.adaptor = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:p.input sourcePixelBufferAttributes:nil];
    [p.writer addInput:p.input];
    if (![p.writer startWriting]) {
        *why = [NSString stringWithFormat:@"the %@ encoder does not start: %@", codec, p.writer.error.localizedDescription ?: @"without a reason"];
        return nil;
    }
    [p.writer startSessionAtSourceTime:kCMTimeZero];
    return p;
}

static NSString *append(Pen *p, CVPixelBufferRef one, size_t number)
{
    for (unsigned n = 0; !p.input.readyForMoreMediaData; ++n) {
        if (n > 20000 || p.writer.status != AVAssetWriterStatusWriting) return [NSString stringWithFormat:@"the encoder stopped at picture %zu: %@", number, p.writer.error.localizedDescription ?: @"it takes no more"];
        usleep(1000);
    }
    return [p.adaptor appendPixelBuffer:one withPresentationTime:CMTimeMake((int64_t)number, 30)] ? nil
        : [NSString stringWithFormat:@"the encoder refuses picture %zu: %@", number, p.writer.error.localizedDescription ?: @"without a reason"];
}

static NSString *finish(Pen *p)
{
    [p.input markAsFinished];
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [p.writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 30 * (int64_t)NSEC_PER_SEC))) return @"the encoder does not finish";
    return p.writer.status == AVAssetWriterStatusCompleted ? nil : [NSString stringWithFormat:@"the film is not finished: %@", p.writer.error.localizedDescription ?: @"without a reason"];
}

static AVAssetReaderTrackOutput *reader(NSURL *url, bool pictures, AVAssetReader *__strong *keep, NSString **why)
{
    AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
    __block AVAssetTrack *track = nil;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *error) {
        (void)error;
        track = tracks.firstObject;
        dispatch_semaphore_signal(done);
    }];
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * (int64_t)NSEC_PER_SEC));
    NSError *error = nil;
    AVAssetReader *r = track ? [AVAssetReader assetReaderWithAsset:asset error:&error] : nil;
    NSDictionary *how = pictures ? @{(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange), (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
                                     (id)kCVPixelBufferMetalCompatibilityKey: @YES} : nil;
    AVAssetReaderTrackOutput *out = r ? [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:how] : nil;
    out.alwaysCopiesSampleData = NO;
    if (out) [r addOutput:out];
    if (!out || ![r startReading]) {
        *why = [NSString stringWithFormat:@"the film cannot be read: %@", (r.error ?: error).localizedDescription ?: @"it has no picture track"];
        return nil;
    }
    *keep = r;
    return out;
}

// ---- the processors' part -----------------------------------------------------------------------------------------------------------------

typedef struct { void *film; size_t count; OSStatus status; } Decoding;

static void decoded(void *context, void *frame, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime at, CMTime duration)
{
    (void)frame, (void)flags, (void)duration;
    Decoding *d = context;
    Film *film = (__bridge Film *)d->film;
    const size_t number = (size_t)(CMTimeGetSeconds(at) * 30 + 0.5);
    if (status || !image || number >= film.pictures) {
        d->status = status ?: -1;
        return;
    }
    CVPixelBufferRef small = picture(film.width / 2, film.height / 2);
    if (!small) {
        d->status = -2;
        return;
    }
    halve(image, small);
    film.decoded[number] = hashOf(image), film.halved[number] = hashOf(small);
    film.small[number] = (__bridge id)small;
    CVPixelBufferRelease(small);
    ++d->count;
}

// Every picture by macOS's software decoder, halved in C.
static NSString *reference(Film *film)
{
    NSString *why = nil;
    AVAssetReader *keep = nil;
    AVAssetReaderTrackOutput *samples = reader(film.first, false, &keep, &why);
    if (!samples) return why;
    Decoding d = {(__bridge void *)film, 0, 0};
    VTDecompressionSessionRef session = NULL;
    for (CMSampleBufferRef sample; (sample = [samples copyNextSampleBuffer]); CFRelease(sample)) {
        if (!CMSampleBufferGetNumSamples(sample)) continue;
        if (!session) {
            NSDictionary *spec = @{(__bridge id)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @NO};
            NSDictionary *give = @{(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)};
            const VTDecompressionOutputCallbackRecord callback = {decoded, &d};
            const OSStatus status = VTDecompressionSessionCreate(NULL, CMSampleBufferGetFormatDescription(sample), (__bridge CFDictionaryRef)spec, (__bridge CFDictionaryRef)give, &callback, &session);
            CFBooleanRef hardware = NULL;           // is it really the processors? A check against the same hardware would see nothing
            if (!status) VTSessionCopyProperty(session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, NULL, &hardware);
            const bool same = hardware == kCFBooleanTrue;
            if (hardware) CFRelease(hardware);
            if (status || same) {
                CFRelease(sample);
                if (session) CFRelease(session);
                return status ? [NSString stringWithFormat:@"no software decoder (%d)", (int)status] : @"macOS gives the hardware instead of the software decoder";
            }
        }
        VTDecompressionSessionDecodeFrame(session, sample, 0, NULL, NULL);
    }
    if (session) {
        VTDecompressionSessionWaitForAsynchronousFrames(session);
        VTDecompressionSessionInvalidate(session);
        CFRelease(session);
    }
    return d.count == film.pictures && !d.status ? nil : [NSString stringWithFormat:@"the software decoder gives %zu of %zu pictures (%d)", d.count, film.pictures, (int)d.status];
}

static Film *begin(Work *w, NSString **why)
{
    Film *film = [Film new];
    film.width = w.quick ? 1920 : 3840, film.height = w.quick ? 1080 : 2160, film.pictures = w.quick ? 30 : 60;
    NSString *stem = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"baldur-workbench-%d", getpid()]];
    film.first = [NSURL fileURLWithPath:[stem stringByAppendingString:@"-1.mov"]], film.second = [NSURL fileURLWithPath:[stem stringByAppendingString:@"-2.mov"]];
    film.decoded = calloc(film.pictures, sizeof(uint64_t)), film.halved = calloc(film.pictures, sizeof(uint64_t));
    film.small = [NSMutableArray new];
    for (size_t i = 0; i < film.pictures; ++i) [film.small addObject:NSNull.null];
    Pen *p = pen(film.first, AVVideoCodecTypeH264, film.width, film.height, w.quick ? 16 : 45, why);
    CVPixelBufferRef one = picture(film.width, film.height);
    if (!p || !one || !film.decoded || !film.halved) {
        if (one) CVPixelBufferRelease(one);
        if (!*why) *why = @"no memory for a picture";
        return nil;
    }
    for (size_t i = 0; i < film.pictures && !*why; ++i) @autoreleasepool {
        CVPixelBufferRef next = picture(film.width, film.height);      // the encoder may still be reading the one before
        if (!next) *why = @"no memory for a picture";
        else {
            draw(next, i);
            *why = append(p, next, i);
            CVPixelBufferRelease(next);
        }
    }
    CVPixelBufferRelease(one);
    if (!*why) *why = finish(p);
    if (!*why) *why = reference(film);
    if (*why) return nil;
    NSError *error = nil;
    id<MTLLibrary> library = [w.device newLibraryWithSource:kHalfSource options:nil error:&error];
    id<MTLFunction> function = [library newFunctionWithName:@"half_size"];
    film.pipeline = function ? [w.device newComputePipelineStateWithFunction:function error:&error] : nil;
    CVMetalTextureCacheRef cache = NULL;
    CVMetalTextureCacheCreate(NULL, NULL, w.device, NULL, &cache);
    film.cache = cache;
    if (!film.pipeline || !cache) *why = [NSString stringWithFormat:@"half_size does not compile: %@", error.localizedDescription ?: @"no texture cache"];
    return *why ? nil : film;
}

// ---- the work ------------------------------------------------------------------------------------------------------------------------------

static NSString *shrink(Work *w, Film *film, CVPixelBufferRef from, CVPixelBufferRef to, double *gpu)
{
    id<MTLCommandBuffer> buffer = [w.queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [buffer computeCommandEncoder];
    [encoder setComputePipelineState:film.pipeline];
    CVMetalTextureRef held[4] = {NULL};
    NSString *why = nil;
    NSDictionary *writes = @{(id)kCVMetalTextureUsage: @(MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite)};
    for (size_t plane = 0; plane < 2 && !why; ++plane) {
        const MTLPixelFormat format = plane ? MTLPixelFormatRG8Uint : MTLPixelFormatR8Uint;
        const size_t width = CVPixelBufferGetWidthOfPlane(to, plane), height = CVPixelBufferGetHeightOfPlane(to, plane);
        CVMetalTextureCacheCreateTextureFromImage(NULL, film.cache, from, NULL, format, CVPixelBufferGetWidthOfPlane(from, plane), CVPixelBufferGetHeightOfPlane(from, plane), plane, &held[plane * 2]);
        CVMetalTextureCacheCreateTextureFromImage(NULL, film.cache, to, (__bridge CFDictionaryRef)writes, format, width, height, plane, &held[plane * 2 + 1]);
        if (!held[plane * 2] || !held[plane * 2 + 1]) {
            why = @"a decoded picture does not become a texture";
            break;
        }
        [encoder setTexture:CVMetalTextureGetTexture(held[plane * 2]) atIndex:0];
        [encoder setTexture:CVMetalTextureGetTexture(held[plane * 2 + 1]) atIndex:1];
        [encoder dispatchThreads:MTLSizeMake(width, height, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
    }
    [encoder endEncoding];
    if (!why) why = workFinish(buffer, 20, gpu);
    for (int i = 0; i < 4; ++i)
        if (held[i]) CFRelease(held[i]);
    return why;
}

static double compareSecond(Film *film, NSString **why)      // the worst picture of the second film against what went into it
{
    AVAssetReader *keep = nil;
    AVAssetReaderTrackOutput *out = reader(film.second, true, &keep, why);
    double worst = out ? 99 : 0;
    size_t number = 0;
    for (CMSampleBufferRef sample; out && (sample = [out copyNextSampleBuffer]); CFRelease(sample)) {
        CVPixelBufferRef image = CMSampleBufferGetImageBuffer(sample);
        if (image && number < film.pictures) worst = MIN(worst, quality(image, (__bridge CVPixelBufferRef)film.small[number++]));
    }
    if (out && number != film.pictures) *why = [NSString stringWithFormat:@"the second film has %zu of %zu pictures", number, film.pictures];
    return worst;
}

WorkResult workFilm(Work *w)
{
    WorkResult r = {0};
    NSString *why = nil;
    Film *film = w.kept[@"film"];
    if (!film) {
        if (!(film = begin(w, &why))) return WORK_FAIL(r, false, "making the film: %s", why.UTF8String);
        w.kept[@"film"] = film;
    }
    double decode = 0, scale = 0, encode = 0;
    size_t number = 0, wrongDecoded = 0, wrongHalved = 0;
    double from = workNow();
    Pen *p = pen(film.second, film.codec ?: AVVideoCodecTypeHEVC, film.width / 2, film.height / 2, 8, &why);
    if (!p && !film.codec) {
        why = nil;
        film.codec = AVVideoCodecTypeH264;
        p = pen(film.second, film.codec, film.width / 2, film.height / 2, 8, &why);
    } else if (!film.codec) {
        film.codec = AVVideoCodecTypeHEVC;
    }
    if (!p) return WORK_FAIL(r, false, "%s", why.UTF8String);
    encode += workNow() - from;
    from = workNow();
    AVAssetReader *keep = nil;
    AVAssetReaderTrackOutput *out = reader(film.first, true, &keep, &why);
    decode += workNow() - from;
    if (!out) return WORK_FAIL(r, false, "%s", why.UTF8String);
    for (bool more = true; more && !why;) @autoreleasepool {
        from = workNow();
        CMSampleBufferRef sample = [out copyNextSampleBuffer];
        decode += workNow() - from;
        CVPixelBufferRef image = sample ? CMSampleBufferGetImageBuffer(sample) : NULL;
        more = sample != NULL;
        if (image && number < film.pictures) {
            wrongDecoded += hashOf(image) != film.decoded[number];
            CVPixelBufferRef small = picture(film.width / 2, film.height / 2);
            from = workNow();
            why = small ? shrink(w, film, image, small, &r.gpu) : @"no memory for a picture";
            scale += workNow() - from;
            if (!why) {
                if (WORK_SPOIL("film") && number == 3) {
                    CVPixelBufferLockBaseAddress(small, 0);
                    ++*((uint8_t *)CVPixelBufferGetBaseAddressOfPlane(small, 1) + 9);
                    CVPixelBufferUnlockBaseAddress(small, 0);
                }
                wrongHalved += hashOf(small) != film.halved[number];
                from = workNow();
                why = append(p, small, number);
                encode += workNow() - from;
            }
            if (small) CVPixelBufferRelease(small);
            ++number;
        }
        if (sample) CFRelease(sample);
    }
    from = workNow();
    NSString *closed = finish(p);
    encode += workNow() - from;
    r.ms = decode + scale + encode;
    if (why || closed) return WORK_FAIL(r, [why containsString:@"GPU"], "%s", (why ?: closed).UTF8String);
    if (film.small) {
        film.quality = compareSecond(film, &why);
        if (why) return WORK_FAIL(r, false, "%s", why.UTF8String);
        film.small = nil;
    }
    r.right = number == film.pictures && !wrongDecoded && !wrongHalved && film.quality >= 30;
    snprintf(r.text, sizeof r.text, "%zu of %zu pictures %zu x %zu, decoded%s %.0f ms, halved %.0f, encoded (%s) %.0f; %zu decoded and %zu halved ones wrong; the new film %.1f dB at the worst", number,
             film.pictures, film.width, film.height, VTIsHardwareDecodeSupported(kCMVideoCodecType_H264) ? " in hardware" : "", decode, scale,
             [film.codec isEqualToString:AVVideoCodecTypeHEVC] ? "HEVC" : "H.264", encode, wrongDecoded, wrongHalved, film.quality);
    return r;
}
