// The panel's profile against ColorSync itself: clang -fobjc-arc -I../menu -o /tmp/t panel_profile.m -framework AppKit -framework ColorSync && /tmp/t
#import <AppKit/AppKit.h>
#import <ColorSync/ColorSync.h>
#include "PanelProfile.h"
static int bad;
static void near(const char *what, double got, double want, double by) { if (fabs(got - want) > by) { printf("BAD %s: %.4f instead of %.4f\n", what, got, want); ++bad; } }
static CGColorSpaceRef space(PanelColours c) {
    uint8_t icc[kPanelProfileBytes];
    panel_profile_write(icc, &c, 2026, 12, 23);
    NSData *data = [NSData dataWithBytes:icc length:sizeof icc];
    CFErrorRef error = NULL, warning = NULL;
    ColorSyncProfileRef p = ColorSyncProfileCreate((__bridge CFDataRef)data, &error);
    if (!p || !ColorSyncProfileVerify(p, &error, &warning)) { printf("BAD profile: %s\n", [[(__bridge NSError *)error description] UTF8String]); ++bad; }
    if (warning) printf("warning: %s\n", [[(__bridge NSError *)warning description] UTF8String]);
    return CGColorSpaceCreateWithICCData((__bridge CFDataRef)data);
}
static void through(CGColorSpaceRef from, CGColorSpaceRef to, const CGFloat in[3], CGFloat out[3]) {
    CGFloat v[4] = {in[0], in[1], in[2], 1};
    CGColorRef a = CGColorCreate(from, v), b = CGColorCreateCopyByMatchingToColorSpace(to, kCGRenderingIntentRelativeColorimetric, a, NULL);
    memcpy(out, CGColorGetComponents(b), 3 * sizeof(CGFloat));
    CGColorRelease(a); CGColorRelease(b);
}
int main(void) { @autoreleasepool {
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB), p3 = CGColorSpaceCreateWithName(kCGColorSpaceDisplayP3);
    // Given P3's or sRGB's own primaries, a colour of that space must come out as it went in (the curves differ: only 0 and 1 are compared).
    PanelColours likeP3 = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 2.2}, likeS = {0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 2.2};
    PanelColours panel = {0.6806640625, 0.3134765625, 0.26953125, 0.6875, 0.1396484375, 0.0556640625, 2.2};
    CGColorSpaceRef a = space(likeP3), b = space(likeS), c = space(panel);
    for (int i = 0; i < 8; ++i) {
        CGFloat in[3] = {i & 1, i >> 1 & 1, i >> 2 & 1}, out[3];
        through(p3, a, in, out);
        for (int k = 0; k < 3; ++k) near("P3 primaries", out[k], in[k], 0.012);
        through(srgb, b, in, out);
        for (int k = 0; k < 3; ++k) near("sRGB primaries", out[k], in[k], 0.012);
    }
    CGFloat red[3] = {1, 0, 0}, grey[3] = {0.5, 0.5, 0.5}, white[3] = {1, 1, 1}, out[3];
    through(srgb, c, red, out);
    printf("sRGB red on the panel: %.0f %.0f %.0f\n", out[0] * 255, out[1] * 255, out[2] * 255);
    near("sRGB red", out[0] * 255, 231, 3); near("sRGB red", out[1] * 255, 55, 4); near("sRGB red", out[2] * 255, 38, 5);
    through(srgb, c, white, out);
    for (int k = 0; k < 3; ++k) near("white", out[k], 1, 0.003);
    through(srgb, c, grey, out);
    for (int k = 0; k < 3; ++k) near("grey", out[k], pow(0.21404, 1 / 2.2), 0.003);
    if (!panel_colours_plausible(&panel) || !panel_colours_plausible(&likeS)) { puts("BAD plausible"); ++bad; }
    PanelColours nothing = {0, 0, 0, 0, 0, 0, 2.2}, line = {0.6, 0.3, 0.4, 0.2, 0.5, 0.25, 2.2};
    if (panel_colours_plausible(&nothing) || panel_colours_plausible(&line)) { puts("BAD implausible"); ++bad; }
    puts(bad ? "FAILED" : "panel profile: all passed");
    return bad != 0;
} }
