// SPDX-License-Identifier: BSD-2-Clause-Patent
// The external display as macOS sees it: a second display of the family that also drives the panel (IOMobileFramebufferLegacy), published
// unplugged at boot and plugged in when BaldurDpEngine.h has a picture running.
//
// From UniXNU-iceland package/dp/NativeLegacyDisplay.cpp (ed9dc17: startDpOut, dpoPrep, publishDisplayAttributes) and UniXNU
// drivers/GopFramebuffer/NativeLegacyDisplay.cpp (swap checks, swap info, power state), reduced to one job. New: a thread of its own waits for the
// GPU, copies the picture and changes frames at a refresh, so that neither the family's work loop nor the panel waits for this display.
//
// The class is Apple's, loaded with the system; this object borrows its method table while running, as the panel's does (GopDisplayStart.cpp).
// Its address, layout and signatures come from scripts/legacy-display-26C5035r.json. Nothing of Apple's is in this file.
#include "GopDisplayTraits.h"
#include "OriginalLegacyFramebufferABI.h"
#include "GopDisplayLayout.h"
#include "NativeLegacyRequest.h"
#include "NativeHalfCodes.h"
#include "BaldurDpDirect.h"
#include "BaldurDpDisplay.h"
#include "BaldurDpModes.h"
#include "BaldurDpClock.h"
#include "BaldurDpWait.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <ptrauth.h>
#include <sys/sysctl.h>

#define say(format, ...) IOLog("BALDUR Dp: display: " format "\n", ##__VA_ARGS__)

extern kmod_info_t g_kernel_kmod_info;
extern "C" uint64_t mach_continuous_time(void);
extern "C" void flush_dcache64(addr64_t address, unsigned bytes, int physical);
// What the panel's display already has for this family (package/BaldurGopDisplay)
extern "C" const OSMetaClass *native_baldur_legacy_parent(void);
extern "C" __attribute__((noreturn)) void native_legacy_backend_guard(unsigned, void *, void *);
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *), native_legacy_surface_height(OSObject *), native_legacy_surface_stride(OSObject *);
extern "C" uint64_t native_legacy_surface_allocation(OSObject *), native_legacy_surface_base_offset(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *), native_legacy_surface_planes(OSObject *);
extern "C" void native_legacy_vsync_notify(void *display, uint64_t timestamp, uint64_t continuousTime, uint64_t interval);
extern "C" bool native_legacy_set_refresh_properties(void *display);
extern "C" void native_legacy_swap_info_dispatch(void *display, void *blob);
extern "C" OSObject *native_legacy_ioav_timing(const void *data, uint32_t standardType, uint32_t timingStandard);
extern "C" void native_legacy_ioav_timing_colors(OSObject *timing, OSArray *colors);
extern "C" OSObject *native_legacy_ioav_color(uint32_t, uint32_t depth, uint32_t, uint32_t, uint32_t, uint32_t colorimetry, bool, const OSDictionary *, const OSDictionary *,
                                              const OSDictionary *, const OSSet *);
extern "C" __attribute__((visibility("hidden"))) volatile uint32_t baldur_gpu_draws;
extern "C" bool native_adreno_both_rings_fences(uint32_t *sent0, uint32_t *done0, uint32_t *sent1, uint32_t *done1) __attribute__((weak_import));
// package/adreno840/IcelandGpuPower.cpp
extern "C" bool baldur_gpu_interrupt_expect(uint64_t deadline) __attribute__((weak_import));
IOReturn sendAsync(io_user_reference_t *reference, IOReturn result, io_user_reference_t *values, UInt32 count, IOOptionBits options)
    __asm("__ZN12IOUserClient28sendAsyncResult64WithOptionsEPyiS0_jj");

namespace {

constexpr uint64_t kMostSource = 5120 * 2880;                       // the largest picture macOS may draw for the monitor: 2560x1440 with two pixels a point
constexpr uint32_t kBgra = 0x42475241, kBgraPacked = 0x26424741, kHalf = 0x52476841;       // 'BGRA', '&BGA', 'RGhA'
constexpr uint64_t kColorId = 100, kTimingId = 2000;
constexpr unsigned kElementId = 16, kElementScore = 24, kHotPlugGate = 0x2108, kHotPlugState = 0x2380;
constexpr uintptr_t kHotPlugNotify = 0xfffffe000ac2e954ull;         // IOMobileFramebufferLegacy::hotPlug_notify(unsigned long long), 26C5035r
constexpr uint32_t kDpi = 92;

uintptr_t gSlide;

uint64_t ticksOf(uint64_t ns)
{
    uint64_t t = 0;
    nanoseconds_to_absolutetime(ns, &t);
    return t;
}

// One byte for each positive half float (NativeHalfCodes.h).
const uint8_t *halfTable()
{
    static uint8_t *table;
    if (table) return table;
    uint8_t *made = static_cast<uint8_t *>(IOMallocData(32768));
    if (!made) return nullptr;
    for (unsigned bits = 0, code = 0; bits < 32768; ++bits) {
        while (code < 255 && bits >= native_half::kLinear[code]) ++code;
        made[bits] = bits > 0x7c00 ? 0 : bits == 0x7c00 ? 255 : uint8_t(code);
    }
    return table = made;                                            // only the copy thread comes here
}

bool put(OSDictionary *d, const char *key, uint64_t value)
{
    OSNumber *n = OSNumber::withNumber(value, 32);
    const bool ok = n && d->setObject(key, n);
    OSSafeReleaseNULL(n);
    return ok;
}
bool put(OSDictionary *d, const char *key, const char *value)
{
    OSString *s = OSString::withCString(value);
    const bool ok = s && d->setObject(key, s);
    OSSafeReleaseNULL(s);
    return ok;
}
bool put(OSDictionary *d, const char *key, uint32_t x, uint32_t y)
{
    OSDictionary *p = OSDictionary::withCapacity(2);
    const bool ok = p && put(p, "X", x) && put(p, "Y", y) && d->setObject(key, p);
    OSSafeReleaseNULL(p);
    return ok;
}

}  // namespace

// Members have no initial values: IOKit allocates objects zeroed, and the constructor must not write before the method table is exchanged.
class BaldurDpDisplay : public IOMobileFramebufferLegacy {
    OSDeclareDefaultStructors(BaldurDpDisplay)

    struct Job {                                                    // one picture for the copy thread
        const OriginalLegacySwapRequest *request;                   // only compared, never followed
        IOMemoryDescriptor *memory;                                 // retained; none: black
        uint64_t offset, stride;
        uint32_t source[4], target[4], width, height, sent[2];
        uint64_t handed;                                            // when the work loop took it from macOS's queue: how far apart the pictures come
        bool half, fence, dark;
    };
    struct View {IOMemoryDescriptor *memory; IOMemoryMap *map; uint32_t used;};
    struct SwapInfo {uint32_t swap, pad; uint64_t words[5];};
    static_assert(sizeof(SwapInfo) == 48, "the family's swap info");
    static constexpr unsigned kViews = 4, kChecked = 8, kInfos = 6;

    const OriginalLegacySwapRequest *checked[kChecked], *flying;    // work loop: accepted by validateSwap; with the copy thread
    bool plugged, power, kicking, again, vsyncOn;
    IOTimerEventSource *vsync;
    uint64_t interval, nextVsync, swapTime;
    uint64_t toldVsync, clockOff, clockMost;                        // work loop: the last refresh told, and how far the timer came from the monitor's (BaldurDpClock.h)
    uint32_t clockCount, clockBlind;                                // refreshes told since the last line; without the line counter
    SwapInfo infos[kInfos];
    unsigned infoRead, infoWrite, refused, lost;
    uint32_t remap;
    IOService *monitor;                                             // the IODisplay below this one, with the EDID

    // ---- the plain copy split across threads: the copy thread takes band 0, the helpers 1 to 3; debug.baldur_dp_copy_threads says how many
    struct Band { uint8_t *to; const uint8_t *from; uint64_t toStride, fromStride, bytes; uint32_t y0, y1; };
    struct Helper { BaldurDpDisplay *self; unsigned index; };
    IOLock *bandLock;
    Band band[4];
    Helper helper[3];
    uint32_t bandGen, bandDone, bandHelpers;                        // the job the helpers are given; how many finished it; helpers running
    static void helperThread(void *context, wait_result_t)
    {
        Helper *h = static_cast<Helper *>(context);
        BaldurDpDisplay *self = h->self;
        uint32_t seen = 0;
        for (;;) {
            IOLockLock(self->bandLock);
            while (self->bandGen == seen) IOLockSleep(self->bandLock, &self->bandGen, THREAD_UNINT);
            seen = self->bandGen;
            const Band b = self->band[h->index + 1];
            IOLockUnlock(self->bandLock);
            for (uint32_t y = b.y0; y < b.y1 && self->plugged; ++y) memcpy(b.to + y * b.toStride, b.from + y * b.fromStride, b.bytes);
            IOLockLock(self->bandLock);
            ++self->bandDone;
            IOLockWakeup(self->bandLock, &self->bandDone, false);
            IOLockUnlock(self->bandLock);
        }
    }
    void copyRows(uint8_t *to, const uint8_t *from, uint64_t toStride, uint64_t fromStride, uint64_t bytes, uint32_t height)
    {
        uint32_t threads = __atomic_load_n(&gCopyThreads, __ATOMIC_RELAXED);
        if (threads > bandHelpers + 1) threads = bandHelpers + 1;
        if (threads <= 1 || height < 64 || !bandLock) {
            for (uint32_t y = 0; y < height && plugged; ++y) memcpy(to + y * toStride, from + y * fromStride, bytes);
            return;
        }
        const uint32_t rows = (height + threads - 1) / threads;
        IOLockLock(bandLock);
        for (unsigned i = 0; i < 4; ++i) {
            const uint32_t y0 = i < threads ? i * rows : 0, y1 = i < threads ? (y0 + rows < height ? y0 + rows : height) : 0;
            band[i] = {to, from, toStride, fromStride, bytes, y0, y1};
        }
        bandDone = 0;
        ++bandGen;
        IOLockWakeup(bandLock, &bandGen, false);
        IOLockUnlock(bandLock);
        for (uint32_t y = band[0].y0; y < band[0].y1 && plugged; ++y) memcpy(to + y * toStride, from + y * fromStride, bytes);
        IOLockLock(bandLock);
        while (bandDone < bandHelpers) IOLockSleep(bandLock, &bandDone, THREAD_UNINT);
        IOLockUnlock(bandLock);
    }

