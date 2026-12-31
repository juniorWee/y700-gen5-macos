// SPDX-License-Identifier: BSD-2-Clause-Patent
// Evidence from a test nobody watches: pictures of the panel and macOS's own reports, kept in the log's export region on UFS (256 MiB
// below the log window; tools/pull-lab.sh reads it from Android), and a restart after a set time, which brings Android back.
// Boot arguments: baldur-shots=<s>: seconds between pictures (0: none; without the word 10 with baldur-lab and none without), baldur-shots-until=<s>: the last one then (0: no end). baldur-lab=<s>: restart macOS that long after its start (0: never).
// baldur-lab-apps=0: do not open the test programs (someone is there to do it).
// baldur-next=android: any restart of this macOS brings Android, as after a test; baldur-next=menu: not even a test's (NextStart.h).
// debug.baldur_next_android: 1 = the next restart brings Android, 0 = it does not (for a test over ssh). Anybody may: so may
// they restart. Only the start menu in the boot partition reads the word.
// /dev/baldurlab: the first read returns "mode <lab seconds>", every later one waits for the next collection ("collect <second>").
// /dev/baldurlab.report: what is written between open and close is one report, its first line the name (package/BaldurDesktop/lab.sh).
// debug.baldur_film: 1 records every picture macOS draws for the panel, small (a pixel of every 32nd in both directions), for about 50 s of movement;
// 0 ends that and keeps it as the report film.bin (tools/film.py finds pictures that differ from the one before and the one after). For faults
// that show for one picture only, which a picture every 10 s never catches.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include "NextStart.h"
#define BT_LOG(format, ...) IOLog("BALDUR Lab: " format "\n", ##__VA_ARGS__)
#include "../BaldurTorch/TorchSpmi.h"

extern "C" {
void baldur_lab_start(void);
uint64_t native_ufs_export_blocks(void) __attribute__((weak_import));
int native_ufs_export_write(uint64_t rel, uint32_t blocks, const void *src) __attribute__((weak_import));
int native_ufs_log_sync(void) __attribute__((weak_import));
void native_ufs_stats_text(char *text, size_t size) __attribute__((weak_import));
void native_ufs_pinned_text(char *text, size_t size) __attribute__((weak_import));
const volatile void *baldur_scan_picture(void) __attribute__((weak_import));
uint32_t baldur_panel_shown(void) __attribute__((weak_import));        // PanelHold.cpp
void boot_log_flush_now(void) __attribute__((weak_import));
bool baldur_dp_picture(const void **frame, uint32_t *width, uint32_t *height) __attribute__((weak_import));      // BaldurDp.cpp: a pretended monitor's
void flush_dcache64(uint64_t addr, unsigned count, int phys);
void baldur_lab_film(const void *picture, uint64_t stride, uint32_t width, uint32_t height, bool stale);         // for PanelTurn.cpp
int reboot_kernel(int howto, char *message);
}

namespace {

constexpr uint32_t kBlock = 4096, kHeadBlocks = 4, kShots = 40, kShotsKept = 20, kShotBlocks = 720, kReports = 160;
constexpr uint32_t kFirstShot = 16, kFirstReport = kFirstShot + kShots * kShotBlocks, kStage = 256 * 1024;

struct Entry {
    uint32_t seconds, last;   // taken, and last seen unchanged (pictures) or finished (reports), seconds since macOS's start
    uint32_t block, bytes, width, height;
    char name[40];            // of a picture: "up <edge>", the panel's edge the desktop's top lay on, for whoever wants to see it the right way up
};
struct Head {
    char magic[8];            // "BDLAB001"
    uint64_t boot;            // the counter when this driver started: tells one run from the next
    uint32_t shots, reports, seconds, lab;
    uint32_t turn, base;      // base: what the kernel log's clock (it runs since the tablet's power-on, fastboot included) said at second 0
    uint32_t reserved[6];
    char tag[32];
    Entry entry[kShots + kReports];
};
static_assert(sizeof(Head) <= kHeadBlocks * kBlock, "header blocks");

IOLock *gNextLock;            // gAndroidNext, and the two places where it is written down
IOLock *gLock, *gWriteLock;   // readers and events; the head and the region
Head *gHead;
uint8_t *gStage;
uint32_t gLab, gCollect = 125, gApps = 1, gShotEvery = 10, gShotsUntil = 0, gRegion, gNextBlock = kFirstReport, gStageUsed, gWritten;
bool gReportOpen, gReportBad, gModeSent, gAndroidNext;
uint32_t gAsked, gServed;
char gText[48];
uint32_t gTextLength, gTextAt;
void *gNodes[2];

uint32_t seconds(uint64_t since)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - since, &ns);
    return uint32_t(ns / 1000000000ull);
}

