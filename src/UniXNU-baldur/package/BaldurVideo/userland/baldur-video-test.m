// SPDX-License-Identifier: BSD-2-Clause-Patent
// Decodes small clips through VideoToolbox with the hardware decoder required, and compares every picture with macOS's own software
// decoder: H.264 and HEVC define each sample exactly, so one wrong sample is an error. For a test nobody watches; prints one line per check.
// VP9 and AV1 are exact as well; those clips (.clip, made by userland/make-clips) bring the check sums of another decoder with them.
//   baldur-video-test [--limit S] [--only NAME] [--software] [clip ...]   default: every clip in /Library/Application Support/BaldurVideo
//   baldur-video-test --sandbox [...]                    the same from inside a sandbox that forbids opening the decoder, as App Store programs' and
//                                                        Chrome's do: VideoToolbox then asks VTDecoderXPCService, which needs userland/service
//   baldur-video-test --make DIR                         (on a Mac) encodes the clips from a pattern drawn here
// Checks per clip: "plain" (all pictures, compared), "speed" (no comparing), "pause" (3 s of nothing in the middle with the session open:
// the core sleeps and must resume), "two" (two sessions at once), "again" (a new session from the second key picture, if there is one).
// Exit status: 0 all right, 1 a check failed, 2 no clip or no hardware decoder. --limit: give up after S seconds (default 150).
#import <AVFoundation/AVFoundation.h>
#import <CommonCrypto/CommonDigest.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <VideoToolbox/VideoToolbox.h>
#include <pthread.h>
#include <unistd.h>

static NSString *const kClips = @"/Library/Application Support/BaldurVideo";
extern int sandbox_init(const char *profile, uint64_t flags, char **error);
static bool gSandbox;
static bool gSoftware;   // --software: the "hardware" side is software too (to try this program on any Mac)

// ---------------------------------------------------------------------------------------------------------------- one decoding
typedef struct {uint8_t digest[CC_SHA256_DIGEST_LENGTH]; bool seen;} Decoded;
typedef struct {
    Decoded *pictures;
    int count, arrived, errors, twice;
    OSStatus first;      // the first error a picture came back with
    bool hash;
    uint32_t format;     // what the decoder gave
    pthread_mutex_t lock;
} Run;

static void hashPlanes(CVPixelBufferRef image, uint8_t out[CC_SHA256_DIGEST_LENGTH])
{
    CC_SHA256_CTX context;
    CC_SHA256_Init(&context);
    const OSType format = CVPixelBufferGetPixelFormatType(image);
    const size_t sample = format == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || format == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange ? 2 : 1;
    CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
    for (size_t plane = 0; plane < CVPixelBufferGetPlaneCount(image); ++plane) {
        const uint8_t *row = CVPixelBufferGetBaseAddressOfPlane(image, plane);
        const size_t bytes = CVPixelBufferGetWidthOfPlane(image, plane) * sample * (plane ? 2 : 1), step = CVPixelBufferGetBytesPerRowOfPlane(image, plane);
        for (size_t y = 0; y < CVPixelBufferGetHeightOfPlane(image, plane); ++y, row += step) CC_SHA256_Update(&context, row, (CC_LONG)bytes);
    }
    CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
    CC_SHA256_Final(out, &context);
}

static void decoded(void *context, void *frame, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime when, CMTime length)
{
    (void)flags, (void)when, (void)length;
    Run *run = context;
    const intptr_t index = (intptr_t)frame;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH] = {0};
    if (!status && image && run->hash) hashPlanes(image, digest);
    pthread_mutex_lock(&run->lock);
    if (status || !image) {
        if (!run->errors++) run->first = status ? status : -1;
    } else if (index >= 0 && index < run->count) {
        run->twice += run->pictures[index].seen;
        run->pictures[index].seen = true;
        memcpy(run->pictures[index].digest, digest, sizeof digest);
        ++run->arrived;
        run->format = CVPixelBufferGetPixelFormatType(image);
    }
    pthread_mutex_unlock(&run->lock);
}

static double now(void) {return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;}

