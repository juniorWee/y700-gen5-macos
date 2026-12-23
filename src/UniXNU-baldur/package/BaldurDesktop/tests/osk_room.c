// clang -fsanitize=undefined -I../osk -o /tmp/t osk_room.c && /tmp/t
#include <stdio.h>
#include <stdlib.h>
#include "BaldurRoom.h"
static int bad;
static void want(int ok, const char *what) { if (!ok) printf("BAD %s\n", what), ++bad; }
int main(void) {
    OskBox to;
    const double top = 32, limit = 560;                       // of 950
    want(osk_make_room((OskBox){100, 100, 800, 600}, (OskBox){120, 200, 1, 20}, top, limit, true, &to) == OskRoomEnough && to.y == 100, "visible: nothing moves");
    want(osk_make_room((OskBox){100, 200, 800, 600}, (OskBox){120, 560, 1, 20}, top, limit, true, &to) == OskRoomMade && to.y == 170 && to.h == 600, "moves up just enough");
    // a chat's line at the lower edge of a window as high as the desktop: it cannot go up, so it ends above the keyboard
    want(osk_make_room((OskBox){0, 32, 1500, 900}, (OskBox){20, 890, 900, 30}, top, limit, true, &to) == OskRoomMade && to.y == 32 && to.h == 528, "becomes lower");
    want(osk_make_room((OskBox){0, 32, 1500, 900}, (OskBox){20, 890, 900, 30}, top, limit, false, &to) == OskRoomNone, "fixed size");
    want(osk_make_room((OskBox){0, 300, 500, 400}, (OskBox){20, 660, 400, 30}, top, limit, false, &to) == OskRoomMade && to.y == 160, "a dialog moves");
    want(osk_make_room((OskBox){0, 10, 500, 900}, (OskBox){20, 600, 400, 30}, top, 150, true, &to) == OskRoomNone, "no room at all");
    srand(1);
    for (int i = 0; i < 200000; ++i) {
        const OskBox w = {0, rand() % 700, 500, 100 + rand() % 900};
        OskBox m = {0, w.y + rand() % 900, 10, 10 + rand() % 60};
        if (m.y + m.h > w.y + w.h) m.y = w.y + w.h - m.h;
        const bool resizable = rand() & 1;
        const OskRoom r = osk_make_room(w, m, top, limit, resizable, &to);
        if (r == OskRoomEnough) want(to.y == w.y && to.h == w.h, "enough changes nothing");
        if (r != OskRoomMade) continue;
        want(to.y <= w.y && (to.y >= top || to.y == w.y) && to.h <= w.h && to.h >= (w.h < OskRoomLeast ? w.h : OskRoomLeast), "in bounds");
        if (to.h == w.h) want(m.y + m.h - (w.y - to.y) <= limit, "above the keyboard");
        else want(resizable && to.y + to.h <= limit + 0.001, "ends above the keyboard");
        if (bad > 5) break;
    }
    want(osk_same_box((OskBox){1, 2, 3, 4}, (OskBox){2, 1, 3, 4}) && !osk_same_box((OskBox){1, 2, 3, 4}, (OskBox){1, 6, 3, 4}), "same");
    puts(bad ? "FAILED" : "room: all passed");
    return bad != 0;
}
