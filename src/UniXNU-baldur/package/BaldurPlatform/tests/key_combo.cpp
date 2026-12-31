// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: c++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined -I.. key_combo.cpp -o key_combo && ./key_combo
// The two keys through KeyCombo.h and PowerKey.h as BaldurButtons.cpp puts them together, a look every 20 ms.
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include "KeyCombo.h"
using namespace baldur_buttons;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
constexpr uint8_t P = kKeyPower, U = kKeyVolumeUp, D = kKeyVolumeDown;

struct Run {
    KeyCombo combo;
    PowerKey power;
    bool lit = true;
    uint64_t now = 1000;
    unsigned shots = 0, shorts = 0, longs = 0, downs = 0, ups = 0, downMs = 0, firstDown = 0;
    uint8_t sent = 0;
    Run &hold(uint8_t keys, unsigned ms)
    {
        for (unsigned t = 0; t < ms; t += 20, now += 20) {
            const ComboStep step = combo.update(keys, lit, now);
            if (step.shot) power.forget(), ++shots;
            const uint8_t left = uint8_t(step.keys | (step.pulse ? D : 0));
            const auto act = power.update(left & P, now);
            shorts += act == PowerKey::Act::Short;
            longs += act == PowerKey::Act::Long;
            const uint8_t report = uint8_t((left & ~P) | (power.reported() ? P : 0));
            if (report & ~sent & D) ++downs, firstDown = unsigned(now - 1000);
            if (report & ~sent & U) ++ups;
            if (report & D) downMs += 20;
            sent = report;
        }
        return *this;
    }
    bool rest() {hold(0, 100); return !sent && !combo.busy() && !power.busy();}
};
int main()
{
    // the chord, whichever is first and whichever is let go first
    for (uint8_t first : {P, D}) for (uint8_t last : {P, D}) for (unsigned apart : {0u, 40u, 140u}) {
        Run r;
        r.hold(first, apart).hold(P | D, 200).hold(last, 300);
        CHECK(r.rest() && r.shots == 1 && !r.shorts && !r.longs && !r.downs);
        r.hold(P, 100);                                 // and the power key is itself again
        CHECK(r.rest() && r.shorts == 1 && r.shots == 1);
    }
    {Run r; r.hold(P, 200).hold(P | D, 200); CHECK(r.rest() && !r.shots && r.shorts == 1 && r.downs == 1);}      // too far apart: what each means alone
    {Run r; r.hold(D, 300).hold(P | D, 200); CHECK(r.rest() && !r.shots && r.shorts == 1 && r.downs == 1);}
    {Run r; r.hold(P | D, 1500); CHECK(r.rest() && !r.shots && !r.shorts && r.longs == 1 && !r.downs);}            // held: macOS's window for the power key
    {Run r; r.hold(P | D, 100).hold(P | D | U, 100); CHECK(r.rest() && !r.shots && r.ups == 1);}                   // a third key: none of it
    {Run r; r.hold(D, 60); CHECK(r.rest() && r.downs == 1 && r.downMs == 20 && !r.shots);}                         // a short press is not lost
    {Run r; r.hold(D, 1000); CHECK(r.rest() && r.downs == 1 && r.firstDown == 160 && r.downMs >= 800);}            // a long one 0.15 s late
    {Run r; r.hold(U, 60); CHECK(r.rest() && r.ups == 1 && r.shots == 0);}                                         // never late
    {Run r; r.hold(U, 100).hold(U | D, 100); CHECK(r.rest() && r.ups == 1 && r.downs == 1);}
    {Run r; r.hold(P, 100); CHECK(r.rest() && r.shorts == 1);}
    {Run r; r.lit = false; r.hold(P | D, 200); CHECK(r.rest() && !r.shots && r.shorts == 1);}                      // in the dark: the power key
    {Run r; r.hold(D, 60); r.lit = false; r.hold(D, 40).hold(0, 40); CHECK(r.rest() && r.downs == 1);}             // dark in the middle of a press
    {Run r; r.hold(P | D, 100); r.lit = false; r.hold(P | D, 100); CHECK(r.rest() && !r.shots && r.shorts == 1);}
    {Run r; for (int i = 0; i < 5; ++i) r.hold(P | D, 120).hold(0, 60); CHECK(r.rest() && r.shots == 5 && !r.shorts);}
    {Run r; r.hold(P | D, 100).hold(P, 40); r.lit = false; r.hold(P, 1500); CHECK(r.rest() && r.shots == 1 && !r.shorts && !r.longs);}     // dark after the picture, power still down
    {Run r; r.hold(P | D, kLongPressMs).hold(P, 600); CHECK(r.rest() && !r.shots && r.longs == 1 && !r.downs);}      // volume down let go just as the press gets long
    std::puts("all passed");
}
