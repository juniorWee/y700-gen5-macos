// SPDX-License-Identifier: BSD-2-Clause-Patent
// Starting the audio DSP of the SM8850P: the votes it needs before it can vote for itself, the "load state" message to the always-on
// processor, and TrustZone's peripheral authentication service (PAS), which checks Lenovo's signature and releases the DSP.
//
// From iceland's IcelandAdspProbe.cpp (OnePlus Pad 3 Pro, same SoC, macOS): the order, the PAS calls, the write-combined placement with
// 64-bit stores and the unmapping before authentication. From UniXNU-wuji's WujiAudioPas.c (sister tablet): the bus vote (LP0 alone:
// "no LP0 vote, no ready in 5 s"), the rail level (384, what Android's device tree asks for) and the wait-queue answers of the secure
// world. Constants of this tablet: BaldurAudioBoard.h.
//
// Shared with other drivers: the RPMh block (one command slot each: USB 0, this 1, Wi-Fi 2; the interrupt enable register all slots share
// is not written here), the always-on processor's mailbox (nobody else uses it now), the secure monitor (the GPU driver calls it while it
// starts, long before BaldurDrivers.cpp starts this driver; "busy" is waited out).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <string.h>
#include "BaldurAudio.h"
#include "BaldurAudioBoard.h"
#include "BaldurAudioMicHw.h"
#include "BaldurAudioFirmware.h"
extern "C" {
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
}

namespace {

#ifdef BALDUR_AUDIO_HOST
void barrier();                                                     // tests/pas_host.cpp: its models see every write
#else
inline void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
#endif

uint64_t milliseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}

// ---- the secure monitor -------------------------------------------------------------------------------------------------------------

constexpr uint32_t kPil = 0x02, kInitImage = 0x01, kMemSetup = 0x02, kAuthAndReset = 0x05, kShutdown = 0x06, kIsSupported = 0x07;
constexpr uint32_t kWaitQueue = 0x24, kResume = 0x02, kGetContext = 0x03;
constexpr uint64_t kInterrupted = 1, kSleeping = 2;

struct Scm {uint64_t x0, x1, x2;};

// SMC64, "yielding", owner 2 (silicon vendor).
constexpr uint64_t function(uint32_t service, uint32_t command) {return 1ull << 30 | 2ull << 24 | service << 8 | command;}

#ifdef BALDUR_AUDIO_HOST
Scm smcOnce(uint64_t call, uint64_t info, uint64_t a, uint64_t b, uint64_t c);          // tests/pas_host.cpp
#else
Scm smcOnce(uint64_t call, uint64_t info, uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t first = call, session = 0;
    for (unsigned resumes = 0;; ++resumes) {
        register uint64_t x0 __asm__("x0") = first, x1 __asm__("x1") = info, x2 __asm__("x2") = a, x3 __asm__("x3") = b,
                          x4 __asm__("x4") = c, x5 __asm__("x5") = 0, x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
        __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                         :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
        if (x0 != kInterrupted || resumes == 100000) return {x0, x1, x2};
        first = kInterrupted;                                       // an interrupt came in: carry on with that session
        session = x6;
    }
}
#endif

IOLock *gScmLock;

bool busy(const Scm &r) {return static_cast<int32_t>(r.x0) == -12;}
bool good(const Scm &r) {return !r.x0 && !r.x1;}

