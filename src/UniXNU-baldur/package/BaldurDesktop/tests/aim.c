// clang -fsanitize=undefined -o /tmp/t aim.c && /tmp/t
#include <stdio.h>
#include "../pace/Aim.h"
static int bad;
static void want(int ok, const char *what) { if (!ok) printf("BAD %s\n", what), ++bad; }
int main(void)
{
    const AimBox safari = {30, 40, 1230, 780};
    double x = -1;
    want(aim_column(safari, 200, 660, NULL, 0, &x) && x == 645, "nothing in front: the middle");
    const AimBox settings = {370, 135, 740, 715};       // as in round 171: over the middle
    want(aim_column(safari, 200, 660, &settings, 1, &x) && x < 364 && x > 340, "beside the window in front, on the nearer side");
    const AimBox right = {770, 135, 740, 715};          // as in round 241
    want(aim_column(safari, 200, 660, &right, 1, &x) && x == 645, "a window at the side changes nothing");
    const AimBox above = {370, 40, 740, 100};
    want(aim_column(safari, 200, 660, &above, 1, &x) && x == 645, "nor one above the finger's way");
    const AimBox both[] = {{0, 0, 700, 900}, {600, 0, 900, 900}};
    x = 5;
    want(!aim_column(safari, 200, 660, both, 2, &x) && x == 5, "covered everywhere: says so");
    want(!aim_column((AimBox){0, 0, 60, 300}, 50, 250, NULL, 0, &x), "a window narrower than its edges");
    puts(bad ? "aim: FAILED" : "aim: ok");
    return bad != 0;
}
