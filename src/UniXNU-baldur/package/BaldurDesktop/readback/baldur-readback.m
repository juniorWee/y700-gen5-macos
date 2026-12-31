// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-readback: does a program that reads back what the GPU wrote get the finished picture? No window, no browser; numbers only, no picture is kept.
//
//   baldur-readback                 everything, about 20 seconds
//   baldur-readback --samples N     N readings of each kind (6)
//   baldur-readback --no-lock       reads after "scheduled" without a lock: on a Mac this has to be wrong, or the test sees nothing
//
// A shader works on every pixel for about 12 ms and writes a pattern that the processor can work out by itself, into an IOSurface of a page's sizes, each time another one, so
// that a pixel of the time before is as wrong as a black one. Then the surface is read in each of the ways that programs use. "gpu" lines, one for each way and size:
//   at work   readings that began while the GPU worked for certain: not told as completed, and in the first half of the time that such work takes
//   wrong     readings with a wrong pixel; the most wrong pixels of one of them, and the first wrong place in it
//   stays     readings that were still wrong once the GPU was done: then it is not the time but the memory (caches, a picture that never arrived)
//   refused   the lock said no: right for kIOSurfaceLockAvoidSync while the GPU works
//   failed    no reading at all: the GPU's work failed, a wait ran out, or the lock said no for another reason; not counted as right or wrong
// "canvas" lines: CoreGraphics draws on its own, as a browser does for a canvas, and reads back in three ways; each reading is compared with the same one 300 ms later.
// Contract on Apple's GPUs: after waitUntilCompleted, a completed handler or a shared event everything is there; after waitUntilScheduled IOSurfaceLock waits for the GPU.
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <ImageIO/ImageIO.h>
#import <Metal/Metal.h>
#include <time.h>

extern CGContextRef CGIOSurfaceContextCreate(IOSurfaceRef, size_t, size_t, size_t, size_t, CGColorSpaceRef, uint32_t);
extern CGImageRef CGIOSurfaceContextCreateImage(CGContextRef);

static double ms(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }
enum { kTimes = 1664525, kPlus = 1013904223, kCanvasSizes = 2, kSizes = 3 };
static const struct { int w, h; } kSize[kSizes] = {{640, 400}, {1280, 800}, {2560, 1600}};
static const double kWork = 12;                 // ms of the GPU for one picture

static NSString *const kShader = @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Job { uint seed, rounds, width; };\n"
    "static float4 made(uint at, constant Job &j) {\n"
    "    uint v = at * 2654435761u ^ j.seed;\n"
    "    for (uint i = 0; i < j.rounds; ++i) v = v * 1664525u + 1013904223u;\n"
    "    v = (v >> 8 & 0xbfbfbfu) | 0x404040u;\n"
    "    return float4(v >> 16 & 255u, v >> 8 & 255u, v & 255u, 255u) / 255.0f;\n"
    "}\n"
    "kernel void fill(texture2d<float, access::write> to [[texture(0)]], constant Job &j [[buffer(0)]], uint2 p [[thread_position_in_grid]]) {\n"
    "    to.write(made(p.y * j.width + p.x, j), p);\n"
    "}\n"
    "vertex float4 whole(uint i [[vertex_id]]) { return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1); }\n"
    "fragment float4 paint(float4 at [[position]], constant Job &j [[buffer(0)]]) { return made(uint(at.y) * j.width + uint(at.x), j); }\n";
typedef struct { uint32_t seed, rounds, width; } Job;

static id<MTLDevice> gDevice;
static id<MTLCommandQueue> gQueue;
static id<MTLComputePipelineState> gFill;
static id<MTLRenderPipelineState> gPaint;
static id<MTLSharedEvent> gEvent;
static uint64_t gSignal;
static bool gNoLock;

static IOReturn hold(IOSurfaceRef f, IOSurfaceLockOptions how) { return gNoLock ? kIOReturnSuccess : IOSurfaceLock(f, how, NULL); }
static void leave(IOSurfaceRef f, IOSurfaceLockOptions how) { if (!gNoLock) IOSurfaceUnlock(f, how, NULL); }

