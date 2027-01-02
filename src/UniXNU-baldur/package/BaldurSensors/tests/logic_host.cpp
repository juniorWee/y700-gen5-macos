// SPDX-License-Identifier: BSD-2-Clause-Patent
// The parts without a kernel, in virtual time: the turn, the hub's client against a small model, the SMMU context against a register model.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "../BaldurLightLogic.h"
#include "../BaldurSensorsFlow.h"
#include "../BaldurSensorsHub.h"
#include "../BaldurSensorsSmmu.h"
#include "../BaldurSensorsTurn.h"

using namespace baldur_sensors;
static int checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static void turn()
{
    constexpr int32_t G = 9807;
    Turn t;
    CHECK(t.held(-G, 0, 0) == 90 && t.held(G, 0, 0) == 270);                    // left edge up, right edge up
    CHECK(!t.held(0, G, 0) && !t.held(0, -G, 0));                               // upright either way
    CHECK(!t.held(0, 0, G) && !t.held(0, 0, -G) && !t.held(3000, 500, 9300));   // flat, on its face, nearly flat
    CHECK(t.held(-4000, 0, 8950) == 90 && t.held(-7000, 6900, 0) == 90 && !t.held(-6900, 7000, 0));
    CHECK(!t.held(-20000, 0, 0) && !t.held(-3600, 0, 0) && !t.held(INT32_MIN, 0, 0) && !t.held(INT32_MAX, INT32_MAX, INT32_MAX));
    uint64_t ms = 1000;
    uint32_t got = 0, n = 0;
    for (; !got && n < 100; ++n, ms += 100) got = t.sample(-G, 100, 300, ms);
    CHECK(got == 90 && n == 6);                                                 // 0.5 s
    for (n = 0; n < 5; ++n, ms += 100) CHECK(!t.sample(G, 0, 0, ms));           // 0.4 s the other way: not yet
    CHECK(!t.sample(-G, 0, 0, ms += 100));                                      // and back: starts again
    for (got = n = 0; !got && n < 100; ++n) got = t.sample(G, 0, 0, ms += 100);
    CHECK(got == 270 && n == 6);
    for (n = 0; n < 50; ++n) CHECK(!t.sample(0, 0, G, ms += 100));              // laid down: stays as it was
    CHECK(!t.sample(-G, 0, 0, ms += 100));
    CHECK(!t.sample(-G, 0, 0, ms += 5000));                                     // a gap does not count as agreement
    t.flip = true;
    CHECK(t.held(-G, 0, 0) == 270 && t.held(G, 0, 0) == 90);
}

// ---- the hub ----
static Hub hub;
static std::vector<std::vector<uint8_t>> sent;
static bool sendWorks = true;
static unsigned seen, logged;
static Hub::Sample last;
static const Hub::Ops kOps = {
    [](const uint8_t *d, uint32_t n) {if (sendWorks) sent.emplace_back(d, d + n); return sendWorks;},
    [](const char *what, int64_t v) {++logged; if (getenv("SHOW")) printf("  hub: %s (%lld)\n", what, (long long)v);},
    [](const Hub::Sample &s, uint64_t) {++seen; last = s;}};
static const SscSuid kAccel = {0x1122334455667788ull, 0x99aabbccddeeff00ull};

