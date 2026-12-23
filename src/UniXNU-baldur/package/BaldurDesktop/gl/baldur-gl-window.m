// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-gl-window: OpenGL in windows, two ways: as games do it (NSOpenGLContext on a view, like GLFW and SDL) and NSOpenGLView.
// A small window at the bottom left for about two seconds; ends by itself within 20.
//   baldur-gl-window --colours   reads the far corner of every frame back, a wrong colour counts. Without it (a driver that has no GPU behind
//                                it, work/drivers/opengl/tests/rig.sh) only an incomplete framebuffer or an OpenGL error does.
// Inside a login session only. The last line is the verdict; status 0 fine, 1 something is wrong.
#define GL_SILENCE_DEPRECATION 1
#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED 1
#pragma clang diagnostic ignored "-Wdeprecated-declarations"   // games use exactly these
#import <Cocoa/Cocoa.h>
#import <OpenGL/gl3.h>
#import <OpenGL/OpenGL.h>
static int bad, colours;
static void pump(double s) {[[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:s]];}
static void frame(NSOpenGLContext *c, const char *how, int k, int wide, int high)
{
    [c makeCurrentContext];
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glViewport(0, 0, wide, high);
    glClearColor(k & 1, 0.5, 0.25, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    unsigned char p[4] = {};
    glReadPixels(wide - 1, high - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);      // the far corner: the picture has the window's size
    const BOOL right = abs(p[0] - (k & 1 ? 255 : 0)) < 3 && abs(p[1] - 128) < 3 && abs(p[2] - 64) < 3;
    const GLenum error = glGetError();
    [c flushBuffer];
    printf("%s frame %d: framebuffer %s, corner %02x%02x%02x %s, error %#x\n", how, k, status == GL_FRAMEBUFFER_COMPLETE ? "complete" : "NOT COMPLETE", p[0], p[1], p[2],
           right ? "right" : "WRONG", error);
    fflush(stdout);
    if (status != GL_FRAMEBUFFER_COMPLETE || error || (colours && !right)) bad = 1;
}
int main(int count, char **words)
{
    colours = count > 1 && !strcmp(words[1], "--colours");
    alarm(20);
    @autoreleasepool {
        id<NSObject> awake = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated reason:@"OpenGL in windows"];
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        NSOpenGLPixelFormatAttribute wish[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, NSOpenGLPFADepthSize, 24, NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion3_2Core, 0};
        NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:wish];
        for (int way = 0; way < 2; ++way) {
            const char *how = way ? "NSOpenGLView" : "game";
            NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(40, 40, 160, 120) styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
            w.releasedWhenClosed = NO;
            NSView *view = w.contentView;
            if (way) w.contentView = view = [[NSOpenGLView alloc] initWithFrame:NSMakeRect(0, 0, 160, 120) pixelFormat:format];
            NSOpenGLContext *c = way ? [(NSOpenGLView *)view openGLContext] : [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
            [w orderBack:nil];
            if (!way) [c setView:view];
            pump(0.1);                                                          // NSOpenGLView has its framebuffer only after the first turn
            [c makeCurrentContext];
            printf("%s: %s, OpenGL %s\n", how, glGetString(GL_RENDERER), glGetString(GL_VERSION));
            const double s = way ? w.backingScaleFactor : 1;
            for (int k = 0; k < 6; ++k) frame(c, how, k, 160 * (way && view.wantsBestResolutionOpenGLSurface ? s : 1), 120), pump(0.05);
            [w setContentSize:NSMakeSize(240, 180)];
            pump(0.1);
            [c update];
            for (int k = 6; k < 10; ++k) frame(c, how, k, 240, 180), pump(0.05);
            [c clearDrawable];
            [w close];
            pump(0.1);
        }
        [NSProcessInfo.processInfo endActivity:awake];
        printf("verdict: %s\n", bad ? "something is WRONG" : "windows work");
    }
    return bad;
}