// One call. "Busy" (another processor's call is running) is tried again for 0.6 s; a call the secure world puts to sleep is resumed when
// it says so, 5 s at most each time.
Scm scm(uint32_t command, uint64_t info, uint64_t a, uint64_t b = 0, uint64_t c = 0)
{
    IOLockLock(gScmLock);
    Scm r = {};
    for (unsigned attempt = 0; attempt < 20; ++attempt) {
        r = smcOnce(function(kPil, command), info, a, b, c);
        for (unsigned turn = 0; r.x0 == kSleeping && turn < 16; ++turn) {
            const uint64_t sleeper = r.x2;
            for (unsigned ms = 0; ms < 5000; ++ms) {
                const Scm w = smcOnce(function(kWaitQueue, kGetContext), 0, 0, 0, 0);
                if (!w.x0 && w.x2 == 1) break;
                IOSleep(1);
            }
            r = smcOnce(function(kWaitQueue, kResume), 1, sleeper, 0, 0);
        }
        if (!busy(r)) break;
        IOSleep(30);
    }
    IOLockUnlock(gScmLock);
    native_adsp_stats[13] = static_cast<int32_t>(r.x0);
    return r;
}

// ---- votes ---------------------------------------------------------------------------------------------------------------------------

class Votes {
    IOMemoryMap *map_ = nullptr;
    volatile uint32_t *rsc_ = nullptr, *tcs_ = nullptr;
    uint8_t *database_ = nullptr;
    QcomRscLayout layout_ = {};
    uint32_t slot(uint32_t offset) const {return tcs_[(layout_.tcs_stride * BA_RSC_SLOT + offset) / 4];}

    bool send(const char *name, uint32_t address, uint32_t value)
    {
        const uint32_t bit = 1u << BA_RSC_SLOT;
        for (unsigned i = 0; !(slot(layout_.status) & 1u); ++i) {   // 1: idle. Whoever works on it gets 10 ms, then it stays theirs
            if (i == 200) {
                BA_LOG("vote %s: command slot %u is in use, not sent", name, BA_RSC_SLOT);
                return false;
            }
            IODelay(50);
        }
        QcomRpmhWrite w[16];
        unsigned n = qcom_rpmh_active_request(&layout_, BA_RSC_SLOT, &address, &value, 1, w, 16);
        if (!n) return false;
        for (unsigned i = 0; i < n; ++i) {tcs_[w[i].offset / 4] = w[i].value; barrier();}
        IODelay(5);
        bool done = false;
        uint32_t command = 0, state = 0;
        for (unsigned i = 0; i < 5000 && !done; ++i) {              // 100 ms
            command = slot(layout_.cmd_data + 4);                   // bit 8 issued, bit 16 answered
            state = slot(layout_.status);
            done = (tcs_[layout_.irq_status / 4] & bit) || ((command & 0x10100u) == 0x10100u && (state & 1u));
            if (!done) IODelay(20);
        }
        if (!done && (state & 1u)) done = true;                     // no trace of the answer, but the slot has finished
        if (!done) {
            BA_LOG("vote %s %#x=%#x: no answer in 100 ms (slot %#x, command %#x)", name, address, value, state, command);
            return false;                                           // left as it is: the slot still belongs to that request
        }
        n = qcom_rpmh_finish(&layout_, BA_RSC_SLOT, w, 16);
        for (unsigned i = 0; i < n; ++i) {tcs_[w[i].offset / 4] = w[i].value; barrier();}
        tcs_[(layout_.tcs_stride * BA_RSC_SLOT + layout_.wait_for_cmpl) / 4] = 0;
        barrier();
        return true;
    }

public:
    ~Votes()
    {
        if (database_) IOFreeData(database_, BA_CMDDB_BYTES);
        if (map_) map_->release();
    }