static uint32_t asked(const std::vector<uint8_t> &frame, SscSuid *suid, bool *wants10)      // message id of a request
{
    SscQmi m;
    uint32_t n = 0, field, wire, id = 0;
    CHECK(!ssc_qmi_parse(frame.data(), uint32_t(frame.size()), &m) && m.type == SSC_QMI_REQUEST && m.message == SSC_QMI_REQ);
    const uint8_t *p = ssc_qmi_tlv(&m, 1, &n);
    CHECK(p && n > 2 && uint32_t(p[0] | p[1] << 8) == n - 2);
    SpbIn in, s;
    spb_in(&in, p + 2, n - 2);
    *wants10 = false;
    while (spb_next(&in, &field, &wire) == 1) {
        const uint8_t *q = nullptr;
        uint32_t k = 0;
        if (field == 2) CHECK(!spb_fixed32_value(&in, wire, &id));
        else {
            CHECK(!spb_bytes_value(&in, wire, &q, &k));
            if (field == 1) {
                spb_in(&s, q, k);
                CHECK(spb_next(&s, &field, &wire) == 1 && !spb_fixed64_value(&s, wire, &suid->low));
                CHECK(spb_next(&s, &field, &wire) == 1 && !spb_fixed64_value(&s, wire, &suid->high));
            } else if (field == 4) {
                static const uint8_t ten[] = {0x12, 5, 0x0d, 0, 0, 0x20, 0x41};             // payload {sample_rate = 10.0}
                *wants10 = k == sizeof ten && !memcmp(q, ten, k);
            }
        }
    }
    CHECK(!in.error);
    return id;
}
static void answer(uint16_t error, uint64_t ms)
{
    const auto &f = sent.back();
    const uint8_t r[] = {SSC_QMI_RESPONSE, f[1], f[2], SSC_QMI_REQ, 0, 7, 0, 2, 4, 0, uint8_t(error ? 1 : 0), 0, uint8_t(error), 0};
    hub.receive(r, sizeof r, ms);
}
static void event(const SscSuid &from, uint32_t id, const std::vector<uint8_t> &payload, uint64_t ms)
{
    uint8_t m[256], f[300];
    SpbOut o;
    spb_out(&o, m, sizeof m);
    uint32_t mark = spb_open(&o, 1);
    spb_put_fixed64(&o, 1, from.low);
    spb_put_fixed64(&o, 2, from.high);
    spb_close(&o, mark);
    mark = spb_open(&o, 2);
    spb_put_fixed32(&o, 1, id);
    spb_put_fixed64(&o, 2, 1);
    spb_put_bytes(&o, 3, payload.data(), uint32_t(payload.size()));
    spb_close(&o, mark);
    const uint32_t n = spb_done(&o);
    CHECK(n);
    const uint8_t head[] = {SSC_QMI_INDICATION, 0, 0, SSC_QMI_REPORT, 0, uint8_t(n + 5), uint8_t((n + 5) >> 8), 2, uint8_t(n + 2), uint8_t((n + 2) >> 8), uint8_t(n), uint8_t(n >> 8)};
    memcpy(f, head, sizeof head);
    memcpy(f + sizeof head, m, n);
    for (uint32_t cut = 0; cut < sizeof head + n; ++cut) {                      // cut short anywhere: never a crash
        std::vector<uint8_t> part(f, f + cut);
        hub.receive(part.data(), cut, ms);
    }
    hub.receive(f, uint32_t(sizeof head + n), ms);
}
static std::vector<uint8_t> floats(float x, float y, float z)
{
    const float v[3] = {x, y, z};
    uint8_t b[32];
    SpbOut o;
    spb_out(&o, b, sizeof b);
    spb_put_bytes(&o, 1, v, sizeof v);
    spb_put_varint(&o, 2, 3);
    return {b, b + spb_done(&o)};
}
static std::vector<uint8_t> list(bool any)
{
    uint8_t b[64];
    SpbOut o;
    spb_out(&o, b, sizeof b);
    spb_put_string(&o, 1, "accel");
    if (any) {
        const uint32_t mark = spb_open(&o, 2);
        spb_put_fixed64(&o, 1, kAccel.low);
        spb_put_fixed64(&o, 2, kAccel.high);
        spb_close(&o, mark);
    }
    return {b, b + spb_done(&o)};
}

