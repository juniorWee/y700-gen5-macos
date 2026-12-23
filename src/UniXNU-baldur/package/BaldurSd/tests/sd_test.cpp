// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests: the driver's own code against sd_model.h. Everything that is read is compared with a plain file.
#include "sd_model.h"

#include <condition_variable>
#include <mutex>
#include <thread>
#include <unistd.h>

#define CHECK(x) do {if (!(x)) die("%s:%d: %s", __FILE__, __LINE__, #x);} while (0)

static unsigned passed;

struct Rig {
    Machine m;
    Pool pool;
    Tables tables;
    std::vector<uint8_t> scratch = std::vector<uint8_t>(kDatabaseBytes);
    Slot slot;

    Rig()
    {
        machine = &m;
        m.boot();
        pool.data = m.base() + 0x100000;
        pool.bytes = 1 << 20;
        pool.dataAddress = kDmaBase;
        tables.words = reinterpret_cast<uint64_t *>(m.base());
        tables.pa = Machine::kDram;
        pool.list = reinterpret_cast<uint32_t *>(m.base() + 0x3000);
        pool.listAddress = kDmaBase + pool.bytes;
        tables.clear();
        bool ok = tables.page(256, tables.pa + 0x3000);
        for (uint32_t i = 0; i < 256; ++i) ok = ok && tables.page(i, m.address(pool.data + i * 4096));
        if (!ok) die("pages");
        tables.link();
    }
    bool start(unsigned uhs = 0, bool dma = true, unsigned rate = 2)
    {
        Options options;
        options.wish = {rate, uhs};
        options.dma = dma;
        return slot.start(options, pool, tables, scratch.data());
    }
};

struct File {                                           // what the card must hold
    FILE *file = tmpfile();
    explicit File(const std::vector<uint8_t> &from) {fwrite(from.data(), 1, from.size(), file);}
    ~File() {fclose(file);}
    void write(uint64_t lba, const uint8_t *from, uint64_t blocks)
    {
        fseeko(file, off_t(lba * 512), SEEK_SET);
        fwrite(from, 512, blocks, file);
    }
    std::vector<uint8_t> read(uint64_t lba, uint64_t blocks)
    {
        std::vector<uint8_t> out(blocks * 512);
        fseeko(file, off_t(lba * 512), SEEK_SET);
        if (fread(out.data(), 512, blocks, file) != blocks) die("file");
        return out;
    }
};

static void fill(std::vector<uint8_t> &data, std::mt19937_64 &random)
{
    for (size_t i = 0; i + 8 <= data.size(); i += 8) {
        const uint64_t v = random();
        memcpy(&data[i], &v, 8);
    }
}

static CardKind kind(const char *name)
{
    CardKind k;
    k.name = name;
    k.sectors = 16384;
    if (!strcmp(name, "old")) k.newer = k.blocks = k.highSpeed = k.uhs = k.sdr104 = false;
    if (!strcmp(name, "SDSC")) k.blocks = k.uhs = k.sdr104 = false;
    if (!strcmp(name, "SDHC")) k.uhs = k.sdr104 = false;
    if (!strcmp(name, "SDR50")) k.sdr104 = false;
    return k;
}

static void begin(const std::string &name)
{
    what = name;
    if (!sd_model_quiet) printf("== %s\n", name.c_str());
}
static void end() {++passed;}