// Decodes samples [from, end). pause: seconds of nothing at half way. Returns what VideoToolbox said first when it said no.
static OSStatus decode(NSArray *samples, NSUInteger from, bool hardware, uint32_t format, double pause, Run *run, bool *isHardware, double *seconds)
{
    CMSampleBufferRef head = (__bridge CMSampleBufferRef)samples[from];
    NSDictionary *want = hardware ? @{(__bridge NSString *)kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder: @YES}
                                  : @{(__bridge NSString *)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @NO};
    NSDictionary *give = @{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(format), (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{}};
    VTDecompressionOutputCallbackRecord callback = {decoded, run};
    VTDecompressionSessionRef session = NULL;
    OSStatus status = VTDecompressionSessionCreate(NULL, CMSampleBufferGetFormatDescription(head), (__bridge CFDictionaryRef)want,
                                                   (__bridge CFDictionaryRef)give, &callback, &session);
    if (status) return status;
    if (isHardware) {
        CFTypeRef value = NULL;
        *isHardware = !VTSessionCopyProperty(session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, NULL, &value) && value == kCFBooleanTrue;
        if (value) CFRelease(value);
    }
    const double start = now();
    for (NSUInteger i = from; i < samples.count && !status; ++i) {
        if (pause > 0 && i == from + (samples.count - from) / 2) {
            VTDecompressionSessionWaitForAsynchronousFrames(session);
            usleep((useconds_t)(pause * 1e6));
        }
        status = VTDecompressionSessionDecodeFrame(session, (__bridge CMSampleBufferRef)samples[i], kVTDecodeFrame_EnableAsynchronousDecompression,
                                                   (void *)(intptr_t)i, NULL);
    }
    const OSStatus finished = VTDecompressionSessionWaitForAsynchronousFrames(session);
    if (seconds) *seconds = now() - start - pause;
    VTDecompressionSessionInvalidate(session);
    CFRelease(session);
    return status ? status : finished;
}

static Run *newRun(int count, bool hash)
{
    Run *run = calloc(1, sizeof *run);
    run->pictures = calloc((size_t)count, sizeof *run->pictures);
    run->count = count;
    run->hash = hash;
    pthread_mutex_init(&run->lock, NULL);
    return run;
}
static void freeRun(Run *run)
{
    pthread_mutex_destroy(&run->lock);
    free(run->pictures);
    free(run);
}

// ------------------------------------------------------------------------------------------------------------------- the checks
static NSArray *samplesOf(NSURL *url, NSString **why)
{
    AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block AVAssetTrack *track = nil;
    [asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *error) {
        (void)error;
        track = tracks.firstObject;
        dispatch_semaphore_signal(done);
    }];
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * (int64_t)NSEC_PER_SEC));
    NSError *error = nil;
    AVAssetReader *reader = track ? [AVAssetReader assetReaderWithAsset:asset error:&error] : nil;
    AVAssetReaderTrackOutput *output = reader ? [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:nil] : nil;
    if (output) [reader addOutput:output];
    NSMutableArray *samples = [NSMutableArray array];
    if (output && [reader startReading])
        for (CMSampleBufferRef sample; (sample = [output copyNextSampleBuffer]);) {
            if (CMSampleBufferGetNumSamples(sample) == 1 && CMSampleBufferGetDataBuffer(sample)) [samples addObject:(__bridge id)sample];
            CFRelease(sample);
        }
    if (!samples.count) *why = [NSString stringWithFormat:@"no pictures (%@)", error ?: reader.error ?: (NSError *)@"no video track"];
    return samples;
}
// A .clip: one codec configuration, pictures in the order they are shown, their SHA-256 (luma rows, then chroma pairs).
static NSArray *samplesOfClip(NSString *path, NSArray<NSData *> **sums, bool *full, NSString **why)
{
    NSDictionary *clip = [NSPropertyListSerialization propertyListWithData:[NSData dataWithContentsOfFile:path] ?: NSData.data options:0 format:NULL error:NULL];
    NSArray<NSData *> *pictures = clip[@"pictures"];
    const char *kind = [clip[@"codec"] UTF8String];
    CMVideoFormatDescriptionRef about = NULL;
    NSMutableArray *samples = [NSMutableArray array];
    *why = @"not a clip";
    if (!pictures.count || !kind || strlen(kind) != 4) return samples;
    NSDictionary *more = @{(__bridge NSString *)kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms: @{clip[@"atom"]: clip[@"config"]}};
    const CMVideoCodecType codec = (CMVideoCodecType)(kind[0] << 24 | kind[1] << 16 | kind[2] << 8 | kind[3]);
    if (CMVideoFormatDescriptionCreate(NULL, codec, [clip[@"width"] intValue], [clip[@"height"] intValue], (__bridge CFDictionaryRef)more, &about)) return samples;
    for (NSUInteger i = 0; i < pictures.count; ++i) {
        CMBlockBufferRef block = NULL;
        CMSampleBufferRef sample = NULL;
        const size_t bytes = pictures[i].length;
        const CMSampleTimingInfo when = {CMTimeMake(1, 30), CMTimeMake((int64_t)i, 30), kCMTimeInvalid};
        if (!CMBlockBufferCreateWithMemoryBlock(NULL, NULL, bytes, NULL, NULL, 0, bytes, kCMBlockBufferAssureMemoryNowFlag, &block) &&
            !CMBlockBufferReplaceDataBytes(pictures[i].bytes, block, 0, bytes) && !CMSampleBufferCreateReady(NULL, block, about, 1, 1, &when, 1, &bytes, &sample)) {
            if (![clip[@"keys"][i] boolValue])
                CFDictionarySetValue((CFMutableDictionaryRef)CFArrayGetValueAtIndex(CMSampleBufferGetSampleAttachmentsArray(sample, true), 0), kCMSampleAttachmentKey_NotSync,
                                     kCFBooleanTrue);
            [samples addObject:CFBridgingRelease(sample)];
        }
        if (block) CFRelease(block);
    }
    CFRelease(about);
    *sums = clip[@"sums"];
    *full = [clip[@"full"] boolValue];
    if (samples.count != pictures.count) [samples removeAllObjects];
    return samples;
}
static bool isKey(CMSampleBufferRef sample)
{
    CFArrayRef list = CMSampleBufferGetSampleAttachmentsArray(sample, false);
    CFDictionaryRef first = list && CFArrayGetCount(list) ? CFArrayGetValueAtIndex(list, 0) : NULL;
    return !first || CFDictionaryGetValue(first, kCMSampleAttachmentKey_NotSync) != kCFBooleanTrue;
}