uint32_t seconds() { return seconds(gHead->boot); }   // since this driver started: the counter itself also ran while the tablet sat in fastboot

void writeHead()   // gWriteLock
{
    gHead->seconds = seconds();
    if (native_ufs_export_write(0, kHeadBlocks, gHead)) native_ufs_log_sync();
}

bool waitForRegion()
{
    if (!&native_ufs_export_blocks || !&native_ufs_export_write || !&native_ufs_log_sync) return false;
    for (unsigned n = 0; n < 240; ++n) {
        gRegion = uint32_t(native_ufs_export_blocks());
        if (gRegion) return gRegion > kFirstReport;
        IOSleep(500);
    }
    return false;
}

// Half the panel's size, two bytes a pixel, as the panel stands. Returns a hash of the picture.
uint64_t take(volatile const uint64_t *panel, uint32_t width, uint32_t height, uint64_t stride, uint16_t *out)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    for (uint32_t y = 0; y + 1 < height; y += 2) {
        volatile const uint64_t *a = panel + stride / 8 * y, *b = a + stride / 8;
        for (uint32_t x = 0; x < width / 2; ++x) {
            const uint64_t two = ((a[x] >> 1) & 0x7f7f7f7f7f7f7f7full) + ((b[x] >> 1) & 0x7f7f7f7f7f7f7f7full);
            const uint32_t p = ((uint32_t(two) >> 1) & 0x7f7f7f7fu) + ((uint32_t(two >> 32) >> 1) & 0x7f7f7f7fu);
            const uint16_t c = uint16_t(((p >> 8) & 0xf800u) | ((p >> 5) & 0x7e0u) | ((p >> 3) & 0x1fu));
            *out++ = c;
            hash = (hash ^ c) * 0x100000001b3ull;
        }
    }
    return hash;
}

// What a pretended monitor would show (baldur-dp-pretend), a third of its size. The panel's own picture has the same second in its name.
uint32_t takeMonitor(uint16_t *out, uint32_t *width, uint32_t *height)
{
    const void *frame = nullptr;
    uint32_t w = 0, h = 0;
    if (!&baldur_dp_picture || !baldur_dp_picture(&frame, &w, &h) || !frame) return 0;
    const volatile uint32_t *from = static_cast<const volatile uint32_t *>(frame);
    const uint32_t step = w > 2560 ? 3 : 2;
    *width = w / step & ~1u, *height = h / step;
    if (*width * *height * 2 > kShotBlocks * kBlock) return 0;
    for (uint32_t y = 0; y < *height; ++y)
        for (uint32_t x = 0; x < *width; ++x) {
            const uint32_t p = from[uint64_t(y) * step * w + x * step];
            *out++ = uint16_t(((p >> 8) & 0xf800u) | ((p >> 5) & 0x7e0u) | ((p >> 3) & 0x1fu));
        }
    return *width * *height * 2;
}

