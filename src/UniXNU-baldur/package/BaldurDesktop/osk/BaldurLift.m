// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <unistd.h>
#include "BaldurLift.h"
#ifndef BALDUR_LIFT_NODE            // tests/osk_lift_node.m has another one
#define BALDUR_LIFT_NODE "/dev/baldurlift"
#endif

static int gNode = -1;
static pthread_t gReader;
static bool gLeave, gGone;                          // the reader shall end; it has
static void (*gLog)(const char *, ...);
static void (*gFingers)(const uint8_t *, long);

bool baldurLiftReady(struct BaldurLiftReady *ready) {
    size_t bytes = sizeof *ready;
    if (sysctlbyname("debug.baldur_lift", ready, &bytes, NULL, 0) || bytes != sizeof *ready || !ready->width || !ready->height || !ready->most) return false;
    const CGDirectDisplayID display = CGMainDisplayID();
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    const bool same = mode && CGDisplayModeGetPixelWidth(mode) == ready->width && CGDisplayModeGetPixelHeight(mode) == ready->height;
    if (mode) CGDisplayModeRelease(mode);
    return same && fabs(CGDisplayRotation(display)) < 1;
}

static void wake(int signal) { (void)signal; }      // only so that read() comes back
static void *reader(void *node) {
    pthread_setname_np("lifted keyboard's fingers");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    struct { uint8_t bytes[kBaldurLiftReport]; } report;
    while (!__atomic_load_n(&gLeave, __ATOMIC_ACQUIRE)) {
        const ssize_t n = read((int)(intptr_t)node, &report, sizeof report);
        if (n < 0 && errno == EINTR) continue;
        if (n != (ssize_t)sizeof report) break;
        dispatch_async(dispatch_get_main_queue(), ^{ gFingers(report.bytes, sizeof report.bytes); });
    }
    memset_s(&report, sizeof report, 0, sizeof report);
    __atomic_store_n(&gGone, true, __ATOMIC_RELEASE);
    return NULL;
}
// The node is closed only when nobody reads from it any more: the driver puts the picture back then.
void baldurLiftClose(void) {
    if (gNode < 0) return;
    __atomic_store_n(&gLeave, true, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&gGone, __ATOMIC_ACQUIRE)) {        // again and again: the first signal may come just before the read
        pthread_kill(gReader, SIGUSR2);
        usleep(500);
    }
    pthread_join(gReader, NULL);
    close(gNode);
    gNode = -1;
}
bool baldurLiftOpen(void) {
    if (gNode >= 0 && !__atomic_load_n(&gGone, __ATOMIC_ACQUIRE)) return true;
    baldurLiftClose();
    const int node = open(BALDUR_LIFT_NODE, O_RDWR | O_CLOEXEC | O_NOCTTY);
    if (node < 0) return gLog("lift: the display driver is not to be had (%d)", errno), false;
    gLeave = gGone = false;
    if (pthread_create(&gReader, NULL, reader, (void *)(intptr_t)node)) return close(node), false;
    gNode = node;
    static const uint8_t none[kBaldurLiftReport] = {1};          // whoever was down when the node was closed has been lifted since, unheard
    gFingers(none, sizeof none);
    return true;
}
void baldurLiftPrepare(void (*log)(const char *, ...), void (*fingers)(const uint8_t *, long)) {
    gLog = log;
    gFingers = fingers;
    struct sigaction action = {.sa_handler = wake};             // without SA_RESTART
    sigaction(SIGUSR2, &action, NULL);
}

bool baldurLiftGive(struct BaldurLiftMessage m, const void *rows) {
    if (!baldurLiftOpen()) return false;
    m.magic = kBaldurLiftMagic;
    struct iovec part[2] = {{&m, sizeof m}, {(void *)(uintptr_t)rows, (size_t)m.rows * m.width * 4}};
    const ssize_t all = (ssize_t)(part[0].iov_len + part[1].iov_len);
    ssize_t n;
    do n = writev(gNode, part, m.rows ? 2 : 1); while (n < 0 && errno == EINTR);
    if (n == all) return true;
    gLog("lift: the display driver refused (%d)", n < 0 ? errno : 0);
    return false;
}
void baldurLiftDown(void) {
    struct BaldurLiftReady ready = {0};
    size_t bytes = sizeof ready;
    if (gNode < 0 || (!sysctlbyname("debug.baldur_lift", &ready, &bytes, NULL, 0) &&
                      baldurLiftGive((struct BaldurLiftMessage){.width = ready.width, .height = ready.height}, NULL))) return;
    baldurLiftClose();
}
