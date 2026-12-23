// SPDX-License-Identifier: BSD-2-Clause-Patent
// PanelHold.h and .cpp with the sensor's turn, the pen's report and a tool that does what baldur-rotated does: whatever way the tablet is held,
// the desktop ends up the right way round, by one turn of one side.
//   xcrun clang++ -std=c++20 -O1 -fsanitize=address,undefined -Wall -Wextra -DBALDUR_HOLD_API -Ipackage/BaldurGopDisplay/tests/stub_hold \
//       package/BaldurGopDisplay/tests/panel_hold.cpp -o /tmp/hold && /tmp/hold
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include "../PanelHold.cpp"
#include "../PanelTurn.h"
#include "../../BaldurSensors/BaldurSensorsTurn.h"
#include "../../BaldurTouch/PenReport.h"
#define CHECK(ok) do {if (!(ok)) {printf("FAILED line %d: %s\n", __LINE__, #ok); exit(1);} ++checks;} while (0)
static unsigned long checks;

static void (*meanwhile)();
static uint32_t argument, driver = 90, flips;                       // driver: what PanelTurn.cpp turns by
extern "C" int PE_parse_boot_argn(const char *name, void *out, int) {CHECK(!strcmp(name, "baldur-portrait")); memcpy(out, &argument, 4); return 1;}
extern "C" void testLog(const char *, ...) {}
extern "C" uint32_t baldur_panel_turn(void) {return driver;}
extern "C" void baldur_panel_turn_request(uint32_t turn, bool fromSensor)
{
    CHECK(fromSensor && (turn == 90 || turn == 270));               // 0 would mean "the other way round"
    flips += turn != driver;
    driver = turn;
    if (meanwhile) {auto f = meanwhile; meanwhile = nullptr; f();}  // the other one, while the picture is being turned over
}

static void tell(const char *name, OSObject &&value) {OSDictionary d; d.all[name] = &value; CHECK(baldur_panel_hold_told(&d));}
static IOService service;
static uint32_t macTurns;
// What baldur-rotated does with what the service says (rotate/baldur-rotated.m, follow()).
static void tool()
{
    for (int i = 0; i < 3; ++i) {
        const uint32_t up = service.properties.count("BaldurHeld") ? service.properties["BaldurHeld"] : baldur_hold::kUnknown;
        if (!service.properties["BaldurFollows"] || up == baldur_hold::kUnknown) return;
        const uint32_t now = service.properties["BaldurDesktop"], wanted = baldur_hold::desktopFor(up, service.properties["BaldurTurn"], now);
        if (wanted == now) return;
        ++macTurns;
        tell("BaldurDesktop", OSNumber(wanted));
    }
    CHECK(!"the tool never comes to an end");
}