    IOLock *lock;                                                   // the job
    Job job;
    bool waiting, copying, held, drawing;                           // a job waits; the thread has one; no drawing now (a new mode); it draws
    ModeList *modes;                                                // the monitor's, as told to macOS
    View view[kViews];                                              // copy thread only
    uint32_t viewClock, drawInto, frames, late, failed;
    void *fit;                                                      // for pictures of another size; copy thread only
    uint64_t fitTicks;
    uint32_t fitted;
    uint64_t madeTicks, madeMax, copyTicks;                         // copy thread only: the time from a job to the picture shown, since the last line; copyTicks: the copy alone
    uint32_t madeCount, madeOver;                                   // pictures counted, and those that took longer than a refresh
    uint64_t ranTicks;                                              // copy thread only: how long it had a processor for them, asking for the GPU and the refresh included
    uint32_t stuck, resized, lastW, lastH;                          // for the log
    bool fresh;
    bool sleeps;                                                    // baldur-dp-wait=2
    baldur_dp_wait::Counts waits;                                   // copy thread only
    static constexpr unsigned kOutcome = baldur_dp_direct::kReasons;   // directCopied: why a picture was copied, then what the glue said
    uint32_t directShown, directCopied[kOutcome + kDirectOutcomes];   // baldur-dp-direct, copy thread only, since the last line
    uint32_t latchNext, latchSecond, latchLate;                     // taken up at the refresh after the flush, at the one after that, later
    uint64_t latchTicks, latchMax;                                  // from the flush to the controller reading the picture
    uint64_t gpuTicks, gpuMax, mapTicks, mapMax;                    // the wait for the GPU to finish the picture; the mapping of its surface (log 195 lumped them)
    uint32_t gpuOver, mapOver;                                      // pictures where each took more than a refresh
    uint64_t lastHanded, second;                                    // when the picture before this one was handed over (0: none yet); a second in ticks
    uint32_t gaps, pauses;                                          // hand-overs two refreshes or more but under a second apart; a second or more