// Random reads and writes straight through the slot; failed writes may have changed only their own blocks.
static void traffic(Rig &rig, SdCard &card, unsigned rounds, uint64_t seed)
{
    std::mt19937_64 random(seed);
    File file(card.disk);
    uint64_t failures = 0;
    for (uint32_t blocks : {1u, 8u, 2048u}) {           // up to the very end
        const uint64_t lba = card.kind.sectors - blocks;
        CHECK(rig.slot.transfer(false, lba, blocks, rig.pool.data) == Sd::Ok && !memcmp(rig.pool.data, file.read(lba, blocks).data(), blocks * 512));
    }
    for (unsigned i = 0; i < rounds; ++i) {
        const uint64_t lba = random() % card.kind.sectors;
        const uint32_t most = uint32_t(std::min<uint64_t>(card.kind.sectors - lba, random() % 8 ? 64 : 2048));
        const uint32_t blocks = random() % 6 ? uint32_t(random() % most + 1) : random() % 2 ? most : 1;
        if (random() % 2) {
            std::vector<uint8_t> data(blocks * 512);
            fill(data, random);
            memcpy(rig.pool.data, data.data(), data.size());
            const std::vector<uint8_t> before = file.read(lba, blocks);
            const Sd why = rig.slot.transfer(true, lba, blocks, rig.pool.data);
            if (why == Sd::Ok) {
                file.write(lba, data.data(), blocks);
            } else {
                ++failures;
                for (uint32_t b = 0; b < blocks; ++b) {
                    const uint8_t *now = &card.disk[(lba + b) * 512];
                    CHECK(!memcmp(now, &data[b * 512], 512) || !memcmp(now, &before[b * 512], 512));
                }
                file.write(lba, &card.disk[lba * 512], blocks);
                if (rig.slot.lame()) CHECK(rig.slot.wake() == Sd::Ok);
            }
        } else {
            memset(rig.pool.data, 0x33, blocks * 512);
            const Sd why = rig.slot.transfer(false, lba, blocks, rig.pool.data);
            if (why == Sd::Ok) CHECK(!memcmp(rig.pool.data, file.read(lba, blocks).data(), blocks * 512));
            else {
                ++failures;
                if (rig.slot.lame()) CHECK(rig.slot.wake() == Sd::Ok);
            }
        }
        CHECK(i % 50 || file.read(0, card.kind.sectors) == card.disk);
    }
    CHECK(file.read(0, card.kind.sectors) == card.disk);
    const Faults &f = rig.m.faults;
    if (!(f.readCrc | f.writeCrc | f.noAnswer | f.stuckBusy | f.cardError | f.silent)) CHECK(failures == 0);
    if (!sd_model_quiet) printf("  | %u rounds, %llu failed\n", rounds, static_cast<unsigned long long>(failures));
}

static void kinds()
{
    for (const char *name : {"old", "SDSC", "SDHC", "SDR50", "SDXC"})
        for (unsigned uhs = 0; uhs < 3; ++uhs)
            for (bool dma : {false, true}) {
                begin(std::string(name) + " uhs " + std::to_string(uhs) + (dma ? " DMA" : " PIO"));
                Rig rig;
                SdCard card(kind(name));
                std::mt19937_64 random(uhs + 7);
                fill(card.disk, random);
                rig.m.card = &card;
                CHECK(rig.start(uhs, dma));
                CHECK(rig.slot.present());
                CHECK(rig.slot.insert() == Sd::Ok);
                CHECK(rig.slot.card().sectors == card.kind.sectors);
                CHECK(rig.slot.usesDma() == dma);
                const bool low = card.kind.uhs && uhs;
                CHECK(card.low == low);
                const uint32_t hz = rig.m.cardHz;
                if (!strcmp(name, "old")) CHECK(hz == 25000000);
                else if (!low) CHECK(hz == 37500000 && card.mode == 1);
                else if (uhs == 2 && card.kind.sdr104) CHECK(hz == 202000000 && card.mode == 3);
                else CHECK(hz == 100000000 && card.mode == (card.kind.sdr104 ? 3 : 2));
                CHECK(!strcmp(rig.slot.card().product, "MODEL"));
                traffic(rig, card, 120, uhs * 2 + dma);
                CHECK(rig.slot.flush() == Sd::Ok);
                rig.slot.end();
                CHECK(!rig.m.powered() && !rig.m.signalRail.on);
                CHECK(rig.m.gcc[0x114004] >> 31 && rig.m.gcc[0x114014] >> 31);
                end();
            }
}