void shotThread(void *, wait_result_t)
{
    PE_Video video = {};
    if (PE_current_console(&video) || !video.v_baseAddr || video.v_depth != 32 || (video.v_rowBytes & 7) || !video.v_height) {
        (void)thread_terminate(current_thread());
        return;
    }
    const uint32_t width = uint32_t(video.v_width), height = uint32_t(video.v_height), bytes = (width / 2) * (height / 2) * 2;
    IODeviceMemory *memory = IODeviceMemory::withRange(video.v_baseAddr & ~0x3fffull, (video.v_rowBytes * height + 0x7fff) & ~0x3fffull);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapReadOnly | kIOMapWriteCombineCache) : nullptr;
    uint16_t *picture = bytes <= kShotBlocks * kBlock ? static_cast<uint16_t *>(IOMallocAligned(kShotBlocks * kBlock, kBlock)) : nullptr;
    if (!map || !picture) {
        IOLog("BALDUR Lab: no pictures of the panel (map %p, %u bytes)\n", (void *)map, bytes);
        (void)thread_terminate(current_thread());
        return;
    }
    memset(picture, 0, kShotBlocks * kBlock);
    volatile const uint64_t *panel = reinterpret_cast<volatile const uint64_t *>(map->getVirtualAddress() + (video.v_baseAddr & 0x3fff));
    uint64_t before = 0, monitorBefore = 0;
    uint32_t slot = 0, monitors = 0;
    for (uint32_t taken = 0;;) {
        const uint32_t now = seconds();
        const volatile void *latest = baldur_scan_picture ? baldur_scan_picture() : nullptr;      // the display changes between buffers
        const uint64_t hash = take(latest ? static_cast<volatile const uint64_t *>(latest) : panel, width, height, video.v_rowBytes, picture);
        IOLockLock(gWriteLock);
        if (hash == before) {
            gHead->entry[slot].last = now;
            writeHead();
        } else {
            slot = taken < kShots ? taken : kShotsKept + (taken - kShotsKept) % (kShots - kShotsKept);   // the first ones stay
            Entry &e = gHead->entry[slot];
            e.bytes = 0;
            const uint32_t block = kFirstShot + slot * kShotBlocks;
            if (native_ufs_export_write(block, (bytes + kBlock - 1) / kBlock, picture)) {
                e = {now, now, block, bytes, width / 2, height / 2, {}};
                if (baldur_panel_shown) snprintf(e.name, sizeof e.name, "up %u", baldur_panel_shown());
                before = hash;
                ++taken;
                gHead->shots = taken < kShots ? taken : kShots;
            }
            writeHead();
        }
        IOLockUnlock(gWriteLock);
        uint32_t w = 0, h = 0;
        const uint32_t size = monitors < 12 ? takeMonitor(picture, &w, &h) : 0;
        uint64_t looks = 0xcbf29ce484222325ull;
        for (uint32_t i = 0; i < size / 2; ++i) looks = (looks ^ picture[i]) * 0x100000001b3ull;
        if (size && looks != monitorBefore) {
            monitorBefore = looks;
            ++monitors;
            IOLockLock(gWriteLock);
            const uint32_t blocks = (size + kBlock - 1) / kBlock;
            if (gHead->reports < kReports && !gReportOpen && gNextBlock + blocks <= gRegion && native_ufs_export_write(gNextBlock, blocks, picture)) {
                Entry &e = gHead->entry[kShots + gHead->reports];
                e = {now, now, gNextBlock, size, w, h, {}};
                strlcpy(e.name, "monitor.565", sizeof e.name);
                gNextBlock += blocks;
                ++gHead->reports;
                writeHead();
            }
            IOLockUnlock(gWriteLock);
        }
        if (gShotsUntil && seconds() >= gShotsUntil) (void)thread_terminate(current_thread());     // nobody's passwords, typed on the on-screen keyboard, end up in a picture
        IOSleep((now < 420 ? gShotEvery : gShotEvery * 6) * 1000);
    }
}

void collect()
{
    IOLockLock(gLock);
    ++gAsked;
    IOLockWakeup(gLock, &gAsked, false);
    IOLockUnlock(gLock);
}

// The same in the power chip, for a restart during which the supply fails. The block's own channel is used only if the arbiter gives it to us.
// Under gNextLock. False: the chip may say something else than was wanted.
bool nextMark(bool android, bool *kept)
{
    static baldur_torch::Bus bus{{baldur_next::kMarkBlock, 0, -1, "the start menu's mark"}};
    static bool ready, foreign;                 // foreign: the arbiter answered, and the block is not ours to write
    *kept = false;
    if (!ready && !foreign) {                   // a passing failure is tried again the next time
        bool ours = false;
        bus.close();
        if (bus.find(&ours)) {
            foreign = !ours;
            ready = ours && bus.openOwn(true);
        }
    }
    if (foreign) return !android;               // without us nobody writes the mark
    const baldur_next::Mark result = ready ? baldur_next::setMark(bus, android) : baldur_next::Mark::Failed;
    *kept = android && result == baldur_next::Mark::Done;
    if (result != baldur_next::Mark::Done)
        IOLog("BALDUR Lab: the lasting mark for the next start: %s\n", result == baldur_next::Mark::Taken ? "its place is in use, left alone" : "not possible");
    return result == baldur_next::Mark::Done || (result == baldur_next::Mark::Taken && !android);
}

