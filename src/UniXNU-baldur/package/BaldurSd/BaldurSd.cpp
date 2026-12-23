// SPDX-License-Identifier: BSD-2-Clause-Patent
// The microSD slot of the TB323FU: boot arguments, memory, the two threads and what the disk (BaldurSdDisk.cpp) and the way to power-off call.
// The hardware is in BaldurSdPower.h, BaldurSdHost.h, BaldurSdSmmu.h, the card in BaldurSdCard.h, the order of things in BaldurSdWork.h.
//
// Boot arguments: baldur-sd=0 nothing (default), 1 power, identification and a few checksums, 2 a disk to read, 3 a disk to read and write.
// baldur-sd-mhz=25|37|50: High Speed clock (default 37, that is 37.5, as Android). baldur-sd-uhs=1: 1.8 V, up to 100 MHz; 2: up to 202 MHz with
// tuning. baldur-sd-dma=0: the processor moves the data. baldur-sd-idle=<s>: without a request for so long the card loses its power (default 60;
// 0 never).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/storage/IOStorage.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "BaldurSdDisk.h"
#include "BaldurSdWork.h"

extern "C" void baldur_sd_start(void);
extern "C" bool baldur_sd_shutdown(void);

inline void *operator new(size_t, void *place) noexcept {return place;}

// The video driver's; this one counts only in a kernel without it.
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t sm8750_rpmh_drv2_owner = 0;

namespace {

class Gate {
    IOLock *lock_ = nullptr;
    thread_t worker_ = nullptr;

public:
    bool make() {return (lock_ = IOLockAlloc()) != nullptr;}
    void lock() {IOLockLock(lock_);}
    void unlock() {IOLockUnlock(lock_);}
    void sleep(void *event, uint32_t ms)                // 0: until woken
    {
        if (!ms) {
            (void)IOLockSleep(lock_, event, THREAD_UNINT);
            return;
        }
        uint64_t deadline = 0;
        clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
        (void)IOLockSleepDeadline(lock_, event, *reinterpret_cast<AbsoluteTime *>(&deadline), THREAD_UNINT);
    }
    void wake(void *event) {IOLockWakeup(lock_, event, false);}
    void becomeWorker() {__atomic_store_n(&worker_, current_thread(), __ATOMIC_RELEASE);}
    bool isWorker() {return __atomic_load_n(&worker_, __ATOMIC_ACQUIRE) == current_thread();}
};

IOReturn result(Sd why)
{
    switch (why) {
    case Sd::Ok: return kIOReturnSuccess;
    case Sd::Gone: return kIOReturnNoMedia;
    default: return kIOReturnIOError;
    }
}

struct Owner {
    uint8_t *pool = nullptr;
    uint32_t poolBytes = kSdPoolBytes;

    bool copy(Job &job, uint64_t offset, uint8_t *at, uint32_t bytes)
    {
        IOMemoryDescriptor *memory = static_cast<IOMemoryDescriptor *>(job.memory);
        return (job.kind == Job::Write ? memory->readBytes(offset, at, bytes) : memory->writeBytes(offset, at, bytes)) == bytes;
    }
    void finish(Job &job, Sd why, uint64_t bytes)
    {
        IOMemoryDescriptor *memory = static_cast<IOMemoryDescriptor *>(job.memory);
        IOStorageCompletion completion;
        memcpy(static_cast<void *>(&completion), job.whom, sizeof completion);
        (void)memory->complete();
        memory->release();
        completion.action(completion.target, completion.parameter, result(why), bytes);
    }
    void tell(bool present) {baldur_sd_disk_tell(present);}
};
static_assert(sizeof(IOStorageCompletion) == sizeof(Job::whom));

struct Everything {
    Slot slot;
    Owner owner;
    Work<Gate, Owner> work{slot, owner};
};
alignas(Everything) uint8_t gPlace[sizeof(Everything)];         // built when the driver starts, so there is nothing to construct at boot
Everything *gAll;
uint32_t gLevel, gStarted, gRunning;

uint32_t argument(const char *name, uint32_t otherwise)
{
    uint32_t value = otherwise;
    return PE_parse_boot_argn(name, &value, sizeof value) ? value : otherwise;
}

// The memory the controller sees: the pool for data, a page for its list, three pages of translation. All of it is macOS's own.
bool memory(Pool *pool, Tables *tables)
{
    constexpr mach_vm_address_t mask = 0xfffffff000ull;         // 40 bits of physical address, whole pages
    IOBufferMemoryDescriptor *data = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut, kSdPoolBytes, mask);
    IOBufferMemoryDescriptor *small = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), 0x4000, 0xffffffc000ull);
    if (!data || !small) {
        OSSafeReleaseNULL(data);
        OSSafeReleaseNULL(small);
        return false;
    }
    pool->data = static_cast<uint8_t *>(data->getBytesNoCopy());
    pool->bytes = kSdPoolBytes;
    pool->dataAddress = kDmaBase;
    tables->words = static_cast<uint64_t *>(small->getBytesNoCopy());
    tables->pa = small->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!pool->data || !tables->words || !tables->pa || (tables->pa & 0x3fff)) return pool->data != nullptr;    // without translation, without DMA
    pool->list = reinterpret_cast<uint32_t *>(tables->words) + 0x3000 / 4;
    pool->listAddress = kDmaBase + kSdPoolBytes;
    tables->clear();
    bool ok = tables->page(kSdPoolBytes / 4096, tables->pa + 0x3000);
    for (uint32_t at = 0; at < kSdPoolBytes && ok; at += 4096) {
        ok = tables->page(at / 4096, data->getPhysicalSegment(at, nullptr, kIOMemoryMapperNone));
    }
    if (ok) tables->link();
    else pool->list = nullptr;
    return true;
}