static uint32_t expected(uint32_t at, uint32_t seed, uint32_t times, uint32_t plus) {     // the shader's rounds in one step: times^rounds and what the plus comes to
    const uint32_t v = (at * 2654435761u ^ seed) * times + plus;
    return 0xff000000u | (v >> 8 & 0xbfbfbfu) | 0x404040u;
}
typedef struct { long wrong; int x, y; } Look;
static Look look(const uint8_t *base, size_t row, int w, int h, const Job *j) {
    uint32_t times = 1, plus = 0;
    for (uint32_t i = 0; i < j->rounds; ++i) times *= kTimes, plus = plus * kTimes + kPlus;
    Look l = {0, -1, -1};
    for (int y = 0; y < h; ++y) {
        const uint32_t *p = (const uint32_t *)(const void *)(base + (size_t)y * row);
        for (int x = 0; x < w; ++x)
            if (p[x] != expected((uint32_t)(y * w + x), j->seed, times, plus) && !l.wrong++) l.x = x, l.y = y;
    }
    return l;
}

enum { Completed, CompletedHandler, SharedEvent, BlitBuffer, GetBytes, ScheduledRead, ScheduledWrite, ScheduledAfter, HandlerLock, AvoidSync, kWays };
static const char *const kWay[kWays] = {"completed, lock", "completed handler, lock", "shared event, lock", "blit to a buffer, completed", "completed, getBytes",
    "scheduled, lock to read", "scheduled, lock to write", "an empty one after it scheduled, lock", "scheduled handler, lock", "scheduled, lock without waiting"};