int main()
{
    using namespace baldur_hold;
    // The angles. A point of the panel on the desktop: by the driver, then by macOS, is by the sum of both.
    std::mt19937 dice(700);
    for (int n = 0; n < 200000; ++n) {
        constexpr int32_t w = 1904, h = 3040;
        const int32_t px = int32_t(dice() % w), py = int32_t(dice() % h);
        const uint32_t turn = dice() % 2 ? 90 : 270, desktop = dice() % 4 * 90;
        int32_t ax = px, ay = py, bx = px, by = py, cx = px, cy = py;
        point(turn, w, h, ax, ay);
        baldur_turn::point(turn, w, h, bx, by);
        CHECK(ax == bx && ay == by);                                // the same as PanelTurn.h's
        point(desktop, h, w, ax, ay);
        point(shown(turn, desktop), w, h, cx, cy);
        CHECK(ax == cx && ay == cy);
        CHECK(ax >= 0 && ay >= 0 && ax < (desktop % 180 ? w : h) && ay < (desktop % 180 ? h : w));
    }
    // CGDisplayRotation: "what was the physical bottom of the display is now the left side, and what was the physical top is now the right side".
    int32_t x = 1000, y = 1903;
    point(90, 3040, 1904, x, y);
    CHECK(x == 0 && y == 1000);
    // Every state and every way to hold it: one of the two sides turns, once.
    for (uint32_t turn : {90u, 270u}) for (uint32_t desktop = 0; desktop < 360; desktop += 90) for (uint32_t up = 0; up < 360; up += 90) {
        const uint32_t t = turnFor(up, desktop), d = desktopFor(up, turn, desktop);
        CHECK(t ? shown(t, desktop) == up && d == desktop : d != desktop && shown(turn, d) == up);
    }
    CHECK(!turnFor(kUnknown, 0) && !turnFor(0, 0) && turnFor(90, 0) == 90 && turnFor(270, 0) == 270 && desktopFor(kUnknown, 90, 180) == 180);
    CHECK(desktopFor(0, 90, 0) == 270 && desktopFor(0, 0, 0) == 0);

    // The sensor in four directions.
    constexpr int32_t G = 9807;
    baldur_sensors::Turn t;
    t.four = true;
    CHECK(t.held(-G, 0, 0) == 90 && t.held(G, 0, 0) == 270 && t.held(0, G, 0) == 360 && t.held(0, -G, 0) == 180);
    CHECK(!t.held(0, 0, G) && !t.held(3000, 500, 9300) && !t.held(0, 3400, 9200) && t.held(0, 3600, 9100) == 360);
    CHECK(!t.held(-7000, 6900, 0) && !t.held(6900, -7000, 0) && t.held(-8100, 5600, 0) == 90 && t.held(5600, 8100, 0) == 360);
    for (int a = 0; a < 3600; ++a) {                                // once round: never two answers next to each other without a silent part between
        const double r = a * 3.14159265358979 / 1800, s = (a + 1) * 3.14159265358979 / 1800;
        const uint32_t p = t.held(int32_t(G * __builtin_sin(r)), int32_t(G * __builtin_cos(r)), 0), q = t.held(int32_t(G * __builtin_sin(s)), int32_t(G * __builtin_cos(s)), 0);
        CHECK(p == q || !p || !q);
    }
    t.flip = true;
    CHECK(t.held(-G, 0, 0) == 270 && t.held(0, G, 0) == 360);
    t.flipUpright = true;
    CHECK(t.held(0, G, 0) == 180 && t.held(0, -G, 0) == 360);

    // The pen: where the tip is and where it leans, in every direction.
    baldur_pen::Sample pen;
    pen.x = 1000, pen.y = 2000, pen.pressure = 9, pen.distance = 1, pen.tiltX = 10, pen.tiltY = -20;       // near the top left corner, leaning right and up
    const struct {uint32_t angle; bool right, below; int tx, ty;} want[] = {{0, false, false, 10, -20}, {90, true, false, 20, 10}, {180, true, true, -10, 20}, {270, false, true, -20, -10}};
    for (const auto &c : want) {
        uint8_t r[baldur_pen::kReport];
        baldur_pen::pack(pen, baldur_pen::kInRange, c.angle, r);
        const int32_t ux = r[2] | r[3] << 8, uy = r[4] | r[5] << 8;
        CHECK((ux > 16384) == c.right && (uy > 16384) == c.below && int8_t(r[8]) == c.tx && int8_t(r[9]) == c.ty);
    }

    // Off: nothing of it, and the service shows nothing.
    IOService bare;
    baldur_panel_hold_publish(&bare);
    OSDictionary none;
    CHECK(!baldur_panel_portrait() && !baldur_panel_hold_told(&none) && bare.properties.empty() && !bare.messages);
    argument = 1;
    gPortrait = kUnknown;                                           // as if started again
    baldur_panel_hold_publish(&service);
    CHECK(!service.properties.count("BaldurHeld"));
    tell("BaldurHeldAs", OSNumber(90));
    CHECK(service.properties.count("BaldurHeld"));
    tell("BaldurHeldAs", OSNumber(360));                            // nobody has said anything yet
    CHECK(!service.properties.count("BaldurHeld"));
    service = IOService();
    gService = nullptr;
    baldur_panel_held(180);                                         // before there is a service: kept
    baldur_panel_hold_publish(&service);
    CHECK(baldur_panel_portrait() && service.properties["BaldurPortrait"] && service.properties["BaldurFollows"] && service.properties["BaldurHeld"] == 180);
    CHECK(!baldur_panel_hold_told(&none) && driver == 90 && !flips);
    // Without the tool: left or right edge up turns the picture over, upright leaves it. As without the argument.
    for (uint32_t up : {270u, 0u, 180u, 270u, 90u, 0u, 90u}) {
        baldur_panel_held(up);
        CHECK(up % 180 ? driver == up : driver == 270 || driver == 90);
    }
    CHECK(flips == 2 && driver == 90);
    meanwhile = [] {gSensed = 270;};                                // turned further, and the other thread has not come to it yet
    driver = 270;
    baldur_panel_held(90);
    CHECK(driver == 270 && !meanwhile);
    baldur_panel_held(90);
    // With it, turned at random, and now and then locked, turned over by hand or by macOS's settings.
    for (int n = 0; n < 200000; ++n) {
        const uint32_t up = dice() % 4 * 90, was = service.properties["BaldurHeld"], before = flips + macTurns, messages = service.messages;
        const bool right = baldur_panel_shown() == was;
        baldur_panel_held(up);
        CHECK(service.messages > messages);
        tool();
        CHECK(baldur_panel_shown() == up && service.properties["BaldurTurn"] == driver && (driver == 90 || driver == 270));
        CHECK(!right || flips + macTurns - before == (up != was));
        if (n % 7 == 0) {
            tell("BaldurTurnBySensor", OSBoolean(false));
            const uint32_t still = baldur_panel_shown(), edge = dice() % 4 * 90;
            baldur_panel_held(edge);
            tool();
            CHECK(baldur_panel_shown() == still && !service.properties["BaldurFollows"]);
            if (n % 14 == 0) tell("BaldurDesktop", OSNumber(dice() % 4 * 90));             // System Settings
            tell("BaldurTurnBySensor", OSBoolean(true));
            tool();
            CHECK(baldur_panel_shown() == edge);
        }
        if (n % 11 == 0) driver = 360 - driver;                     // "Turn the Picture Upside Down": stays until the tablet is turned
        if (n % 13 == 0) {                                          // a test: the sensor counts again afterwards
            const uint32_t as = dice() % 4 * 90, real = dice() % 4 * 90;
            tell("BaldurHeldAs", OSNumber(as));
            tool();
            CHECK(baldur_panel_shown() == as);
            baldur_panel_held(real);
            CHECK(baldur_panel_shown() == as);
            tell("BaldurHeldAs", OSNumber(360));
            tool();
            CHECK(baldur_panel_shown() == real);
        }
        tell("BaldurDesktop", OSNumber(45));                        // not an angle
        CHECK(isAngle(baldur_panel_desktop()));
    }
    printf("all passed: %lu checks\n", checks);
}