static void speeds()
{
    begin("50 MHz on request");
    {
        Rig rig;
        SdCard card(kind("SDHC"));
        rig.m.card = &card;
        CHECK(rig.start(0, true, 3) && rig.slot.insert() == Sd::Ok && rig.m.cardHz == 50000000);
        traffic(rig, card, 50, 3);
    }
    end();
    const struct {uint32_t good, uhs, rate, expected;} cases[] = {
        {40000000, 0, 3, 37500000}, {30000000, 0, 2, 25000000}, {120000000, 2, 2, 100000000}, {80000000, 1, 2, 75000000}, {60000000, 2, 2, 50000000}};
    for (const auto &c : cases) {
        begin("lines good up to " + std::to_string(c.good));
        Rig rig;
        CardKind k = kind("SDXC");
        k.goodHz = c.good;
        SdCard card(k);
        std::mt19937_64 random(1);
        fill(card.disk, random);
        rig.m.card = &card;
        CHECK(rig.start(c.uhs, true, c.rate) && rig.slot.insert() == Sd::Ok);
        CHECK(rig.m.cardHz == c.expected);
        traffic(rig, card, 40, 5);
        end();
    }
    begin("the card fails at 1.8 V");
    {
        Rig rig;
        CardKind k = kind("SDXC");
        k.switchFails = true;
        SdCard card(k);
        rig.m.card = &card;
        CHECK(rig.start(1) && rig.slot.insert() == Sd::Ok && !card.low && rig.m.cardHz == 37500000);
        traffic(rig, card, 40, 6);
    }
    end();
}

static void refusals()
{
    const struct {const char *name; std::function<void(CardKind &)> change; Sd expected;} cards[] = {
        {"locked with a password", [](CardKind &k) {k.locked = true;}, Sd::NotForUs},
        {"no SD card", [](CardKind &k) {k.mmc = true;}, Sd::NotForUs},
        {"write-protected", [](CardKind &k) {k.writeProtected = true;}, Sd::Ok}};
    for (const auto &c : cards) {
        begin(c.name);
        Rig rig;
        CardKind k = kind("SDHC");
        c.change(k);
        SdCard card(k);
        rig.m.card = &card;
        CHECK(rig.start() && rig.slot.insert() == c.expected);
        if (c.expected == Sd::Ok) CHECK(rig.slot.card().readOnly);
        else CHECK(!rig.m.powered());
        CHECK(card.writeCommands == 0);
        end();
    }
    const struct {const char *name; std::function<void(Machine &)> change; bool starts; Sd inserted; bool dma;} troubles[] = {
        {"clocks do not run", [](Machine &m) {m.clockDead = true;}, true, Sd::Power, false},
        {"clock source stuck", [](Machine &m) {m.sourceStuck = true;}, true, Sd::Power, false},
        {"power firmware silent", [](Machine &m) {m.firmwareSilent = true;}, true, Sd::Power, false},
        {"request slot busy", [](Machine &m) {m.slotTaken = true;}, true, Sd::Power, false},
        {"the camera keeps the request slot", [](Machine &) {sm8750_rpmh_drv2_owner = 0x43414d31;}, true, Sd::Power, false},
        {"the camera has the request slot for a while", [](Machine &m) {
            sm8750_rpmh_drv2_owner = 0x43414d31;
            m.later(400000, [] {sm8750_rpmh_drv2_owner = 0;});
        }, true, Sd::Ok, true},
        {"another controller", [](Machine &m) {m.controllerForeign = true;}, true, Sd::Power, false},
        {"no command database", [](Machine &m) {m.database[4] = 0;}, false, Sd::Ok, false},
        {"the controller does not ask for power", [](Machine &m) {m.noPowerQuestion = true;}, true, Sd::Ok, true},
        {"SMMU closed", [](Machine &m) {m.smmuRefuses = true;}, true, Sd::Ok, false},
        {"64-bit lists broken", [](Machine &m) {m.wide64Broken = true;}, true, Sd::Ok, true},
        {"32-bit controller", [](Machine &m) {m.abilities64 = false; m.wide64Broken = true; m.coreReset();}, true, Sd::Ok, true},
        {"no lists at all", [](Machine &m) {m.wide64Broken = m.wide32Broken = true;}, true, Sd::Ok, false}};
    for (const auto &t : troubles) {
        begin(t.name);
        Rig rig;
        SdCard card(kind("SDHC"));
        std::mt19937_64 random(1);
        fill(card.disk, random);
        rig.m.card = &card;
        t.change(rig.m);
        CHECK(rig.start() == t.starts);
        if (t.starts) {
            const uint64_t before = rig.m.now;
            CHECK(rig.slot.insert() == t.inserted);
            CHECK(rig.m.now - before < 20000000);
            if (t.inserted == Sd::Ok) {
                CHECK(rig.slot.usesDma() == t.dma);
                traffic(rig, card, 40, 9);
                rig.slot.end();
                CHECK(!rig.m.powered() && !rig.m.signalRail.on);
            }
        }
        CHECK(sm8750_rpmh_drv2_owner == (strstr(t.name, "camera keeps") ? 0x43414d31 : 0));
        sm8750_rpmh_drv2_owner = 0;
        end();
    }
}

