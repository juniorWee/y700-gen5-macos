// SPDX-License-Identifier: BSD-2-Clause-Patent
// PmicBus.h against an arbiter with one engine behind all its channels: four drivers read and write at the same time, each on a channel of its own.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include "PmicBus.h"

using namespace baldur_pmic;

static std::atomic<unsigned> gFailures{0};
static void check(bool good, const char *what)
{
    if (!good && ++gFailures <= 12) printf("FAILED: %s\n", what);
}

class Arbiter {
    std::mutex lock_;
    uint8_t reg_[8][256] = {};
    uint32_t status_[8] = {}, data_[8] = {}, last_ = 0;
    int running_ = -1;                      // the channel whose command is under way
    uint32_t command_ = 0;
    unsigned left_ = 0;

    void finish()
    {
        const uint8_t at = uint8_t(command_ >> 4);
        if (command_ & 1u << 27) {
            last_ = 0;
            for (unsigned i = 0; i <= (command_ & 3); ++i) last_ |= uint32_t(reg_[running_][uint8_t(at + i)]) << 8 * i;
        } else {
            reg_[running_][at] = uint8_t(data_[running_]);
        }
        status_[running_] = refuse ? Done | refuse : uint32_t(Done);
        running_ = -1;
    }

public:
    uint32_t refuse = 0;
    bool dead = false;
    std::atomic<unsigned> dropped{0};

    Arbiter() {for (unsigned c = 0; c < 8; ++c) for (unsigned r = 0; r < 256; ++r) reg_[c][r] = uint8_t(c * 37 + r);}
    void tick()
    {
        std::lock_guard<std::mutex> hold(lock_);
        if (running_ >= 0 && !dead && !--left_) finish();
    }
    uint32_t get(unsigned channel, uint32_t at)
    {
        std::lock_guard<std::mutex> hold(lock_);
        return at == Status ? status_[channel] : at == ReadData ? last_ : 0;
    }
    void put(unsigned channel, uint32_t at, uint32_t value)
    {
        std::lock_guard<std::mutex> hold(lock_);
        if (at == WriteData) data_[channel] = value;
        if (at != Command) return;
        if (running_ >= 0) {
            status_[channel] = Done | Dropped;
            ++dropped;
            return;
        }
        running_ = int(channel), command_ = value, left_ = 3, status_[channel] = 0;
    }
};

struct Channel {
    Arbiter &arbiter;
    unsigned number;
    uint32_t get(uint32_t at) const {return arbiter.get(number, at);}
    void put(uint32_t at, uint32_t value) const {arbiter.put(number, at, value);}
    void microsecond() const
    {
        arbiter.tick();
        std::this_thread::yield();
    }
};

// A thread of a test can be stopped while it holds the bus, which the kernel's cannot: then the others ask again.
static Answer patient(const Channel &channel, uint32_t command, uint32_t value = 0)
{
    for (;;)
        if (const Answer answer = exchange(channel, command, value); answer.status != Busy) return answer;
}

int main()
{
    Arbiter arbiter;
    const Channel one{arbiter, 1};
    Answer a = exchange(one, read(0x10));
    check(a.ok() && (a.data & 0xff) == 37 + 0x10, "one byte");
    a = exchange(one, read(0x48, 4));
    check(a.ok() && a.data == (uint32_t(37 + 0x4b) << 24 | uint32_t(37 + 0x4a) << 16 | uint32_t(37 + 0x49) << 8 | uint32_t(37 + 0x48)), "four bytes");
    check(exchange(one, write(0x46), 0x80).ok() && (exchange(one, read(0x46)).data & 0xff) == 0x80, "a byte written");
    check(read(0x48, 4) == (1u << 27 | 0x48u << 4 | 3) && write(0x46) == 0x460, "the commands");

    std::vector<std::thread> drivers;
    std::atomic<unsigned> refused{0}, wrong{0};
    for (unsigned n = 2; n < 6; ++n) drivers.emplace_back([&, n] {
        const Channel channel{arbiter, n};
        for (unsigned i = 0; i < 20000; ++i) {
            const uint8_t reg = uint8_t(i), value = uint8_t(i * n);
            if (i % 8 == 0) {
                if (!patient(channel, write(reg), value).ok()) ++refused;
                const Answer back = patient(channel, read(reg));
                if (!back.ok()) ++refused;
                else if ((back.data & 0xff) != value) ++wrong;
                if (!patient(channel, write(reg), uint8_t(n * 37 + reg)).ok()) ++refused;
                continue;
            }
            const Answer answer = patient(channel, read(reg));
            if (!answer.ok()) ++refused;
            else if ((answer.data & 0xff) != uint8_t(n * 37 + reg)) ++wrong;
        }
    });
    for (auto &d : drivers) d.join();
    printf("four drivers at once: %u refused, %u with another's value, %u dropped, waited %u times\n", refused.load(), wrong.load(), arbiter.dropped.load(),
           baldur_pmic_waits);
    check(!refused && !wrong && !arbiter.dropped, "the drivers disturb each other");
    check(baldur_pmic_waits > 0, "nobody ever met: the test shows nothing");

    for (uint32_t error : {Failed, Denied, Dropped}) {
        arbiter.refuse = error;
        check(!exchange(one, read(0x10)).ok(), "a refusal counts as an answer");
    }
    arbiter.refuse = 0;
    arbiter.dead = true;
    a = exchange(one, read(0x10));
    check(!a.ok() && !a.status && !baldur_pmic_busy, "no answer: said, and the bus is free again");
    arbiter.dead = false;
    for (unsigned i = 0; i < 5; ++i) arbiter.tick();
    check(exchange(one, read(0x10)).ok(), "after that it goes on");
    baldur_pmic_busy = 1;                   // somebody never gives it back
    a = exchange(one, write(0x10), 0);
    check(a.status == Busy && !a.ok(), "nothing is sent past somebody else");
    baldur_pmic_busy = 0;
    check((exchange(one, read(0x10)).data & 0xff) == 37 + 0x10, "that write did not happen");
    printf(gFailures ? "%u FAILED\n" : "all good\n", gFailures.load());
    return gFailures ? 1 : 0;
}
