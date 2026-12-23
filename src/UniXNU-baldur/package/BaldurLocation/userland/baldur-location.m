// SPDX-License-Identifier: BSD-2-Clause-Patent
// Location Services on this tablet, for root. "on" switches them on, as System Settings does. "test" says whether macOS finds out where it
// is, and how exactly. The place itself is never printed.
//
// The test asks as macOS's own "Time Zone & System Customization" service (entitlement com.apple.locationd.effective_bundle), which needs no
// answer to a question on the screen. If that service is off in System Settings, the test says "not allowed".
#import <CoreLocation/CoreLocation.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

@interface CLLocationManager (BaldurPrivate)
+ (void)setLocationServicesEnabled:(BOOL)enabled;
- (instancetype)initWithEffectiveBundlePath:(NSString *)path delegate:(id<CLLocationManagerDelegate>)delegate onQueue:(dispatch_queue_t)queue;
@end

static NSString *const kService = @"/System/Library/LocationBundles/TimeZone.bundle";

@interface BaldurLocationTest : NSObject <CLLocationManagerDelegate>
@property(nonatomic) NSDate *start;
@property(nonatomic) NSInteger lastError;   // of kCLErrorDomain; -1: none yet
@property(nonatomic) BOOL sawOld;
@property(nonatomic) BOOL found;
@property(nonatomic) dispatch_semaphore_t finished;
@end

@implementation BaldurLocationTest
- (instancetype)init {
    if ((self = [super init])) {
        _start = [NSDate date];
        _lastError = -1;
        _finished = dispatch_semaphore_create(0);
    }
    return self;
}

- (void)locationManagerDidChangeAuthorization:(CLLocationManager *)manager {
    CLAuthorizationStatus status = manager.authorizationStatus;
    puts(status == kCLAuthorizationStatusAuthorizedAlways ? "test client: allowed" :
         status == kCLAuthorizationStatusNotDetermined ? "test client: not decided" : "test client: not allowed");
}

- (void)locationManager:(CLLocationManager *)manager didUpdateLocations:(NSArray<CLLocation *> *)locations {
    (void)manager;
    for (CLLocation *location in locations) {
        if (self.found || location.horizontalAccuracy < 0)
            continue;
        // locationd first hands out what it still knows. Only a place found after the start proves that scan and request work today.
        if ([location.timestamp compare:self.start] == NSOrderedAscending) {
            if (!self.sawOld)
                puts("an older place is known, waiting for a new one");
            self.sawOld = YES;
            continue;
        }
        self.found = YES;
        printf("place found, accuracy %.0f m, after %.0f s\n", location.horizontalAccuracy, -self.start.timeIntervalSinceNow);
        dispatch_semaphore_signal(self.finished);
    }
}

- (void)locationManager:(CLLocationManager *)manager didFailWithError:(NSError *)error {
    (void)manager;
    self.lastError = error.code;   // 0 (not found yet) and 2 (network) may still be followed by a place
}
@end

static int switch_on(void) {
    if (![CLLocationManager locationServicesEnabled]) {
        if (![CLLocationManager respondsToSelector:@selector(setLocationServicesEnabled:)]) {
            puts("location services: this macOS has no call to switch them on");
            return 1;
        }
        [CLLocationManager setLocationServicesEnabled:YES];
        for (int i = 0; i < 20 && ![CLLocationManager locationServicesEnabled]; i++)
            usleep(250000);
    }
    BOOL on = [CLLocationManager locationServicesEnabled];
    printf("location services: %s\n", on ? "on" : "still off");
    return on ? 0 : 1;
}

static int test(int seconds) {
    if (![CLLocationManager locationServicesEnabled]) {
        puts("location services: off");
        return 1;
    }
    puts("location services: on");
    if (![CLLocationManager instancesRespondToSelector:@selector(initWithEffectiveBundlePath:delegate:onQueue:)]) {
        puts("no test: this macOS has no client that acts for a system service");
        return 1;
    }
    BaldurLocationTest *result = [BaldurLocationTest new];
    dispatch_queue_t queue = dispatch_queue_create("org.baldur.location", DISPATCH_QUEUE_SERIAL);
    CLLocationManager *manager = [[CLLocationManager alloc] initWithEffectiveBundlePath:kService delegate:result onQueue:queue];
    manager.desiredAccuracy = kCLLocationAccuracyHundredMeters;
    [manager startUpdatingLocation];
    long late = dispatch_semaphore_wait(result.finished, dispatch_time(DISPATCH_TIME_NOW, seconds * (int64_t)NSEC_PER_SEC));
    [manager stopUpdatingLocation];
    if (late && result.lastError >= 0)
        printf("no place after %d s, last error %ld (0 not found, 1 refused, 2 network)\n", seconds, (long)result.lastError);
    else if (late)
        printf("no place after %d s, no error either\n", seconds);
    return late ? 1 : 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        if (argc == 2 && !strcmp(argv[1], "on")) {
            alarm(30);   // tune.sh waits for it at every boot until it has worked once
            return switch_on();
        }
        int seconds = argc == 3 ? atoi(argv[2]) : 60;
        if ((argc == 2 || argc == 3) && !strcmp(argv[1], "test") && seconds > 0) {
            alarm((unsigned)seconds + 10);
            return test(seconds);
        }
        fprintf(stderr, "usage: baldur-location on | test [SECONDS]\n");
        return 2;
    }
}