static void errors()
{
    const struct {const char *name; Faults faults;} cases[] = {
        {"damaged reads", {.readCrc = 400}}, {"damaged writes", {.writeCrc = 400}}, {"lost answers", {.noAnswer = 60}},
        {"a card that stays busy", {.stuckBusy = 3000}}, {"errors the card reports", {.cardError = 1000}}, {"data that never comes", {.silent = 3000}},
        {"all of it", {1000, 1000, 200, 9000, 3000, 9000}}};
    for (const auto &c : cases)
        for (unsigned uhs = 0; uhs < 3; ++uhs)
            for (bool dma : {false, true}) {
                begin(std::string(c.name) + " uhs " + std::to_string(uhs) + (dma ? " DMA" : " PIO"));
                Rig rig;
                SdCard card(kind("SDXC"));
                std::mt19937_64 random(1);
                fill(card.disk, random);
                rig.m.card = &card;
                CHECK(rig.start(uhs, dma) && rig.slot.insert() == Sd::Ok);
                rig.m.faults = c.faults;
                // A card that has to be restarted meets the same faults on its way; that is the threads' business, not this test's.
                std::mt19937_64 order(uhs * 2 + dma + 100);
                File file(card.disk);
                unsigned reads = 0, writes = 0, failedReads = 0, failedWrites = 0;
                for (unsigned i = 0; i < 400; ++i) {
                    const uint64_t lba = order() % (card.kind.sectors - 256);
                    const uint32_t blocks = uint32_t(order() % 256 + 1);
                    const bool write = order() % 2;
                    std::vector<uint8_t> data(blocks * 512), before = file.read(lba, blocks);
                    if (write) {
                        fill(data, order);
                        memcpy(rig.pool.data, data.data(), data.size());
                    }
                    const unsigned ordered = card.writeCommands;
                    const uint64_t since = rig.m.now;
                    const Sd why = rig.slot.transfer(write, lba, blocks, rig.pool.data);
                    CHECK(rig.m.now - since < 60000000);
                    CHECK(card.writeCommands - ordered <= (write ? 1u : 0u));       // no second try of a write
                    ++(write ? writes : reads);
                    if (write && why == Sd::Ok) {
                        CHECK(!memcmp(&card.disk[lba * 512], data.data(), data.size()));
                        file.write(lba, data.data(), blocks);
                    } else if (write) {
                        ++failedWrites;
                        for (uint32_t b = 0; b < blocks; ++b) {
                            const uint8_t *now = &card.disk[(lba + b) * 512];
                            CHECK(!memcmp(now, &data[b * 512], 512) || !memcmp(now, &before[b * 512], 512));
                        }
                        file.write(lba, &card.disk[lba * 512], blocks);
                    } else if (why == Sd::Ok) {
                        CHECK(!memcmp(rig.pool.data, before.data(), blocks * 512));
                    } else {
                        ++failedReads;
                    }
                    if (rig.slot.lame()) {
                        const Faults keep = rig.m.faults;
                        rig.m.faults = {};
                        CHECK(rig.slot.wake() == Sd::Ok);
                        rig.m.faults = keep;
                    }
                }
                CHECK(file.read(0, card.kind.sectors) == card.disk);
                CHECK(failedReads * 10 <= reads);       // a read that fails is brought to an end and tried again
                const bool harmsWrites = c.faults.writeCrc | c.faults.stuckBusy | c.faults.cardError | c.faults.silent | c.faults.noAnswer;
                CHECK(harmsWrites == (failedWrites != 0));
                if (!sd_model_quiet) printf("  | %u reads (%u failed), %u writes (%u failed)\n", reads, failedReads, writes, failedWrites);
                end();
            }
}

