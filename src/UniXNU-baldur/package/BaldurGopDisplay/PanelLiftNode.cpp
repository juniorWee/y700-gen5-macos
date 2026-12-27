// SPDX-License-Identifier: BSD-2-Clause-Patent
// /dev/baldurlift: the on-screen keyboard hands its own picture to the display driver, which shows it below macOS's lifted one (docs/baldur-keyboard.md).
// and gets the fingers that are on it from BaldurTouch.cpp. What is written and read is in PanelLiftMessage.h; the drawing is PanelTurn.cpp's. One
// program at a time, root's or the user's whose desktop is on the screen.
// When that program ends, however it ends, the node is closed and the picture is back at once.
//
// The node and debug.baldur_lift are there as soon as there are pictures to lift and BaldurTouch.cpp can tell the keyboard's fingers from macOS's,
// whatever baldur-osk-lift says: that is only what is chosen until the user chooses (1, the default: lifted; 0: the window makes room).
//
// Nothing here knows which key is pressed, but the rows that change tell where: neither they nor their number are logged.
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include "PanelLift.h"

extern "C" bool baldur_panel_lift_begin(void);          // PanelTurn.cpp
extern "C" void baldur_panel_lift_end(void);
extern "C" bool baldur_panel_lift(const uint8_t *layer, uint32_t width, uint32_t height, uint32_t keys, uint32_t first, uint32_t rows, uint32_t shift, bool jump);
extern "C" bool baldur_at_the_screen(void);             // BaldurTouch.cpp: root, or the user whose desktop is on the screen

namespace {

IOLock *gLock;                              // what follows, and one change at a time
bool gOpen;
uint8_t *gLayer[2];                         // the keyboard's picture twice: the display driver has one of them, the other is written into
vm_size_t gLayerBytes;
uint32_t gFront, gWidth, gHeight;           // gWidth, gHeight: of the picture that the layers are for
uint32_t gKeys;                             // rows in them, 0: nothing yet
uint32_t gRefused;
IOLock *gTouch;                             // gReports, gReads: a finger does not wait for a picture that is being drawn
baldur_lift::Reports gReports;
bool gReads;                                // there is somebody to read them

uint32_t gSize;                             // of macOS's picture now, width << 16 | height
bool gFingers;                              // BaldurTouch.cpp is ready
uint32_t gOffered;
uint32_t gStandard = 1;
struct sysctl_oid gOid;

uint32_t width() { return __atomic_load_n(&gSize, __ATOMIC_ACQUIRE) >> 16; }
uint32_t height() { return __atomic_load_n(&gSize, __ATOMIC_ACQUIRE) & 0xffff; }

void giveBack()
{
    for (uint8_t *&l : gLayer) {
        if (l) IOFreeAligned(l, gLayerBytes);
        l = nullptr;
    }
    gKeys = 0;
}

// Memory for the highest keyboard this picture can have, once.
bool layers(uint32_t w, uint32_t h)
{
    if (gLayer[0] && w == gWidth && h == gHeight) return true;
    if (gLayer[0]) {                        // macOS's picture has another size now: the display driver lets go of the old ones first
        baldur_panel_lift_end();
        giveBack();
        if (!baldur_panel_lift_begin()) return false;
    }
    gLayerBytes = vm_size_t(baldur_lift::most(h)) * w * 4;
    for (uint8_t *&l : gLayer) l = static_cast<uint8_t *>(IOMallocAligned(gLayerBytes, 16384));
    if (!gLayer[0] || !gLayer[1]) return giveBack(), false;
    gWidth = w, gHeight = h, gFront = 0;
    return true;
}

void listen(bool on)
{
    IOLockLock(gTouch);
    gReports.clear();
    gReads = on;
    IOLockUnlock(gTouch);
}

int liftOpen(dev_t, int, int, struct proc *)
{
    if (!baldur_at_the_screen()) {
        if (__atomic_fetch_add(&gRefused, 1u, __ATOMIC_RELAXED) < 4) IOLog("BALDUR Lift: neither root nor the user at the screen: refused\n");
        return EPERM;
    }
    IOLockLock(gLock);
    const int error = gOpen ? EBUSY : baldur_panel_lift_begin() ? 0 : ENXIO;
    if (!error) gOpen = true, listen(true);
    IOLockUnlock(gLock);
    return error;
}

int liftClose(dev_t, int, int, struct proc *)
{
    IOLockLock(gLock);
    if (gOpen) {
        listen(false);
        baldur_panel_lift_end();            // nobody looks at the layers after this
        giveBack();
        gOpen = false;
    }
    IOLockUnlock(gLock);
    return 0;
}

int change(struct uio *uio)
{
    BaldurLiftMessage m;
    if (uio_resid(uio) < user_ssize_t(sizeof m)) return EINVAL;
    if (const int error = uiomove(reinterpret_cast<char *>(&m), sizeof m, uio)) return error;
    const uint32_t w = width(), h = height();
    const uint64_t line = uint64_t(w) * 4, bytes = uint64_t(uio_resid(uio));
    if (!baldur_lift::good(m, w, h, w == gWidth && h == gHeight ? gKeys : 0, bytes)) return EINVAL;
    if (!m.keys) return baldur_panel_lift(nullptr, w, h, 0, 0, 0, 0, m.flags & kBaldurLiftJump) ? 0 : EAGAIN;
    if (!layers(w, h)) return ENOMEM;
    uint8_t *const back = gLayer[gFront ^ 1] + m.first * line, *const front = gLayer[gFront] + m.first * line;
    int error = bytes ? uiomove(reinterpret_cast<char *>(back), int(bytes), uio) : 0;
    if (!error && !baldur_panel_lift(gLayer[gFront ^ 1], w, h, m.keys, m.first, m.rows, m.shift, m.flags & kBaldurLiftJump)) error = EAGAIN;
    if (error) {                            // half of a keyboard is not shown: what has been written is taken back
        if (gKeys) __builtin_memcpy(back, front, bytes);
        return error;
    }
    __builtin_memcpy(front, back, bytes);   // the display driver has the other one now
    gFront ^= 1;
    gKeys = m.keys;
    return 0;
}

int liftWrite(dev_t, struct uio *uio, int)
{
    IOLockLock(gLock);
    const int error = gOpen ? change(uio) : ENXIO;
    IOLockUnlock(gLock);
    return error;
}

int liftRead(dev_t, struct uio *uio, int flags)
{
    uint8_t report[kBaldurLiftReport];
    if (uio_resid(uio) < user_ssize_t(sizeof report)) return EINVAL;
    int error = 0;
    IOLockLock(gTouch);
    while (!error && !gReports.take(report)) {
        if (flags & IO_NDELAY) error = EAGAIN;
        else if (IOLockSleep(gTouch, &gReports, THREAD_ABORTSAFE) != THREAD_AWAKENED) error = EINTR;
    }
    IOLockUnlock(gTouch);
    return error ? error : uiomove(reinterpret_cast<char *>(report), sizeof report, uio);
}

int liftSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
    if (req->newptr) return EPERM;
    const BaldurLiftReady ready = {width(), height(), baldur_lift::most(height()), gStandard};
    return SYSCTL_OUT(req, &ready, sizeof ready);
}

