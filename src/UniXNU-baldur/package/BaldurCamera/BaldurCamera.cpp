// SPDX-License-Identifier: BSD-2-Clause-Patent
// The front and rear cameras of the TB323FU: boot arguments, the thread that owns the hardware, memory, and what the service asks for.
// What happens to the hardware is in BaldurCameraEngine.h, how macOS gets a camera out of it in extension/.
//
// Boot arguments: baldur-camera=0 nothing (default), 1 asks both sensors who they are and switches them off again, 2 works.
// baldur-camera-which=<bits>  1 front, 2 rear (default 3)
// baldur-camera-test=<bits>   the same bits: at the start three seconds of the sensor's colour bars, their mean values in the log
// baldur-camera-live=1        the test takes real frames; only their brightness and contrast are logged, no picture is kept
// baldur-camera-pattern=1     programs get the colour bars as well
// baldur-camera-stop=<n>      a start ends after step n (BaldurCameraPath.h, BaldurCameraEngine.h) and is undone
// baldur-camera-mains=<Hz>    50 (default) or 60: exposure times that do not make bands under lamps; 0 any time
// baldur-camera-turn=<n>      0 or 2: pictures as the sensor sees them or turned by 180 degrees, if the calculated way is wrong
// baldur-camera-focus=0       the rear lens stays where it rests
// baldur-camera-bus=1         also asks for the way from the multimedia bus to memory (MM0, SH1), if frames arrive torn
#include "BaldurCameraEngine.h"
#include "BaldurCameraService.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#if __has_include("BaldurCameraTables.h")
#include "BaldurCameraTables.h"                                     // made at build time, private: kSensorTables
#else
namespace {constexpr SensorTables kSensorTables[kBaldurCameraCount] = {};}
#endif

// The video driver's; these count only in a kernel without it.
extern "C" {
__attribute__((weak, visibility("hidden"))) volatile uint32_t sm8750_rpmh_drv2_owner = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t sm8750_mm_votes_owner = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t sm8750_mm_votes[SM8750_MM_WORDS] = {};
}
extern "C" uint32_t baldur_panel_turn(void) __attribute__((weak_import));
extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void baldur_camera_service_init(void) __asm__("__GLOBAL__sub_I_BaldurCameraService.cpp");

namespace {

enum State : uint32_t {Off, Starting, Streams, Stopping};

Engine gEngine;
Memory gMemory;
IOBufferMemoryDescriptor *gFrames, *gTables;
IOLock *gLock;                                                      // the ring and everything below
uint32_t gStarted, gLevel, gWhich, gMains, gMissing;                // gMissing: cameras that did not answer
State gState;
bool gWanted, gFailed;
unsigned gCamera;
const void *gOwner;
int gWake;                                                          // the hardware thread waits here, everybody else at gState

uint32_t argument(const char *name, uint32_t otherwise)
{
    uint32_t value = otherwise;
    return PE_parse_boot_argn(name, &value, sizeof value) ? value : otherwise;
}

uint64_t pageOf(void *descriptor, uint32_t offset)
{
    IOByteCount length = 0;
    const addr64_t pa = static_cast<IOBufferMemoryDescriptor *>(descriptor)->getPhysicalSegment(offset, &length, kIOMemoryMapperNone);
    return length >= kPage ? pa : 0;
}

IOBufferMemoryDescriptor *allocate(uint32_t bytes, IOOptionBits options)
{
    IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut | options, bytes, PAGE_SIZE);
    if (m && m->prepare() == kIOReturnSuccess) {
        bzero(m->getBytesNoCopy(), bytes);                          // programs will see it
        return m;
    }
    if (m) m->release();
    return nullptr;
}

// 60 MB, taken when a camera is wanted for the first time and then kept.
bool openMemory()
{
    if (gMemory.frames) return true;
    if (!gFrames) {
        IOBufferMemoryDescriptor *m = allocate(kFrameBytes, kIOMemoryKernelUserShared);
        IOLockLock(gLock);
        gFrames = m;
        IOLockUnlock(gLock);
    }
    if (!gTables) gTables = allocate(kTableBytes, 0);
    if (!gFrames || !gTables) {
        camera_log("no memory for the frames (%u MB)", kFrameBytes >> 20);
        return false;
    }
    gMemory.tables = static_cast<uint64_t *>(gTables->getBytesNoCopy());
    gMemory.frameAt = {gFrames, pageOf};
    gMemory.tableAt = {gTables, pageOf};
    gMemory.frames = static_cast<uint8_t *>(gFrames->getBytesNoCopy());
    camera_log("%u buffers of %u bytes at %#llx", kBaldurCameraSlots, kSlotBytes, pageOf(gFrames, 0));
    return true;
}