static void levelOne()
{
    begin("level 1");
    Rig rig;
    SdCard card(kind("SDXC"));
    std::mt19937_64 random(1);
    fill(card.disk, random);
    rig.m.card = &card;
    CHECK(rig.start(0, false) && rig.slot.insert() == Sd::Ok);
    rig.slot.look();
    rig.slot.remove();
    CHECK(card.writeCommands == 0 && rig.m.smmuWrites == 0 && rig.m.busVote == 0 && !rig.m.powered());
    end();
}

static void sleeping()
{
    begin("rest and wake");
    {
        Rig rig;
        SdCard card(kind("SDXC"));
        rig.m.card = &card;
        CHECK(rig.start(1) && rig.slot.insert() == Sd::Ok);
        for (unsigned i = 0; i < 5; ++i) {
            traffic(rig, card, 10, i);
            CHECK(rig.slot.rest() == Sd::Ok && !rig.m.powered() && rig.slot.resting());
            CHECK(rig.slot.flush() == Sd::Ok);
            sd_pause(100000);
            CHECK(rig.slot.wake() == Sd::Ok && rig.slot.usesDma());
            rig.slot.doze();
        }
    }
    end();
    begin("another card while the first one rests");
    {
        Rig rig;
        CardKind k = kind("SDXC");
        SdCard card(k);
        k.serial = 2;
        SdCard other(k);
        rig.m.card = &card;
        CHECK(rig.start() && rig.slot.insert() == Sd::Ok && rig.slot.rest() == Sd::Ok);
        rig.m.card = &other;
        CHECK(rig.slot.wake() == Sd::Changed && !rig.m.powered() && other.writeCommands == 0);
    }
    end();
}

static void pulled()
{
    for (unsigned seed = 0; seed < 60; ++seed) {
        begin("pulled at a random moment " + std::to_string(seed));
        Rig rig;
        SdCard card(kind(seed % 3 ? "SDXC" : "SDSC"));
        std::mt19937_64 random(seed);
        fill(card.disk, random);
        rig.m.card = &card;
        rig.m.random.seed(seed);
        CHECK(rig.start(seed % 3, seed % 2));
        const bool early = seed % 4 == 0;               // while it is being identified
        if (early) rig.m.later(random() % 600000, [&] {rig.m.dead = true;});
        const Sd first = rig.slot.insert();
        if (first == Sd::Ok) {
            if (!early) rig.m.later(random() % 300000, [&] {rig.m.dead = true;});
            Sd why = Sd::Ok;
            for (unsigned i = 0; i < 2000 && why == Sd::Ok; ++i) {
                const uint64_t since = rig.m.now;
                why = rig.slot.transfer(random() % 2, random() % 8192, uint32_t(random() % 2048 + 1), rig.pool.data);
                CHECK(rig.m.now - since < 5000000);
            }
            CHECK(why == Sd::Gone);
            rig.slot.remove();
        } else {
            CHECK(first == Sd::Gone);
        }
        CHECK(!rig.m.powered() || rig.slot.gone());
        rig.slot.remove();
        CHECK(!rig.m.powered());
        end();
    }
}

// ---- the threads -----------------------------------------------------------------------------------------------------------------------

class TestGate {
    std::mutex mutex_;
    std::condition_variable bell_;
    std::atomic<std::thread::id> worker_{};

public:
    bool make() {return true;}
    void lock() {mutex_.lock();}
    void unlock() {mutex_.unlock();}
    void sleep(void *, uint32_t ms)                     // simulated time runs only while the slot's thread waits
    {
        std::unique_lock<std::mutex> held(mutex_, std::adopt_lock);
        if (!ms) {
            bell_.wait(held);
        } else if (isWorker()) {
            if (bell_.wait_for(held, std::chrono::microseconds(100)) == std::cv_status::timeout) {
                held.unlock();
                sd_pause(ms * 1000);
                held.lock();
            }
        } else {
            bell_.wait_for(held, std::chrono::milliseconds(ms));
        }
        held.release();
    }
    void wake(void *) {bell_.notify_all();}
    void becomeWorker() {worker_ = std::this_thread::get_id();}
    bool isWorker() {return worker_.load() == std::this_thread::get_id();}
};