static IOSurfaceRef surface(int w, int h) {
    const size_t row = IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, (size_t)w * 4);
    return IOSurfaceCreate((__bridge CFDictionaryRef)@{(id)kIOSurfaceWidth: @(w), (id)kIOSurfaceHeight: @(h), (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfaceBytesPerRow: @(row),
        (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA')});
}
static void work(id<MTLCommandBuffer> c, id<MTLTexture> to, const Job *j, bool render) {
    if (render) {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = to;
        pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:pass];
        [e setRenderPipelineState:gPaint];
        [e setFragmentBytes:j length:sizeof *j atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
    } else {
        id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
        [e setComputePipelineState:gFill];
        [e setTexture:to atIndex:0];
        [e setBytes:j length:sizeof *j atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake((to.width + 15) / 16, (to.height + 15) / 16, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
        [e endEncoding];
    }
}

static int gpu(int samples) {
    int trouble = 0;
    for (int render = 0; render < 2; ++render) for (int s = 0; s < kSizes; ++s) @autoreleasepool {
        const int w = kSize[s].w, h = kSize[s].h;
        IOSurfaceRef f = surface(w, h);
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:(NSUInteger)w height:(NSUInteger)h mipmapped:NO];
        d.usage = MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
        d.storageMode = MTLStorageModeShared;
        id<MTLTexture> t = f ? [gDevice newTextureWithDescriptor:d iosurface:f plane:0] : nil;
        const size_t row = f ? IOSurfaceGetBytesPerRow(f) : 0;
        id<MTLBuffer> buffer = [gDevice newBufferWithLength:row * (size_t)h options:MTLResourceStorageModeShared];
        uint8_t *copy = malloc(row * (size_t)h);
        if (!f || !t || !buffer || !copy) { printf("NOT MEASURED: no surface of %dx%d\n", w, h); ++trouble; continue; }
        Job j = {1, 32, (uint32_t)w};
        double took = 0;
        for (int again = 0; ; ++again) {        // the first one also makes the shader ready
            id<MTLCommandBuffer> c = [gQueue commandBuffer];
            work(c, t, &j, render);
            const double from = ms();
            [c commit], [c waitUntilCompleted];
            took = ms() - from;
            if (c.status != MTLCommandBufferStatusCompleted) { printf("NOT MEASURED: the GPU's work failed: %s\n", c.error.localizedDescription.UTF8String); ++trouble; break; }
            if (!again) continue;
            if (took >= kWork || j.rounds >= 1u << 17) break;
            j.rounds *= 2;
        }
        printf("work %s %dx%d: %.1f ms with %u rounds\n", render ? "render" : "compute", w, h, took, j.rounds);
        for (int way = 0; way < kWays; ++way) {
            int busy = 0, wrong = 0, stays = 0, refused = 0, failed = 0;
            Look worst = {0, -1, -1};
            double waited = 0, locked = 0;
            for (int n = 0; n < samples; ++n) @autoreleasepool {
                j.seed = arc4random();
                id<MTLCommandBuffer> c = [gQueue commandBuffer];
                work(c, t, &j, render);
                dispatch_semaphore_t said = dispatch_semaphore_create(0);
                if (way == CompletedHandler) [c addCompletedHandler:^(id<MTLCommandBuffer> b) { (void)b; dispatch_semaphore_signal(said); }];
                if (way == HandlerLock) [c addScheduledHandler:^(id<MTLCommandBuffer> b) { (void)b; dispatch_semaphore_signal(said); }];
                if (way == SharedEvent) [c encodeSignalEvent:gEvent value:++gSignal];
                if (way == BlitBuffer) {
                    id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
                    [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                              toBuffer:buffer destinationOffset:0 destinationBytesPerRow:row destinationBytesPerImage:row * (size_t)h];
                    [e endEncoding];
                }
                const double from = ms();
                [c commit];
                id<MTLCommandBuffer> after = way == ScheduledAfter ? [gQueue commandBuffer] : nil;
                [after commit];
                bool good = true;
                const dispatch_time_t end = dispatch_time(DISPATCH_TIME_NOW, 5 * (int64_t)NSEC_PER_SEC);
                switch (way) {
                case Completed: case BlitBuffer: case GetBytes: [c waitUntilCompleted]; break;
                case CompletedHandler: case HandlerLock: good = !dispatch_semaphore_wait(said, end); break;
                case SharedEvent: good = [gEvent waitUntilSignaledValue:gSignal timeoutMS:5000]; break;
                case ScheduledAfter: [after waitUntilScheduled]; break;
                default: [c waitUntilScheduled];
                }
                const double then = ms();
                busy += way != SharedEvent && way != CompletedHandler && c.status < MTLCommandBufferStatusCompleted && then - from < took / 2;    // these two may be told before the status changes
                const IOSurfaceLockOptions how = way == ScheduledWrite ? 0 : way == AvoidSync ? kIOSurfaceLockReadOnly | kIOSurfaceLockAvoidSync : kIOSurfaceLockReadOnly;
                Look l = {0, -1, -1};
                if (way == BlitBuffer) l = look(buffer.contents, row, w, h, &j);
                else if (way == GetBytes) {
                    [t getBytes:copy bytesPerRow:row fromRegion:MTLRegionMake2D(0, 0, (NSUInteger)w, (NSUInteger)h) mipmapLevel:0];
                    l = look(copy, row, w, h, &j);
                } else {
                    const IOReturn no = hold(f, how);
                    if (no) {
                        if (way == AvoidSync && no == kIOReturnCannotLock) ++refused; else good = false;
                    } else {
                        locked += ms() - then;
                        memcpy(copy, IOSurfaceGetBaseAddress(f), row * (size_t)h);      // as fast as a program reads; looked at afterwards
                        leave(f, how);
                        l = look(copy, row, w, h, &j);
                    }
                }
                waited += then - from;
                [c waitUntilCompleted];
                if (!good || c.status != MTLCommandBufferStatusCompleted) { ++failed; continue; }
                wrong += l.wrong != 0;
                if (l.wrong > worst.wrong) worst = l;
                if (l.wrong) {          // the same place again: what was copied for the program, or the surface
                    usleep(20000);
                    if (way == BlitBuffer) stays += look(buffer.contents, row, w, h, &j).wrong != 0;
                    else if (way == GetBytes) {
                        [t getBytes:copy bytesPerRow:row fromRegion:MTLRegionMake2D(0, 0, (NSUInteger)w, (NSUInteger)h) mipmapLevel:0];
                        stays += look(copy, row, w, h, &j).wrong != 0;
                    } else if (!IOSurfaceLock(f, kIOSurfaceLockReadOnly, NULL)) {
                        stays += look(IOSurfaceGetBaseAddress(f), row, w, h, &j).wrong != 0;
                        IOSurfaceUnlock(f, kIOSurfaceLockReadOnly, NULL);
                    } else ++failed;
                }
            }
            printf("gpu %s %dx%d %s: readings %d, at work %d, wrong %d, stays %d, refused %d, failed %d, most %ld of %d pixels, first at %d,%d; waited %.2f ms, lock %.2f ms\n",
                render ? "render" : "compute", w, h, kWay[way], samples, busy, wrong, stays, refused, failed, worst.wrong, w * h, worst.x, worst.y, waited / samples, locked / samples);
        }
        free(copy);
        CFRelease(f);
    }
    return trouble;
}

// ---------------------------------------------------------------- CoreGraphics on the GPU

static const int kMark = 32;                    // a block of a known colour, drawn last, in the corner that is drawn last: is the late reading this very picture?
static void mark(CGContextRef c, int w, int h, int which) {
    (void)h;
    CGContextSetRGBFillColor(c, (100 + 15 * which) / 255.0, 200 / 255.0, 90 / 255.0, 1);
    CGContextFillRect(c, CGRectMake(w - kMark, 0, kMark, kMark));
}
static bool marked(NSData *pixels, int w, int h, int which) {
    const uint8_t *p = (const uint8_t *)pixels.bytes + ((size_t)(h - kMark / 2) * (size_t)w + (size_t)(w - kMark / 2)) * 4;
    return abs(p[2] - (100 + 15 * which)) < 9 && abs(p[1] - 200) < 9 && abs(p[0] - 90) < 9;
}
static void draw(CGContextRef c, int w, int h, int which) {     // the test page's pictures, no dark pixel in them
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    const CGFloat parts[8] = {0.9, 0.4 + 0.05 * which, 0.4, 1, 0.4, 0.5, 0.9 - 0.05 * which, 1}, places[2] = {0, 1};
    CGGradientRef g = CGGradientCreateWithColorComponents(space, parts, places, 2);
    CGContextDrawLinearGradient(c, g, CGPointZero, CGPointMake(w, h), kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation);
    CGContextSetRGBFillColor(c, 1, 1, 1, 0.4);
    for (int k = 0; k < 40; ++k) {
        const CGFloat r = 8 + k % 30;
        CGContextFillEllipseInRect(c, CGRectMake((k * 97 + which * 31) % w - r, (k * 61) % h - r, 2 * r, 2 * r));
    }
    mark(c, w, h, which);
    CGGradientRelease(g);
    CGColorSpaceRelease(space);
}
static NSData *into(CGImageRef image, int w, int h, bool jpeg) {   // its pixels, by way of a JPEG or not; nil: no picture
    if (!image) return nil;
    CGImageRef from = CGImageRetain(image);
    if (jpeg) {
        NSMutableData *file = [NSMutableData new];
        CGImageDestinationRef to = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)file, CFSTR("public.jpeg"), 1, NULL);
        CGImageDestinationAddImage(to, image, (__bridge CFDictionaryRef)@{(id)kCGImageDestinationLossyCompressionQuality: @0.8});
        const bool made = CGImageDestinationFinalize(to);
        CFRelease(to);
        CGImageRelease(from);
        if (!made) return nil;
        CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)file, NULL);
        from = source ? CGImageSourceCreateImageAtIndex(source, 0, NULL) : NULL;
        if (source) CFRelease(source);
        if (!from) return nil;
    }
    NSMutableData *pixels = [NSMutableData dataWithLength:(NSUInteger)w * (NSUInteger)h * 4];
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef c = CGBitmapContextCreate(pixels.mutableBytes, (size_t)w, (size_t)h, 8, (size_t)w * 4, space, (uint32_t)kCGImageAlphaPremultipliedFirst | (uint32_t)kCGBitmapByteOrder32Host);
    CGContextDrawImage(c, CGRectMake(0, 0, w, h), from);
    CGContextRelease(c);
    CGColorSpaceRelease(space);
    CGImageRelease(from);
    return pixels;
}
static NSData *locked(IOSurfaceRef f, int w, int h) {
    NSMutableData *pixels = [NSMutableData dataWithLength:(NSUInteger)w * (NSUInteger)h * 4];
    if (hold(f, kIOSurfaceLockReadOnly)) return nil;
    const uint8_t *base = IOSurfaceGetBaseAddress(f);
    for (int y = 0; y < h; ++y) memcpy((uint8_t *)pixels.mutableBytes + (size_t)y * (size_t)w * 4, base + (size_t)y * IOSurfaceGetBytesPerRow(f), (size_t)w * 4);
    leave(f, kIOSurfaceLockReadOnly);
    return pixels;
}
static Look differs(NSData *early, NSData *late, int w, int h) {  // or dark: a kept copy of the first reading would hide a difference
    const uint8_t *a = early.bytes, *b = late.bytes;
    Look l = {0, -1, -1};
    for (int i = 0; i < w * h; ++i, a += 4, b += 4)
        if ((memcmp(a, b, 4) || (a[0] < 24 && a[1] < 24 && a[2] < 24)) && !l.wrong++) l.x = i % w, l.y = i / w;
    return l;
}
static int canvas(int samples) {
    static const char *const ways[3] = {"flush, lock", "image into memory", "image into a JPEG"};
    int trouble = 0;
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    for (int s = 0; s < kCanvasSizes; ++s) for (int way = 0; way < 3; ++way) {
        const int w = kSize[s].w, h = kSize[s].h;
        int wrong = 0, stays = 0, failed = 0;
        Look worst = {0, -1, -1};
        double took = 0;
        for (int n = 0; n < samples; ++n) @autoreleasepool {
            IOSurfaceRef f = surface(w, h);
            CGContextRef c = f ? CGIOSurfaceContextCreate(f, (size_t)w, (size_t)h, 8, 32, space, (uint32_t)kCGImageAlphaPremultipliedFirst | (uint32_t)kCGBitmapByteOrder32Host) : NULL;
            if (!c) { printf("NOT MEASURED: no canvas of %dx%d\n", w, h); if (f) CFRelease(f); ++trouble; break; }
            draw(c, w, h, n % 10);
            const double from = ms();
            CGImageRef image = NULL;
            if (way) image = CGIOSurfaceContextCreateImage(c);
            else CGContextFlush(c);
            NSData *early = way ? into(image, w, h, way == 2) : locked(f, w, h);
            took += ms() - from;
            usleep(300000);
            CGImageRef again = NULL;
            if (way) {                  // a new image, not what the first one may have kept; the last block once more, or there would be nothing new to look at
                mark(c, w, h, n % 10);
                again = CGIOSurfaceContextCreateImage(c);
                usleep(100000);
            }
            NSData *late = way ? into(again, w, h, way == 2) : locked(f, w, h);
            CGImageRelease(again);
            CGImageRelease(image);
            CGContextRelease(c);
            CFRelease(f);
            if (!early || !late) { ++failed; continue; }
            const Look l = differs(early, late, w, h), after = differs(late, late, w, h);
            wrong += l.wrong != 0;
            stays += after.wrong != 0 || !marked(late, w, h, n % 10);
            if (l.wrong > worst.wrong) worst = l;
        }
        printf("canvas %dx%d %s: readings %d, wrong %d, stays %d, failed %d, most %ld of %d pixels, first at %d,%d; took %.2f ms\n",
            w, h, ways[way], samples, wrong, stays, failed, worst.wrong, w * h, worst.x, worst.y, took / samples);
    }
    CGColorSpaceRelease(space);
    return trouble;
}

