// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of keepSize in rotate/baldur-rotated.m: after a turn the desktop has the size and the refresh rate it had before, also when there are
// several rates for each size (baldur-modes=1). The display and its modes are made up; nothing of the Mac it runs on is changed.
//   xcrun clang -Wall -Wextra -fobjc-arc -fblocks -fsanitize=address,undefined -I.. rotate_rate.m -framework Foundation -framework CoreGraphics \
//       -framework IOKit -o /tmp/rate && /tmp/rate
#import <Foundation/Foundation.h>
#include <CoreGraphics/CoreGraphics.h>
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } ++checks; } while (0)
static int checks;

struct Mode { size_t width, height, pixelsWide, pixelsHigh; double rate; };
static struct Mode modes[64];
static int count, now, changes, completed;
static const struct Mode *of(CGDisplayModeRef m) { return (const struct Mode *)(const void *)m; }
static CGDisplayModeRef fakeMode(CGDirectDisplayID d) { (void)d; return (CGDisplayModeRef)(void *)&modes[now]; }
static CFArrayRef fakeModes(CGDirectDisplayID d, CFDictionaryRef o)
{
    (void)d, (void)o;
    const void *all[64];
    for (int i = 0; i < count; ++i) all[i] = &modes[i];
    return CFArrayCreate(NULL, all, count, NULL);
}
static int chosen;
static CGError fakeConfigure(CGDisplayConfigRef c, CGDirectDisplayID d, CGDisplayModeRef m, CFDictionaryRef o) { (void)c, (void)d, (void)o; chosen = (int)(of(m) - modes), ++changes; return kCGErrorSuccess; }
static CGError fakeBegin(CGDisplayConfigRef *c) { *c = NULL; return kCGErrorSuccess; }
static CGError fakeComplete(CGDisplayConfigRef c, CGConfigureOption o) { (void)c; CHECK(o == kCGConfigurePermanently); now = chosen, ++completed; return kCGErrorSuccess; }
#define CGDisplayCopyDisplayMode fakeMode
#define CGDisplayCopyAllDisplayModes fakeModes
#define CGDisplayModeGetWidth(m) (of(m)->width)
#define CGDisplayModeGetHeight(m) (of(m)->height)
#define CGDisplayModeGetPixelWidth(m) (of(m)->pixelsWide)
#define CGDisplayModeGetPixelHeight(m) (of(m)->pixelsHigh)
#define CGDisplayModeGetRefreshRate(m) (of(m)->rate)
#define CGDisplayModeRelease(m) ((void)(m))
#define CGBeginDisplayConfiguration fakeBegin
#define CGConfigureDisplayWithDisplayMode fakeConfigure
#define CGCompleteDisplayConfiguration fakeComplete
#define CGCancelDisplayConfiguration(c) (kCGErrorSuccess)
#define main rotatedMain
#include "rotate/baldur-rotated.m"
#undef main

static void offer(int rates)                                        // the panel's sizes, both ways round, each at every rate
{
    const double hz[] = {165, 120, 90, 60};
    const size_t sizes[][4] = {{1520, 952, 3040, 1904}, {1520, 952, 1520, 952}, {3040, 1904, 3040, 1904}, {1024, 641, 2048, 1282}};
    count = 0;
    for (int s = 0; s < 4; ++s) for (int turned = 0; turned < 2; ++turned) for (int r = 0; r < rates; ++r)
        modes[count++] = turned ? (struct Mode){sizes[s][1], sizes[s][0], sizes[s][3], sizes[s][2], hz[r]} : (struct Mode){sizes[s][0], sizes[s][1], sizes[s][2], sizes[s][3], hz[r]};
}

int main(void)
{
    @autoreleasepool {
        for (int rates = 1; rates <= 4; ++rates) {
            offer(rates);
            for (int want = 0; want < count; ++want) for (int got = 0; got < count; ++got) {
                now = got, changes = completed = 0;
                const DrawnSize w = {modes[want].width, modes[want].height, modes[want].pixelsWide, modes[want].pixelsHigh, modes[want].rate};
                keepSize(1, w);
                CHECK(now == want && changes == (want != got) && completed == changes);
            }
        }
        // A size there is not: left alone. A rate there is not (the driver has fallen back since): the nearest.
        now = 3, changes = 0;
        keepSize(1, (DrawnSize){1111, 700, 2222, 1400, 120});
        CHECK(now == 3 && !changes);
        now = 0;
        keepSize(1, (DrawnSize){1520, 952, 3040, 1904, 131});
        CHECK(modes[now].rate == 120);
        now = 5, changes = 0;
        keepSize(1, (DrawnSize){0});
        CHECK(now == 5 && !changes);
        printf("all passed: %d checks\n", checks);
    }
    return 0;
}
