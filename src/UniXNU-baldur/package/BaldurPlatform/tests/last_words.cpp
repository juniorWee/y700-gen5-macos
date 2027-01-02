// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of LastWords.h: what macOS writes is read back by its own next start and by Linux, as fs/pstore/ram_core.c does it with 16 bytes of parity.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "LastWords.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_words;

struct Memory {
    mutable std::vector<uint8_t> b = std::vector<uint8_t>(kBytes, 0x5a);
    mutable long left = -1;                                 // the machine stops after so many writes
    uint32_t rd(uint32_t at) const { uint32_t v; CHECK(!(at & 3) && at + 4 <= kBytes); std::memcpy(&v, &b[at], 4); return v; }
    void wr(uint32_t at, uint32_t v) const
    {
        CHECK(!(at & 3) && at + 4 <= kBytes);
        if (!left) return;
        if (left > 0) --left;
        std::memcpy(&b[at], &v, 4);
    }
};

// persistent_ram_init_ecc and persistent_ram_post_init, by their arithmetic: the old text, or nothing.
static std::string linux(const Memory &m)
{
    uint32_t size = kBytes - 12;
    const uint32_t blocks = (size - 16 + 128 + 16 - 1) / (128 + 16);
    size -= (blocks + 1) * 16;
    CHECK(size == kRoom);
    if (m.rd(0) != 0x43474244u || !m.rd(8)) return "";
    const uint32_t start = m.rd(4), bytes = m.rd(8);
    if (bytes > size || start > bytes) return "BOGUS";
    const char *data = reinterpret_cast<const char *>(&m.b[12]);
    return std::string(data + start, bytes - start) + std::string(data, start);
}

int main()
{
    static_assert(kPlace == 0xc2000000 + 0xc0000 - 0x40000 - 0x40000);
    const Memory m;
    char text[4096];
    Page<Memory> page(m);
    CHECK(!page.read(text, sizeof text));                   // whatever the memory holds after the power was gone
    page.begin();
    CHECK(!page.read(text, sizeof text));                   // begun, nothing said
    page.say("the cores stop"), page.say("the storage rests");
    CHECK(linux(m) == "BALDUR last words\nthe cores stop\nthe storage rests\n");
    Page<Memory> next(m);
    CHECK(next.read(text, sizeof text) == 33 && !std::strcmp(text, "the cores stop\nthe storage rests\n"));
    CHECK(next.read(text, 9) == 8 && !std::strcmp(text, "e rests\n"));      // the end of it, if there is little room
    next.forget();
    CHECK(!next.read(text, sizeof text) && linux(m).empty());

    // A sleep that ended, then one that is called off before it begins its record: nothing of the first may show up again.
    page.begin(), page.say("a sleep that ended well"), page.forget();
    page.say("the radio is back");
    CHECK(!next.read(text, sizeof text) && linux(m).empty());

    // No parity of an older text is left that could change this one: Linux corrects up to eight bytes of a block.
    page.begin();
    for (uint32_t at = kHead + kRoom + 3 & ~3u; at + 16 <= kBytes; at += 16) {
        unsigned same = 0;
        for (unsigned n = 0; n < 16; ++n) same += m.b[at + n] == 0x5a;
        CHECK(same < 8);
    }
    // Stopped in the middle of a line: the ones before it are whole.
    page.say("one");
    m.left = 3;
    page.say("two, which is longer");
    m.left = -1;
    CHECK(linux(m) == "BALDUR last words\none\n");
    // Android's own console is not ours.
    Memory theirs;
    const std::string console = "[    0.000000] Booting Linux on physical CPU\n";
    theirs.wr(0, kSign), theirs.wr(4, uint32_t(console.size())), theirs.wr(8, uint32_t(console.size()));
    std::memcpy(&theirs.b[12], console.data(), console.size());
    CHECK(!Page<Memory>(theirs).read(text, sizeof text));
    // Too much of it: the room is full, nothing behind it is touched.
    page.begin();
    const uint32_t behind = m.rd((kHead + kRoom + 3) & ~3u);
    const std::string line(1000, 'x');
    for (unsigned n = 0; n < 400; ++n) page.say(line.c_str());
    CHECK(m.rd(8) == kRoom && linux(m).size() == kRoom && m.rd((kHead + kRoom + 3) & ~3u) == behind);
    std::printf("last words: good\n");
}
