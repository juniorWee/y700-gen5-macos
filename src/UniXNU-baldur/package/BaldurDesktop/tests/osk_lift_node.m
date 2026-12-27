// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurLift.m with a pseudo terminal in place of the display driver's node: what is written arrives whole, fingers reach the main thread, and the node
// can be closed while somebody waits for the next finger.
//   xcrun clang -fobjc-arc -Wall -Wextra -I package/BaldurDesktop/osk -I package/BaldurGopDisplay package/BaldurDesktop/tests/osk_lift_node.m -framework Foundation -framework CoreGraphics -o /tmp/n && /tmp/n
#include <util.h>
#include <termios.h>
static char gPath[128];
#define BALDUR_LIFT_NODE gPath
#import "BaldurLift.m"

#define CHECK(ok) do { if (!(ok)) { printf("  FAILED line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)
static unsigned gHeard, gUps, gLast;
static void quiet(const char *format, ...) { (void)format; }
static void heard(const uint8_t *report, long bytes) {
    CHECK([NSThread isMainThread] && bytes == kBaldurLiftReport && report[0] == 1);
    if (report[1]) ++gHeard, gLast = report[3]; else ++gUps;
}
static void until(bool (^done)(void)) {
    for (int i = 0; i < 2000 && !done(); ++i) [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.001]];
    CHECK(done());
}
static int terminal(void) {
    int driver, node;
    struct termios raw;
    CHECK(!openpty(&driver, &node, gPath, NULL, NULL) && !tcgetattr(node, &raw));
    cfmakeraw(&raw);
    raw.c_cc[VMIN] = kBaldurLiftReport;                 // whole reports, as the driver gives them
    CHECK(!tcsetattr(node, TCSANOW, &raw));
    return driver;                                      // the other end stays open: the settings live as long as it does
}
int main(void) {
    @autoreleasepool {
        baldurLiftPrepare(quiet, heard);
        const int driver = terminal();
        for (int round = 0; round < 3; ++round) {
            const unsigned ups = gUps, before = gHeard;
            CHECK(baldurLiftOpen() && baldurLiftOpen() && gUps == ups + 1);         // everybody up, once
            for (uint8_t i = 1; i <= 5; ++i) {
                uint8_t report[kBaldurLiftReport] = {1, 5, 0, i};
                CHECK(write(driver, report, sizeof report) == sizeof report);
            }
            until(^bool { return gHeard == before + 5; });
            CHECK(gLast == 5);
            uint8_t rows[2 * 4 * 16], got[sizeof(struct BaldurLiftMessage) + sizeof rows];
            for (size_t i = 0; i < sizeof rows; ++i) rows[i] = (uint8_t)(i * 7 + round);
            CHECK(baldurLiftGive((struct BaldurLiftMessage){.width = 2, .height = 64, .keys = 16, .rows = 16, .shift = 16}, rows));
            size_t have = 0;
            while (have < sizeof got) { const ssize_t n = read(driver, got + have, sizeof got - have); CHECK(n > 0); have += (size_t)n; }
            const struct BaldurLiftMessage *m = (const void *)got;
            CHECK(m->magic == kBaldurLiftMagic && m->keys == 16 && m->shift == 16 && !memcmp(got + sizeof *m, rows, sizeof rows));
            const uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            baldurLiftDown();                           // no such driver on a Mac: it closes the node, with the reader asleep in it
            const double ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / 1e6;
            CHECK(gNode < 0 && ms < 500);
            baldurLiftDown();
            printf("closed in %.1f ms\n", ms);
        }
        strcpy(gPath, "/dev/there is no such node");
        CHECK(!baldurLiftOpen() && !baldurLiftGive((struct BaldurLiftMessage){.width = 2, .height = 64}, NULL) && gNode < 0);
        puts("lift's node: all passed");
        return 0;
    }
}