    bool open()
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(BA_CMDDB_PA, BA_CMDDB_BYTES);
        IOMemoryMap *db = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (!db) return false;
        const volatile uint32_t *from = reinterpret_cast<const volatile uint32_t *>(db->getVirtualAddress());
        const bool real = from[1] == QCOM_CMD_DB_MAGIC;
        database_ = real ? static_cast<uint8_t *>(IOMallocData(BA_CMDDB_BYTES)) : nullptr;
        for (uint32_t at = 0; database_ && at < BA_CMDDB_BYTES; at += 4) {
            const uint32_t word = from[at / 4];
            memcpy(database_ + at, &word, 4);
        }
        db->release();
        if (!database_) {
            BA_LOG("command database not usable (magic %s)", real ? "ok" : "wrong");
            return false;
        }
        memory = IODeviceMemory::withRange(BA_RSC_PA, 0x10000);
        map_ = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (!map_) return false;
        rsc_ = reinterpret_cast<volatile uint32_t *>(map_->getVirtualAddress());
        tcs_ = rsc_ + BA_RSC_TCS / 4;
        const uint32_t id = rsc_[0], major = id >> 16 & 0xff;
        if (id == 0xffffffffu || major < 2 || major > 5) {
            BA_LOG("resource controller id %#x is not one this code knows", id);
            return false;
        }
        layout_ = qcom_rsc_layout(id);
        return true;
    }

    // A rail (or the crystal) to the first level at or above level.
    bool rail(const char *name, uint32_t level)
    {
        QcomRpmhResource r = {};
        uint32_t index = 0;
        if (qcom_cmd_db_find(database_, BA_CMDDB_BYTES, name, &r) || qcom_rpmh_level_index(&r, level, &index)) {
            BA_LOG("vote %s: not in the command database", name);
            return false;
        }
        const bool ok = send(name, r.address, index);
        BA_LOG("vote %s %#x index %u (level %u of %u) %s", name, r.address, index, r.levels[index], r.level_count, ok ? "ok" : "FAILED");
        return ok;
    }

    // The DSP's own way to memory. 0 takes it back.
    bool bus(uint32_t peak)
    {
        QcomRpmhResource r = {};
        if (qcom_cmd_db_find(database_, BA_CMDDB_BYTES, "LP0", &r)) {
            BA_LOG("vote LP0: not in the command database");
            return false;
        }
        const uint32_t value = 1u << 30 | (peak ? 1u << 29 : 0u) | peak;    // commit, valid, average 0, peak
        const bool ok = send("LP0", r.address, value);
        BA_LOG("vote LP0 %#x=%#x %s", r.address, value, ok ? "ok" : "FAILED");
        return ok;
    }

    // A regulator (the microphones' codec): its voltage in millivolts (0: as it is), then on. The mode stays what others asked for.
    int supply(const char *name, uint32_t millivolts, bool dry)
    {
        QcomRpmhResource r = {};
        if (qcom_cmd_db_find(database_, BA_CMDDB_BYTES, name, &r)) {
            BA_LOG("vote %s: not in the command database", name);
            return -2;
        }
        if (dry) return 0;
        const bool ok = (!millivolts || send(name, r.address, millivolts)) && send(name, r.address + 4, 1);
        BA_LOG("vote %s %#x %u mV, on: %s", name, r.address, millivolts, ok ? "ok" : "FAILED");
        return ok ? 0 : -5;
    }
};

// ---- the always-on processor's mailbox -----------------------------------------------------------------------------------------------

struct Mailbox {
    QcomQmp queue;
    volatile uint32_t *ram, *doorbell;

    static void kick(void *context)
    {
        barrier();
        static_cast<Mailbox *>(context)->doorbell[0x0c / 4] = BA_IPCC_AOP << 16 | BA_SIGNAL_GLINK;
        barrier();
    }

    int step(int until, unsigned ms)
    {
        int state = qcom_qmp_step(&queue);
        for (; state != until && state >= 0 && ms; --ms) {
            IOSleep(1);
            state = qcom_qmp_step(&queue);
        }
        return state;
    }

    bool loadState(bool on)
    {
        if (queue.state != QcomQmpOpen) return false;
        int state = qcom_qmp_send(&queue, on ? "{class: image, res: load_state, name: adsp, val: on}" :
                                               "{class: image, res: load_state, name: adsp, val: off}");
        if (state == QcomQmpSending) state = step(QcomQmpOpen, 1000);
        if (state != QcomQmpOpen) qcom_qmp_abandon(&queue);
        BA_LOG("load state %s: %s (%d)", on ? "on" : "off", state == QcomQmpOpen ? "taken" : "NOT TAKEN", state);
        return state == QcomQmpOpen;
    }