Options options()
{
    Options o = {};
    o.stop = argument("baldur-camera-stop", 0);
    o.mains = gMains;
    o.wideBus = argument("baldur-camera-bus", 0) != 0;
    o.focus = argument("baldur-camera-focus", 1) != 0;
    o.panel = &baldur_panel_turn ? baldur_panel_turn() : 90;
    o.turn = argument("baldur-camera-turn", 4);
    return o;
}

// Without any program: three seconds.
void test(unsigned camera, bool live)
{
    camera_log("test of the %s camera with %s", kCameras[camera].name, live ? "real frames, of which only brightness and contrast are logged" : "its colour bars");
    if (openMemory() && gEngine.start(camera, !live, kSensorTables[camera], gMemory, options())) {
        const uint64_t start = camera_us();
        bool shown = false;
        while (camera_us() - start < 3000000) {
            if (gEngine.poll() == Engine::Dead) break;
            if (!live && !shown && gEngine.frames() >= 10) {
                gEngine.logBars();
                shown = true;
            }
            camera_pause(gEngine.pauseUs());
        }
        camera_log("test of the %s camera: %u frames in 3 s: %s", kCameras[camera].name, gEngine.frames(), gEngine.frames() > 60 ? "good" : "NOT GOOD");
    }
    gEngine.stop();
}

void setState(State state)
{
    IOLockLock(gLock);
    gState = state;
    IOLockWakeup(gLock, &gState, false);
    IOLockUnlock(gLock);
}

[[noreturn]] void serve()
{
    for (;;) {
        IOLockLock(gLock);
        while (!gWanted) IOLockSleep(gLock, &gWake, THREAD_UNINT);
        const unsigned camera = gCamera;
        gState = Starting;
        IOLockUnlock(gLock);

        camera_log("%s: a program wants it", kCameras[camera].name);
        const bool good = openMemory() && gEngine.start(camera, argument("baldur-camera-pattern", 0) != 0, kSensorTables[camera], gMemory, options());
        if (good) {
            setState(Streams);
            while (__atomic_load_n(&gWanted, __ATOMIC_ACQUIRE)) {
                const Engine::Event event = gEngine.poll();
                if (event == Engine::Dead) break;
                if (event == Engine::Stored) {
                    IOLockLock(gLock);
                    IOLockWakeup(gLock, &gState, false);
                    IOLockUnlock(gLock);
                }
                camera_pause(gEngine.pauseUs());
            }
        }
        setState(Stopping);
        gEngine.stop();
        IOLockLock(gLock);
        gFailed = gWanted;                                          // it was still wanted: this end is not the program's
        gWanted = false;
        gState = Off;
        IOLockWakeup(gLock, &gState, false);
        IOLockUnlock(gLock);
    }
}

void run(void *, wait_result_t)
{
    camera_log("level %u, cameras %u", gLevel, gWhich);
    bool ok = gEngine.open();
    if (!ok) camera_log("the PMIC or the power manager cannot be reached: no cameras");
    if (ok && !gEngine.smmu.look()) ok = false;
    for (unsigned i = 0; ok && i < kBaldurCameraCount; ++i)
        if ((gWhich >> i & 1) && !gEngine.identify(i)) gMissing |= 1u << i;
    if (ok && gLevel >= 2) {
        const uint32_t tests = argument("baldur-camera-test", 0) & gWhich & ~gMissing;
        for (unsigned i = 0; i < kBaldurCameraCount; ++i) if (tests >> i & 1) test(i, argument("baldur-camera-live", 0) != 0);
        if ((gWhich & ~gMissing) != 0) {
            void *loading = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
            bool published = false;
            if (loading) {
                baldur_camera_service_init();
                published = !OSMetaClass::postModLoad(loading) && baldur_camera_service_start();
            }
            camera_log("service %s, cameras %u", published ? "ready" : "CANNOT BE PUBLISHED", gWhich & ~gMissing);
            camera_flush();
            if (published) serve();
        }
    }
    camera_flush();
    thread_terminate(current_thread());
}

bool timeOut(uint32_t ms, wait_interrupt_t how)                     // with the lock; false: something happened
{
    AbsoluteTime until;
    clock_interval_to_deadline(ms, kMillisecondScale, &until);
    return IOLockSleepDeadline(gLock, &gState, until, how) != THREAD_AWAKENED;
}

}  // namespace

