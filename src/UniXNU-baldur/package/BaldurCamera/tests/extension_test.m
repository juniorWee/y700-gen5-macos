// SPDX-License-Identifier: BSD-2-Clause-Patent
// The camera extension with a kernel that is played: what programs would get, that a sensor is on only between start and stop, and what happens
// when the kernel says no, stops by itself or sends nonsense. No camera of this computer is touched, nothing is registered with CoreMediaIO.
#import <CoreMediaIO/CoreMediaIO.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <mach/mach_time.h>
#include "BaldurCameraAbi.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "extension_test line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum { kSlot = 0xf00000 };
static struct {
    _Atomic(int) open, on;
    _Atomic(uint32_t) starts, frames;
    int busy, refuse, dieAfter, nonsense;
    uint32_t camera;
    uint8_t *memory;
} k;

static io_service_t playedService(mach_port_t port, CFDictionaryRef matching) {(void)port; CFRelease(matching); return 77;}
static kern_return_t playedRelease(io_object_t object) {(void)object; return 0;}
static kern_return_t playedOpen(io_service_t service, task_port_t task, uint32_t type, io_connect_t *connection)
{
    (void)task;
    CHECK(service == 77 && !type);
    ++k.open;
    *connection = 78;
    return 0;
}
static kern_return_t playedClose(io_connect_t connection) {CHECK(connection == 78); --k.open; k.on = 0; return 0;}
static kern_return_t playedMap(io_connect_t c, uint32_t type, task_port_t task, mach_vm_address_t *at, mach_vm_size_t *size, IOOptionBits options)
{
    (void)task;
    CHECK(c == 78 && !type && (options & kIOMapReadOnly) && k.on);
    *at = (mach_vm_address_t)k.memory;
    *size = (mach_vm_size_t)kBaldurCameraSlots * kSlot;
    return 0;
}
static kern_return_t playedUnmap(io_connect_t c, uint32_t type, task_port_t task, mach_vm_address_t at) {(void)task; CHECK(c == 78 && !type && at); return 0;}
static kern_return_t playedCall(io_connect_t c, uint32_t selector, const uint64_t *in, uint32_t inCount, const void *inBytes, size_t inSize, uint64_t *out, uint32_t *outCount,
                                void *outBytes, size_t *outSize)
{
    (void)out, (void)outCount;
    CHECK(c == 78 && !inBytes && !inSize);
    switch (selector) {
    case kBaldurCameraInfo: {
        CHECK(*outSize == sizeof(BaldurCameraInfoReply) && !inCount);
        *(BaldurCameraInfoReply *)outBytes = (BaldurCameraInfoReply){kBaldurCameraAbi, 3, kSlot, kBaldurCameraSlots, 0, 0, 0, 0, 50, 0};
        return 0;
    }
    case kBaldurCameraStart:
        CHECK(inCount == 1 && in[0] < 2 && !k.on);
        if (k.refuse) return kIOReturnNotResponding;
        if (k.busy) return --k.busy, kIOReturnBusy;
        k.camera = (uint32_t)in[0];
        k.on = 1;
        ++k.starts;
        k.frames = 0;
        return 0;
    case kBaldurCameraStop: k.on = 0; return 0;
    case kBaldurCameraWait: {
        CHECK(inCount == 2 && *outSize == sizeof(BaldurCameraFrame) && k.on);
        usleep(10000);
        if (k.dieAfter && k.frames == (uint32_t)k.dieAfter) return k.on = 0, k.dieAfter = 0, kIOReturnNotResponding;
        if (k.frames % 5 == 4 && in[0] == k.frames && !(arc4random() & 3)) return kIOReturnTimeout;
        const uint32_t n = ++k.frames;
        const uint32_t width = k.camera ? 4080 : 3264, height = k.camera ? 3072 : 2448, stride = (width / 4 * 5 + 15) & ~15u;
        *(BaldurCameraFrame *)outBytes = (BaldurCameraFrame){kBaldurCameraAbi, k.camera, k.nonsense ? 9 : n % 4, n, width, height, stride, stride * height,
                                                             k.camera, 64, 512, 20000, 2, 0, 0, 0, mach_absolute_time()};
        return 0;
    }
    }
    CHECK(!"selector");
    return -1;
}
static kern_return_t playedScalar(io_connect_t c, uint32_t selector, const uint64_t *in, uint32_t inCount, uint64_t *out, uint32_t *outCount)
{
    return playedCall(c, selector, in, inCount, NULL, 0, out, outCount, NULL, NULL);
}
#define IOServiceGetMatchingService playedService
#define IOObjectRelease playedRelease
#define IOServiceOpen playedOpen
#define IOServiceClose playedClose
#define IOConnectMapMemory64 playedMap
#define IOConnectUnmapMemory64 playedUnmap
#define IOConnectCallMethod playedCall
#define IOConnectCallScalarMethod playedScalar
#define main extensionMain
#include "BaldurCameraExtension.m"
#undef main