static bool gOk = true;
// Compares a run with the reference from picture `from` on and prints the line. What the software decoder could not decode either (pictures
// that lean on ones before the start) is not asked for.
static void verdict(const char *clip, const char *check, OSStatus status, const Run *run, const Run *reference, NSUInteger from, const char *more)
{
    int expected = 0, missing = 0, wrong = 0, first = -1;
    for (int i = (int)from; i < run->count; ++i) {
        if (!reference->pictures[i].seen) continue;
        ++expected;
        const bool bad = !run->pictures[i].seen || (run->hash && memcmp(run->pictures[i].digest, reference->pictures[i].digest, CC_SHA256_DIGEST_LENGTH));
        missing += !run->pictures[i].seen;
        wrong += bad && run->pictures[i].seen;
        if (bad && first < 0) first = i;
    }
    const bool ok = !status && !missing && !wrong && run->errors <= reference->errors && !run->twice;
    gOk = gOk && ok;
    printf("%s %s: %s: %d of %d pictures", clip, check, ok ? "ok" : "FAILED", run->arrived, expected);
    if (run->hash) printf(", %d differ from software", wrong);
    if (first >= 0) printf(", first bad %d", first);
    if (status || run->errors) printf(", status %d, %d picture errors, first %d", (int)status, run->errors, (int)run->first);
    if (run->twice) printf(", %d came twice", run->twice);
    printf("%s\n", more);
    fflush(stdout);
}

