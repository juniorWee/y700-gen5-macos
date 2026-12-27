// SPDX-License-Identifier: BSD-2-Clause-Patent
// PanelLiftNode.cpp itself, without a kernel: who may open it, what it takes, what the display driver gets, and that nothing is left behind.
//   xcrun clang++ -std=c++20 -O1 -Wall -Wextra -Ipackage/BaldurGopDisplay/tests/stub_lift package/BaldurGopDisplay/tests/panel_lift_node.cpp -o /tmp/node && /tmp/node
#include <cstdarg>
#include <random>
#include <string>
#include <vector>
#include "../PanelLiftNode.cpp"

#define CHECK(ok) do { if (!(ok)) { printf("  FAILED line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)
int gAlive, gFail;
const cdevsw *gNode;
sysctl_oid *gSysctl;
static std::string gLog;
extern "C" int testLog(const char *format, ...)
{
    char line[400];
    va_list a;
    va_start(a, format);
    vsnprintf(line, sizeof line, format, a);
    va_end(a);
    gLog += line;
    return 0;
}
static bool gThere = true;
extern "C" bool baldur_at_the_screen(void) { return gThere; }
int (*gAsleep)();
static int gWord = -1;
extern "C" int PE_parse_boot_argn(const char *name, void *out, int) { CHECK(!strcmp(name, "baldur-osk-lift")); if (gWord >= 0) memcpy(out, &gWord, 4); return gWord >= 0; }

// ---- the display driver ----
static const uint32_t kW = 640, kH = 400;
static bool gCan = true, gUsed, gBusy;
static struct {const uint8_t *layer; uint32_t keys, first, rows, shift, calls; bool jump;} gGot;
extern "C" bool baldur_panel_lift_begin(void) { gUsed = gCan; return gCan; }
extern "C" void baldur_panel_lift_end(void) { gUsed = false, gGot.layer = nullptr; }
extern "C" bool baldur_panel_lift(const uint8_t *layer, uint32_t w, uint32_t h, uint32_t keys, uint32_t first, uint32_t rows, uint32_t shift, bool jump)
{
    CHECK(gUsed && w == width() && h == height() && (layer != nullptr) == (keys != 0));
    if (gBusy) return false;
    CHECK(!keys || layer != gGot.layer);                            // never the one that is being shown
    gGot = {keys ? layer : gGot.layer, keys, first, rows, shift, gGot.calls + 1, jump};
    return true;
}

// ---- the keyboard ----
static std::vector<char> gBytes;
static std::vector<uint32_t> gWant;
static std::mt19937 rng{3};
static int tell(uint32_t keys, uint32_t first, uint32_t rows, uint32_t shift, uint32_t flags = 0, int64_t fault = INT64_MAX, int more = 0, uint32_t w = kW, uint32_t h = kH)
{
    const BaldurLiftMessage m = {kBaldurLiftMagic, w, h, keys, first, rows, shift, flags};
    gBytes.assign(sizeof m + rows * w * 4, 0);
    memcpy(gBytes.data(), &m, sizeof m);
    std::vector<uint32_t> want = gWant;
    want.resize(size_t(keys) * w);
    for (uint32_t i = 0; i < rows * w; ++i) want[first * w + i] = rng();
    if (rows) memcpy(gBytes.data() + sizeof m, want.data() + first * w, rows * w * 4);
    gBytes.resize(size_t(int64_t(gBytes.size()) + more));
    struct uio u = {gBytes.data(), user_ssize_t(gBytes.size()), fault, false};
    const int error = gNode->d_write(0, &u, 0);
    if (!error && keys) gWant = want;
    if (!error) CHECK(!uio_resid(&u));
    if (gGot.layer) CHECK(!memcmp(gGot.layer, gWant.data(), gWant.size() * 4));             // whatever happened: what is shown is what was sent last
    return error;
}
static int open() { return gNode->d_open(0, 0, 0, nullptr); }
static void close() { gNode->d_close(0, 0, 0, nullptr); gWant.clear(); }