bool nextWord(bool android)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(baldur_next::kPage, baldur_next::kPageBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(memory);
    volatile uint64_t *word = map ? reinterpret_cast<volatile uint64_t *>(map->getVirtualAddress() + baldur_next::kInPage) : nullptr;
    const bool done = word && (android ? baldur_next::ask(word) : baldur_next::forget(word));
    OSSafeReleaseNULL(map);
    return done;
}

// Once when macOS starts, so that a panic or a hang brings Android as well, and once more right before the test's own restart.
void askForAndroid()
{
    bool mark = false;
    IOLockLock(gNextLock);
    if (!gAndroidNext) {
        (void)nextMark(false, &mark);   // macOS is up: whoever asked for Android had it, or chose macOS in the menu
        IOLockUnlock(gNextLock);
        return;
    }
    (void)nextMark(true, &mark);
    const bool word = nextWord(true);
    IOLockUnlock(gNextLock);
    IOLog("BALDUR Lab: next start: %s%s\n", word || mark ? "Android" : "Android wanted, but it cannot be written down", mark ? ", also after a lost supply" : "");
}

int nextSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    IOLockLock(gNextLock);
    int value = gAndroidNext;
    IOLockUnlock(gNextLock);
    const int error = sysctl_io_number(request, value, sizeof value, &value, nullptr);
    if (error || !request->newptr) return error;
    if (value != 0 && value != 1) return EINVAL;
    // Asking is done when one of the two places has it, taking back only when neither has it.
    bool mark = false;
    IOLockLock(gNextLock);
    const bool chip = nextMark(value, &mark), word = nextWord(value), done = value ? mark || word : chip && word;
    if (done) gAndroidNext = value;
    IOLockUnlock(gNextLock);
    if (!done) return EIO;
    IOLog("BALDUR Lab: next start: %s%s, asked by a program\n", value ? "Android" : "as usual", mark ? ", also after a lost supply" : "");
    return 0;
}

void orderlyRestart(void *, wait_result_t)
{
    char why[] = "baldur-lab";
    (void)reboot_kernel(0, why);   // every process ends, the file systems are written
    (void)thread_terminate(current_thread());
}