    // ---- the family's calls ------------------------------------------------------------------------------------------------------------
public:
    bool begin()
    {
        lock = IOLockAlloc();
        remap = 6;
        interval = ticksOf(1000000000ull / 60);
        uint32_t wait = 0;
        sleeps = PE_parse_boot_argn("baldur-dp-wait", &wait, sizeof wait) && wait == 2;
        if (sleeps) say("the copy thread sleeps until the GPU's interrupt%s and the refresh (baldur-dp-wait=2)", &baldur_gpu_interrupt_expect ? "" : " (there is none)");
        thread_t thread = nullptr;
        if (!lock || kernel_thread_start(copyThread, this, &thread) != KERN_SUCCESS) return false;
        thread_deallocate(thread);
        bandLock = IOLockAlloc();
        for (unsigned i = 0; bandLock && i < 3; ++i) {
            helper[i] = {this, i};
            thread_t t = nullptr;
            if (kernel_thread_start(helperThread, &helper[i], &t) != KERN_SUCCESS) break;
            thread_deallocate(t);
            ++bandHelpers;
        }
        copyThreadsSysctl();
        say("the copy is split across %u threads (debug.baldur_dp_copy_threads)", __atomic_load_n(&gCopyThreads, __ATOMIC_RELAXED) < bandHelpers + 1 ?
            __atomic_load_n(&gCopyThreads, __ATOMIC_RELAXED) : bandHelpers + 1);
        return true;
    }
    void free() override {native_legacy_parent_free(this);}
    void stop(IOService *provider) override {native_legacy_parent_stop(this, provider);}
    bool start(IOService *provider) override
    {
        if (!native_legacy_parent_start(this, provider)) return false;
        startHardware();
        OriginalLegacyStateRequest on = {1, 0, 0, 1, 1, {}};        // powered: otherwise every client waits for ever
        applyStateRequest(&on, false);
        static IOPMPowerState states[2];
        states[0].version = states[1].version = 1;
        states[1].capabilityFlags = kIOPMDeviceUsable;
        PMinit();
        provider->joinPMtree(this);
        power = registerPowerDriver(this, states, 2) == kIOReturnSuccess && changePowerStateToPriv(1) == kIOReturnSuccess;
        if (!power) say("no power state (goes on without)");
        OSDictionary *layers = OSDictionary::withCapacity(1);
        if (layers && put(layers, "MaxNumLayers", 1ull)) setProperty("IOMFBNumLayers", layers);
        OSSafeReleaseNULL(layers);
        setProperty("IOMFBSupportsICC", false);                     // keeps Core Animation at 8 bits each (iceland)
        setProperty("IOMFBUUID", "B41D0D90-0000-5000-8000-0000DB850001");
        Mode small = ofKnown(kKnown[6]);                            // 1280x720 while nothing is plugged in
        small.millihertz = 60000;
        ModeList *list = static_cast<ModeList *>(IOMallocZeroData(sizeof(ModeList)));
        if (list) {
            list->mode[0] = small;
            list->count = 1;
            publish(*list, 0);
            IOFreeData(list, sizeof(ModeList));
        }
        IOWorkLoop *loop = getWorkLoop();
        vsync = loop ? IOTimerEventSource::timerEventSource(this, vsyncFired) : nullptr;
        if (vsync && loop->addEventSource(vsync) != kIOReturnSuccess) OSSafeReleaseNULL(vsync);
        const uint32_t unplugged = 0;
        memcpy(reinterpret_cast<uint8_t *>(this) + kHotPlugState, &unplugged, 4);
        return loop != nullptr;
    }
    IOReturn setPowerState(unsigned long state, IOService *device) override
    {
        return state > 1 ? kIOReturnUnsupported : native_legacy_parent_set_power_state(this, state, device);
    }
    void registerService(IOOptionBits options = 0) override {IOService::registerService(options);}
    IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **client) override
    {
        return native_legacy_parent_new_user_client(this, task, security, type, client);
    }
    bool isMainDisplay() override {return false;}
    bool startHardware() override
    {
        uint32_t w = 0, h = 0;
        getDisplayDimensions(&w, &h);
        if (!w || !h) installBootDimensions(1280, 720);
        return true;
    }
    bool getRefreshAttributes(uint64_t *words, bool fixed) override
    {
        if (!native_legacy_parent_refresh_attributes(this, words, fixed) || !words) return false;
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(interval, &ns);
        words[0] = words[2] = (ns << 32) / 1000000000ull;           // one fixed rate; seconds as 32.32, then in ticks
        words[1] = words[3] = interval;
        return true;
    }
    IOReturn getDotPitch(uint32_t *pitch) override
    {
        if (!pitch) return kIOReturnBadArgument;
        *pitch = kDpi;
        return kIOReturnSuccess;
    }
    IOReturn setDigitalOutMode(uint32_t color, uint32_t timing) override
    {
        const uint32_t now = numberOf("DPTimingModeId"), index = timing - uint32_t(kTimingId);
        if (color != kColorId || timing < kTimingId || timing >= kTimingId + kModes) return kIOReturnBadArgument;
        if (!plugged || timing == now) return kIOReturnSuccess;
        if (!modes || index >= modes->count || modes->mode[index].refused) return kIOReturnBadArgument;
        const Mode &m = modes->mode[index];
        say("mode %u asked for: %ux%u", index, m.w, m.h);
        IOLockLock(lock);
        held = true;                                                // pictures wait until the monitor shows the new mode
        IOLockUnlock(lock);
        installBootDimensions(m.w, m.h);
        interval = ticksOf(1000000000000ull / m.millihertz);
        setProperty("DisplayWidth", uint64_t(m.w), 32);
        setProperty("DisplayHeight", uint64_t(m.h), 32);
        setProperty("DPTimingModeId", timing, 32);
        (void)native_legacy_set_refresh_properties(this);
        IOLockLock(lock);
        held = true;                                                // again: the mode before this one may just have been released
        baldur_dp_request_mode(int(index));                         // together: hold() looks at both
        IOLockUnlock(lock);
        return kIOReturnSuccess;
    }
    // There is no hardware behind these; the picture is shown as macOS drew it. An error makes the window server ask again for ever.
    IOReturn setDisplayDevice(uint32_t) override {return kIOReturnSuccess;}
    IOReturn setGammaTable(void *) override {return kIOReturnSuccess;}
    IOReturn swapSetColorMatrix(void *, uint32_t, uint32_t) override {return kIOReturnSuccess;}
    IOReturn setColorRemapMode(uint32_t mode) override {remap = mode; return kIOReturnSuccess;}
    IOReturn getColorRemapMode(uint32_t *mode) override
    {
        if (!mode) return kIOReturnBadArgument;
        *mode = remap;
        return kIOReturnSuccess;
    }
    IOReturn factoryPortal(void *, task_t) override {return kIOReturnUnsupported;}
    IOReturn executeFactoryConfigurations() override {return kIOReturnUnsupported;}
    IOReturn notifyCrcReady(uint32_t) override {return kIOReturnSuccess;}
    void getDisplayDimensions(uint32_t *w, uint32_t *h) override {native_legacy_parent_display_dimensions(this, w, h);}
    void completeCurrentSwap() override {native_legacy_parent_complete_current_swap(this);}
    int applyStateRequest(OriginalLegacyStateRequest *request, bool powered) override {return native_legacy_parent_apply_state_request(this, request, powered);}
    void create_default_fb_surface() override {native_legacy_parent_create_default_surface(this);}

    // ---- swaps (on the work loop) --------------------------------------------------------------------------------------------------------

    bool isChecked(const OriginalLegacySwapRequest *r) const
    {
        for (const auto *c : checked)
            if (c == r) return true;
        return false;
    }
    void forget(const OriginalLegacySwapRequest *r)
    {
        for (auto &c : checked)
            if (c == r) c = nullptr;
    }
    static uint32_t word(const OriginalLegacySwapRequest *r, unsigned at)
    {
        uint32_t value;
        memcpy(&value, reinterpret_cast<const uint8_t *>(r) + at, 4);
        return value;
    }
    // The surface and rectangles of a request as a job without the request; false: not something this display shows.
    // submitted: the layer masks still say what the window server asked for. Between validateSwap and kickSwapQueue the family marks every layer
    // whose surface is ready in the second mask (26C5035r, 0xfffffe000ac2b640), so a queued request is not asked about its masks again.
    bool describe(const OriginalLegacySwapRequest *r, Job &j, bool submitted)
    {
        const uint8_t *bytes = reinterpret_cast<const uint8_t *>(r);
        OSObject *surface[4];
        memcpy(surface, bytes + kRequestSurfaces, sizeof surface);
        const uint32_t m0 = word(r, kRequestMasks), m1 = word(r, kRequestMasks + 4), m2 = word(r, kRequestMasks + 8);
        j = {};
        j.request = r;
        getDisplayDimensions(&j.width, &j.height);
        if (!j.width || !j.height || surface[1] || surface[2] || surface[3]) return false;
        if (!surface[0]) return j.dark = !submitted || native_legacy_blank_state(m0, m1, m2);
        if (!surface[0]->metaCast("IOSurface") || (submitted && !native_legacy_single_layer_state(m0, m1, m2))) return false;
        memcpy(j.source, bytes + kRequestRect0, 16);
        memcpy(j.target, bytes + kRequestRect1, 16);
        const uint64_t w = native_legacy_surface_width(surface[0]), h = native_legacy_surface_height(surface[0]);
        const uint32_t format = native_legacy_surface_format(surface[0]), planes = native_legacy_surface_planes(surface[0]);
        j.half = format == kHalf && !planes;
        if (!j.half && !(format == kBgra && !planes) && !(format == kBgraPacked && planes <= 1)) return false;
        j.memory = native_legacy_surface_descriptor(surface[0]);
        j.stride = native_legacy_surface_stride(surface[0]);
        j.offset = native_legacy_surface_base_offset(surface[0]);
        if (!j.memory || !j.memory->metaCast("IOMemoryDescriptor") || !native_legacy_rect_in_bounds(j.source, w, h) || !native_legacy_rect_in_bounds(j.target, j.width, j.height))
            return false;
        const uint64_t length = j.memory->getLength();
        return native_legacy_surface_bounds_bpp(j.source[0] + j.source[2], j.source[1] + j.source[3], j.half ? 8 : 4, j.stride, native_legacy_surface_allocation(surface[0]), length) &&
               baldur_gop_plane_span(j.offset, j.stride, j.source[1] + j.source[3], length, nullptr, nullptr);
    }
    bool validateSwap(const OriginalLegacySwapRequest *r) override
    {
        Job j;
        if (!r) return false;
        forget(r);
        if (!describe(r, j, true)) {
            OSObject *surface = nullptr;
            memcpy(&surface, reinterpret_cast<const uint8_t *>(r) + kRequestSurfaces, sizeof surface);
            if (refused++ < 6)
                say("a swap is refused: masks %x %x %x, source %u,%u %ux%u, target %u,%u %ux%u on %ux%u, format %x", word(r, kRequestMasks), word(r, kRequestMasks + 4),
                    word(r, kRequestMasks + 8), j.source[0], j.source[1], j.source[2], j.source[3], j.target[0], j.target[1], j.target[2], j.target[3], j.width, j.height,
                    surface ? native_legacy_surface_format(surface) : 0);
            return false;
        }
        unsigned at = 0;
        while (at < kChecked && checked[at]) ++at;
        if (at == kChecked) {                                       // the family never has that many: the oldest are gone
            memset(checked, 0, sizeof checked);
            at = 0;
        }
        checked[at] = r;
        return true;
    }
    void kickSwapQueue() override
    {
        armVsync();
        if (kicking) {
            again = true;
            return;
        }
        kicking = true;
        do {
            again = false;
            kick();
        } while (again && !flying);
        kicking = false;
    }
    void kick()
    {
        const OriginalLegacySwapRequest *r = flying ? nullptr : pendingSwapRequest();
        Job j;
        if (!r) return;
        if (!isChecked(r) || !describe(r, j, false)) {
            if (lost++ < 6)
                say("a queued picture is not shown: %s, masks %x %x %x", isChecked(r) ? "not understood any more" : "never checked", word(r, kRequestMasks), word(r, kRequestMasks + 4),
                    word(r, kRequestMasks + 8));
            again = retire(r, 0);
            return;
        }
        j.fence = false;
        uint32_t done[2];
        if (j.memory && baldur_gpu_draws && &native_adreno_both_rings_fences) j.fence = native_adreno_both_rings_fences(&j.sent[0], &done[0], &j.sent[1], &done[1]);
        IOLockLock(lock);
        if (!waiting && !copying) {
            if (j.memory) j.memory->retain();
            j.handed = mach_absolute_time();
            job = j;
            waiting = true;
            flying = r;
            IOLockWakeup(lock, &waiting, true);
        }                                                           // else: finish() kicks again
        IOLockUnlock(lock);
    }
    bool retire(const OriginalLegacySwapRequest *r, uint64_t shownAt)
    {
        forget(r);
        if (!activateOnlyPendingSwap(r)) return false;
        const uint64_t now = mach_absolute_time();
        swapTime = shownAt ? mach_continuous_time() - (now - shownAt) : 0;
        native_legacy_parent_complete_current_swap(this);
        swapTime = 0;
        return true;
    }
    static IOReturn finishAction(OSObject *owner, void *request, void *shownAt, void *, void *)
    {
        BaldurDpDisplay *self = static_cast<BaldurDpDisplay *>(owner);
        if (self->flying && self->flying == request) {              // not cancelled meanwhile
            self->flying = nullptr;
            self->retire(static_cast<const OriginalLegacySwapRequest *>(request), *static_cast<uint64_t *>(shownAt));
        }
        self->kickSwapQueue();
        return kIOReturnSuccess;
    }
    bool cancelSwapsAfterTimeout() override                         // the family has waited five seconds and drops its queue
    {
        say("macOS gave up on a swap (%u shown so far)", frames);
        memset(checked, 0, sizeof checked);
        flying = nullptr;
        return false;
    }

    // ---- how many threads copy (1 to 4) ------------------------------------------------------------------------------------------------------
    static inline volatile uint32_t gCopyThreads = 4;
    static inline struct sysctl_oid gCopyOid = {};
    static inline bool gCopyRegistered = false;
    // Whether macOS hears of the monitor's own refreshes (BaldurDpClock.h). Everybody may change it, not only root: it is there to compare by eye while a
    // window is being dragged, and 0 and 1 are both harmless.
    static inline volatile uint32_t gClock = 1;
    static inline struct sysctl_oid gClockOid = {};
    static int clockSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
    {
        int changed = 0;
        uint32_t wanted = gClock;
        const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
        if (error || !changed) return error;
        if (wanted > 1) return EINVAL;
        __atomic_store_n(&gClock, wanted, __ATOMIC_RELAXED);
        return 0;
    }
    static int copySysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
    {
        int changed = 0;
        uint32_t wanted = gCopyThreads;
        const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
        if (error || !changed) return error;
        if (wanted < 1 || wanted > 4) return EINVAL;
        __atomic_store_n(&gCopyThreads, wanted, __ATOMIC_RELAXED);
        return 0;
    }
    static void copyThreadsSysctl()
    {
        if (gCopyRegistered) return;
        gCopyRegistered = true;
        uint32_t n = 0;
        if (PE_parse_boot_argn("baldur-dp-copy-threads", &n, sizeof n) && n >= 1 && n <= 4) gCopyThreads = n;
        gCopyOid.oid_parent = &sysctl__debug_children;
        gCopyOid.oid_number = OID_AUTO;
        gCopyOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
        gCopyOid.oid_name = "baldur_dp_copy_threads";
        gCopyOid.oid_handler = copySysctl;
        gCopyOid.oid_fmt = "IU";
        gCopyOid.oid_descr = "BaldurDp: how many threads copy a picture for the monitor, 1 to 4";
        gCopyOid.oid_version = SYSCTL_OID_VERSION;                  // without it the kernel drops the entry
        sysctl_register_oid(&gCopyOid);
        uint32_t clock = 0;
        if (PE_parse_boot_argn("baldur-dp-clock", &clock, sizeof clock) && clock <= 1) gClock = clock;
        gClockOid.oid_parent = &sysctl__debug_children;
        gClockOid.oid_number = OID_AUTO;
        gClockOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;
        gClockOid.oid_name = "baldur_dp_clock";
        gClockOid.oid_handler = clockSysctl;
        gClockOid.oid_fmt = "IU";
        gClockOid.oid_descr = "BaldurDp: 1 macOS hears of the monitor's own refreshes, 0 of a timer's";
        gClockOid.oid_version = SYSCTL_OID_VERSION;
        sysctl_register_oid(&gClockOid);
    }

    // ---- the copy thread -----------------------------------------------------------------------------------------------------------------

    static void copyThread(void *context, wait_result_t)
    {
        BaldurDpDisplay *self = static_cast<BaldurDpDisplay *>(context);
        for (;;) {
            Job j;
            IOLockLock(self->lock);
            while (!self->waiting) IOLockSleep(self->lock, &self->waiting, THREAD_UNINT);
            j = self->job;
            self->waiting = false;
            self->copying = true;
            IOLockUnlock(self->lock);
            uint64_t shownAt = 0;
            const bool there = self->plugged && j.request;
            const char *why = "there is no memory for it";
            if (there && baldur_dp_frame(1)) {
                if (self->mayDraw(j, why)) shownAt = self->present(j, why);
                self->drew();
            }
            else IOSleep(16);                                       // nothing plugged in: at an even pace, or the window server spins
            if (there && !shownAt && self->plugged && self->failed++ < 6) say("a picture is not shown: %s", why);
            if (!self->plugged || !j.request) self->dropViews();
            if (j.memory) j.memory->release();
            IOLockLock(self->lock);
            self->copying = false;
            IOLockUnlock(self->lock);
            if (IOWorkLoop *loop = self->getWorkLoop()) loop->runAction(finishAction, self, const_cast<OriginalLegacySwapRequest *>(j.request), &shownAt);
        }
    }
    // Waits while the monitor changes its mode: macOS draws a still picture only once, so it must not be lost. Less than the family's five seconds.
    bool mayDraw(const Job &j, const char *&why)
    {
        for (unsigned i = 0;; ++i) {
            IOLockLock(lock);
            const bool wait = held && plugged;
            if (!wait) drawing = true;
            IOLockUnlock(lock);
            if (!wait) break;
            if (i == 450) {
                why = "the monitor takes too long for its new mode";
                return false;
            }
            IOSleep(10);
        }
        uint32_t w = 0, h = 0;
        getDisplayDimensions(&w, &h);
        if (w == j.width && h == j.height) return true;
        why = "it has the size before the change";
        return false;
    }
    void drew()
    {
        IOLockLock(lock);
        drawing = false;
        IOLockUnlock(lock);
    }
    void dropViews()
    {
        for (View &v : view) {
            OSSafeReleaseNULL(v.map);
            OSSafeReleaseNULL(v.memory);
        }
        baldur_dp_direct_release();
    }
    const uint8_t *viewOf(IOMemoryDescriptor *memory, uint64_t *bytes)
    {
        View *oldest = &view[0];
        for (View &v : view) {
            if (v.memory == memory) {
                v.used = ++viewClock;
                *bytes = v.map->getLength();
                return reinterpret_cast<const uint8_t *>(v.map->getVirtualAddress());
            }
            if (!v.map || (oldest->map && v.used < oldest->used)) oldest = &v;
        }
        IOMemoryMap *map = memory->map(kIOMapAnywhere | kIOMapReadOnly | kIOMapCopybackCache);
        if (!map || !map->getVirtualAddress()) {
            OSSafeReleaseNULL(map);
            return nullptr;
        }
        OSSafeReleaseNULL(oldest->map);
        OSSafeReleaseNULL(oldest->memory);
        memory->retain();
        *oldest = {memory, map, ++viewClock};
        *bytes = map->getLength();
        return reinterpret_cast<const uint8_t *>(map->getVirtualAddress());
    }
    // What BaldurDpWait.h asks for.
    struct Waiting {
        const Job *job;
        static uint64_t now()
        {
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
            return ns;
        }
        bool done() const
        {
            uint32_t sent0, done0, sent1, done1;
            return !native_adreno_both_rings_fences(&sent0, &done0, &sent1, &done1) || (int32_t(done0 - job->sent[0]) >= 0 && int32_t(done1 - job->sent[1]) >= 0);
        }
        static bool expect(uint64_t until) {return &baldur_gpu_interrupt_expect && baldur_gpu_interrupt_expect(ticksOf(until));}
        static void cancel() {(void)clear_wait(current_thread(), THREAD_AWAKENED);}
        static bool sleep() {return thread_block(THREAD_CONTINUE_NULL) == THREAD_AWAKENED;}
        static bool shown() {return baldur_dp_shown();}
        static bool place(uint64_t *since, uint64_t *left) {return baldur_dp_refresh(since, left);}
        static void nap(uint64_t until)                             // without the leeway the kernel gives its own sleeps, an eighth of them
        {
            static int event;
            if (assert_wait_deadline_with_leeway(event_t(&event), THREAD_UNINT, TIMEOUT_URGENCY_SYS_CRITICAL, ticksOf(until), 0) == THREAD_WAITING)
                (void)thread_block(THREAD_CONTINUE_NULL);
        }
    };
    struct LatchWaiting {                                           // the same, for the controller taking a direct picture up
        static uint64_t now() {return Waiting::now();}
        static bool shown() {return baldur_dp_direct_latched();}
        static bool place(uint64_t *since, uint64_t *left) {return baldur_dp_refresh(since, left);}
        static void nap(uint64_t until) {Waiting::nap(until);}
    };
    void waitForGpu(const Job &j)                                   // macOS hands a picture over before the GPU has finished it
    {
        if (!j.fence) return;
        baldur_dp_wait::Gpu how = baldur_dp_wait::kNoInterrupts;
        if (sleeps) {
            Waiting io = {&j};
            how = baldur_dp_wait::forGpu(io, waits);
            if (how == baldur_dp_wait::kDone) return;
        }
        for (unsigned i = 0; i < 400 && how == baldur_dp_wait::kNoInterrupts; ++i) {
            uint32_t sent0, done0, sent1, done1;
            if (!native_adreno_both_rings_fences(&sent0, &done0, &sent1, &done1)) return;
            if (int32_t(done0 - j.sent[0]) >= 0 && int32_t(done1 - j.sent[1]) >= 0) return;
            if (i < 40) IODelay(50);
            else IOSleep(1);
        }
        if (late++ < 5) say("the GPU did not finish a picture in time");
    }
    // A picture larger or smaller than the monitor ("looks like 2560x1440"), mixed from its neighbours; false: the plain way is used.
    bool fits(const Job &j, uint8_t *frame, uint64_t stride, const uint8_t *from)
    {
        if (j.source[2] == j.target[2] && j.source[3] == j.target[3]) return false;
        if (!fit) fit = IOMallocZeroData(baldur_dp_fit_bytes());
        if (!fit) return false;
        const uint64_t began = mach_absolute_time();
        native_legacy_clear_margins(reinterpret_cast<uintptr_t>(frame), stride, j.width, j.height, j.target, 0xff000000u);
        if (!baldur_dp_fit(fit, frame + j.target[1] * stride + j.target[0] * 4ull, stride, j.target[2], j.target[3], from + j.source[1] * j.stride + j.source[0] * 4ull, j.stride,
                        j.source[2], j.source[3], &plugged))
            return false;
        fitTicks += mach_absolute_time() - began;
        if (++fitted == 100) {
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(fitTicks, &ns);
            say("%ux%u is fitted to %ux%u in %llu us", j.source[2], j.source[3], j.target[2], j.target[3], ns / 100000);
        }
        return true;
    }
    void madeLine()                                                 // copy thread only
    {
        if (!madeCount) return;
        uint64_t sum = 0, most = 0, refresh = 0, copy = 0, ran = 0;
        absolutetime_to_nanoseconds(madeTicks, &sum);
        absolutetime_to_nanoseconds(copyTicks, &copy);
        absolutetime_to_nanoseconds(ranTicks, &ran);
        absolutetime_to_nanoseconds(madeMax, &most);
        absolutetime_to_nanoseconds(interval, &refresh);
        say("%u pictures: made in %llu us on average (the copy itself %llu), the longest %llu us, %u longer than a refresh of %llu us; a processor busy for %llu us each", madeCount,
            sum / 1000 / madeCount, copy / 1000 / madeCount, most / 1000, madeOver, refresh / 1000, ran / 1000 / madeCount);
        madeTicks = madeMax = copyTicks = ranTicks = 0, madeCount = madeOver = 0;
        say("handed over: %u gaps of two refreshes or more within a second, %u pauses of a second or more", gaps, pauses);
        gaps = pauses = 0;
        directLine();
        if (!sleeps) return;
        say("asleep: %u times for the GPU (%u times the clock found a finished picture, not an interrupt), %u for the refresh; awake %llu us after it on average, %u at most; "
            "%u of %u pictures not at the first one%s", waits.gpuSleeps, waits.gpuMissed, waits.naps, waits.lateSum / (waits.pictures ? waits.pictures : 1), waits.lateMost,
            waits.second, waits.pictures, waits.counterStands ? "; the line counter STANDS STILL" : "");
        const bool stands = waits.counterStands;
        waits = {};
        waits.counterStands = stands;
    }
    void directLine()                                               // copy thread only
    {
        namespace dd = baldur_dp_direct;
        if (!baldur_dp_direct_level() && !directShown) return;
        uint32_t mapped = 0, faults = 0;
        baldur_dp_direct_counts(&mapped, &faults);
        uint64_t wait = 0, most = 0;
        absolutetime_to_nanoseconds(latchTicks, &wait);
        absolutetime_to_nanoseconds(latchMax, &most);
        const uint32_t *c = directCopied;
        const char *why = baldur_dp_direct_why();
        say("scanned directly: %u pictures, taken up within a refresh and a quarter %u, within two and a quarter %u, later %u (%llu us after the flush on average, %llu at most); copied: %u not whole, "
            "%u half float, %u stride, %u too large, %u no window, %u pages, %u not translated, %u gone, %u late; %u surfaces mapped, %u SMMU faults%s%s", directShown, latchNext,
            latchSecond, latchLate, wait / 1000 / (directShown ? directShown : 1), most / 1000, c[dd::kNotWhole], c[dd::kHalf], c[dd::kStride], c[dd::kTooLarge],
            c[kOutcome + kDirectNoWindow], c[kOutcome + kDirectNoPages], c[kOutcome + kDirectOff], c[kOutcome + kDirectGone], c[kOutcome + kDirectLate], mapped, faults,
            why ? "; the stream does not translate: " : "", why ? why : "");
        if (directShown) {
            uint64_t gpu = 0, gpuMost = 0, mapping = 0, mapMost = 0;
            absolutetime_to_nanoseconds(gpuTicks, &gpu);
            absolutetime_to_nanoseconds(gpuMax, &gpuMost);
            absolutetime_to_nanoseconds(mapTicks, &mapping);
            absolutetime_to_nanoseconds(mapMax, &mapMost);
            say("scanned directly: waited for the GPU %llu us a picture on average, %llu at most, %u pictures over a refresh; mapped and flushed in %llu us on average, %llu at most, "
                "%u over a refresh (the pictures scanned directly only)", gpu / 1000 / directShown, gpuMost / 1000, gpuOver, mapping / 1000 / directShown, mapMost / 1000, mapOver);
        }
        directShown = latchNext = latchSecond = latchLate = gpuOver = mapOver = 0, latchTicks = latchMax = gpuTicks = gpuMax = mapTicks = mapMax = 0;
        memset(directCopied, 0, sizeof directCopied);
    }
    void told(const Job &j, uint64_t ticks, const char *how)        // the first picture after a plug, a new mode or a new size from macOS
    {
        if (!fresh && lastW == j.source[2] && lastH == j.source[3]) return;
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(ticks, &ns);
        if (fresh || resized++ < 20)
            say("%spicture from macOS, %ux%u of %ux%u%s, %s in %llu us", frames == 1 ? "first " : fresh ? "first new " : "", j.source[2], j.source[3], j.width, j.height,
                j.half ? ", half float" : "", how, ns / 1000);
        fresh = false;
        lastW = j.source[2], lastH = j.source[3];
    }
    // The picture read where it is (baldur-dp-direct): its pages into a window of the SMMU's table, the pipes pointed there, and then the wait until
    // the controller has taken it up: only then is the picture before free for macOS to draw into, and only then is the swap finished. Nothing is
    // copied, so the copy's time is 0 in the line above. 0: it is copied after all.
    uint64_t presentDirect(const Job &j, unsigned level, bool whole, uint64_t began, uint64_t ran)
    {
        const baldur_dp_direct::Reason r = baldur_dp_direct::fits(whole, j.half, j.stride, j.width, j.height, j.offset, j.memory->getLength());
        if (r != baldur_dp_direct::kFits) {
            ++directCopied[r];
            return 0;
        }
        const uint64_t ready = mach_absolute_time();
        waitForGpu(j);
        const uint64_t finished = mach_absolute_time();            // the GPU's wait, alone; then the mapping and the flush
        const int got = baldur_dp_direct_show(j.memory, j.offset, j.stride, j.width, j.height, level >= 2);
        if (got != kDirectShown) {
            ++directCopied[kOutcome + unsigned(got)];
            return 0;
        }
        const uint64_t drawn = mach_absolute_time();
        bool latched = false;
        if (sleeps) {
            LatchWaiting io;
            latched = baldur_dp_wait::forRefresh(io, waits);
        } else
            for (unsigned i = 0; i < 100 && !(latched = baldur_dp_direct_latched()); ++i) IODelay(i < 20 ? 100 : 500);
        if (!latched && !baldur_dp_direct_latched()) {
            baldur_dp_direct_failed("the controller did not take a picture up within a refresh");
            ++directCopied[kOutcome + kDirectLate];
            return 0;
        }
        const uint64_t now = mach_absolute_time(), made = drawn - began, wait = now - drawn, gpu = finished - ready, mapping = drawn - finished;
        ++frames, ++directShown;
        madeTicks += made, ranTicks += thread_get_runtime_self() - ran, latchTicks += wait, gpuTicks += gpu, mapTicks += mapping;
        if (made > madeMax) madeMax = made;
        if (wait > latchMax) latchMax = wait;
        if (gpu > gpuMax) gpuMax = gpu;
        if (mapping > mapMax) mapMax = mapping;
        if (made > interval) ++madeOver;
        if (gpu > interval) ++gpuOver;
        if (mapping > interval) ++mapOver;
        if (wait <= interval + interval / 4) ++latchNext;           // within a refresh and a quarter (the quarter: the wake-up after the refresh), two and a quarter, later
        else if (wait <= 2 * interval + interval / 4) ++latchSecond;
        else ++latchLate;
        if (++madeCount == 300) madeLine();
        told(j, made, "scanned directly, pointed to");
        return now;
    }
    uint64_t present(const Job &j, const char *&why)                        // when it was shown; 0: it was not, for this reason
    {
        const uint64_t began = mach_absolute_time(), ran = thread_get_runtime_self();
        if (lastHanded && interval) {                              // how far apart macOS's pictures come: in an animation, a gap is a picture it did not hand over in time
            if (!second) second = ticksOf(1000000000ull);
            const uint64_t apart = j.handed - lastHanded;
            if (apart >= second) ++pauses;
            else if (apart >= 2 * interval) ++gaps;
        }
        lastHanded = j.handed;
        uint8_t *frame = baldur_dp_frame(drawInto);
        const uint64_t stride = uint64_t(j.width) * 4, bytes = stride * j.height;
        if (bytes > kFrameBytes) {
            why = "larger than the memory for it";
            return 0;
        }
        const bool whole = !j.half && !j.source[0] && !j.source[1] && !j.target[0] && !j.target[1] && j.source[2] == j.width && j.source[3] == j.height &&
                           j.target[2] == j.width && j.target[3] == j.height;
        if (j.dark) (void)native_legacy_fill_pixels(frame, bytes, stride, j.width, j.height, 0xff000000u);
        else {
            if (const unsigned level = baldur_dp_direct_level()) {
                const uint64_t shownAt = presentDirect(j, level, whole, began, ran);
                if (shownAt) return shownAt;
            }
            waitForGpu(j);
            uint64_t length = 0;
            const uint8_t *from = viewOf(j.memory, &length);
            const uint64_t used = j.stride * (j.source[1] + j.source[3]);
            if (!from || j.offset > length || used > length - j.offset) {
                why = from ? "outside its memory" : "its memory cannot be mapped";
                return 0;
            }
            from += j.offset;
            const uint64_t copying = mach_absolute_time();
            for (uint64_t at = 0; at < used; at += 1u << 30) flush_dcache64(addr64_t(from + at), unsigned(used - at < 1u << 30 ? used - at : 1u << 30), false);
            if (whole) copyRows(frame, from, stride, j.stride, stride, j.height);
            else if (!j.half && fits(j, frame, stride, from)) {
            } else {
                const uint8_t *table = j.half ? halfTable() : nullptr;
                if ((j.half && !table) || !native_legacy_blit_scaled(frame, bytes, stride, j.width, j.height, from, used, j.stride, j.source, j.target, j.half, table, 0xff000000u)) {
                    why = "it cannot be scaled";
                    return 0;
                }
            }
            copyTicks += mach_absolute_time() - copying;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        if (!baldur_dp_show(drawInto)) {
            why = "the monitor is going";
            return 0;
        }
        const uint64_t drawn = mach_absolute_time();
        if (sleeps) {
            Waiting io = {&j};
            (void)baldur_dp_wait::forRefresh(io, waits);
        } else
            for (unsigned i = 0; i < 100 && !baldur_dp_shown(); ++i) IODelay(i < 20 ? 100 : 500);
        if (!baldur_dp_shown() && stuck++ < 6) say("the display controller does not take a picture up in time");
        drawInto ^= 1;
        ++frames;
        {
            const uint64_t made = drawn - began;
            madeTicks += made;
            ranTicks += thread_get_runtime_self() - ran;
            if (made > madeMax) madeMax = made;
            if (made > interval) ++madeOver;
            if (++madeCount == 300) madeLine();
        }
        told(j, drawn - began, "made");
        return mach_absolute_time();
    }

    // ---- the refresh clock ---------------------------------------------------------------------------------------------------------------

    bool vsyncWanted() const
    {
        const void *client = nullptr;
        memcpy(&client, reinterpret_cast<const uint8_t *>(this) + kLegacyVsyncClients, sizeof client);
        return client != nullptr;
    }
    // Ticks from the monitor's last refresh and to the next; false: not known, or debug.baldur_dp_clock says 0.
    static bool monitorPlace(uint64_t *since, uint64_t *left)
    {
        uint64_t past = 0, ahead = 0;
        if (!__atomic_load_n(&gClock, __ATOMIC_RELAXED) || !baldur_dp_refresh(&past, &ahead)) return false;
        *since = ticksOf(past), *left = ticksOf(ahead);
        return true;
    }
    void armVsync()
    {
        if (!vsync || vsyncOn || !plugged || !vsyncWanted()) return;
        vsyncOn = true;
        uint64_t since = 0, left = 0;
        const bool known = monitorPlace(&since, &left);
        toldVsync = 0;
        nextVsync = baldur_dp_clock::first(mach_absolute_time(), interval, known, left);
        vsync->wakeAtTime(nextVsync);
    }
    static void vsyncFired(OSObject *owner, IOTimerEventSource *)
    {
        BaldurDpDisplay *self = static_cast<BaldurDpDisplay *>(owner);
        self->vsyncOn = false;
        if (!self->plugged || !self->vsyncWanted()) return;
        uint64_t since = 0, left = 0;
        const bool known = monitorPlace(&since, &left);
        const uint64_t now = mach_absolute_time(), continuous = mach_continuous_time();
        const baldur_dp_clock::Next n = baldur_dp_clock::next(now, self->nextVsync, self->interval, known, since, left, self->toldVsync);
        native_legacy_vsync_notify(self, n.told, continuous + n.told - now, self->interval);
        self->toldVsync = n.told;
        self->clockOff += n.off;
        if (n.off > self->clockMost) self->clockMost = n.off;
        self->clockBlind += !known;
        if (++self->clockCount == 3600) {
            uint64_t sum = 0, most = 0;
            absolutetime_to_nanoseconds(self->clockOff, &sum);
            absolutetime_to_nanoseconds(self->clockMost, &most);
            say("told macOS of %u refreshes: the timer came %llu us from the monitor's own on average, %llu at most; %u by the timer alone", self->clockCount,
                      sum / 1000 / self->clockCount, most / 1000, self->clockBlind);
            self->clockOff = self->clockMost = 0, self->clockCount = self->clockBlind = 0;
        }
        self->nextVsync = n.wake;
        self->vsyncOn = true;
        self->vsync->wakeAtTime(self->nextVsync);
    }

    // ---- when a swap was shown, for the clients that ask --------------------------------------------------------------------------------------

    IOReturn collectCompletionReports(uint32_t swap, void *, uint32_t *, uint32_t) override
    {
        const uint8_t *self = reinterpret_cast<const uint8_t *>(this), *current = nullptr;
        memcpy(&current, self + kLegacyCurrentSwap, sizeof current);
        uint32_t dropped = 0, second = 0;
        if (current) memcpy(&dropped, current + kRequestDropReasons, 4);
        if (!current || dropped) return kIOReturnUnsupported;
        SwapInfo &info = infos[infoWrite];
        info = {};
        info.swap = swap;
        info.words[0] = swapTime;
        memcpy(&info.words[2], current + kRequestSwapInfoA, 8);
        memcpy(&second, current + kRequestSwapInfoB, 4);
        info.words[3] = second;
        uint16_t held = 0;
        memcpy(&held, self + kLegacySwapInfoHeld, 2);
        if (held) {
            infoWrite = (infoWrite + 1) % kInfos;
            if (infoWrite == infoRead) infoRead = (infoRead + 1) % kInfos;
            return kIOReturnSuccess;
        }
        for (; infoRead != infoWrite; infoRead = (infoRead + 1) % kInfos) native_legacy_swap_info_dispatch(this, &infos[infoRead]);
        native_legacy_swap_info_dispatch(this, &info);
        return kIOReturnSuccess;
    }
    IOReturn doSwapInfoNotify(void *request, const void *blob) override
    {
        uint8_t *r = static_cast<uint8_t *>(request);
        const SwapInfo *info = static_cast<const SwapInfo *>(blob);
        uint32_t mask = 0;
        uint64_t last = 0;
        memcpy(&mask, r + kNotifyMask, 4);
        memcpy(&last, r + kNotifyLastTime, 8);
        io_user_reference_t values[12] = {mask, info->swap};
        unsigned count = 2;
        for (unsigned i = 0; i < 5; ++i) {
            if (!(mask >> i & 1)) continue;
            const uint64_t value = i != 1 ? info->words[i] : last && info->words[0] >= last ? info->words[0] - last : 0;
            const bool two = mask >> 31;
            if (count + two + 1 > 12) break;
            values[count++] = two ? uint32_t(value) : value;
            if (two) values[count++] = value >> 32;
        }
        if (info->words[0]) memcpy(r + kNotifyLastTime, &info->words[0], 8);
        return sendAsync(reinterpret_cast<io_user_reference_t *>(r + kNotifyAsyncReference), kIOReturnSuccess, values, count, kIOUserNotifyOptionCanDrop);
    }
    IOReturn setNotifyTagMaskGated(uint32_t type, void *request, uint32_t mask) override
    {
        if (type != 3 || !request) return kIOReturnBadArgument;
        memcpy(static_cast<uint8_t *>(request) + kNotifyMask, &mask, 4);
        return kIOReturnSuccess;
    }
    IOReturn supportedFrameInfo(uint32_t index, uint32_t *count, char *key, uint32_t *mask) override
    {
        static const char keys[3][24] = {"Presentation_time", "Presentation_delta", "Requested_presentation"};
        if (!count || !key || !mask) return kIOReturnBadArgument;
        *count = 3;
        *mask = 0;
        bzero(key, 64);
        if (index >= 3) return kIOReturnBadArgument;
        memcpy(key, keys[index], sizeof keys[index]);
        return kIOReturnSuccess;
    }
    IOReturn setFrameInfoNotificationState(void *request, bool enable) override
    {
        if (!enable && request) {
            bzero(static_cast<uint8_t *>(request) + kNotifyMask, 4);
            bzero(static_cast<uint8_t *>(request) + kNotifyLastTime, 8);
        }
        return kIOReturnSuccess;
    }

    // ---- what macOS reads about the monitor -------------------------------------------------------------------------------------------------

    uint32_t numberOf(const char *key)
    {
        OSObject *value = copyProperty(key);
        OSNumber *number = OSDynamicCast(OSNumber, value);
        const uint32_t n = number ? number->unsigned32BitValue() : 0;
        OSSafeReleaseNULL(value);
        return n;
    }
    static OSObject *timingOf(const Mode &m)
    {
        uint32_t t[20] = {};
        t[1] = m.htot(), t[2] = m.w, t[3] = m.hsw, t[4] = m.hbp, t[5] = m.hfp, t[7] = 1;
        t[9] = m.vtot(), t[10] = m.h, t[11] = m.vsw, t[12] = m.vbp, t[13] = m.vfp;
        t[14] = uint32_t((uint64_t(m.millihertz) << 16) / 1000);
        t[17] = m.khz * 1000;
        return native_legacy_ioav_timing(t, 2, 4);
    }
    bool publish(const ModeList &list, unsigned chosen)
    {
        const Mode &now = list.mode[chosen];
        const Mode *native = &now;
        for (unsigned i = 0; i < list.count; ++i)
            if (list.mode[i].preferred && !list.mode[i].refused) native = &list.mode[i];
        auto mark = [](OSObject *element, uint64_t id, uint32_t score) {
            memcpy(reinterpret_cast<uint8_t *>(element) + kElementId, &id, 8);
            memcpy(reinterpret_cast<uint8_t *>(element) + kElementScore, &score, 4);
        };
        OSObject *color = native_legacy_ioav_color(2, 8, 0, 0, 0, 0, false, nullptr, nullptr, nullptr, nullptr);
        OSArray *colors = OSArray::withCapacity(1), *timings = OSArray::withCapacity(list.count), *first = OSArray::withCapacity(1);
        OSDictionary *all = OSDictionary::withCapacity(16), *product = OSDictionary::withCapacity(4), *primaries = OSDictionary::withCapacity(3), *white = OSDictionary::withCapacity(3);
        OSDictionary *transport = OSDictionary::withCapacity(2), *source = OSDictionary::withCapacity(7), *scaling = OSDictionary::withCapacity(2);
        bool ok = color && colors && timings && first && all && product && primaries && white && transport && source && scaling;
        if (ok) {
            mark(color, kColorId, uint32_t(kColorId));
            ok = colors->setObject(color);
            for (unsigned i = 0; ok && i < list.count; ++i) {
                const Mode &m = list.mode[i];
                if (m.refused || m.w < 640 || m.h < 480) continue;
                OSObject *t = timingOf(m);
                if (!t) {
                    ok = false;
                    break;
                }
                mark(t, kTimingId + i, i == chosen ? 3000 : m.preferred ? 2500 : 2000 - i);
                native_legacy_ioav_timing_colors(t, colors);
                ok = timings->setObject(t) && (i != chosen || first->setObject(t));
                t->release();
            }
        }
        const uint32_t wide = list.widthMm ? list.widthMm : now.w * 254u / kDpi / 10, high = list.heightMm ? list.heightMm : now.h * 254u / kDpi / 10;
        ok = ok && put(product, "ManufacturerID", list.maker[0] ? list.maker : "UNX") && put(product, "ProductID", uint64_t(list.product)) && put(product, "SerialNumber", 0ull) &&
             put(product, "ProductName", list.name[0] ? list.name : "External Display") && put(primaries, "Red", 41943, 21627) && put(primaries, "Green", 19661, 39322) &&
             put(primaries, "Blue", 9830, 3932) && put(white, "X", 20493ull) && put(white, "Y", 21561ull) && put(white, "Gamma", 144179ull) &&
             all->setObject("SupportsPQEOTF", kOSBooleanFalse) && all->setObject("ProductAttributes", product) && all->setObject("Chromaticity", primaries) &&
             all->setObject("DefaultColorSpaceIsSRGB", kOSBooleanTrue) && all->setObject("DefaultWhitePoint", white) && all->setObject("SupportsStandby", kOSBooleanTrue) &&
             put(all, "ContinuousFrequencySupport", 3ull) && put(all, "NativeFormatHorizontalPixels", uint64_t(native->w)) && put(all, "NativeFormatVerticalPixels", uint64_t(native->h)) &&
             put(all, "PreciseAspectRatio", (uint64_t(native->w) << 16) / native->h) && put(all, "MaxHorizontalImageSize", uint64_t((wide + 5) / 10)) &&
             put(all, "MaxVerticalImageSize", uint64_t((high + 5) / 10)) && put(transport, "Upstream", "DisplayPort") && put(transport, "Downstream", "DisplayPort") &&
             put(source, "MaxSrcBufferWidth", 16384ull) && put(source, "MaxSrcBufferHeight", 16384ull) && put(source, "MaxSrcRectWidth", 8192ull) &&
             put(source, "MaxSrcRectTotal", kMostSource) && put(source, "IOMFBMaxCompressedSizeInBytes", 0ull) && put(source, "IOMFBCompressionSupport", 0ull) &&
             put(source, "IOMFBAsyncRGBCompressionSupport", 0ull) && put(scaling, "RGBLayer_MinScaleFraction", 2ull) && put(scaling, "RGBLayer_MaxScale", 2ull);      // BaldurDpFit.h
        ok = ok && setProperty("DisplayAttributes", all) && setProperty("Transport", transport) && setProperty("ColorElements", colors) && setProperty("TimingElements", timings) &&
             setProperty("PreferredTimingElements", first) && setProperty("IOMFBMaxSrcPixels", source) && setProperty("IOMFBScalingLimits", scaling);
        setProperty("DisplayWidth", uint64_t(now.w), 32);
        setProperty("DisplayHeight", uint64_t(now.h), 32);
        setProperty("DPTimingModeId", kTimingId + chosen, 32);
        const unsigned offered = timings ? timings->getCount() : 0;
        OSObject *used[] = {color, colors, timings, first, all, product, primaries, white, transport, source, scaling};
        for (OSObject *o : used)
            if (o) o->release();
        say("%ux%u and %u modes published%s", now.w, now.h, offered, ok ? "" : " INCOMPLETE");
        return ok;
    }
    // The monitor as an object of its own below the display: CoreDisplay reads the EDID there.
    void publishEdid(const uint8_t *edid, uint32_t bytes)
    {
        uint8_t *copy = bytes >= 128 ? static_cast<uint8_t *>(IOMallocData(bytes)) : nullptr;
        if (!copy) return;
        memcpy(copy, edid, bytes);
        copy[126] = uint8_t(bytes / 128 - 1);                       // as many extensions as were read
        copy[127] = 0;
        uint8_t sum = 0;
        for (unsigned i = 0; i < 127; ++i) sum = uint8_t(sum + copy[i]);
        copy[127] = uint8_t(-sum);
        OSData *data = OSData::withBytes(copy, bytes);
        IOFreeData(copy, bytes);
        if (!data) return;
        if (!monitor) {
            const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
            OSObject *object = OSMetaClass::allocClassWithName("IODisplay");
            if (!object) object = OSMetaClass::allocClassWithName("IODisplayConnect");      // the family's base class cannot be made on macOS
            IOService *made = OSDynamicCast(IOService, object);
            if (made && made->init()) {
                made->setProperty("IODisplayEDID", data);
                made->setName("BaldurDpMonitor");
                if (made->attach(this)) monitor = made;
            }
            say("monitor object %s (family %x)", monitor ? "attached" : "NOT attached", loaded);
            if (!monitor) OSSafeReleaseNULL(object);
        }
        if (monitor) {
            const uint8_t *e = static_cast<const uint8_t *>(data->getBytesNoCopy());
            monitor->setProperty("IODisplayEDID", data);
            monitor->setProperty("DisplayVendorID", uint64_t(e[8] << 8 | e[9]), 32);
            monitor->setProperty("DisplayProductID", uint64_t(e[10] | e[11] << 8), 32);
        }
        data->release();
    }

    // The family's own way tells the clients; it is called at its place in Apple's code after a look at its first instruction.
    void hotPlug(uint64_t state)
    {
        const uintptr_t at = kHotPlugNotify + gSlide;
        const uint32_t start = *reinterpret_cast<const volatile uint32_t *>(at);
        const void *gate = nullptr;
        memcpy(&gate, reinterpret_cast<const uint8_t *>(this) + kHotPlugGate, sizeof gate);
        if ((start == 0xd503245f || start == 0xd503237f) && gate) {
            typedef void (*Notify)(void *, uint64_t);
            reinterpret_cast<Notify>(ptrauth_sign_unauthenticated(reinterpret_cast<void *>(at), ptrauth_key_function_pointer, 0))(this, state);
            uint32_t now = 0;
            memcpy(&now, reinterpret_cast<const uint8_t *>(this) + kHotPlugState, 4);
            say("hot plug %llu told to macOS (state %u)", state, now);
            return;
        }
        const uint32_t value = uint32_t(state);
        memcpy(reinterpret_cast<uint8_t *>(this) + kHotPlugState, &value, 4);
        say("hot plug %llu only noted (code %08x, gate %d)", state, start, gate != nullptr);
    }
    static IOReturn plugAction(OSObject *owner, void *mode, void *, void *, void *)
    {
        BaldurDpDisplay *self = static_cast<BaldurDpDisplay *>(owner);
        IOLockLock(self->lock);
        self->held = false;
        IOLockUnlock(self->lock);
        if (const Mode *m = static_cast<const Mode *>(mode)) {
            self->installBootDimensions(m->w, m->h);
            self->interval = ticksOf(1000000000000ull / m->millihertz);
            self->drawInto = 1;
            self->frames = self->late = self->refused = self->lost = self->failed = self->fitted = 0;
            self->fitTicks = 0;
            self->stuck = self->resized = 0;
            self->fresh = true;
            self->plugged = true;
        } else {
            self->plugged = false;
            self->vsyncOn = false;
            if (self->vsync) self->vsync->cancelTimeout();
        }
        return kIOReturnSuccess;
    }
    static IOReturn hotPlugAction(OSObject *owner, void *on, void *, void *, void *)
    {
        BaldurDpDisplay *self = static_cast<BaldurDpDisplay *>(owner);
        self->hotPlug(on ? 1 : 0);
        self->kickSwapQueue();
        return kIOReturnSuccess;
    }
    bool connect(const ModeList &list, unsigned chosen, const uint8_t *edid, uint32_t bytes)
    {
        IOWorkLoop *loop = getWorkLoop();
        if (!loop || chosen >= list.count) return false;
        Mode mode = list.mode[chosen];
        if (!modes) modes = static_cast<ModeList *>(IOMallocZeroData(sizeof(ModeList)));
        if (!modes) return false;
        memcpy(modes, &list, sizeof(ModeList));                     // unplugged here: nobody reads it
        loop->runAction(plugAction, this, &mode);
        (void)native_legacy_set_refresh_properties(this);
        if (!publish(list, chosen)) {
            loop->runAction(plugAction, this, nullptr);
            return false;
        }
        publishEdid(edid, bytes);
        loop->runAction(hotPlugAction, this, this);
        return true;
    }
    static IOReturn kickAction(OSObject *owner, void *, void *, void *, void *)
    {
        static_cast<BaldurDpDisplay *>(owner)->kickSwapQueue();
        return kIOReturnSuccess;
    }
    void hold(bool on)
    {
        if (!on) {
            fresh = true;                                           // what goes wrong now is told again
            failed = refused = lost = 0;
        }
        IOLockLock(lock);
        held = on || baldur_dp_mode_waits();                        // asked for another one meanwhile: the pictures are already for that
        IOLockUnlock(lock);
        if (!on) {
            if (IOWorkLoop *loop = getWorkLoop()) loop->runAction(kickAction, this);
            return;
        }
        for (unsigned i = 0; i < 1000; ++i) {                       // a picture under way
            IOLockLock(lock);
            const bool busy = drawing;
            IOLockUnlock(lock);
            if (!busy) break;
            IOSleep(1);
        }
    }
    void disconnect()
    {
        IOWorkLoop *loop = getWorkLoop();
        if (!loop) return;
        const uint32_t shown = frames;
        loop->runAction(plugAction, this, nullptr);
        loop->runAction(hotPlugAction, this, nullptr);
        for (unsigned i = 0; i < 1000; ++i) {                       // the copy thread's last picture
            IOLockLock(lock);
            const bool busy = copying || waiting;
            if (!busy) {                                            // an empty job: the thread lets go of the last surfaces
                job = {};
                waiting = true;
                IOLockWakeup(lock, &waiting, true);
            }
            IOLockUnlock(lock);
            if (!busy) break;
            IOSleep(1);
        }
        madeLine();
        say("unplugged after %u pictures", shown);
    }

#define LEAF(n) __attribute__((noreturn, noinline)) void opaque##n() override {native_legacy_backend_guard(n, this, __builtin_return_address(0));}
    NATIVE_LEGACY_LEAVES(LEAF)
#undef LEAF
};