static void client()
{
    SscSuid to = {};
    bool ten = false;
    uint64_t ms = 0;
    hub.begin(&kOps, 10);
    hub.tick(ms, true);
    CHECK(sent.empty());                                                        // no service, nothing said
    hub.service(true);
    hub.tick(ms, false);
    CHECK(sent.empty());                                                        // dark: nothing asked
    hub.tick(ms, true);
    CHECK(sent.size() == 1 && asked(sent[0], &to, &ten) == SSC_MSG_SUID_REQ && ssc_suid_equal(&to, &ssc_suid_lookup));
    hub.tick(ms + 1000, true);
    CHECK(sent.size() == 1);
    answer(0, ms);
    event(ssc_suid_lookup, SSC_MSG_SUID_EVENT, list(false), ms);                // none yet: asked again after 5 s
    CHECK(hub.state() == Hub::Unknown);
    hub.tick(ms += 4900, true);
    CHECK(sent.size() == 1);
    hub.tick(ms += 200, true);
    CHECK(sent.size() == 2);
    answer(0, ms);
    event(ssc_suid_lookup, SSC_MSG_SUID_EVENT, list(true), ms);
    CHECK(hub.state() == Hub::Known);
    hub.tick(ms, true);
    CHECK(sent.size() == 3 && asked(sent[2], &to, &ten) == SSC_MSG_SENSOR_CONFIG && ssc_suid_equal(&to, &kAccel) && ten);
    event(kAccel, SSC_MSG_SENSOR_EVENT, floats(-9.81f, 0.5f, 1.25f), ms);       // the first sample before the answer
    CHECK(seen == 1 && last.x == -9810 && last.y == 500 && last.z == 1250);
    answer(0, ms);
    CHECK(hub.streaming());
    for (int i = 0; i < 50; ++i) {
        event(kAccel, SSC_MSG_SENSOR_EVENT, floats(1, 2, 3), ms += 100);
        hub.tick(ms, true);
    }
    CHECK(seen == 51 && sent.size() == 3);
    hub.tick(ms - 430, true);                                                   // a clock read before the last sample was dealt with (test 28)
    hub.tick(ms, true);
    CHECK(hub.streaming() && sent.size() == 3);
    event(ssc_suid_lookup, SSC_MSG_SENSOR_EVENT, floats(1, 2, 3), ms);          // not from the accelerometer
    CHECK(seen == 51);
    hub.tick(ms, false);                                                        // dark: off
    CHECK(sent.size() == 4 && asked(sent[3], &to, &ten) == SSC_MSG_DISABLE_REQ);
    answer(0, ms);
    CHECK(!hub.streaming());
    event(kAccel, SSC_MSG_SENSOR_EVENT, floats(1, 2, 3), ms);
    CHECK(seen == 51);                                                          // a late one
    hub.tick(ms += 60000, false);
    CHECK(sent.size() == 4);
    hub.tick(ms, true);                                                         // light: on
    CHECK(sent.size() == 5);
    answer(0, ms);
    hub.tick(ms += 4100, true);                                                 // nothing comes: off, then on again
    CHECK(sent.size() == 5);
    hub.tick(ms += 1000, true);
    CHECK(sent.size() == 6 && asked(sent[5], &to, &ten) == SSC_MSG_DISABLE_REQ);
    answer(0, ms);
    hub.tick(ms, true);
    CHECK(sent.size() == 7 && asked(sent[6], &to, &ten) == SSC_MSG_SENSOR_CONFIG);
    answer(0, ms);
    event(kAccel, SSC_MSG_SENSOR_EVENT, floats(1, 2, 3), ms);
    CHECK(seen == 52);
    hub.service(false);                                                         // the service goes and comes: all over again
    hub.tick(ms, true);
    CHECK(sent.size() == 7 && hub.state() == Hub::Absent);
    hub.service(true);
    size_t before = sent.size();
    const unsigned lines = logged;
    for (int i = 0; i < 40000; ++i) hub.tick(ms += 250, true);                  // nobody ever answers: it gives up
    CHECK(hub.state() == Hub::GaveUp && sent.size() - before < 40 && logged - lines < 40);
    before = sent.size();
    for (int i = 0; i < 40000; ++i) hub.tick(ms += 250, true);
    CHECK(sent.size() == before);
    hub.service(true);
    sendWorks = false;
    for (int i = 0; i < 40000; ++i) hub.tick(ms += 250, true);
    CHECK(hub.state() == Hub::GaveUp);
}