    bool open(volatile uint32_t *ipcc)
    {
        doorbell = ipcc;
        ram = baldur_audio_map(BA_QMP_PA, BA_QMP_BYTES);
        if (!ram) return false;
        qcom_qmp_init(&queue, ram, BA_QMP_BYTES, kick, this);
        const int state = step(QcomQmpOpen, 3000);
        BA_LOG("always-on processor's mailbox %s (%d)", state == QcomQmpOpen ? "open" : "NOT OPEN", state);
        return state == QcomQmpOpen;
    }
};

// ---- images --------------------------------------------------------------------------------------------------------------------------

struct Image {
    const char *name;
    uint32_t pas;
    uint64_t base, size;
    BaldurAudioImage *file;
    IOBufferMemoryDescriptor *metadata;
    QcomMdtImage headers;
};

struct Load {                                       // big (the volume and two header tables): never on the stack
    BaldurAudioFw *volume;
    Image tree, main;
    Mailbox mailbox;
};

int openImage(Load *l, Image *m, const char *name, uint32_t pas, uint64_t base, uint64_t size)
{
    m->name = name; m->pas = pas; m->base = base; m->size = size;
    uint64_t bytes = 0;
    int rc = baldur_audio_fw_image(l->volume, name, &m->file, &bytes);
    if (!rc) {
        rc = qcom_mdt_parse(&m->headers, bytes, baldur_audio_fw_read, m->file);
        if (rc) rc -= 100;
    }
    uint64_t offset = 0;
    for (unsigned i = 0; !rc && i < m->headers.count; ++i)
        if (m->headers.segment[i].load && qcom_mdt_place(&m->headers, i, base, size, &offset)) rc = -200;
    BA_LOG("firmware %s: rc=%d %llu bytes, %u segments, needs %#llx of %#llx", name, rc, bytes, rc ? 0 : m->headers.count,
           rc ? 0 : qcom_mdt_span(&m->headers), size);
    return rc;
}

void closeImage(Image *m)
{
    if (m->file) baldur_audio_fw_image_close(m->file);
    if (m->metadata) {m->metadata->complete(); m->metadata->release();}
    m->file = nullptr; m->metadata = nullptr;
}

int openFirmware(Load *l, unsigned slot)
{
    unsigned used = 0;
    const int rc = baldur_audio_fw_open(slot, &l->volume, &used);
    BA_LOG("firmware partition modem_%c: rc=%d (boot loader's active slot %u, asked %u)", used == 1 ? 'a' : used == 2 ? 'b' : '?', rc,
           baldur_audio_fw_active_slot(), slot);
    if (rc) return rc;
    const int tree = openImage(l, &l->tree, "adsp_dtb", BA_PAS_ADSP_DTB, BA_ADSP_DTB_PA, BA_ADSP_DTB_BYTES);
    return tree ? tree : openImage(l, &l->main, "adsp", BA_PAS_ADSP, BA_ADSP_PA, BA_ADSP_BYTES);
}

void closeFirmware(Load *l)
{
    closeImage(&l->tree);
    closeImage(&l->main);
    baldur_audio_fw_close(l->volume);
    l->volume = nullptr;
}

void cleanToMemory(const void *start, size_t length)
{
#ifndef BALDUR_AUDIO_HOST
    uint64_t type = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(type));
    const uintptr_t line = static_cast<uintptr_t>(4) << (type >> 16 & 15);
    const uintptr_t end = reinterpret_cast<uintptr_t>(start) + length;
    for (uintptr_t at = reinterpret_cast<uintptr_t>(start) & ~(line - 1); at < end; at += line)
        __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
#else
    (void)start; (void)length;
#endif
    barrier();
}