@interface Sink : NSObject {
@public
    _Atomic(uint32_t) count, beginnings, dropped;
    uint64_t last;
    uint32_t width, height;
    OSType format;
}
@end
@implementation Sink
- (void)sendSampleBuffer:(CMSampleBufferRef)sample discontinuity:(CMIOExtensionStreamDiscontinuityFlags)flags hostTimeInNanoseconds:(uint64_t)time
{
    CHECK(CMSampleBufferIsValid(sample) && CMSampleBufferDataIsReady(sample) && time > last);
    CHECK(CMTimeCompare(CMSampleBufferGetPresentationTimeStamp(sample), CMTimeMake((int64_t)time, 1000000000)) == 0);
    CVPixelBufferRef buffer = CMSampleBufferGetImageBuffer(sample);
    CHECK(CVPixelBufferGetIOSurface(buffer));
    width = (uint32_t)CVPixelBufferGetWidth(buffer), height = (uint32_t)CVPixelBufferGetHeight(buffer), format = CVPixelBufferGetPixelFormatType(buffer);
    CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    const uint8_t *middle = CVPixelBufferIsPlanar(buffer) ? (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(buffer, 0) + CVPixelBufferGetBytesPerRowOfPlane(buffer, 0) * (height / 2)
                                                           : (const uint8_t *)CVPixelBufferGetBaseAddress(buffer) + CVPixelBufferGetBytesPerRow(buffer) * (height / 2);
    CHECK(middle[width / 2] > 60);                                  // a grey picture, not an empty buffer
    CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    last = time;
    if (flags & CMIOExtensionStreamDiscontinuityFlagTime) ++beginnings;
    if (flags & CMIOExtensionStreamDiscontinuityFlagSampleDropped) ++dropped;
    ++count;
}
- (void)notifyPropertiesChanged:(NSDictionary *)changed {CHECK(changed.count == 1);}
@end

static void until(_Atomic(uint32_t) *value, uint32_t least)
{
    for (int i = 0; i < 500 && *value < least; ++i) usleep(20000);
    CHECK(*value >= least);
}

int main(void)
{
    @autoreleasepool {
        gLog = os_log_create("org.baldur.camera", "test");
        k.memory = valloc((size_t)kBaldurCameraSlots * kSlot);
        for (size_t i = 0; i < (size_t)kBaldurCameraSlots * kSlot; ++i) k.memory[i] = (uint8_t)(i % 5 == 4 ? 0 : 60);

        NSError *error = nil;
        for (uint32_t camera = 0; camera < 2; ++camera) {
            BaldurStream *s = [[BaldurStream alloc] initWithName:@"test" identifier:[NSUUID UUID] camera:camera];
            CHECK(s && s.formats.count == kFormatCount);
            Sink *sink = [Sink new];
            s.stream = (CMIOExtensionStream *)sink;
            CHECK(!k.on && [s startStreamAndReturnError:&error] && [s startStreamAndReturnError:&error]);
            until(&sink->count, 5);
            CHECK(k.on && k.camera == camera && k.starts == 1 + camera * 7 && sink->beginnings == 1 && sink->width == 1280 && sink->height == 720);
            for (uint32_t i = 0; i < kFormatCount; ++i) {           // a change while it runs
                CMIOExtensionStreamProperties *wish = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
                wish.activeFormatIndex = @(i);
                CHECK([s setStreamProperties:wish error:&error]);
                until(&sink->count, sink->count + 3);
                CHECK(sink->width == kFormats[i].width && sink->height == kFormats[i].height && sink->format == kFormats[i].format);
            }
            CMIOExtensionStreamProperties *wrong = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
            wrong.activeFormatIndex = @(kFormatCount);
            CHECK(![s setStreamProperties:wrong error:&error] && error);
            CHECK([s stopStreamAndReturnError:&error] && !k.on && !k.open);
            const uint32_t before = sink->count;
            usleep(100000);
            CHECK(sink->count == before && [s stopStreamAndReturnError:&error]);

            k.busy = 2;                                             // the other camera is still going down
            CHECK([s startStreamAndReturnError:&error]);
            until(&sink->count, before + 3);
            CHECK([s stopStreamAndReturnError:&error] && !k.on && !k.open);

            k.refuse = 1;                                           // no camera: no pictures, no endless attempts
            CHECK([s startStreamAndReturnError:&error]);
            usleep(200000);
            CHECK(!k.open && !k.on);
            k.refuse = 0;

            const uint32_t starts = k.starts, count = sink->count;  // the sensor dies once: it is started again
            k.dieAfter = 4;
            CHECK([s startStreamAndReturnError:&error]);
            until(&sink->count, count + 10);
            CHECK(k.starts == starts + 2 && [s stopStreamAndReturnError:&error] && !k.on && !k.open);

            k.nonsense = 1;
            CHECK([s startStreamAndReturnError:&error]);
            usleep(200000);
            CHECK(!k.open && !k.on);
            k.nonsense = 0;
            for (int i = 0; i < 2; ++i) {                           // quickly on and off
                CHECK([s startStreamAndReturnError:&error] && [s stopStreamAndReturnError:&error] && !k.on && !k.open);
            }
            k.starts = 7;
        }
        BaldurDevice *device = [[BaldurDevice alloc] initWithName:@"Front Camera" device:[NSUUID UUID].UUIDString stream:[NSUUID UUID].UUIDString camera:0];
        CHECK(device && [device devicePropertiesForProperties:device.availableProperties error:&error].transportType.unsignedIntValue == 'bltn');
        printf("extension: all tests passed\n");
    }
    return 0;
}