int main(int count, char **words) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    int samples = 6;
    for (int i = 1; i < count; ++i) {
        if (!strcmp(words[i], "--samples") && i + 1 < count && atoi(words[i + 1]) > 0) samples = atoi(words[++i]);
        else if (!strcmp(words[i], "--no-lock")) gNoLock = true;
        else { fprintf(stderr, "usage: baldur-readback [--samples N] [--no-lock]\n"); return 2; }
    }
    @autoreleasepool {
        NSError *error = nil;
        gDevice = MTLCreateSystemDefaultDevice();
        gQueue = [gDevice newCommandQueue];
        gEvent = [gDevice newSharedEvent];
        id<MTLLibrary> library = [gDevice newLibraryWithSource:kShader options:nil error:&error];
        gFill = library ? [gDevice newComputePipelineStateWithFunction:[library newFunctionWithName:@"fill"] error:&error] : nil;
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [library newFunctionWithName:@"whole"];
        d.fragmentFunction = [library newFunctionWithName:@"paint"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        gPaint = library ? [gDevice newRenderPipelineStateWithDescriptor:d error:&error] : nil;
        if (!gDevice || !gQueue || !gEvent || !gFill || !gPaint) { printf("NOT MEASURED: %s\n", error ? error.localizedDescription.UTF8String : "no GPU"); return 1; }
        printf("%s, %d readings of each kind\n", gDevice.name.UTF8String, samples);
        const double from = ms();
        const int trouble = gpu(samples) + canvas(samples);
        printf("readback: done in %.1f s, %d parts not measured\n", (ms() - from) / 1e3, trouble);
        return trouble != 0;
    }
}
