// SPDX-License-Identifier: BSD-2-Clause-Patent
// Where does the time go when a program works in small steps with the GPU and waits for each of them? Settings pages with a picture of the wallpaper,
// the icon service and screenshots do that, and on the tablet a step took 12 to 30 ms. No window; prints times only.
//   baldur-steps [--picture FILE]... [--gpu]      without anything: the default wallpaper and the GPU
#import <CoreImage/CoreImage.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <ImageIO/ImageIO.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }
static int up(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static void tell(const char *what, double *t, unsigned n)
{
    if (!n) return;
    const double first = t[0];
    qsort(t, n, sizeof *t, up);
    printf("  %-58s %8.2f ms, one in ten over %8.2f, longest %8.2f, the first %8.2f (%u times)\n", what, t[n / 2], t[n * 9 / 10], t[n - 1], first, n);
    fflush(stdout);
}

// As the Displays page makes its picture of the wallpaper: a small picture out of the big one, 760 points at most.
static void picture(NSString *path)
{
    CGImageSourceRef from = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], NULL);
    NSDictionary *seen = from ? CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(from, 0, NULL)) : nil;
    if (from) CFRelease(from);
    printf("picture %s, %d x %d\n", path.lastPathComponent.UTF8String, [seen[(id)kCGImagePropertyPixelWidth] intValue], [seen[(id)kCGImagePropertyPixelHeight] intValue]);
    if (!seen) return;
    double t[4];
    unsigned n = 0;
    for (unsigned i = 0; i < 4; ++i) @autoreleasepool {
        const double start = ms();
        CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], NULL);
        CGImageRef small = source ? CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)@{
            (id)kCGImageSourceCreateThumbnailFromImageAlways: @YES, (id)kCGImageSourceThumbnailMaxPixelSize: @760,
            (id)kCGImageSourceCreateThumbnailWithTransform: @YES, (id)kCGImageSourceShouldCacheImmediately: @YES}) : NULL;
        if (small) t[n++] = ms() - start;
        if (small) CGImageRelease(small);
        if (source) CFRelease(source);
    }
    if (n) tell("a small picture of it", t, n);
    else printf("  could not be made\n");
}

static IOSurfaceRef surface(size_t w, size_t h)
{
    return IOSurfaceCreate((__bridge CFDictionaryRef)@{(id)kIOSurfaceWidth: @(w), (id)kIOSurfaceHeight: @(h), (id)kIOSurfaceBytesPerElement: @4,
                                                      (id)kIOSurfacePixelFormat: @(kCVPixelFormatType_32BGRA)});
}
static id<MTLTexture> texture(id<MTLDevice> device, IOSurfaceRef from)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:IOSurfaceGetWidth(from) height:IOSurfaceGetHeight(from)
                                                                            mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
    return [device newTextureWithDescriptor:d iosurface:from plane:0];
}
// Reads a square of 512 x 512 as a program does that looks at the finished picture; the sum keeps the compiler from leaving it out.
static uint64_t look(IOSurfaceRef s, size_t x, size_t y)
{
    uint64_t sum = 0;
    static uint8_t line[2048];
    IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
    const uint8_t *base = IOSurfaceGetBaseAddress(s);
    const size_t row = IOSurfaceGetBytesPerRow(s);
    for (size_t i = 0; i < 512; ++i) {
        memcpy(line, base + (y + i) * row + x * 4, sizeof line);
        sum += line[i];
    }
    IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
    return sum;
}