// ---- the light sensor: speaks when something changes ----
static std::vector<uint8_t> lux(float v)
{
    const float both[2] = {v, 4711};                                            // lux, and the raw count that comes with it
    uint8_t b[32];
    SpbOut o;
    spb_out(&o, b, sizeof b);
    spb_put_bytes(&o, 1, both, sizeof both);
    spb_put_varint(&o, 2, 3);
    return {b, b + spb_done(&o)};
}
static std::vector<uint8_t> magnet(int near, int status)
{
    uint8_t b[16];
    SpbOut o;
    spb_out(&o, b, sizeof b);
    if (near >= 0) spb_put_varint(&o, 1, uint64_t(near));
    if (status >= 0) spb_put_varint(&o, 2, uint64_t(status));
    return {b, b + spb_done(&o)};
}
// The magnet's sensor speaks in a message of its own (sns_hall.proto), and only when the magnet comes or goes.
static void cover()
{
    SscSuid to = {};
    bool ten = false;
    uint64_t ms = 1000;
    hub = {};
    sent.clear();
    sendWorks = true;
    seen = 0;
    hub.begin(&kOps, 5, &kMagnetSensor);
    hub.service(true);
    hub.tick(ms, false);
    CHECK(sent.empty());                                                        // the switch is off: not even a search
    hub.tick(ms, true);
    CHECK(sent.size() == 1 && asked(sent[0], &to, &ten) == SSC_MSG_SUID_REQ);
    CHECK(std::string(sent[0].begin(), sent[0].end()).find("hall") != std::string::npos);
    answer(0, ms);
    event(ssc_suid_lookup, SSC_MSG_SUID_EVENT, list(true), ms);
    hub.tick(ms, true);
    CHECK(sent.size() == 2 && asked(sent[1], &to, &ten) == SSC_MSG_ON_CHANGE_CONFIG && ssc_suid_equal(&to, &kAccel));
    answer(0, ms);
    event(kAccel, SSC_MSG_SENSOR_EVENT, lux(1), ms);                            // another sensor's message is not a magnet
    event(kAccel, SSC_MSG_HALL_EVENT, magnet(-1, 3), ms);                       // nor is half a message, or a third place
    event(kAccel, SSC_MSG_HALL_EVENT, magnet(1, -1), ms);
    event(kAccel, SSC_MSG_HALL_EVENT, magnet(2, 3), ms);
    CHECK(!seen);
    event(kAccel, SSC_MSG_HALL_EVENT, magnet(0, 3), ms);
    CHECK(seen == 1 && last.x == 0 && last.y == 3);
    for (int i = 0; i < 4000; ++i) hub.tick(ms += 250, true);                   // a quarter of an hour without a word: that is how it is
    CHECK(hub.streaming() && sent.size() == 2);
    event(kAccel, SSC_MSG_HALL_EVENT, magnet(1, 3), ms);
    CHECK(seen == 2 && last.x == 1 && last.y == 3);
    event(kAccel, SSC_MSG_HALL_EVENT, magnet(0, 0), ms);
    CHECK(seen == 3 && last.x == 0 && last.y == 0);                             // the caller sees that it is not to be trusted
    hub.tick(ms, false);
    CHECK(sent.size() == 3 && asked(sent[2], &to, &ten) == SSC_MSG_DISABLE_REQ);
    answer(0, ms);
    event(kAccel, SSC_MSG_HALL_EVENT, magnet(1, 3), ms);
    CHECK(seen == 3);
    hub.service(false);
}
static void light()
{
    SscSuid to = {};
    bool ten = false;
    uint64_t ms = 1000;
    hub = {};
    sent.clear();
    sendWorks = true;
    seen = 0;
    hub.begin(&kOps, 5, &kLightSensor);
    hub.service(true);
    hub.tick(ms, true);
    CHECK(sent.size() == 1 && asked(sent[0], &to, &ten) == SSC_MSG_SUID_REQ);
    CHECK(std::string(sent[0].begin(), sent[0].end()).find("ambient_light") != std::string::npos);
    answer(0, ms);
    event(ssc_suid_lookup, SSC_MSG_SUID_EVENT, list(true), ms);
    hub.tick(ms, true);
    CHECK(sent.size() == 2 && asked(sent[1], &to, &ten) == SSC_MSG_ON_CHANGE_CONFIG && ssc_suid_equal(&to, &kAccel));
    answer(0, ms);
    hub.tick(ms += 4100, true);                                                 // not even the first value: off, then asked for by a rate
    hub.tick(ms += 1000, true);
    CHECK(sent.size() == 3 && asked(sent[2], &to, &ten) == SSC_MSG_DISABLE_REQ);
    answer(0, ms);
    hub.tick(ms, true);
    CHECK(sent.size() == 4 && asked(sent[3], &to, &ten) == SSC_MSG_SENSOR_CONFIG);
    answer(0, ms);
    hub.tick(ms += 4100, true);
    hub.tick(ms += 2000, true);
    answer(0, ms);
    hub.tick(ms, true);
    CHECK(sent.size() == 6 && asked(sent[5], &to, &ten) == SSC_MSG_ON_CHANGE_CONFIG);
    answer(0, ms);
    event(kAccel, SSC_MSG_SENSOR_EVENT, lux(123.4567f), ms);
    CHECK(seen == 1 && last.x == 123457 && last.y == 4711000 && !last.z);
    for (int i = 0; i < 4000; ++i) hub.tick(ms += 250, true);                   // a quarter of an hour of the same light
    CHECK(hub.streaming() && sent.size() == 6);
    hub.tick(ms, false);
    CHECK(sent.size() == 7 && asked(sent[6], &to, &ten) == SSC_MSG_DISABLE_REQ);
    answer(0, ms);
    hub.tick(ms += 1000, true);                                                 // lit again: the value may come before the answer, and only once
    CHECK(sent.size() == 8 && asked(sent[7], &to, &ten) == SSC_MSG_ON_CHANGE_CONFIG);
    event(kAccel, SSC_MSG_SENSOR_EVENT, lux(50), ms);
    CHECK(seen == 2 && last.x == 50000 && hub.alive() && !hub.streaming());
    answer(0, ms);
    for (int i = 0; i < 100; ++i) hub.tick(ms += 250, true);
    CHECK(hub.streaming() && hub.alive() && sent.size() == 8);
    hub.service(false);
    CHECK(!hub.alive());
}