// The signed headers go to the secure world, which then owns the check of everything that is placed after them.
int present(Image *m)
{
    const uint64_t bytes = qcom_mdt_metadata_size(&m->headers);
    if (!bytes || bytes > 0x100000) return -22;
    m->metadata = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous), bytes, 0xfffffffffffff000ull);
    if (!m->metadata) return -12;
    if (m->metadata->prepare() != kIOReturnSuccess) {
        m->metadata->release();
        m->metadata = nullptr;
        return -12;
    }
    uint8_t *to = static_cast<uint8_t *>(m->metadata->getBytesNoCopy());
    if (qcom_mdt_metadata(&m->headers, baldur_audio_fw_read, m->file, to, bytes)) return -5;
    cleanToMemory(to, bytes);
    const uint64_t physical = m->metadata->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!physical) return -14;
    Scm r = scm(kInitImage, 2 | 2u << 6, m->pas, physical);         // two arguments, the second a buffer
    BA_LOG("%s: secure world takes the headers (%llu bytes at %#llx): %lld/%#llx", m->name, bytes, physical, static_cast<int64_t>(r.x0), r.x1);
    if (!good(r)) return -1;
    if (m->headers.relocatable) {
        r = scm(kMemSetup, 3, m->pas, m->base, qcom_mdt_span(&m->headers));
        BA_LOG("%s: memory %#llx + %#llx: %lld/%#llx", m->name, m->base, qcom_mdt_span(&m->headers), static_cast<int64_t>(r.x0), r.x1);
        if (!good(r)) return -2;
    }
    return 0;
}

// Aligned stores only: the hypervisor may map the region as device memory.
void store(volatile uint8_t *to, const uint8_t *from, uint64_t bytes)
{
    uint64_t at = 0;
    if (!(reinterpret_cast<uintptr_t>(to) & 7u))
        for (; at + 8 <= bytes; at += 8) {
            uint64_t word;
            memcpy(&word, from + at, 8);
            *reinterpret_cast<volatile uint64_t *>(to + at) = word;
        }
    for (; at < bytes; ++at) to[at] = from[at];
}
void clear(volatile uint8_t *to, uint64_t bytes)
{
    uint64_t at = 0;
    for (; at < bytes && (reinterpret_cast<uintptr_t>(to + at) & 7u); ++at) to[at] = 0;
    for (; at + 8 <= bytes; at += 8) *reinterpret_cast<volatile uint64_t *>(to + at) = 0;
    for (; at < bytes; ++at) to[at] = 0;
}

int place(Image *m)
{
    constexpr uint64_t kPiece = 256 * 1024;
    const uint64_t began = milliseconds();
    IODeviceMemory *memory = IODeviceMemory::withRange(m->base, m->size);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    if (memory) memory->release();
    uint8_t *piece = map ? static_cast<uint8_t *>(IOMallocData(kPiece)) : nullptr;
    int rc = piece ? 0 : -12;
    uint64_t total = 0;
    volatile uint8_t *region = map ? reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress()) : nullptr;
    for (unsigned i = 0; !rc && i < m->headers.count; ++i) {
        const QcomMdtSegment &s = m->headers.segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (qcom_mdt_place(&m->headers, i, m->base, m->size, &at) || s.file_size > s.memory_size) {rc = -7; break;}
        for (uint64_t done = 0; done < s.file_size;) {
            const uint64_t n = s.file_size - done < kPiece ? s.file_size - done : kPiece;
            if (baldur_audio_fw_read(m->file, s.file_offset + done, piece, n)) {rc = -5; break;}
            store(region + at + done, piece, n);
            done += n;
        }
        if (!rc) clear(region + at + s.file_size, s.memory_size - s.file_size);
        total += s.file_size;
    }
    barrier();
    if (piece) IOFreeData(piece, kPiece);
    if (map) {map->unmap(); map->release();}        // gone before the secure world locks the region: no stray access may hit it after
    BA_LOG("%s: %llu bytes placed at %#llx in %llu ms, rc=%d", m->name, total, m->base, milliseconds() - began, rc);
    return rc;
}