void tellThread(void *, wait_result_t)
{
    gAll->work.tell();
    (void)thread_terminate(current_thread());
}

bool prepare()
{
    const uint32_t mhz = argument("baldur-sd-mhz", 37);
    Options options;
    options.wish.topRate = mhz >= 50 ? 3 : mhz >= 37 ? 2 : 1;
    options.wish.uhs = argument("baldur-sd-uhs", 0);
    options.dma = gLevel >= 2 && argument("baldur-sd-dma", 1);
    Pool pool;
    Tables tables;
    if (!memory(&pool, &tables)) {
        sd_log("no memory");
        return false;
    }
    gAll->owner.pool = pool.data;
    uint8_t *scratch = static_cast<uint8_t *>(IOMallocData(kDatabaseBytes));
    if (!scratch) return false;
    sd_log("next: clocks, rails, card switch (level %u, %s%s)", gLevel, options.wish.uhs ? "1.8 V allowed" : "3.3 V only",
           options.dma ? "" : ", no DMA");
    sd_flush_log();
    const bool up = gAll->slot.start(options, pool, tables, scratch);
    IOFreeData(scratch, kDatabaseBytes);
    if (!up) return false;
    if (gLevel < 2) return true;
    sd_log("next: disk");
    sd_flush_log();
    if (!baldur_sd_disk_publish()) {
        sd_log("the disk cannot be registered");
        return false;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(tellThread, nullptr, &thread) != KERN_SUCCESS) return false;
    thread_deallocate(thread);
    sd_log("an empty drive is there, waiting for a card");
    return true;
}

void slotThread(void *, wait_result_t)
{
    gAll = new (gPlace) Everything;
    if (gAll->work.prepare(gLevel, argument("baldur-sd-idle", 60)) && prepare()) {
        __atomic_store_n(&gRunning, 1, __ATOMIC_RELEASE);
        gAll->work.run();
    } else {
        sd_log("the slot stays off");
    }
    (void)thread_terminate(current_thread());
}

}  // namespace

extern "C" void baldur_sd_start(void)
{
    gLevel = argument("baldur-sd", 0);
    if (!gLevel || __atomic_exchange_n(&gStarted, 1, __ATOMIC_ACQ_REL)) return;
    if (gLevel > 3) gLevel = 1;                         // not a level: the harmless one
    thread_t thread = nullptr;
    if (kernel_thread_start(slotThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}

// Last thing before restart and power-off, after the file systems are done: what is queued is written, the card finishes, its power goes off.
// Returns after 6 s at most; false: it did not finish. Without the driver it returns at once.
extern "C" bool baldur_sd_shutdown(void)
{
    if (!__atomic_load_n(&gRunning, __ATOMIC_ACQUIRE)) return true;
    const bool done = gAll->work.close(6000);
    sd_log("slot %s", done ? "off" : "NOT OFF in time");
    return done;
}

// ---- for the disk ---------------------------------------------------------------------------------------------------------------------

bool baldur_sd_medium(uint64_t *sectors, bool *readOnly, char name[8])
{
    Medium medium;
    const bool there = gAll->work.medium(&medium);
    *sectors = medium.sectors;
    *readOnly = medium.readOnly;
    if (name) memcpy(name, medium.name, sizeof medium.name);
    return there;
}

IOReturn baldur_sd_submit(bool write, uint64_t lba, uint64_t blocks, IOMemoryDescriptor *buffer, const IOStorageCompletion *completion)
{
    const IOReturn wired = buffer->prepare();
    if (wired != kIOReturnSuccess) return wired;
    buffer->retain();
    Job job;
    job.kind = write ? Job::Write : Job::Read;
    job.lba = lba;
    job.blocks = blocks;
    job.memory = buffer;
    memcpy(job.whom, static_cast<const void *>(completion), sizeof job.whom);
    if (gAll->work.submit(job) == Sd::Ok) return kIOReturnSuccess;
    (void)buffer->complete();
    buffer->release();
    return kIOReturnNoMedia;
}

IOReturn baldur_sd_flush(void) {return result(gAll->work.ask(Job::Flush));}
IOReturn baldur_sd_eject(void) {return result(gAll->work.ask(Job::Eject));}