static void lightUse()
{
    using namespace baldur_light;
    Teller t;
    CHECK(t.due(10, 5000) && !t.due(10, 5100) && !t.due(11, 5099) && t.due(11, 5100) && !t.due(11, 7099) && t.due(11, 7100));
    t.forget();
    CHECK(t.due(11, 7101));
    Calm c;
    CHECK(c.step(300, 1000, 25, false) == 300 && c.step(378, 2000, 25, false) == 300 && c.step(378, 9000, 25, false) == 300);   // 75 and 3 more
    CHECK(c.step(379, 9100, 25, false) == 300 && c.step(379, 10599, 25, false) == 300 && c.step(400, 10600, 25, false) == 400); // brighter: 1.5 s
    CHECK(c.step(200, 11000, 25, false) == 400 && c.step(600, 13900, 25, false) == 400 && c.step(200, 14000, 25, false) == 400 && // to and fro
          c.step(200, 16999, 25, false) == 400 && c.step(200, 17000, 25, false) == 200);                                        // darker: 3 s
    for (uint64_t at = 20000; at < 40000; at += 100) CHECK(c.step(20, at, 25, true) == 200);                                     // fingers
    for (uint64_t at = 40000; at < 42900; at += 100) CHECK(c.step(20, at, 25, true) == 200);                                     // not for ever
    CHECK(c.step(20, 43000, 25, true) == 20 && c.step(21, 43001, 0, true) == 21 && c.step(0, 43002, 0, true) == 0);
    c.forget();
    CHECK(c.step(5000, 43003, 25, true) == 5000);
    CHECK(curve(0) == 8000 && curve(10) == 19000 && curve(100) == 100000 && curve(999999) == 552000);
    for (uint32_t i = 1; i < 6000; ++i) CHECK(curve(i) >= curve(i - 1));

    Loop loop;
    uint64_t ms = 10000;
    uint32_t screen = 100000, light = 100;
    const auto run = [&](uint32_t time) {                                       // as BaldurLight.cpp: the backlight rounds
        unsigned writes = 0;
        for (const uint64_t until = ms + time; ms < until; ms += 30) {
            const uint32_t next = loop.step(light, screen, ms);
            if (!next) continue;
            CHECK(next >= kDarkest && next <= kBrightest && next <= screen * 21 / 20 + 700 && next + 700 >= screen * 19 / 20);
            screen = next / 170 * 170;
            if (screen < kDarkest) screen = kDarkest;
            loop.set(screen);
            ++writes;
        }
        return writes;
    };
    CHECK(!run(10000));                                                         // already right
    light = 115;
    CHECK(!run(10000));                                                         // hardly different
    light = 2000;
    CHECK(!run(1900) && run(4000) && screen > 339000 && screen <= 340000);
    CHECK(!run(60000));
    light = 5;
    run(2000);
    light = 2000;                                                               // a hand went by
    CHECK(!run(20000));
    screen = 170000;                                                            // the user: half as bright, please
    CHECK(!run(20000) && screen == 170000 && loop.wishes == 1 && loop.bend() == 512);
    light = 100;
    run(10000);
    CHECK(screen > 49000 && screen <= 50000 && loop.wishes == 1);               // and so it is in the evening too
    light = 0;
    run(10000);
    CHECK(screen == kDarkest);
    loop.pause();                                                               // dark for a while; macOS has set something meanwhile
    screen = 400000;
    light = 100;
    run(10000);
    CHECK(screen > 49000 && screen <= 50000 && loop.wishes == 1);
}