static bool test(NSString *path)
{
    const char *clip = path.lastPathComponent.UTF8String;
    NSString *why = nil;
    NSArray<NSData *> *sums = nil;
    bool full = false;                                              // the stream's range; another one would be converted, and nothing be equal
    NSArray *samples = [path.pathExtension isEqual:@"clip"] ? samplesOfClip(path, &sums, &full, &why) : samplesOf([NSURL fileURLWithPath:path], &why);
    if (!samples.count) {
        printf("%s: FAILED: %s\n", clip, why.UTF8String);
        return gOk = false;
    }
    CMVideoFormatDescriptionRef about = CMSampleBufferGetFormatDescription((__bridge CMSampleBufferRef)samples[0]);
    const CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(about);
    const uint32_t codec = CMFormatDescriptionGetMediaSubType(about);
    NSNumber *bits = (__bridge NSNumber *)CMFormatDescriptionGetExtension(about, kCMFormatDescriptionExtension_BitsPerComponent);
    const bool deep = bits.intValue > 8 || [path containsString:@"10bit"];
    const uint32_t format = deep ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : full ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    const int count = (int)samples.count;
    const bool hardware = !gSoftware;
    printf("%s: %c%c%c%c %dx%d %s, %d pictures; VTIsHardwareDecodeSupported %d\n", clip, codec >> 24, codec >> 16 & 255, codec >> 8 & 255, codec & 255,
           size.width, size.height, deep ? "10 bit" : "8 bit", count, VTIsHardwareDecodeSupported(codec));

    double seconds = 0;
    Run *reference = newRun(count, true);
    OSStatus status = 0;
    if (sums) {
        for (int i = 0; i < count && i < (int)sums.count; ++i) {
            memcpy(reference->pictures[i].digest, sums[(NSUInteger)i].bytes, CC_SHA256_DIGEST_LENGTH);
            reference->pictures[i].seen = true;
            ++reference->arrived;
        }
    } else status = decode(samples, 0, false, format, 0, reference, NULL, &seconds);
    if (status || reference->arrived != count) {
        printf("%s software: FAILED: %d of %d pictures, status %d: nothing to compare with\n", clip, reference->arrived, count, (int)status);
        freeRun(reference);
        return gOk = false;
    }
    bool isHardware = false;
    char more[160];
    Run *run = newRun(count, true);
    status = decode(samples, 0, hardware, format, 0, run, &isHardware, NULL);
    snprintf(more, sizeof more, "; hardware %d", isHardware);
    verdict(clip, "plain", status, run, reference, 0, more);
    const bool opened = run->arrived > 0;
    freeRun(run);
    if (hardware && !isHardware) gOk = false;
    if (opened) {
        run = newRun(count, false);
        double fast = 0;
        status = decode(samples, 0, hardware, format, 0, run, NULL, &fast);
        snprintf(more, sizeof more, "; %.0f pictures/s", count / (fast > 0 ? fast : 1));
        verdict(clip, "speed", status, run, reference, 0, more);
        freeRun(run);

        run = newRun(count, true);
        status = decode(samples, 0, hardware, format, 3, run, NULL, NULL);
        verdict(clip, "pause", status, run, reference, 0, "; 3 s of nothing in the middle");
        freeRun(run);

        Run *two[2] = {newRun(count, true), newRun(count, true)};
        OSStatus answers[2] = {0, 0}, *each = answers;
        Run **both = two;
        dispatch_apply(2, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^(size_t i) {
            each[i] = decode(samples, 0, hardware, format, 0, both[i], NULL, NULL);
        });
        for (int i = 0; i < 2; ++i) {
            verdict(clip, i ? "two/b" : "two/a", answers[i], two[i], reference, 0, "");
            freeRun(two[i]);
        }
        NSUInteger key = 1;
        while (key < samples.count && !isKey((__bridge CMSampleBufferRef)samples[key])) ++key;
        if (key < samples.count) {
            Run *late = newRun(count, true);
            if (sums) memcpy(late->pictures, reference->pictures, (size_t)count * sizeof *late->pictures);
            else decode(samples, key, false, format, 0, late, NULL, NULL);
            run = newRun(count, true);
            status = decode(samples, key, hardware, format, 0, run, NULL, NULL);
            snprintf(more, sizeof more, "; from key picture %lu", (unsigned long)key);
            verdict(clip, "again", status, run, late, key, more);
            freeRun(run);
            freeRun(late);
        }
    }
    freeRun(reference);
    return opened;
}