BaldurDpDisplay::MetaClass BaldurDpDisplay::gMetaClass;
const OSMetaClass * const BaldurDpDisplay::metaClass = &BaldurDpDisplay::gMetaClass;
const OSMetaClass * const BaldurDpDisplay::superClass = &IOService::gMetaClass;
BaldurDpDisplay::BaldurDpDisplay(const OSMetaClass *meta) : IOMobileFramebufferLegacy(meta) {}
BaldurDpDisplay::~BaldurDpDisplay() {}
const OSMetaClass *BaldurDpDisplay::getMetaClass() const {return &gMetaClass;}
BaldurDpDisplay::MetaClass::MetaClass() : OSMetaClass("BaldurDpDisplay", native_baldur_legacy_parent(), sizeof(BaldurDpDisplay)) {}
OSDefineBasicStructors(BaldurDpDisplay, IOMobileFramebufferLegacy)
OSDefineOperatorMethods(BaldurDpDisplay)

namespace {

BaldurDpDisplay *gDisplay;

// The family's method table, live, with this class's own methods in their places; every entry signed again for its new address
// (GopDisplayStart.cpp, native_baldur_gop_adopt, has the reasons). The two classes own the same places: the build script checks that.
bool adopt(BaldurDpDisplay *display)
{
    const uint64_t *live = reinterpret_cast<const uint64_t *>(uintptr_t(BALDUR_GOP_VTABLE_VA) + gSlide);
    for (unsigned slot = 0; slot < BALDUR_GOP_SLOT_COUNT; ++slot) {
        const uintptr_t at = reinterpret_cast<uintptr_t>(ptrauth_strip(reinterpret_cast<void *>(live[slot]), ptrauth_key_function_pointer));
        if (at >> 48 != 0xffff || at & 3) {
            say("the family's method table is not where it should be (entry %u)", slot);
            return false;
        }
    }
    uint64_t *table = static_cast<uint64_t *>(IOMallocZeroData(8 * BALDUR_GOP_SLOT_COUNT));
    if (!table) return false;
    const uint64_t *own = static_cast<const uint64_t *>(ptrauth_strip(*reinterpret_cast<void **>(display), ptrauth_key_cxx_vtable_pointer));
    for (unsigned slot = 0; slot < BALDUR_GOP_SLOT_COUNT; ++slot) {
        bool mine = slot == BALDUR_GOP_SLOT_START || slot == BALDUR_GOP_SLOT_STOP || slot == BALDUR_GOP_SLOT_FREE || slot == BALDUR_GOP_SLOT_SETPOWERSTATE ||
                    slot == BALDUR_GOP_SLOT_NEWUSERCLIENT || slot == BALDUR_GOP_SLOT_REGISTERSERVICE;
        for (unsigned i = 0; i < BALDUR_GOP_OWNED_COUNT; ++i) mine = mine || baldur_gop_owned_slots[i] == slot;
        void *method = ptrauth_strip(reinterpret_cast<void *>(mine ? own[slot] : live[slot]), ptrauth_key_function_pointer);
        table[slot] = reinterpret_cast<uint64_t>(
            ptrauth_sign_unauthenticated(method, ptrauth_key_function_pointer, ptrauth_blend_discriminator(&table[slot], baldur_gop_slot_diversity[slot])));
    }
    *reinterpret_cast<void **>(display) = ptrauth_sign_unauthenticated(reinterpret_cast<void *>(table), ptrauth_key_cxx_vtable_pointer, ptrauth_blend_discriminator(display, 0xcda1));
    return true;
}

IOService *waitFor(const char *name, uint64_t seconds)
{
    OSDictionary *matching = OSDictionary::withCapacity(1);
    OSString *string = OSString::withCString(name);
    IOService *found = matching && string && matching->setObject(gIONameMatchKey, string) ? IOService::waitForMatchingService(matching, seconds * 1000000000ull) : nullptr;
    OSSafeReleaseNULL(string);
    OSSafeReleaseNULL(matching);
    return found;
}

IOService *makeProvider(IOService *resources)
{
    IOService *nub = OSDynamicCast(IOService, OSMetaClass::allocClassWithName("AppleARMIODevice"));
    if (!nub) nub = new IOService;
    if (!nub || !nub->init()) return nullptr;
    nub->setName("BaldurDpOut");
    const uint32_t dpi = kDpi;
    const char type[] = "display-subsystem";
    OSData *pitch = OSData::withBytes(&dpi, sizeof dpi), *kind = OSData::withBytes(type, sizeof type);
    if (pitch) nub->setProperty("dot-pitch", pitch);
    if (!nub->attach(resources)) {
        OSSafeReleaseNULL(pitch);
        OSSafeReleaseNULL(kind);
        nub->release();
        return nullptr;
    }
    (void)nub->start(resources);
    if (IORegistryEntry *arm = IORegistryEntry::fromPath("/arm-io", gIODTPlane)) {
        if (kind) nub->setProperty("device_type", kind);
        nub->setName("dpout-display", gIODTPlane);
        (void)nub->attachToParent(arm, gIODTPlane);
        arm->release();
    }
    OSSafeReleaseNULL(pitch);
    OSSafeReleaseNULL(kind);
    return nub;
}

bool makeDisplay()
{
    IOService *panel = waitFor("IOMobileFramebuffer", 180);         // the panel's comes first and stays the main one
    if (!panel) {
        say("the panel has no display, so neither has the connector");
        return false;
    }
    panel->release();
    const OSSymbol *name = OSSymbol::withCString("IOMobileFramebufferLegacy");
    const OSMetaClass *family = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!family || family->getClassSize() != BALDUR_GOP_INSTANCE_SIZE || family != native_baldur_legacy_parent()) {
        say("the display family is not the expected one");
        return false;
    }
    gSlide = reinterpret_cast<uintptr_t>(family) - uintptr_t(BALDUR_GOP_METACLASS_VA);
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return false;
    baldur_dp_display_class();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return false;
    OSDictionary *matching = IOService::serviceMatching("IOResources");
    IOService *resources = matching ? IOService::waitForMatchingService(matching, 5000000000ull) : nullptr;
    OSSafeReleaseNULL(matching);
    IOService *provider = resources ? makeProvider(resources) : nullptr;
    OSSafeReleaseNULL(resources);
    if (!provider) {
        say("no provider");
        return false;
    }
    BaldurDpDisplay *display = new BaldurDpDisplay;
    if (!display || !adopt(display)) return false;          // not released: its method table is not a working one
    if (!display->init()) return false;
    display->setProperty("IOClass", "IOMobileFramebuffer");
    display->setProperty("IOMatchCategory", "IOMobileFramebuffer");
    display->setProperty("IOProviderClass", provider->getMetaClass()->getClassName());
    display->setName("IOMobileFramebuffer");
    display->setProperty("external", true);                         // before any UUID: the touch screen takes the first display without this
    if (!display->begin() || !display->attach(provider)) return false;
    if (!display->start(provider)) {
        say("the family does not start");
        display->detach(provider);
        return false;
    }
    display->registerService();
    __atomic_store_n(&gDisplay, display, __ATOMIC_RELEASE);
    say("published, nothing plugged in");
    return true;
}

void publishThread(void *, wait_result_t)
{
    if (!makeDisplay()) say("macOS gets no external display");
    thread_terminate(current_thread());
}

}  // namespace

extern "C" void baldur_dp_display_publish(void)
{
    thread_t thread = nullptr;
    if (kernel_thread_start(publishThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
extern "C" bool baldur_dp_display_ready(void) {return __atomic_load_n(&gDisplay, __ATOMIC_ACQUIRE) != nullptr;}
extern "C" bool baldur_dp_display_connect(const void *list, unsigned chosen, const uint8_t *edid, uint32_t bytes)
{
    BaldurDpDisplay *display = __atomic_load_n(&gDisplay, __ATOMIC_ACQUIRE);
    return display && display->connect(*static_cast<const ModeList *>(list), chosen, edid, bytes);
}
extern "C" void baldur_dp_display_hold(bool on)
{
    if (BaldurDpDisplay *display = __atomic_load_n(&gDisplay, __ATOMIC_ACQUIRE)) display->hold(on);
}
extern "C" void baldur_dp_display_disconnect(void)
{
    if (BaldurDpDisplay *display = __atomic_load_n(&gDisplay, __ATOMIC_ACQUIRE)) display->disconnect();
}