struct TestOwner;
struct Stream2 {                                        // one user of the disk, as the storage family is: the next piece goes out from the end of the last
    TestOwner *owner;
    std::vector<uint8_t> data;
    uint64_t lba = 0;
    unsigned left = 0;
    std::atomic<int> state{0};                          // 1 on its way, 2 done
    bool write = false;
    Sd why = Sd::Ok;
    uint64_t bytes = 0;
};

struct TestOwner {
    uint8_t *pool = nullptr;
    uint32_t poolBytes = 1 << 20;
    Work<TestGate, TestOwner> *work = nullptr;
    std::atomic<unsigned> came{0}, went{0};
    std::atomic<bool> there{false};
    std::atomic<unsigned> finished{0};

    bool copy(Job &job, uint64_t offset, uint8_t *at, uint32_t bytes)
    {
        Stream2 *s = static_cast<Stream2 *>(job.memory);
        if (offset + bytes > s->data.size()) die("copy");
        if (job.kind == Job::Write) memcpy(at, &s->data[offset], bytes);
        else memcpy(&s->data[offset], at, bytes);
        return true;
    }
    void finish(Job &job, Sd why, uint64_t bytes)
    {
        Stream2 *s = static_cast<Stream2 *>(job.memory);
        ++finished;
        if (why == Sd::Ok && s->left) {                 // from the slot's own thread
            --s->left;
            Job next = job;
            if (work->submit(next) == Sd::Ok) return;
            why = Sd::Gone;
        }
        s->why = why;
        s->bytes = bytes;
        s->state.store(2, std::memory_order_release);
    }
    void tell(bool present)
    {
        ++(present ? came : went);
        if (there == present) die("told the same twice");
        there = present;
    }
};

static bool eventually(const std::function<bool()> &yes)
{
    for (unsigned i = 0; i < 100000; ++i) {
        if (yes()) return true;
        usleep(100);
    }
    return false;
}

struct Office {                                         // the driver as it runs
    Rig rig;
    TestOwner owner;
    Work<TestGate, TestOwner> work{rig.slot, owner};
    std::thread slotThread, tellThread;
    std::atomic<int> hand{0};                           // what happens to the card: 1 in, 2 out, 3 the other one in, 4 it turns bad; on the slot's thread
    Faults coming;
    SdCard *first, *second;
    std::atomic<SdCard *> next{nullptr};

    Office(SdCard *a, SdCard *b, unsigned level, unsigned uhs, unsigned idle) : first(a), second(b)
    {
        owner.pool = rig.pool.data;
        owner.work = &work;
        if (!rig.start(uhs, level >= 2) || !work.prepare(level, idle)) die("start");
        watchHand();
        slotThread = std::thread([this] {work.run();});
        tellThread = std::thread([this] {work.tell();});
    }
    void watchHand()
    {
        rig.m.later(3000, [this] {
            const int now = hand.exchange(0);
            if (now == 1 || now == 3) {
                rig.m.card = now == 1 ? first : second;
                rig.m.card->reset();
                rig.m.dead = false;
            } else if (now == 2) {
                rig.m.dead = true;
            } else if (now == 4) {
                rig.m.faults = coming;
            }
            watchHand();
        });
    }
    void close()
    {
        if (!work.close(20000)) die("close");
        slotThread.join();
        tellThread.join();
        if (rig.m.powered()) die("power after the end");
        rig.m.events.clear();
    }
};