// ---- the SMMU ----
struct Model {
    mutable std::vector<uint32_t> word = std::vector<uint32_t>(kSmmuBytes / 4);
    mutable unsigned writes = 0;
    mutable uint32_t locked = ~0u;                                              // a register that ignores writes
    uint32_t get(uint32_t at) const {CHECK(!(at & 3) && at < kSmmuBytes); return word[at / 4];}
    void put(uint32_t at, uint32_t v) const {CHECK(!(at & 3) && at < kSmmuBytes); ++writes; if (at != locked) word[at / 4] = v;}
    void pause(uint32_t) const {}
};
static void quiet(const char *, ...) {}
static constexpr uint32_t kGroup[2][2] = {{0x1003, 0x80}, {0x1043, 0x20}};
static void layout(Model &m)
{
    m.word[0x20 / 4] = 122;                                                     // as the tablet says: 122 entries, 81 banks
    m.word[0x24 / 4] = 81 | 6u << 28;
    m.word[(0x800 + 4 * 120) / 4] = 0x80000040;
    m.word[(0xc00 + 4 * 120) / 4] = 78;
    m.word[((128 + 78) * 0x1000) / 4] = 0x1027;
}
static uint64_t onePage(uint32_t i) {return 0x8d0000000ull + uint64_t(i ^ 5) * 4096;}