static void registry(void)
{
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("BaldurVideo"));
    io_service_t apple = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleVideoToolboxParavirtualizationDriver"));
    printf("driver object %s, VideoToolbox service %s\n", service ? "present" : "absent", apple ? "published" : "ABSENT");
    for (NSString *key in @[@"baldur-video-stats", @"baldur-video-bringup", @"baldur-video-diag"]) {
        CFTypeRef value = service ? IORegistryEntryCreateCFProperty(service, (__bridge CFStringRef)key, NULL, 0) : NULL;
        if (value) printf("%s: %s\n", key.UTF8String, [(__bridge id)value description].UTF8String);
        if (value) CFRelease(value);
    }
    if (service) IOObjectRelease(service);
    if (apple) IOObjectRelease(apple);
}

// ------------------------------------------------------------------------------------------------------------------- the clips
// Moving edges, gradients and a little noise: something for prediction, transforms and the filters to do.
static void draw(CVPixelBufferRef image, int picture, bool deep)
{
    CVPixelBufferLockBaseAddress(image, 0);
    uint32_t noise = 0x9e3779b9u * (uint32_t)(picture + 1);
    for (size_t plane = 0; plane < 2; ++plane) {
        const size_t width = CVPixelBufferGetWidthOfPlane(image, plane), height = CVPixelBufferGetHeightOfPlane(image, plane);
        uint8_t *row = CVPixelBufferGetBaseAddressOfPlane(image, plane);
        for (size_t y = 0; y < height; ++y, row += CVPixelBufferGetBytesPerRowOfPlane(image, plane))
            for (size_t x = 0; x < width * (plane ? 2 : 1); ++x) {
                const size_t at = plane ? x / 2 : x, band = height / 8 ? height / 8 : 1;
                int value;
                if (plane) value = x & 1 ? 128 + (int)((y * 90 / height + (size_t)picture) % 90) - 45 : 128 + (int)((at * 90 / width + 2 * (size_t)picture) % 90) - 45;
                else {
                    value = 40 + (int)((at * 170 / width + y * 40 / height) % 180);
                    const size_t left = ((y / band) & 1 ? width - (size_t)(picture * 13) % width : (size_t)(picture * 7) % width);
                    if (y % band < band / 2 && at - left < width / 6) value = 215 - (int)(y % band);
                    noise = noise * 1664525u + 1013904223u;
                    value += (int)(noise >> 30) - 1;
                }
                value = value < 16 ? 16 : value > 235 ? 235 : value;
                if (deep) ((uint16_t *)row)[x] = (uint16_t)((value << 2 | (picture + (int)at) % 4) << 6);
                else row[x] = (uint8_t)value;
            }
    }
    CVPixelBufferUnlockBaseAddress(image, 0);
}

static bool make(NSString *folder, NSString *name, AVVideoCodecType codec, NSString *profile, int width, int height, int pictures, int rate, bool deep, bool reorder)
{
    NSURL *url = [NSURL fileURLWithPath:[folder stringByAppendingPathComponent:name]];
    [NSFileManager.defaultManager removeItemAtURL:url error:nil];
    NSError *error = nil;
    AVAssetWriter *writer = [AVAssetWriter assetWriterWithURL:url fileType:AVFileTypeQuickTimeMovie error:&error];
    NSDictionary *settings = @{AVVideoCodecKey: codec, AVVideoWidthKey: @(width), AVVideoHeightKey: @(height),
        AVVideoCompressionPropertiesKey: @{AVVideoAverageBitRateKey: @(rate), AVVideoMaxKeyFrameIntervalKey: @(pictures / 2), AVVideoProfileLevelKey: profile,
                                           AVVideoAllowFrameReorderingKey: @(reorder)}};
    AVAssetWriterInput *input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:settings];
    const uint32_t format = deep ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    AVAssetWriterInputPixelBufferAdaptor *adaptor = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:input
        sourcePixelBufferAttributes:@{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(format), (__bridge NSString *)kCVPixelBufferWidthKey: @(width),
                                      (__bridge NSString *)kCVPixelBufferHeightKey: @(height)}];
    [writer addInput:input];
    bool ok = [writer startWriting];
    [writer startSessionAtSourceTime:kCMTimeZero];
    for (int i = 0; ok && i < pictures; ++i) {
        while (!input.readyForMoreMediaData) usleep(2000);
        CVPixelBufferRef image = NULL;
        ok = !CVPixelBufferPoolCreatePixelBuffer(NULL, adaptor.pixelBufferPool, &image);
        if (ok) {
            draw(image, i, deep);
            ok = [adaptor appendPixelBuffer:image withPresentationTime:CMTimeMake(i, 30)];
            CVPixelBufferRelease(image);
        }
    }
    [input markAsFinished];
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [writer finishWritingWithCompletionHandler:^{dispatch_semaphore_signal(done);}];
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    ok = ok && writer.status == AVAssetWriterStatusCompleted;
    printf("%s: %s%s\n", name.UTF8String, ok ? "made" : "FAILED ", ok ? "" : [(writer.error ?: error) description].UTF8String);
    return ok;
}