void timeThread(void *, wait_result_t)
{
    if (!gLab) {   // someone is at the tablet and will switch it off without warning: collect now and then
        for (uint32_t at = 150;; at += 300) {
            while (seconds() < at) IOSleep(1000);
            collect();
        }
    }
    // The reports take about 75 s; the drivers that wait for baldur-drivers-late start after them, so one that stops the machine costs none.
    while (seconds() + gCollect < gLab) IOSleep(1000);
    collect();
    while (seconds() < gLab) IOSleep(1000);
    IOLog("BALDUR Lab: %u seconds are over, restarting\n", gLab);
    askForAndroid();
    if (&boot_log_flush_now) boot_log_flush_now();
    thread_t thread = nullptr;
    if (kernel_thread_start(orderlyRestart, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    IOSleep(60000);
    IOLog("BALDUR Lab: still here after 60 s, resetting\n");
    if (&boot_log_flush_now) boot_log_flush_now();
    IOSleep(500);
    (void)PEHaltRestart(kPERestartCPU);
    (void)thread_terminate(current_thread());
}

bool flushStage()   // gWriteLock
{
    const uint32_t blocks = (gStageUsed + kBlock - 1) / kBlock;
    if (!blocks) return true;
    if (gNextBlock + blocks > gRegion) return false;
    memset(gStage + gStageUsed, 0, blocks * kBlock - gStageUsed);
    if (!native_ufs_export_write(gNextBlock, blocks, gStage)) return false;
    gNextBlock += blocks;
    gStageUsed = 0;
    return true;
}

void finishReport()   // gWriteLock
{
    if (!gReportOpen) return;
    gReportOpen = false;
    Entry &e = gHead->entry[kShots + gHead->reports];
    if (flushStage() && gWritten) {
        e.bytes = gWritten;
        e.last = seconds();
        ++gHead->reports;
    }
    writeHead();
}

int labOpen(dev_t dev, int, int, struct proc *)
{
    if (minor(dev) != 1) return 0;
    IOLockLock(gWriteLock);
    finishReport();   // of a tool that was killed while something it started still holds the device
    const int error = gHead->reports >= kReports || gNextBlock >= gRegion ? ENOSPC : 0;
    if (!error) {
        gReportOpen = true;
        gReportBad = false;
        gStageUsed = gWritten = 0;
        gHead->entry[kShots + gHead->reports] = {seconds(), 0, gNextBlock, 0, 0, 0, {}};
    }
    IOLockUnlock(gWriteLock);
    return error;
}

int labClose(dev_t dev, int, int, struct proc *)
{
    if (minor(dev) != 1) return 0;
    IOLockLock(gWriteLock);
    finishReport();
    IOLockUnlock(gWriteLock);
    return 0;
}

int labWrite(dev_t dev, struct uio *uio, int)
{
    if (minor(dev) != 1) return ENODEV;
    int error = 0;
    IOLockLock(gWriteLock);
    while (!error && uio_resid(uio) > 0) {
        if (!gReportOpen || gReportBad) {
            error = EIO;
            break;
        }
        const uint32_t room = kStage - gStageUsed, n = uio_resid(uio) < user_ssize_t(room) ? uint32_t(uio_resid(uio)) : room;
        error = uiomove(reinterpret_cast<const char *>(gStage + gStageUsed), int(n), uio);
        if (error) break;
        Entry &e = gHead->entry[kShots + gHead->reports];
        for (uint32_t i = 0; !gWritten && i < n && i + 1 < sizeof e.name && gStage[i] != '\n'; ++i) e.name[i] = char(gStage[i]);
        gStageUsed += n;
        gWritten += n;
        if (gStageUsed == kStage && !flushStage()) {
            gReportBad = true;
            error = ENOSPC;
        }
    }
    IOLockUnlock(gWriteLock);
    return error;
}

int labRead(dev_t dev, struct uio *uio, int)
{
    if (minor(dev) != 0) return ENODEV;
    int error = 0;
    IOLockLock(gLock);
    while (gTextAt == gTextLength && !error) {
        if (!gModeSent) {
            gModeSent = true;
            gTextLength = uint32_t(snprintf(gText, sizeof gText, "mode %u\n", gApps ? gLab : 0));
            gTextAt = 0;
        } else if (gServed != gAsked) {
            gServed = gAsked;
            gTextLength = uint32_t(snprintf(gText, sizeof gText, "collect %u\n", seconds()));
            gTextAt = 0;
        } else if (IOLockSleep(gLock, &gAsked, THREAD_ABORTSAFE) != THREAD_AWAKENED) {
            error = EINTR;
        }
    }
    if (!error) {
        const uint32_t left = gTextLength - gTextAt, n = uio_resid(uio) < user_ssize_t(left) ? uint32_t(uio_resid(uio)) : left;
        error = uiomove(gText + gTextAt, int(n), uio);
        if (!error) gTextAt += n;
    }
    IOLockUnlock(gLock);
    return error;
}

const struct cdevsw kDevice = {
    .d_open = labOpen, .d_close = labClose, .d_read = labRead, .d_write = labWrite, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
    .d_reset = eno_reset, .d_ttys = nullptr, .d_select = eno_select, .d_mmap = eno_mmap, .d_strategy = eno_strat,
    .d_reserved_1 = nullptr, .d_reserved_2 = nullptr, .d_type = 0};

// debug.baldur_ufs: the storage driver's counters (ShengUfs, native_ufs_stats_text) and how often the pieces of the pinned file cut a request.
int storageSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    constexpr size_t kText = 1200;
    char *text = static_cast<char *>(IOMallocZeroData(kText));
    if (!text) return ENOMEM;
    if (&native_ufs_stats_text) native_ufs_stats_text(text, kText - 100);
    const size_t used = strnlen(text, kText - 100);
    if (&native_ufs_pinned_text) native_ufs_pinned_text(text + used, kText - used);
    const int error = SYSCTL_OUT(request, text, strnlen(text, kText - 1) + 1);
    IOFreeData(text, kText);
    return error;
}
struct sysctl_oid gStorageOid, gFilmOid, gNextOid;

// ---- the film -----------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kFilmStep = 32, kFilmMost = 96 * 60, kFilmBytes = 96u << 20;
struct FilmPicture {
    uint32_t us, width, height, number;     // us: since the film's start
    uint16_t pixel[kFilmMost];              // rows of width, RGB565, as macOS drew them
};
constexpr uint32_t kFilmPictures = kFilmBytes / sizeof(FilmPicture);
FilmPicture *gFilm;
uint32_t gFilmed, gFilmOn;
uint64_t gFilmStart;

bool keepFilm()                             // gWriteLock
{
    const uint32_t count = gFilmed < kFilmPictures ? gFilmed : kFilmPictures, bytes = count * uint32_t(sizeof(FilmPicture)), blocks = (bytes + kBlock - 1) / kBlock;
    if (!count || gReportOpen || gHead->reports >= kReports || gNextBlock + blocks > gRegion) return false;
    for (uint32_t at = 0; at < blocks; at += 256)
        if (!native_ufs_export_write(gNextBlock + at, blocks - at < 256 ? blocks - at : 256, reinterpret_cast<const uint8_t *>(gFilm) + uint64_t(at) * kBlock)) return false;
    Entry &e = gHead->entry[kShots + gHead->reports];
    e = {seconds() - seconds(gFilmStart), seconds(), gNextBlock, bytes, 0, 0, {}};
    strlcpy(e.name, "film.bin", sizeof e.name);
    gNextBlock += blocks;
    ++gHead->reports;
    writeHead();
    return true;
}

int filmSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int value = int(__atomic_load_n(&gFilmed, __ATOMIC_RELAXED));       // read: how many pictures there are
    const int error = sysctl_io_number(request, value, sizeof value, &value, nullptr);
    if (error || !request->newptr) return error;
    if (value != 0 && value != 1) return EINVAL;
    __atomic_store_n(&gFilmOn, 0u, __ATOMIC_RELEASE);
    IOSleep(30);                                                        // a picture under way
    if (value) {
        if (!gFilm) gFilm = static_cast<FilmPicture *>(IOMallocAligned(kFilmBytes, kBlock));
        if (!gFilm) return ENOMEM;
        gFilmed = 0;
        gFilmStart = mach_absolute_time();
        __atomic_store_n(&gFilmOn, 1u, __ATOMIC_RELEASE);
        return 0;
    }
    if (!gFilm || !gRegion) return ENOENT;
    IOLockLock(gWriteLock);
    const bool kept = keepFilm();
    IOLockUnlock(gWriteLock);
    IOLog("BALDUR Lab: a film of %u pictures, %s\n", gFilmed, kept ? "kept" : "NOT kept");
    return kept ? 0 : EIO;
}

