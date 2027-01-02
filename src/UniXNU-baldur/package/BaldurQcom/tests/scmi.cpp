// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of Scmi.h: a control processor made up here answers as the real ones do.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
#include "Scmi.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_scmi;

struct Firmware {
    std::map<uint32_t, uint32_t> words{{kStatus, kFree}};
    std::vector<uint32_t> headers, lengths, answer{0};
    std::vector<uint32_t> asked;                            // the last message's words
    unsigned rings = 0, waited = 0, slow = 0;               // slow: answers only after so many pauses
    bool deaf = false, failed = false, pending = false;
    uint32_t length = 0;                                    // not 0: a length made up
    void reply()
    {
        pending = false;
        words[kLength] = length ? length : 4 + 4 * uint32_t(answer.size());
        for (size_t i = 0; i < answer.size(); ++i) words[kPayload + 4 * uint32_t(i)] = answer[i];
        words[kStatus] = kFree | (failed ? kFailed : 0);
    }
};
struct Area {
    Firmware *f;
    uint32_t rd(uint32_t at) const { CHECK(!(at & 3)); return f->words[at]; }
    void wr(uint32_t at, uint32_t v) const
    {
        CHECK(!(at & 3) && at < kPayload + kMostBytes);
        if (at != kStatus) CHECK(f->words[kStatus] & kFree);            // the area is ours only while it is free
        f->words[at] = v;
    }
    void ring() const
    {
        CHECK(!(f->words[kStatus] & kFree));                            // handed over first
        CHECK(f->words[kFlags] == 0);
        ++f->rings;
        f->headers.push_back(f->words[kHeader]), f->lengths.push_back(f->words[kLength]);
        f->asked.clear();
        for (uint32_t i = 0; 4 + 4 * i < f->words[kLength]; ++i) f->asked.push_back(f->words[kPayload + 4 * i]);
        if (!f->deaf) f->pending = true;
        if (f->pending && !f->slow) f->reply();
    }
    void pause(unsigned us) const
    {
        f->waited += us;
        if (f->pending && f->slow && !--f->slow) f->reply();
    }
};

int main()
{
    Firmware f;
    Channel<Area> c = {{&f}};
    uint32_t out[4] = {9, 9, 9, 9};
    const uint32_t args[4] = {0, 0x45545259, 0x454c454d, 0};

    f.answer = {0, 0x81f01000, 0};
    CHECK(c.message(0x80, 0x11, args, 4, out, 4) == 0);
    CHECK(out[0] == 0x81f01000 && out[1] == 0 && out[2] == 0 && out[3] == 0);   // what did not come is 0
    CHECK(f.lengths[0] == 20 && f.asked == std::vector<uint32_t>(args, args + 4));
    CHECK((f.headers[0] & 0xff) == 0x11 && (f.headers[0] >> 10 & 0xff) == 0x80 && f.headers[0] >> 18 == 1);
    CHECK(c.message(0x10, 0, nullptr, 0, out, 1) == 0 && f.lengths[1] == 4 && f.headers[1] >> 18 == 2);

    f.slow = 30;                                                        // 3 ms
    f.waited = 0;
    CHECK(c.message(0x13, 8, args, 1, out, 1) == 0 && f.waited == 3000);

    f.answer = {uint32_t(-3)};                                          // the firmware's own no
    CHECK(c.message(0x13, 7, args, 2, out, 1) == -3 && out[0] == 0);
    f.answer = {0};
    f.failed = true;
    CHECK(c.message(0x13, 7, args, 2, out, 1) == kFault);
    f.failed = false;
    f.length = 4;                                                       // not even a status
    CHECK(c.message(0x13, 7, args, 2, out, 1) == kOdd);
    f.length = 0x200;
    CHECK(c.message(0x13, 7, args, 2, out, 1) == kOdd);
    f.length = 0;

    std::vector<uint32_t> many(40, 1);
    const unsigned rings = f.rings;
    CHECK(c.message(0x13, 7, many.data(), 40, out, 1) == kOdd && f.rings == rings);     // more than the area holds: not sent

    f.deaf = true;
    f.waited = 0;
    CHECK(c.message(0x10, 0, nullptr, 0, out, 1) == kNoAnswer && f.waited == 50000 && out[0] == 0);
    const unsigned before = f.rings;
    CHECK(c.message(0x10, 0, nullptr, 0, out, 1) == kNoAnswer && f.rings == before);    // still not free: nothing is written over
    std::printf("scmi: all good\n");
}