static void smmu()
{
    Model m;
    layout(m);
    Context<Model, void (*)(const char *, ...)> c(m, quiet);
    CHECK(!c.look(kGroup) && !m.writes);
    CHECK(!c.on(kGroup, 0x8e7134000ull));
    uint32_t entries = 0, bank = 0;
    for (uint32_t i = 0; i < 122; ++i) {
        const uint32_t s = m.word[(0x800 + 4 * i) / 4];
        if (i == 120 || !(s >> 31)) continue;
        ++entries;
        CHECK(s == 0x80801003 || s == 0x80201043);
        CHECK(i > 40 && i < 119);
        bank = m.word[(0xc00 + 4 * i) / 4];
    }
    CHECK(entries == 2 && bank > 9 && bank < 78);
    const uint32_t at = (128 + bank) * 0x1000 / 4;
    CHECK(m.word[at] == 0x1027 && m.word[at + 0x20 / 4] == 0xe7134000 && (m.word[at + 0x24 / 4] & 0xffff) == 8 && m.word[at + 0x24 / 4] >> 16);
    CHECK(m.word[((128 + 78) * 0x1000) / 4] == 0x1027);
    const unsigned writes = m.writes;
    CHECK(!c.on(kGroup, 0x8e7134000ull) && m.writes == writes);                 // once is enough
    uint64_t address = 0;
    uint32_t status = 0;
    CHECK(!c.fault(&address, &status));
    m.word[at + 0x58 / 4] = 2;
    m.word[at + 0x60 / 4] = 0x1234000;
    CHECK(c.fault(&address, &status) && address == 0x1234000 && status == 2);

    Model taken;                                                                // the stream goes somewhere already
    layout(taken);
    taken.word[(0x800 + 4 * 3) / 4] = 0x80000000 | 0x0fff << 16 | 0x1000;
    Context<Model, void (*)(const char *, ...)> d(taken, quiet);
    CHECK(d.on(kGroup, 0x8e7134000ull) == -16 && !taken.writes);

    Model full;                                                                 // room for one entry only: everything taken back
    layout(full);
    for (uint32_t i = 0; i < 122; ++i) if (i != 7) full.word[(0x800 + 4 * i) / 4] = 0x80000000 | i, full.word[(0xc00 + 4 * i) / 4] = 1u << 16;
    const auto before = full.word;
    Context<Model, void (*)(const char *, ...)> e(full, quiet);
    CHECK(e.on(kGroup, 0x8e7134000ull) == -13 && full.word[(0x800 + 4 * 7) / 4] == 0);
    for (uint32_t i = 0; i < 122; ++i) CHECK(full.word[(0x800 + 4 * i) / 4] == before[(0x800 + 4 * i) / 4]);
    for (uint32_t b = 0; b < 81; ++b) CHECK(!(full.word[(128 + b) * 0x1000 / 4] & 1) || b == 78);

    alignas(4096) static uint64_t table[kTableBytes / 8];
    windowTable(table, 0x8e7134000ull, 2048, onePage);
    for (uint32_t i = 0; i < 2048; ++i) {                                       // walked as the hardware does
        const uint32_t va = kWindow + i * 4096;
        const uint64_t l1 = table[va >> 30], base = 0x8e7134000ull;
        CHECK((l1 & 0xfff) == 3);
        const uint64_t l2 = table[((l1 & ~0xfffull) - base) / 8 + ((va >> 21) & 511)];
        CHECK((l2 & 0xfff) == 3);
        const uint64_t l3 = table[((l2 & ~0xfffull) - base) / 8 + ((va >> 12) & 511)];
        CHECK((l3 & 0xfffffff000ull) == onePage(i) && (l3 & 3) == 3 && (l3 >> 10 & 1) && (l3 >> 11 & 1));
    }
    unsigned used = 0;
    for (const uint64_t e2 : table) used += e2 != 0;
    CHECK(used == 1 + 4 + 2048);
}

// ---- the router's confirmations ----
static std::vector<std::vector<uint8_t>> confirmations;
static bool linkTakes = true;
static void flow()
{
    Flow f;
    const auto packet = [](uint32_t type, uint32_t confirm) {
        const uint32_t w[] = {1, type, 5, 19, confirm, 4, 1, 0x4e01, 0xaabbccdd};
        std::vector<uint8_t> v(sizeof w);
        memcpy(v.data(), w, sizeof w);
        return v;
    };
    f.begin(1, [](const uint8_t *p, uint32_t n) {if (linkTakes) confirmations.emplace_back(p, p + n); return linkTakes;});
    f.answer();
    auto plain = packet(QCOM_QRTR_DATA, 0), hello = packet(QCOM_QRTR_HELLO, 1), asks = packet(QCOM_QRTR_DATA, 1);
    CHECK(!f.take(plain.data(), 36) && !f.take(hello.data(), 36) && !f.take(asks.data(), 31) && !f.owed() && confirmations.empty());
    CHECK(Flow::toPort(asks.data(), 36) == 0x4e01 && !Flow::toPort(asks.data(), 31));
    CHECK(f.take(asks.data(), 36) && f.owed() && asks == plain);                // the request is gone, nothing else has changed
    linkTakes = false;
    f.answer();
    CHECK(f.owed() && f.refused == 1 && confirmations.empty());
    linkTakes = true;
    f.answer();
    f.answer();
    const uint32_t want[] = {1, 7, 1, 0x4e01, 0, 20, 5, 19, 7, 1, 0x4e01, 0, 0};    // from our port to the sender, naming our port
    CHECK(!f.owed() && f.sent == 1 && confirmations.size() == 1 && confirmations[0].size() == sizeof want && !memcmp(confirmations[0].data(), want, sizeof want));
}

int main()
{
    flow();
    turn();
    client();
    light();
    cover();
    lightUse();
    smmu();
    printf("logic: %d checks passed\n", checks);
}