void storageCounters()
{
    gFilmOid.oid_parent = &sysctl__debug_children;
    gFilmOid.oid_number = OID_AUTO;
    gFilmOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gFilmOid.oid_name = "baldur_film";
    gFilmOid.oid_handler = filmSysctl;
    gFilmOid.oid_fmt = "I";
    gFilmOid.oid_descr = "record the panel's pictures, small";
    gFilmOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gFilmOid);

    gNextOid.oid_parent = &sysctl__debug_children;
    gNextOid.oid_number = OID_AUTO;
    gNextOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gNextOid.oid_name = "baldur_next_android";
    gNextOid.oid_handler = nextSysctl;
    gNextOid.oid_fmt = "I";
    gNextOid.oid_descr = "the next restart brings Android";
    gNextOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gNextOid);

    gStorageOid.oid_parent = &sysctl__debug_children;
    gStorageOid.oid_number = OID_AUTO;
    gStorageOid.oid_kind = CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gStorageOid.oid_name = "baldur_ufs";
    gStorageOid.oid_handler = storageSysctl;
    gStorageOid.oid_fmt = "A";
    gStorageOid.oid_descr = "the storage driver's counters";
    gStorageOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gStorageOid);
}

void startThread(void *, wait_result_t)
{
    askForAndroid();
    if (!waitForRegion()) {
        IOLog("BALDUR Lab: no export region (%u blocks)\n", gRegion);
        gRegion = 0;
    }
    thread_t thread = nullptr;
    if (gRegion) {
        IOLockLock(gWriteLock);
        writeHead();
        IOLockUnlock(gWriteLock);
        if (gShotEvery && kernel_thread_start(shotThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
        const int major = cdevsw_add(-1, &kDevice);
        if (major >= 0) {
            gNodes[0] = devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0600, "baldurlab");
            gNodes[1] = devfs_make_node(makedev(major, 1), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0600, "baldurlab.report");
        }
        IOLog("BALDUR Lab: pictures every %u s, restart after %u s, device %s\n", gShotEvery, gLab, gNodes[0] && gNodes[1] ? "ready" : "failed");
    }
    storageCounters();
    timeThread(nullptr, 0);
}

}  // namespace

