// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of SleepRequests.h and of what QcomRpmh.c remembers.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "SleepLists.h"
#include "SleepRequests.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_requests;

struct Words {
    std::vector<uint32_t> w = std::vector<uint32_t>(0x4000);
    uint32_t rd(uint32_t at) const { CHECK(!(at & 3) && at / 4 < w.size()); return w[at / 4]; }
    void half(uint32_t at, uint32_t v) { w[at / 4] |= v << (at & 2 ? 16 : 0); }
};

static Words gDb, gRsc;
static const QcomRscLayout kLayout = qcom_rsc_layout(0x00030000);

static void entry(uint32_t at, const char *name, uint32_t address)
{
    char id[8] = {};
    std::memcpy(id, name, std::strlen(name));
    std::memcpy(&gDb.w[at / 4], id, 8);
    gDb.w[at / 4 + 4] = address;
}
static void send(unsigned slot, std::vector<uint32_t> addresses, std::vector<uint32_t> values, bool answered)
{
    QcomRpmhWrite w[18];
    const unsigned n = qcom_rpmh_active_request(&kLayout, slot, addresses.data(), values.data(), unsigned(addresses.size()), w, 18);
    CHECK(n);
    for (unsigned i = 0; i < n; ++i) gRsc.w[(kSlotsAt + w[i].offset) / 4] = w[i].value;
    if (!answered) return;
    const unsigned done = qcom_rpmh_finish(&kLayout, slot, w, 18);
    for (unsigned i = 0; i < done; ++i) gRsc.w[(kSlotsAt + w[i].offset) / 4] = w[i].value;
}
static void word(unsigned slot, unsigned command, uint32_t address, uint32_t value)
{
    const uint32_t at = kSlotsAt + kLayout.tcs_stride * slot + kLayout.cmd_stride * command;
    gRsc.w[(at + kLayout.cmd_addr) / 4] = address, gRsc.w[(at + kLayout.cmd_data) / 4] = value;
}
static Chip gChip;
static std::vector<std::string> look()
{
    QcomRpmhAsked asked[QCOM_RPMH_ASKED];
    const unsigned n = qcom_rpmh_asked(asked, QCOM_RPMH_ASKED);
    std::vector<std::string> lines;
    gChip = survey(gDb, 0x10000, gRsc, asked, n, [&](const char *text) { CHECK(std::strlen(text) < 199); lines.push_back(text); });
    CHECK(gChip != Chip::Unreadable);
    return lines;
}
static bool has(const std::vector<std::string> &lines, const std::string &text)
{
    for (const auto &l : lines) if (l == text) return true;
    return false;
}