static void office()
{
    begin("threads: traffic, eject, pull, put in");
    std::mt19937_64 random(4);
    CardKind k = kind("SDXC");
    SdCard a(k);
    k.serial = 9;
    k.sectors = 8192;
    SdCard b(k);
    Office o(&a, &b, 3, 0, 1);
    Medium medium;
    CHECK(!o.work.medium(&medium));
    CHECK(o.work.ask(Job::Eject) == Sd::Ok && o.work.ask(Job::Flush) == Sd::Gone);
    for (unsigned round = 0; round < 12; ++round) {
        SdCard &card = round % 3 == 2 ? b : a;
        o.hand = &card == &a ? 1 : 3;
        CHECK(eventually([&] {return o.owner.there.load();}));
        CHECK(o.work.medium(&medium) && medium.sectors == card.kind.sectors && !medium.readOnly);
        std::vector<std::thread> users;
        std::atomic<unsigned> good{0}, bad{0};
        const bool pull = round % 2;
        for (unsigned u = 0; u < 6; ++u) {
            const uint64_t seed = random();
            users.emplace_back([&, u, seed] {
                std::mt19937_64 mine(seed);
                const uint64_t zone = medium.sectors / 6, from = zone * u;          // each user its own part of the card
                std::vector<uint8_t> expected(zone * 512);
                bool known = false;
                for (unsigned i = 0; i < 60; ++i) {
                    std::vector<Stream2> streams(mine() % 3 + 1);
                    for (Stream2 &s : streams) {
                        s.owner = &o.owner;
                        s.write = !known || mine() % 2;
                        const uint64_t at = known ? mine() % (zone - 8) : 0, count = known ? mine() % std::min<uint64_t>(zone - at, 300) + 1 : zone;
                        s.lba = from + at;
                        s.data.resize(count * 512);
                        s.left = unsigned(mine() % 3);
                        if (s.write) fill(s.data, mine);
                        Job job;
                        job.kind = s.write ? Job::Write : Job::Read;
                        job.lba = s.lba;
                        job.blocks = count;
                        job.memory = &s;
                        s.state = 1;
                        if (o.work.submit(job) != Sd::Ok) {
                            s.why = Sd::Gone;
                            s.state = 2;
                        }
                        if (!eventually([&] {return s.state.load(std::memory_order_acquire) == 2;})) die("a request without an end");
                        if (s.why != Sd::Ok) {
                            ++bad;
                            if (!pull) die("a request failed: %s", word(s.why));
                            return;
                        }
                        ++good;
                        if (s.write) memcpy(&expected[at * 512], s.data.data(), s.data.size());
                        else if (memcmp(&expected[at * 512], s.data.data(), s.data.size())) die("other bytes");
                        known = true;
                    }
                    if (mine() % 8 == 0 && o.work.ask(Job::Flush) != Sd::Ok && !pull) die("flush");
                    if (mine() % 16 == 0) usleep(20000);
                }
            });
        }
        if (pull) {
            usleep(useconds_t(random() % 20000));
            o.hand = 2;
        }
        for (std::thread &t : users) t.join();
        if (!pull) {
            CHECK(o.work.ask(Job::Eject) == Sd::Ok);
            CHECK(!o.work.medium(&medium));
            o.hand = 2;
        }
        CHECK(eventually([&] {return !o.owner.there.load();}));
        CHECK(!o.work.medium(&medium));
        // The switch must have been open for a while, else the next card is the same visit.
        CHECK(eventually([&] {return o.hand == 0;}));
        const uint64_t then = o.rig.m.now;
        CHECK(eventually([&] {return o.rig.m.now > then + 600000;}));
    }
    CHECK(o.owner.came == 12 && o.owner.went == 12);
    o.close();
    end();
}