static bool makeAll(NSString *folder)
{
    [NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:nil];
    NSString *main = (__bridge NSString *)kVTProfileLevel_HEVC_Main_AutoLevel, *main10 = (__bridge NSString *)kVTProfileLevel_HEVC_Main10_AutoLevel;
    return make(folder, @"1-h264-720p.mov", AVVideoCodecTypeH264, AVVideoProfileLevelH264HighAutoLevel, 1280, 720, 60, 3000000, false, true) &&
           make(folder, @"2-hevc-1080p.mov", AVVideoCodecTypeHEVC, main, 1920, 1080, 60, 4000000, false, true) &&
           make(folder, @"3-hevc-1080p-10bit.mov", AVVideoCodecTypeHEVC, main10, 1920, 1080, 60, 4000000, true, true) &&
           make(folder, @"4-hevc-4k-10bit.mov", AVVideoCodecTypeHEVC, main10, 3840, 2160, 60, 9000000, true, true);
}

static void tooLong(int signal)
{
    (void)signal;
    static const char text[] = "FAILED: gave up, the time is over (a decode call that does not return)\n";
    (void)write(STDOUT_FILENO, text, sizeof text - 1);
    _exit(1);
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        NSMutableArray<NSString *> *clips = [NSMutableArray array];
        NSString *only = nil;
        unsigned limit = 150;
        for (int i = 1; i < argc; ++i) {
            NSString *word = @(argv[i]);
            if ([word isEqual:@"--make"] && i + 1 < argc) return makeAll(@(argv[i + 1])) ? 0 : 1;
            else if ([word isEqual:@"--limit"] && i + 1 < argc) limit = (unsigned)atoi(argv[++i]);
            else if ([word isEqual:@"--only"] && i + 1 < argc) only = @(argv[++i]);
            else if ([word isEqual:@"--software"]) gSoftware = true;
            else if ([word isEqual:@"--sandbox"]) gSandbox = true;
            else [clips addObject:word];
        }
        setvbuf(stdout, NULL, _IOLBF, 0);
        // Before anything else: a program that asked VideoToolbox once keeps what it found then, and the result would be worth nothing. The second
        // class is this Mac's own decoder, so that the way through the service can be tried here, too.
        char *refused = NULL;
        if (gSandbox && sandbox_init("(version 1)(allow default)(deny iokit-open* (iokit-user-client-class \"AppleVideoToolboxParavirtualizationUserClient\")"
                                     "(iokit-user-client-class \"AppleAVDUserClient\"))", 0, &refused)) {
            printf("video test: FAILED: no sandbox: %s\n", refused ? refused : "");
            return 2;
        }
        if (gSandbox) printf("in a sandbox that forbids opening the decoder\n");
        VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_VP9);     // macOS offers these two only to programs that ask
        VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_AV1);
        signal(SIGALRM, tooLong);
        alarm(limit);
        if (!clips.count)
            for (NSString *name in [[NSFileManager.defaultManager contentsOfDirectoryAtPath:kClips error:nil] sortedArrayUsingSelector:@selector(compare:)])
                if (([name.pathExtension isEqual:@"mov"] || [name.pathExtension isEqual:@"clip"]) && (!only || [name containsString:only])) [clips addObject:[kClips stringByAppendingPathComponent:name]];
        bool any = false;
        for (NSString *clip in clips) @autoreleasepool {any |= test(clip);}
        registry();
        if (!clips.count) printf("no clip in %s\n", kClips.UTF8String);
        printf("video test: %s\n", !any ? "FAILED: nothing was decoded in hardware" : gOk ? "all ok" : "FAILED");
        return !any ? 2 : gOk ? 0 : 1;
    }
}