int main()
{
    // two kinds: supplies at 0x200, buses at 0x400
    gDb.w[1] = QCOM_CMD_DB_MAGIC;
    gDb.half(8, 3), gDb.half(10, 0x200 - 144), gDb.half(14, 2);
    gDb.half(24, 5), gDb.half(26, 0x400 - 144), gDb.half(30, 5);
    entry(0x200, "cx.lvl", 0x30000), entry(0x218, "mmcx.lvl", 0x30080);
    entry(0x400, "MC0", 0x50000), entry(0x418, "SH0", 0x50004), entry(0x430, "QUP0", 0x50040), entry(0x448, "MM1", 0x5002c), entry(0x460, "CN0", 0x50030);
    gRsc.w[0] = 0x00030000, gRsc.w[3] = 16u << 27 | 8u << 12;
    // what the boot program left: the first command is written over by the first request of ours, the others stay; the later slot counts
    word(0, 0, 0x50004, 0x60000001), word(0, 5, 0x50000, 0x60004001), word(2, 7, 0x50000, 0x60008002), word(1, 3, 0x30000, 5);

    auto lines = look();
    CHECK(has(lines, "buses left by the boot program: MC0=60008002 SH0=60000001") && has(lines, "buses named by nobody: QUP0 MM1 CN0"));
    CHECK(has(lines, "supplies left by the boot program: cx.lvl=5") && has(lines, "supplies named by nobody: mmcx.lvl"));
    CHECK(gChip == Chip::MayGoDown);                                        // the boot program's words are no promise: they may have been taken back
    CHECK(has(lines, "slot 3 for sleeping: commands 0") && has(lines, "slot 6 for waking: commands 0"));

    send(0, {0x5002c}, {0x60000001}, true);                                 // over SH0's word: nobody knows it any more, and the log says so
    send(2, {0x30080}, {9}, true);
    lines = look();
    CHECK(has(lines, "buses ours: MM1=60000001") && has(lines, "supplies ours: mmcx.lvl=9") && has(lines, "buses named by nobody: SH0 QUP0 CN0"));
    CHECK(gChip == Chip::MayGoDown);                                        // the multimedia bus and its supply do not need the main one

    send(0, {0x50000, 0x50004}, {0x60000003, 0x60000004}, false);           // two in one, no answer; one that the boot program had asked for too
    lines = look();
    CHECK(has(lines, "buses ours, NOT acknowledged: MC0=60000003 SH0=60000004") && has(lines, "buses ours: MM1=60000001"));
    CHECK(gChip == Chip::MayGoDown);
    send(1, {0x5002c}, {0x40000000}, true);                                 // another slot meanwhile: the answer is that request's alone
    lines = look();
    CHECK(has(lines, "buses ours: MM1=40000000") && has(lines, "buses ours, NOT acknowledged: MC0=60000003 SH0=60000004"));
    send(0, {0x50000}, {0x60000005}, true);
    CHECK(has(look(), "buses ours: MC0=60000005 MM1=40000000") && has(look(), "buses ours, NOT acknowledged: SH0=60000004"));
    send(1, {0x5002c}, {0x60000001}, false);                                // an old answer does not count for a new question
    CHECK(has(look(), "buses ours, NOT acknowledged: SH0=60000004 MM1=60000001"));

    // who keeps the main supply on: traffic to the memory does, a request that says "none" does not, a level of the supply itself does
    CHECK(gChip == Chip::HeldUp);
    send(0, {0x50000}, {0x40000000}, true), (void)look();
    CHECK(gChip == Chip::MayGoDown);
    send(0, {0x50030}, {0x60000001}, true), (void)look();
    CHECK(gChip == Chip::HeldUp);
    send(0, {0x50030}, {0x40000000}, true), send(1, {0x30000}, {3}, true), (void)look();
    CHECK(gChip == Chip::HeldUp);
    send(1, {0x30000}, {0}, true), (void)look();
    CHECK(gChip == Chip::MayGoDown);

    // The memory driver's own slot, the "fast path": it is written again without being returned to idle, and its sender says when it was free again. For weeks
    // nothing that went through it was remembered, so a sleep that takes everything back left the memory's request standing (31 December).
    send(7, {0x50000, 0x50004}, {0x61000400, 0x61000400}, false);
    CHECK(has(look(), "buses ours, NOT acknowledged: MC0=61000400 SH0=61000400 MM1=60000001"));
    qcom_rpmh_answered(7);
    CHECK(has(look(), "buses ours: MC0=61000400 SH0=61000400 CN0=40000000") && gChip == Chip::HeldUp);
    {
        using namespace baldur_lists;
        QcomRpmhAsked asked[QCOM_RPMH_ASKED];
        Found found[kGoing] = {};
        for (unsigned g = 0; g < kGoing; ++g)
            found[g].address = !std::strcmp(kMayGo[g].name, "MC0") ? 0x50000 : !std::strcmp(kMayGo[g].name, "SH0") ? 0x50004 : 0;
        Lists l;
        baldur_steps::Steps steps;
        compose(asked, qcom_rpmh_asked(asked, QCOM_RPMH_ASKED), found, baldur_lists::kLast, l, steps);
        unsigned both = 0;
        for (unsigned n = 0; n < l.count; ++n)
            both += (l.asleep[n].address == 0x50000 || l.asleep[n].address == 0x50004) && l.asleep[n].value == kCommit && l.waking[n].value == 0x61000400;
        CHECK(both == 2 && l.taken == 2);
    }
    send(7, {0x50000, 0x50004}, {0x40000000, 0x40000000}, true), (void)look();
    CHECK(gChip == Chip::MayGoDown);
    QcomRpmhWrite none[18];
    const uint32_t address = 0x50000, value = 0;
    CHECK(!qcom_rpmh_active_request(&kLayout, QCOM_RPMH_SLOTS, &address, &value, 1, none, 18) && !qcom_rpmh_finish(&kLayout, QCOM_RPMH_SLOTS, none, 18));

    // the slots for the sleeping and the waking state
    word(3, 0, 0x50000, 0x40000000), word(3, 2, 0x50004, 0), gRsc.w[(kSlotsAt + 3 * kLayout.tcs_stride + kLayout.cmd_enable) / 4] = 5;
    CHECK(has(look(), "slot 3 for sleeping: commands 5 50000=40000000 50004=0"));

    // Three slots at work at once, each with addresses of its own: none is lost, none twice.
    std::vector<std::thread> threads;
    for (unsigned slot = 0; slot < 3; ++slot)
        threads.emplace_back([slot] {
            QcomRpmhWrite w[18];
            for (uint32_t n = 0; n < 24000; ++n) {
                const uint32_t address = 0x41000 + 0x1000 * slot + 4 * (n % 20), value = n;
                CHECK(qcom_rpmh_active_request(&kLayout, slot, &address, &value, 1, w, 18) && qcom_rpmh_finish(&kLayout, slot, w, 18));
            }
        });
    for (auto &t : threads) t.join();
    QcomRpmhAsked asked[QCOM_RPMH_ASKED];
    const unsigned n = qcom_rpmh_asked(asked, QCOM_RPMH_ASKED);
    CHECK(n == 6 + 60);
    unsigned good = 0;
    for (unsigned i = 0; i < n; ++i) {
        for (unsigned j = 0; j < i; ++j) CHECK(asked[i].address != asked[j].address);
        if (asked[i].address >> 16 == 4) good += asked[i].acknowledged && asked[i].value == 23980 + (asked[i].address & 0xff) / 4;
    }
    CHECK(good == 60);
    // More addresses than lines: the request itself goes on as ever.
    for (uint32_t i = 0; i < 200; ++i) send(0, {0x60000 + 4 * i}, {i}, true);
    CHECK(qcom_rpmh_asked(asked, QCOM_RPMH_ASKED) == QCOM_RPMH_ASKED && qcom_rpmh_asked(asked, 3) == 3);

    gRsc.w[3] = 0xffffffff;                                                 // a controller that does not answer
    CHECK(survey(gDb, 0x10000, gRsc, asked, 0, [](const char *) { CHECK(false); }) == Chip::Unreadable);
    std::puts("sleep requests: all right");
}