static void idleAndEnd()
{
    begin("threads: rests by itself, wakes for a request, ends in the middle of traffic");
    CardKind k = kind("SDXC");
    SdCard a(k);
    Office o(&a, &a, 3, 1, 1);
    o.hand = 1;
    CHECK(eventually([&] {return o.owner.there.load();}));
    std::mt19937_64 random(3);
    std::vector<uint8_t> written;
    for (unsigned i = 0; i < 4; ++i) {
        const uint64_t then = o.rig.m.now;
        CHECK(eventually([&] {return o.rig.m.now > then + 3000000;}));
        Stream2 s;
        s.owner = &o.owner;
        s.data.resize(64 * 512);
        fill(s.data, random);
        Job job;
        job.kind = Job::Write;
        job.lba = 100 * i;
        job.blocks = 64;
        job.memory = &s;
        CHECK(o.work.submit(job) == Sd::Ok);
        CHECK(eventually([&] {return s.state == 2;}) && s.why == Sd::Ok);
    }
    std::vector<Stream2> many(30);
    for (unsigned i = 0; i < many.size(); ++i) {
        Stream2 &s = many[i];
        s.owner = &o.owner;
        s.data.resize(256 * 512, uint8_t(i + 1));
        Job job;
        job.kind = Job::Write;
        job.lba = 1024 + 256 * i;
        job.blocks = 256;
        job.memory = &s;
        CHECK(o.work.submit(job) == Sd::Ok);
    }
    o.close();
    for (unsigned i = 0; i < many.size(); ++i) {        // what was accepted before the end is on the card
        CHECK(many[i].state == 2 && many[i].why == Sd::Ok && a.disk[(1024 + 256 * i) * 512 + 77] == uint8_t(i + 1));
    }
    Job late;
    CHECK(o.work.submit(late) == Sd::Gone && o.work.ask(Job::Flush) == Sd::Gone);
    CHECK(o.owner.went == 0);                           // no "disk removed" while the system goes down
    end();

    begin("threads: read-only level");
    {
        SdCard c(k);
        Office r(&c, &c, 2, 0, 0);
        r.hand = 1;
        CHECK(eventually([&] {return r.owner.there.load();}));
        Medium medium;
        CHECK(r.work.medium(&medium) && medium.readOnly);
        Stream2 s;
        s.owner = &r.owner;
        s.data.resize(512);
        Job job;
        job.kind = Job::Write;                          // the disk refuses this already; the slot does as well
        job.blocks = 1;
        job.memory = &s;
        CHECK(r.work.submit(job) == Sd::Ok);
        CHECK(eventually([&] {return s.state == 2;}) && s.why != Sd::Ok && c.writeCommands == 0);
        r.close();
        CHECK(c.writeCommands == 0);
    }
    end();

    begin("threads: level 1");
    {
        SdCard c(k);
        Office r(&c, &c, 1, 0, 0);
        r.hand = 1;
        usleep(300000);
        CHECK(!r.owner.there);
        r.close();
        CHECK(c.writeCommands == 0 && c.commands > 10 && r.rig.m.smmuWrites == 0);
    }
    end();
}

static void officeWithErrors()
{
    for (unsigned seed = 0; seed < 6; ++seed) {
        begin("threads: a bad card " + std::to_string(seed));
        SdCard a(kind("SDXC"));
        Office o(&a, &a, 3, seed % 3, 1);
        o.hand = 1;
        CHECK(eventually([&] {return o.owner.there.load();}));
        CHECK(eventually([&] {return o.hand == 0;}));
        o.coming = {2000, 2000, 300, 9000, 5000, 9000};
        o.hand = 4;
        std::vector<std::thread> users;
        std::atomic<unsigned> good{0}, bad{0};
        for (unsigned u = 0; u < 4; ++u) users.emplace_back([&, u] {
            std::mt19937_64 mine(seed * 10 + u);
            for (unsigned i = 0; i < 80; ++i) {
                Stream2 s;
                s.owner = &o.owner;
                s.data.resize((mine() % 200 + 1) * 512);
                Job job;
                job.kind = mine() % 2 ? Job::Write : Job::Read;
                job.lba = mine() % 16000;
                job.blocks = s.data.size() / 512;
                job.memory = &s;
                if (o.work.submit(job) != Sd::Ok) {
                    ++bad;
                    usleep(1000);
                    continue;
                }
                if (!eventually([&] {return s.state == 2;})) die("a request without an end");
                ++(s.why == Sd::Ok ? good : bad);
            }
        });
        for (std::thread &t : users) t.join();
        CHECK(good + bad == 320);
        o.close();
        end();
    }
}

int main(int count, char **words)
{
    bool threads = true, rest = true;
    for (int i = 1; i < count; ++i) {
        if (!strcmp(words[i], "-v")) sd_model_quiet = false;
        if (!strcmp(words[i], "-t")) rest = false;
        if (!strcmp(words[i], "-s")) threads = false;
    }
    if (rest) {
        kinds();
        speeds();
        refusals();
        levelOne();
        sleeping();
        errors();
        pulled();
    }
    if (threads) {
        office();
        idleAndEnd();
        officeWithErrors();
    }
    printf("sd: %u tests passed\n", passed);
}