int main(int count, char **arguments)
{
    if (count > 1) gWord = atoi(arguments[1]);
    baldur_lift_offer(kW, kH);
    CHECK(!gNode && gLog.empty());                                  // without the touch driver no keyboard that nobody can press
    baldur_panel_lift_fingers();
    baldur_lift_offer(kW, kH), baldur_lift_offer(kW, kH);
    CHECK(gNode && gSysctl && gLog.find("ready, 640x400, the keyboard may have 192 rows") != std::string::npos);
    BaldurLiftReady ready = {};
    sysctl_req ask = {nullptr, &ready, sizeof ready}, set = {&ready, &ready, sizeof ready};
    CHECK(!gSysctl->oid_handler(nullptr, nullptr, 0, &ask) && ready.width == kW && ready.height == kH && ready.most == 192 && ready.standard == (gWord != 0));
    CHECK(gSysctl->oid_handler(nullptr, nullptr, 0, &set) == EPERM);

    gThere = false;
    CHECK(open() == EPERM && gLog.find("refused") != std::string::npos);
    gThere = true, gCan = false;
    CHECK(open() == ENXIO);
    gCan = true;
    CHECK(tell(192, 0, 192, 192) == ENXIO && open() == 0 && open() == EBUSY);
    CHECK(tell(192, 0, 192, 192) == 0 && gAlive == 2 && gGot.keys == 192 && gGot.shift == 192 && !gGot.jump);
    for (int i = 0; i < 300; ++i) {
        const uint32_t what = rng() % 12, keys = 16 + rng() % 12 * 16, f = rng() % (gKeys / 16) * 16, r = 16 + rng() % ((gKeys - f) / 16) * 16;
        if (what < 6) CHECK(tell(gKeys, f, r, gGot.shift <= gKeys ? gGot.shift : 0) == 0 && gGot.first == f && gGot.rows == r);
        else if (what < 8) CHECK(tell(keys, 0, keys, keys, kBaldurLiftJump) == 0 && gGot.jump);
        else if (what == 8) CHECK(tell(0, 0, 0, 0) == 0 && gGot.keys == 0);
        else if (what == 9) CHECK(tell(gKeys, f, r, 0, 0, int64_t(sizeof(BaldurLiftMessage)) + rng() % (r * kW * 4)) == EFAULT);     // its memory ends in the middle
        else if (what == 10) {
            gBusy = true;
            CHECK(tell(gKeys, f, r, 0) == EAGAIN);
            gBusy = false;
        }
        else CHECK(tell(gKeys, 0, 0, 0) == 0);                      // only the picture moves
    }
    CHECK(gAlive == 2);
    const uint32_t calls = gGot.calls;
    CHECK(tell(gKeys, 0, 16, 0, 0, INT64_MAX, 4) == EINVAL && tell(gKeys, 0, 16, 0, 0, INT64_MAX, -4) == EINVAL && tell(208, 0, 208, 0) == EINVAL);
    CHECK(tell(gKeys, 0, 16, 0, 0, 8) == EFAULT && tell(gKeys, 0, 16, 0, 0, INT64_MAX, 0, kH, kW) == EINVAL);
    struct uio little = {gBytes.data(), 12, 12, false};
    CHECK(gNode->d_write(0, &little, 0) == EINVAL && gNode->d_read(0, &little, 0) == EINVAL && gGot.calls == calls);

    // The fingers: one report for one read, a wait when there is none, nothing left over for the next program.
    static uint8_t one[kBaldurLiftReport] = {1, 7, 1}, two[kBaldurLiftReport] = {1, 4, 1};
    const auto read = [](uint8_t *into, int flags) { struct uio u = {reinterpret_cast<char *>(into), 100, 100, true}; const int e = gNode->d_read(0, &u, flags); return e ? e : u.left == 39 ? 0 : -1; };
    uint8_t got[100];
    CHECK(read(got, IO_NDELAY) == EAGAIN && baldur_panel_lift_touch(one) && baldur_panel_lift_touch(two));
    CHECK(!read(got, 0) && !memcmp(got, one, sizeof one) && !read(got, 0) && !memcmp(got, two, sizeof two));
    gAsleep = [] { CHECK(baldur_panel_lift_touch(one)); return int(THREAD_AWAKENED); };
    CHECK(!read(got, 0) && !memcmp(got, one, sizeof one));
    gAsleep = [] { return int(THREAD_INTERRUPTED); };
    CHECK(read(got, 0) == EINTR && baldur_panel_lift_touch(one));
    close();
    CHECK(!baldur_panel_lift_touch(one) && open() == 0 && read(got, IO_NDELAY) == EAGAIN);
    close();
    CHECK(!gAlive && !gUsed && tell(192, 0, 192, 192) == ENXIO);
    close();

    // Memory runs out; macOS's picture gets another size.
    CHECK(open() == 0);
    gFail = 1;
    CHECK(tell(64, 0, 64, 64) == ENOMEM && !gAlive && tell(64, 0, 16, 64) == EINVAL && tell(64, 0, 64, 64) == 0 && gAlive == 2);
    baldur_lift_offer(kW / 2, kH);
    CHECK(tell(64, 0, 64, 64) == EINVAL && tell(64, 0, 16, 64, 0, INT64_MAX, 0, kW / 2) == EINVAL);
    gWant.clear();
    CHECK(tell(64, 0, 64, 64, 0, INT64_MAX, 0, kW / 2) == 0 && gAlive == 2 && gUsed);
    close();
    CHECK(!gAlive && !gUsed);
    puts("ok");
}