static void gpu(void)
{
    enum {Most = 200};
    static double t[Most], r[Most];
    double start = ms();
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> queue = [device newCommandQueue];
    printf("gpu %s, opened in %.1f ms\n", device.name.UTF8String ?: "none", ms() - start);
    if (!queue) return;

    // Nothing to do: what sending and waiting cost, after a pause of a few lengths. A GPU that has gone to sleep shows here.
    static const unsigned pause[] = {0, 1, 4, 16, 60, 250}, times[] = {200, 100, 60, 40, 20, 8};
    for (unsigned p = 0; p < 6; ++p) {
        for (unsigned i = 0; i < times[p]; ++i) @autoreleasepool {
            if (pause[p]) usleep(pause[p] * 1000);
            const double at = ms();
            id<MTLCommandBuffer> c = [queue commandBuffer];
            [c commit];
            [c waitUntilCompleted];
            t[i] = ms() - at;
        }
        char what[64];
        snprintf(what, sizeof what, "an empty step, %u ms after the last one", pause[p]);
        tell(what, t, times[p]);
    }

    // A step as the picture decoder does it: 512 x 512 written by the processor, put into its place in a 4K picture by the GPU, waited for, read back.
    IOSurfaceRef tile = surface(512, 512), canvas = surface(3840, 2160);
    id<MTLTexture> a = tile ? texture(device, tile) : nil, b = canvas ? texture(device, canvas) : nil;
    uint64_t sum = 0;
    if (a && b) {
        static double w[Most];
        for (unsigned i = 0; i < 80; ++i) @autoreleasepool {
            const size_t x = i % 7 * 512, y = i / 7 % 4 * 512;
            const double at = ms();
            IOSurfaceLock(tile, 0, NULL);
            memset(IOSurfaceGetBaseAddress(tile), (int)i, IOSurfaceGetBytesPerRow(tile) * 512);
            IOSurfaceUnlock(tile, 0, NULL);
            const double written = ms();
            id<MTLCommandBuffer> c = [queue commandBuffer];
            id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
            [e copyFromTexture:a sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(512, 512, 1) toTexture:b destinationSlice:0
                destinationLevel:0 destinationOrigin:MTLOriginMake(x, y, 0)];
            [e endEncoding];
            [c commit];
            [c waitUntilCompleted];
            const double done = ms();
            sum += look(canvas, x, y);
            w[i] = written - at, t[i] = done - written, r[i] = ms() - done;
        }
        tell("the processor writes 512 x 512", w, 80);
        tell("the GPU copies it into a 4K picture", t, 80);
        tell("the processor reads it there", r, 80);
    }

    // The same through Core Image, which makes the step's program too: with one context for all, and with a new one each time.
    for (unsigned fresh = 0; fresh < 2 && canvas && tile; ++fresh) {
        CIContext *one = [CIContext contextWithMTLCommandQueue:queue options:@{kCIContextCacheIntermediates: @NO}];
        const unsigned n = fresh ? 24 : 60;
        for (unsigned i = 0; i < n; ++i) @autoreleasepool {
            const double at = ms();
            CIContext *context = fresh ? [CIContext contextWithMTLDevice:device options:@{kCIContextCacheIntermediates: @NO}] : one;
            CIImage *image = [[CIImage imageWithIOSurface:tile] imageByApplyingFilter:@"CIColorControls" withInputParameters:@{@"inputSaturation": @0.5}];
            [context render:image toIOSurface:canvas bounds:CGRectMake(0, 0, 512, 512) colorSpace:NULL];
            sum += look(canvas, 0, 1648);
            t[i] = ms() - at;
        }
        tell(fresh ? "a step of Core Image, everything made anew" : "a step of Core Image", t, n);
    }
    printf("  (%llu)\n", (unsigned long long)(sum & 1));
    if (tile) CFRelease(tile);
    if (canvas) CFRelease(canvas);
}

int main(int count, char **word)
{
    @autoreleasepool {
        bool some = false;
        for (int i = 1; i < count; ++i) {
            if (!strcmp(word[i], "--picture") && i + 1 < count) picture(@(word[++i])), some = true;
            else if (!strcmp(word[i], "--gpu")) gpu(), some = true;
            else {
                fprintf(stderr, "usage: baldur-steps [--picture FILE]... [--gpu]\n");
                return 2;
            }
        }
        if (!some) picture(@"/System/Library/CoreServices/DefaultDesktop.heic"), gpu();
    }
    return 0;
}