int release(Image *m)
{
    const uint64_t began = milliseconds();
    const Scm r = scm(kAuthAndReset, 1, m->pas);
    BA_LOG("%s: signature check and start: %lld/%#llx in %llu ms", m->name, static_cast<int64_t>(r.x0), r.x1, milliseconds() - began);
    return good(r) ? 0 : -3;
}

void shutDown(const Image *m)
{
    const Scm r = scm(kShutdown, 1, m->pas);
    BA_LOG("%s: shut down again: %lld/%#llx", m->name, static_cast<int64_t>(r.x0), r.x1);
}

int run(Load *l, unsigned stop)
{
    const Image *const both[2] = {&l->main, &l->tree};
    for (const Image *m : both) {
        const Scm r = scm(kIsSupported, 1, m->pas);  // told, not decided on: the real calls below refuse what they do not know
        BA_LOG("%s: does the secure world know image %u: %lld/%#llx (0/1 is yes)", m->name, m->pas, static_cast<int64_t>(r.x0), r.x1);
    }
    Votes votes;
    if (!votes.open()) return -19;
    // Android's order: the bus, the message to the always-on processor, the rails. The rails are never voted back: nothing here knows
    // who else on this processor relied on them.
    int rc = votes.bus(0x3fff) ? 0 : -16;
    if (!rc && !l->mailbox.loadState(true)) rc = -17;
    if (!rc && (!votes.rail("lcx.lvl", BA_RAIL_LEVEL) || !votes.rail("lmx.lvl", BA_RAIL_LEVEL))) rc = -18;
    if (!rc) (void)votes.rail("xo.lvl", 0xffff);
    const bool voted = !rc;
    if (voted && stop == 1) rc = 1;

    bool tree = false;
    if (!rc) rc = present(&l->tree);
    if (!rc) rc = place(&l->tree);
    if (!rc) {
        rc = release(&l->tree);
        tree = !rc;
    }
    if (!rc && stop == 2) rc = 1;
    if (!rc) rc = present(&l->main);
    if (!rc) rc = place(&l->main);
    if (!rc) rc = release(&l->main);
    if (!rc) return 0;                              // from here on the DSP is never stopped: on this tablet that takes the SoC down

    if (tree) shutDown(&l->tree);
    (void)l->mailbox.loadState(false);
    (void)votes.bus(0);
    return rc;
}

Load *newLoad()
{
    Load *l = static_cast<Load *>(IOMallocZero(sizeof(Load)));
    if (!gScmLock) gScmLock = IOLockAlloc();
    if (l && gScmLock) return l;
    if (l) IOFree(l, sizeof(Load));
    return nullptr;
}

}  // namespace

extern "C" int baldur_audio_dsp_look(unsigned slot)
{
    Load *l = newLoad();
    if (!l) return -12;
    const int rc = openFirmware(l, slot);
    closeFirmware(l);
    IOFree(l, sizeof(Load));
    return rc;
}

extern "C" int baldur_audio_dsp_start(unsigned stop, unsigned slot, volatile uint32_t *ipcc)
{
    Load *l = newLoad();
    if (!l) return -12;
    int rc = openFirmware(l, slot);                 // nothing is asked of anybody before the files are known to be there and whole
    if (!rc && !l->mailbox.open(ipcc)) rc = -15;
    if (!rc) rc = run(l, stop);
    closeFirmware(l);
    IOFree(l, sizeof(Load));
    return rc;
}

// For the microphones' thread, long after the DSP's start has finished with the command slot.
extern "C" int baldur_audio_rail(const char *name, uint32_t millivolts, bool dry)
{
    Votes votes;
    return votes.open() ? votes.supply(name, millivolts, dry) : -12;
}