const struct cdevsw kDevice = {
    .d_open = liftOpen, .d_close = liftClose, .d_read = liftRead, .d_write = liftWrite, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
    .d_reset = eno_reset, .d_ttys = nullptr, .d_select = eno_select, .d_mmap = eno_mmap, .d_strategy = eno_strat,
    .d_reserved_1 = nullptr, .d_reserved_2 = nullptr, .d_type = 0};

void publish(void *, wait_result_t)
{
    uint32_t value = 1;
    (void)PE_parse_boot_argn("baldur-osk-lift", &value, sizeof value);
    gStandard = value != 0;
    gLock = IOLockAlloc(), gTouch = IOLockAlloc();
    const int major = gLock && gTouch ? cdevsw_add(-1, &kDevice) : -1;
    void *node = major >= 0 ? devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "baldurlift") : nullptr;
    if (node) {
        gOid.oid_parent = &sysctl__debug_children;
        gOid.oid_number = OID_AUTO;
        gOid.oid_kind = CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;
        gOid.oid_name = "baldur_lift";
        gOid.oid_handler = liftSysctl;
        gOid.oid_fmt = "S,BaldurLiftReady";
        gOid.oid_descr = "PanelLiftMessage.h";
        gOid.oid_version = SYSCTL_OID_VERSION;
        sysctl_register_oid(&gOid);
    }
    IOLog("BALDUR Lift: /dev/baldurlift %s, %ux%u, the keyboard may have %u rows, until the user chooses the picture is %s\n", node ? "ready" : "failed",
          width(), height(), baldur_lift::most(height()), gStandard ? "lifted" : "not lifted");
    (void)thread_terminate(current_thread());
}

}  // namespace

// BaldurTouch.cpp: a finger on a lifted keyboard goes to the keyboard from now on, one above it to where the picture is.
extern "C" void baldur_panel_lift_fingers(void) { __atomic_store_n(&gFingers, true, __ATOMIC_RELEASE); }

// One report of the fingers that are on the keyboard, kBaldurLiftReport bytes. False: nobody is there to read it.
extern "C" bool baldur_panel_lift_touch(const uint8_t *report)
{
    if (!__atomic_load_n(&gOffered, __ATOMIC_ACQUIRE) || !gTouch) return false;
    IOLockLock(gTouch);
    const bool reads = gReads;
    if (reads) gReports.add(report), IOLockWakeup(gTouch, &gReports, true);
    IOLockUnlock(gTouch);
    return reads;
}

// PanelTurn.cpp, with every picture: there is one of this size. Its lock is held.
extern "C" void baldur_lift_offer(uint32_t w, uint32_t h)
{
    if (w > 0xffff || h > 0xffff) return;
    if (const uint32_t size = w << 16 | h; __atomic_load_n(&gSize, __ATOMIC_RELAXED) != size) __atomic_store_n(&gSize, size, __ATOMIC_RELEASE);
    if (gOffered || !__atomic_load_n(&gFingers, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&gOffered, 1u, __ATOMIC_RELEASE);
    thread_t thread = nullptr;
    if (kernel_thread_start(publish, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