// On the display's thread, right after the picture has gone to the panel: what is read here is in the processor's cache or on its way there.
// Not so when the GPU turned it (stale): every place is read from memory then.
void baldur_lab_film(const void *picture, uint64_t stride, uint32_t width, uint32_t height, bool stale)
{
    if (!__atomic_load_n(&gFilmOn, __ATOMIC_ACQUIRE)) return;
    const uint32_t number = gFilmed, w = width / kFilmStep, h = height / kFilmStep;
    if (number >= kFilmPictures || !w || !h || w * h > kFilmMost) return;
    FilmPicture &f = gFilm[number];
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - gFilmStart, &ns);
    f.us = uint32_t(ns / 1000), f.width = w, f.height = h, f.number = number;
    uint16_t *out = f.pixel;
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t *row = reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(picture) + (uint64_t(y) * kFilmStep + kFilmStep / 2) * stride);
        for (uint32_t x = 0; x < w; ++x) {
            if (stale) flush_dcache64(reinterpret_cast<uint64_t>(row + x * kFilmStep + kFilmStep / 2), 4, 0);
            const uint32_t p = row[x * kFilmStep + kFilmStep / 2];
            *out++ = uint16_t(((p >> 8) & 0xf800u) | ((p >> 5) & 0x7e0u) | ((p >> 3) & 0x1fu));
        }
    }
    __atomic_store_n(&gFilmed, number + 1, __ATOMIC_RELEASE);
}

void baldur_lab_start(void)
{
    (void)PE_parse_boot_argn("baldur-lab", &gLab, sizeof gLab);
    (void)PE_parse_boot_argn("baldur-lab-collect", &gCollect, sizeof gCollect);     // seconds before that restart in which the reports are made
    (void)PE_parse_boot_argn("baldur-lab-apps", &gApps, sizeof gApps);
    if (!gLab) gShotEvery = 0;          // an everyday start takes no pictures unless the word asks for them
    (void)PE_parse_boot_argn("baldur-shots", &gShotEvery, sizeof gShotEvery);
    (void)PE_parse_boot_argn("baldur-shots-until", &gShotsUntil, sizeof gShotsUntil);
    if (gLab && gLab < 120) gLab = 120;
    char next[16] = "";
    (void)PE_parse_boot_arg_str("baldur-next", next, sizeof next);
    gAndroidNext = baldur_next::wanted(gLab, next);
    gNextLock = IOLockAlloc();
    gLock = IOLockAlloc();
    gWriteLock = IOLockAlloc();
    gHead = static_cast<Head *>(IOMallocAligned(kHeadBlocks * kBlock, kBlock));
    gStage = static_cast<uint8_t *>(IOMallocAligned(kStage, kBlock));
    if (!gNextLock || !gLock || !gWriteLock || !gHead || !gStage) return;
    memset(gHead, 0, kHeadBlocks * kBlock);
    memcpy(gHead->magic, "BDLAB001", 8);
    gHead->boot = mach_absolute_time();
    gHead->base = seconds(0);
    gHead->lab = gLab;
    gHead->turn = 90;
    (void)PE_parse_boot_argn("baldur-rotate", &gHead->turn, sizeof gHead->turn);
    (void)PE_parse_boot_arg_str("build-tag", gHead->tag, sizeof gHead->tag);
    thread_t thread = nullptr;
    if (kernel_thread_start(startThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