void baldur_camera_guard(bool enter)
{
    if (enter) IOLockLock(gLock);
    else IOLockUnlock(gLock);
}

IOReturn baldur_camera_begin(const void *who, uint32_t camera)
{
    if (camera >= kBaldurCameraCount) return kIOReturnBadArgument;
    if (!((gWhich & ~gMissing) >> camera & 1)) return kIOReturnNoDevice;
    IOLockLock(gLock);
    if (gOwner) {
        IOLockUnlock(gLock);
        return kIOReturnBusy;
    }
    gOwner = who;
    IOReturn result = kIOReturnSuccess;
    const uint64_t start = camera_us();
    while (gState != Off && result == kIOReturnSuccess) {           // the camera before is still on its way down
        (void)timeOut(100, THREAD_UNINT);
        if (msSince(start) > 5000) result = kIOReturnTimeout;
    }
    if (result == kIOReturnSuccess) {
        gCamera = camera;
        gFailed = false;
        __atomic_store_n(&gWanted, true, __ATOMIC_RELEASE);
        IOLockWakeup(gLock, &gWake, true);
        while (gState != Streams && !gFailed && gWanted) {          // not wanted any more: the connection was closed meanwhile
            (void)timeOut(100, THREAD_UNINT);
            if (msSince(start) > 15000) break;
        }
        if (gState != Streams) {
            result = gFailed ? kIOReturnNotResponding : gWanted ? kIOReturnTimeout : kIOReturnAborted;
            __atomic_store_n(&gWanted, false, __ATOMIC_RELEASE);
        }
    }
    if (result != kIOReturnSuccess && gOwner == who) gOwner = nullptr;
    IOLockUnlock(gLock);
    return result;
}

IOReturn baldur_camera_end(const void *who)
{
    IOReturn result = kIOReturnSuccess;
    IOLockLock(gLock);
    if (gOwner == who && who) {
        __atomic_store_n(&gWanted, false, __ATOMIC_RELEASE);
        const uint64_t start = camera_us();
        while (gState != Off && result == kIOReturnSuccess) {
            (void)timeOut(100, THREAD_UNINT);
            if (msSince(start) > 5000) result = kIOReturnTimeout;
        }
        gOwner = nullptr;
    }
    IOLockUnlock(gLock);
    return result;
}

IOReturn baldur_camera_next(const void *who, uint32_t last, uint32_t ms, BaldurCameraFrame *frame)
{
    const uint64_t start = camera_us();
    if (ms > 2000) ms = 2000;
    IOReturn result = kIOReturnTimeout;
    IOLockLock(gLock);
    for (;;) {
        if (gOwner != who || !who) {
            result = kIOReturnNotOpen;
            break;
        }
        if (gState != Streams) {
            result = kIOReturnNotResponding;
            break;
        }
        const int newest = gEngine.ring.newest();
        if (newest != Ring::kNone && gEngine.about[newest].sequence != last) {
            *frame = gEngine.about[gEngine.ring.hold()];
            result = kIOReturnSuccess;
            break;
        }
        const uint32_t spent = msSince(start);
        if (spent >= ms) break;
        if (timeOut(ms - spent, THREAD_ABORTSAFE) && msSince(start) < ms) {
            result = kIOReturnAborted;
            break;
        }
    }
    IOLockUnlock(gLock);
    return result;
}

void baldur_camera_info(BaldurCameraInfoReply *info)
{
    *info = {};
    IOLockLock(gLock);
    info->abi = kBaldurCameraAbi;
    info->cameras = gWhich & ~gMissing;
    info->slotBytes = kSlotBytes;
    info->slots = kBaldurCameraSlots;
    info->state = gState;
    info->camera = gCamera;
    info->frames = gEngine.frames();
    info->lost = gEngine.lost();
    info->mains = gMains;
    IOLockUnlock(gLock);
}

IOMemoryDescriptor *baldur_camera_frames(void)
{
    IOLockLock(gLock);
    IOMemoryDescriptor *m = gFrames;
    if (m) m->retain();
    IOLockUnlock(gLock);
    return m;
}

extern "C" void baldur_camera_start(void)
{
    gLevel = argument("baldur-camera", 0);
    if (!gLevel || __atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
    gWhich = argument("baldur-camera-which", 3) & 3;
    gMains = argument("baldur-camera-mains", 50);
    if (gMains != 0 && gMains != 60) gMains = 50;
    gLock = IOLockAlloc();
    if (!gLock) return;
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(run, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
