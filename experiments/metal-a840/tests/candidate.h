// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#include <sys/stat.h>

@protocol ProbeDeviceFactory
- (instancetype)initWithAcceleratorPort:(io_service_t)port;
@end

static id<MTLDevice> candidate(void) {
    setbuf(stdout, NULL);
    const char *path = getenv("TEST_METAL_BUNDLE");
    if (!path) return MTLCreateSystemDefaultDevice();
    if (NSClassFromString(@"NMAdrenoMetalDevice")) {
        fprintf(stderr, "Another NativeMetal bundle is already loaded\n");
        return nil;
    }
    NSString *bundlePath = [NSString stringWithUTF8String:path];
    NSBundle *bundle = [NSBundle bundleWithPath:bundlePath];
    NSError *error = nil;
    if (!bundle || ![bundle loadAndReturnError:&error]) {
        NSLog(@"Unable to load %@: %@", bundlePath, error);
        return nil;
    }
    Class deviceClass = bundle.principalClass;
    const char *image = deviceClass ? class_getImageName(deviceClass) : NULL;
    struct stat expected, actual;
    if (!image || stat(bundle.executablePath.fileSystemRepresentation, &expected) ||
        stat(image, &actual) || actual.st_dev != expected.st_dev || actual.st_ino != expected.st_ino) {
        fprintf(stderr, "Unexpected image %s for %s\n", image ?: "(nil)", bundle.executablePath.fileSystemRepresentation);
        return nil;
    }
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AGXAccelerator"));
    if (!service) return nil;
    id<ProbeDeviceFactory> shell = [deviceClass alloc];
    id gpu = [shell initWithAcceleratorPort:service];
    IOObjectRelease(service);
    puts("Verified the plug-in image.");
    return gpu;
}
