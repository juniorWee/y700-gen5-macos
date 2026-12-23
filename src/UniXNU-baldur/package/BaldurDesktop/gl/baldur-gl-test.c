// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-gl-test: does OpenGL work, and does the GPU do it? No window, no sound, ends by itself within 20 seconds.
//
//   baldur-gl-test                 all checks, one line each, and a verdict as the last line
//   baldur-gl-test --only NAME     one check (may be given more than once)
//   baldur-gl-test --software      the same with Apple's software renderer, for comparison
//   baldur-gl-test --list          the names
//   baldur-gl-test --blind         does not look at the pixels: for a driver without a GPU behind it. Proves only that nothing breaks
//
// Every check runs in a process of its own (this program started again; after a plain fork() Metal and CoreFoundation do not work), so
// a crash or a hang costs that one line only and is reported as such. It has to run inside a login session: CGL asks WindowServer which
// accelerator belongs to which display. As root: launchctl asuser <uid> sudo -u <user> baldur-gl-test
//
// Exit status: 0 everything right on the GPU, 1 something failed, 2 everything right but only on the processors, 3 no OpenGL at all.
//
// Build: xcrun clang -target arm64e-apple-macos14.0 -O2 -Wall -Wextra -Werror baldur-gl-test.c -o baldur-gl-test
//            -framework OpenGL -framework IOSurface -framework IOKit -framework CoreFoundation
#define GL_SILENCE_DEPRECATION 1
#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED 1
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurface.h>
#include <OpenGL/CGLIOSurface.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/gl3.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { kSide = 64, kTotalSeconds = 19, kCheckSeconds = 8 };

static bool gSoftware;          // --software
static bool gBlind;             // --blind
static bool gOnGpu;             // the context of this check belongs to a hardware renderer
static char gSaid[1024];        // what a passed check has to tell

static double now(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

// ---------------------------------------------------------------- in the child

__attribute__((noreturn, format(printf, 1, 2))) static void fail(const char *format, ...) {
    char text[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    printf("@FAIL %s\n", text);
    fflush(stdout);
    _exit(1);
}

#define WRONG(...) do { if (!gBlind) fail(__VA_ARGS__); } while (0)     // a wrong picture or number, as against an error

__attribute__((format(printf, 1, 2))) static void say(const char *format, ...) {
    const size_t used = strlen(gSaid);
    va_list args;
    va_start(args, format);
    vsnprintf(gSaid + used, sizeof gSaid - used, format, args);
    va_end(args);
}

static void glOk(const char *what) {
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) fail("%s: glGetError 0x%04x", what, error);
}

// A context without any drawable. profile 0: what programs from before 10.7 get, OpenGL 2.1.
static CGLContextObj context(int profile) {
    CGLPixelFormatObj format = NULL;
    GLint count = 0;
    CGLError error = kCGLNoError;
    for (int attempt = gSoftware ? 1 : 0; attempt < 2 && !format; ++attempt) {
        CGLPixelFormatAttribute want[24];
        int n = 0;
        if (gSoftware) {
            want[n++] = kCGLPFARendererID;
            want[n++] = (CGLPixelFormatAttribute)kCGLRendererGenericFloatID;
        } else if (attempt == 0) {
            want[n++] = kCGLPFAAccelerated;
        }
        want[n++] = kCGLPFAColorSize;
        want[n++] = (CGLPixelFormatAttribute)24;
        want[n++] = kCGLPFAAllowOfflineRenderers;
        if (profile) {
            want[n++] = kCGLPFAOpenGLProfile;
            want[n++] = (CGLPixelFormatAttribute)profile;
        }
        want[n] = (CGLPixelFormatAttribute)0;
        error = CGLChoosePixelFormat(want, &format, &count);
        if (error != kCGLNoError) format = NULL;
        gOnGpu = format && attempt == 0;
    }
    if (!format) fail("CGLChoosePixelFormat: %s", error == kCGLNoError ? "no renderer fits" : CGLErrorString(error));
    CGLContextObj made = NULL;
    error = CGLCreateContext(format, NULL, &made);
    CGLDestroyPixelFormat(format);
    if (error != kCGLNoError || !made) fail("CGLCreateContext: %s", CGLErrorString(error));
    error = CGLSetCurrentContext(made);
    if (error != kCGLNoError) fail("CGLSetCurrentContext: %s", CGLErrorString(error));
    // The verdict needs to know who draws. The software renderer calls itself so.
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    if (renderer && strstr(renderer, "Software")) gOnGpu = false;
    return made;
}

static void checkContext(int profile, int major, int minor) {
    context(profile);
    const char *vendor = (const char *)glGetString(GL_VENDOR), *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION), *shading = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
    glOk("strings");
    if (!vendor || !renderer || !version || !shading) fail("glGetString answers nothing");
    int have[2] = {0, 0};
    if (sscanf(version, "%d.%d", &have[0], &have[1]) != 2) fail("version \"%s\"", version);
    say("%s | %s | OpenGL %s | GLSL %s", vendor, renderer, version, shading);
    if (have[0] < major || (have[0] == major && have[1] < minor)) fail("wanted at least %d.%d: %s", major, minor, gSaid);
}

static void checkLegacy(void) { checkContext(0, 2, 1); }
static void checkCore32(void) { checkContext(kCGLOGLPVersion_GL3_Core, 3, 2); }
static void checkCore41(void) { checkContext(kCGLOGLPVersion_GL4_Core, 4, 1); }

static void checkRegistry(void) {
    CFMutableDictionaryRef match = IOServiceMatching("IOAccelerator");
    io_iterator_t all = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &all) != KERN_SUCCESS) fail("IOServiceGetMatchingServices");
    int found = 0, named = 0;
    for (io_service_t one; (one = IOIteratorNext(all)); IOObjectRelease(one)) {
        io_name_t kind = "?";
        IOObjectGetClass(one, kind);
        char text[2][80] = {"none", "none"};
        const CFStringRef keys[2] = {CFSTR("IOGLBundleName"), CFSTR("MetalPluginName")};
        for (int i = 0; i < 2; ++i) {
            CFTypeRef value = IORegistryEntryCreateCFProperty(one, keys[i], kCFAllocatorDefault, 0);
            if (!value) continue;
            if (CFGetTypeID(value) == CFStringGetTypeID()) CFStringGetCString((CFStringRef)value, text[i], sizeof text[i], kCFStringEncodingUTF8);
            if (i == 0) ++named;
            CFRelease(value);
        }
        say("%s%s: IOGLBundleName %s, MetalPluginName %s", found++ ? "; " : "", kind, text[0], text[1]);
    }
    IOObjectRelease(all);
    if (!found) fail("no IOAccelerator in the registry");
    // Without the name CGL never looks for a hardware renderer; the checks that follow then show the processors' work.
    if (!named) say(" (CGL has the software renderer only)");
}

static void checkRenderers(void) {
    CGLRendererInfoObj info = NULL;
    GLint count = 0;
    const CGLError error = CGLQueryRendererInfo(0xffffffff, &info, &count);
    if (error != kCGLNoError || count < 1) fail("CGLQueryRendererInfo: %s, %d renderers", CGLErrorString(error), count);
    int fast = 0;
    for (GLint i = 0; i < count; ++i) {
        GLint id = 0, accelerated = 0, version = 0, memory = 0;
        CGLDescribeRenderer(info, i, kCGLRPRendererID, &id);
        CGLDescribeRenderer(info, i, kCGLRPAccelerated, &accelerated);
        CGLDescribeRenderer(info, i, kCGLRPMajorGLVersion, &version);
        CGLDescribeRenderer(info, i, kCGLRPVideoMemoryMegabytes, &memory);
        fast += accelerated ? 1 : 0;
        say("%s0x%x %s, OpenGL %d, %d MB", i ? "; " : "", id, accelerated ? "GPU" : "processors", version, memory);
    }
    CGLDestroyRendererInfo(info);
    gOnGpu = fast > 0;
}

// ---- drawing helpers. The entry points of the framebuffer objects are the same in 2.1 and in the core profiles here.

typedef struct { GLuint fbo, color, depth; } Target;

static Target target(GLenum internal, GLenum format, GLenum type, bool depth) {
    Target t = {0, 0, 0};
    glGenTextures(1, &t.color);
    glBindTexture(GL_TEXTURE_2D, t.color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, (GLint)internal, kSide, kSide, 0, format, type, NULL);
    glGenFramebuffers(1, &t.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.color, 0);
    if (depth) {
        glGenRenderbuffers(1, &t.depth);
        glBindRenderbuffer(GL_RENDERBUFFER, t.depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, kSide, kSide);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, t.depth);
    }
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) fail("framebuffer 0x%04x is incomplete: 0x%04x", internal, status);
    glViewport(0, 0, kSide, kSide);
    glOk("framebuffer");
    return t;
}

typedef struct { unsigned char c[4]; } Pixel;

static void readBack(Pixel *into) {
    memset(into, 0xa5, sizeof(Pixel) * kSide * kSide);      // a readback that writes nothing must not look like a clear
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, kSide, kSide, GL_RGBA, GL_UNSIGNED_BYTE, into);
    glOk("glReadPixels");
}

static bool near(Pixel have, Pixel want, int by) {
    for (int i = 0; i < 4; ++i)
        if (abs(have.c[i] - want.c[i]) > by) return false;
    return true;
}

static void expectPixel(const char *what, const Pixel *image, int x, int y, Pixel want, int by) {
    const Pixel have = image[y * kSide + x];
    if (!near(have, want, by))
        WRONG("%s: pixel %d,%d is %02x%02x%02x%02x, not %02x%02x%02x%02x", what, x, y, have.c[0], have.c[1], have.c[2], have.c[3],
             want.c[0], want.c[1], want.c[2], want.c[3]);
}

static GLuint shader(GLenum kind, const char *text) {
    const GLuint s = glCreateShader(kind);
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[400] = "";
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fail("shader: %s", log);
    }
    return s;
}

static GLuint program(const char *vertex, const char *fragment) {
    const GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, vertex));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fragment));
    glBindAttribLocation(p, 0, "at");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[400] = "";
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        fail("program: %s", log);
    }
    glUseProgram(p);
    glOk("program");
    return p;
}

static void corners(const float *xyz, int count) {
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * 3 * (size_t)count), xyz, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, NULL);
    glOk("vertices");
}

static void vertexArray(void) {     // the core profiles draw nothing without one
    GLuint array = 0;
    glGenVertexArrays(1, &array);
    glBindVertexArray(array);
}

static const char *kVertex120 = "#version 120\nattribute vec3 at; varying vec2 uv;\n"
                                "void main() { uv = at.xy * 0.5 + 0.5; gl_Position = vec4(at, 1.0); }\n";
static const char *kSample120 = "#version 120\nuniform sampler2D picture; varying vec2 uv;\n"
                                "void main() { gl_FragColor = texture2D(picture, uv); }\n";
static const char *kVertex410 = "#version 410 core\nin vec3 at; out vec2 uv;\n"
                                "void main() { uv = at.xy * 0.5 + 0.5; gl_Position = vec4(at, 1.0); }\n";
static const char *kSample410 = "#version 410 core\nuniform sampler2D picture; in vec2 uv; layout(location = 0) out vec4 color;\n"
                                "void main() { color = texture(picture, uv); }\n";
static const char *kPaint410 = "#version 410 core\nuniform vec4 paint; in vec2 uv; layout(location = 0) out vec4 color;\n"
                               "void main() { color = paint + vec4(0.0 * uv, 0.0, 0.0); }\n";
static const char *kPlace410 = "#version 410 core\nuniform vec4 place; in vec3 at; out vec2 uv;\n"
                               "void main() { uv = at.xy; gl_Position = vec4(at.xy * place.zw + place.xy, at.z, 1.0); }\n";

static const float kSquare[18] = {-1, -1, 0, 1, -1, 0, -1, 1, 0, -1, 1, 0, 1, -1, 0, 1, 1, 0};

static void clearAndRead(int profile) {
    context(profile);
    static const float colors[3][4] = {{1, 0, 0, 1}, {0, 0.5f, 1, 1}, {0.25f, 0.75f, 0.125f, 0.5f}};
    static Pixel image[kSide * kSide];
    target(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false);
    for (int i = 0; i < 3; ++i) {
        glClearColor(colors[i][0], colors[i][1], colors[i][2], colors[i][3]);
        glClear(GL_COLOR_BUFFER_BIT);
        readBack(image);
        Pixel want;
        for (int k = 0; k < 4; ++k) want.c[k] = (unsigned char)lrintf(colors[i][k] * 255);
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x) expectPixel("clear", image, x, y, want, 1);
    }
    // A part only: the scissor counts from the lower left corner.
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, kSide / 4, kSide / 2);
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    readBack(image);
    const Pixel white = {{255, 255, 255, 255}}, last = {{64, 191, 32, 128}};
    expectPixel("scissor, inside", image, 2, 2, white, 1);
    expectPixel("scissor, above", image, 2, kSide - 3, last, 1);
    expectPixel("scissor, right of it", image, kSide - 3, 2, last, 1);
    say("3 colours and a part, %d pixels each", kSide * kSide);
}

static void checkClear21(void) { clearAndRead(0); }
static void checkClear41(void) { clearAndRead(kCGLOGLPVersion_GL4_Core); }

// 4 x 4 texels, each its own colour; the origin of a texture is its lower left corner in OpenGL.
static Pixel texel(int x, int y) { return (Pixel){{(unsigned char)(40 + 60 * x), (unsigned char)(30 + 70 * y), (unsigned char)(200 - 50 * ((x + y) & 3)), 255}}; }

static void paintedTexture(void) {
    Pixel texels[16];
    for (int i = 0; i < 16; ++i) texels[i] = texel(i & 3, i >> 2);
    GLuint picture = 0;
    glGenTextures(1, &picture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, picture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glOk("texture");
}

// The triangle covers the picture's lower left half. Pixels on its long edge are left out: who owns them is the rasteriser's business.
static void expectTriangle(const char *what, const Pixel *image, Pixel outside) {
    int inside = 0;
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x) {
            const int sum = x + y;
            if (sum >= kSide - 2 && sum <= kSide) continue;
            if (sum < kSide) ++inside;
            expectPixel(what, image, x, y, sum < kSide ? texel(x * 4 / kSide, y * 4 / kSide) : outside, 1);
        }
    say("%s%d textured pixels right", gSaid[0] ? ", " : "", inside);
}

static void triangle(bool core) {
    context(core ? kCGLOGLPVersion_GL4_Core : 0);
    if (core) vertexArray();
    target(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false);
    const GLuint p = core ? program(kVertex410, kSample410) : program(kVertex120, kSample120);
    glUniform1i(glGetUniformLocation(p, "picture"), 0);
    paintedTexture();
    const float three[9] = {-1, -1, 0, 1, -1, 0, -1, 1, 0};
    corners(three, 3);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glOk("draw");
    static Pixel image[kSide * kSide];
    readBack(image);
    expectTriangle("triangle", image, (Pixel){{0, 0, 0, 255}});
}

static void checkTriangle21(void) { triangle(false); }
static void checkTriangle41(void) { triangle(true); }

// What programs from the nineties do: no shader, no buffer, a matrix, one vertex at a time. Quads and fans are not Metal primitives.
static void checkFixed21(void) {
    context(0);
    target(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, kSide, 0, kSide, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glShadeModel(GL_FLAT);
    glBegin(GL_QUADS);
    glColor3ub(255, 0, 0);
    glVertex2i(0, 0), glVertex2i(32, 0), glVertex2i(32, 32), glVertex2i(0, 32);
    glEnd();
    glBegin(GL_TRIANGLE_FAN);
    glColor3ub(0, 255, 0);
    glVertex2i(48, 16), glVertex2i(32, 0), glVertex2i(64, 0), glVertex2i(64, 32), glVertex2i(32, 32), glVertex2i(32, 0);
    glEnd();
    paintedTexture();
    glEnable(GL_TEXTURE_2D);
    glColor3ub(255, 255, 255);
    glTranslatef(0, 32, 0);
    glBegin(GL_TRIANGLE_STRIP);
    glTexCoord2f(0, 0), glVertex2i(0, 0);
    glTexCoord2f(1, 0), glVertex2i(64, 0);
    glTexCoord2f(0, 1), glVertex2i(0, 32);
    glTexCoord2f(1, 1), glVertex2i(64, 32);
    glEnd();
    glOk("glBegin");
    static Pixel image[kSide * kSide];
    readBack(image);
    for (int y = 1; y < 31; ++y)
        for (int x = 1; x < 63; ++x) {
            if (x == 31 || x == 32) continue;
            expectPixel(x < 32 ? "quad" : "fan", image, x, y, x < 32 ? (Pixel){{255, 0, 0, 255}} : (Pixel){{0, 255, 0, 255}}, 1);
        }
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 64; ++x) expectPixel("textured strip", image, x, y + 32, texel(x / 16, y / 8), 1);
    say("quads, a fan and a textured strip without a shader");
}

// Into a texture, from that texture into another one, a copy turned over, and the smallest step of its mipmaps.
static void checkFbo(void) {
    context(kCGLOGLPVersion_GL4_Core);
    vertexArray();
    const Target first = target(GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, false);
    const GLuint paint = program(kPlace410, kPaint410);
    corners(kSquare, 6);
    glClearColor(0.25f, 0.25f, 0.25f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform4f(glGetUniformLocation(paint, "place"), -0.5f, -0.5f, 0.5f, 0.5f);     // the lower left quarter
    glUniform4f(glGetUniformLocation(paint, "paint"), 2.0f, 0.5f, 0, 1);             // brighter than 1: only a float target keeps it
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glOk("first pass");
    float hdr[4] = {0, 0, 0, 0};
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_FLOAT, hdr);
    glOk("read floats");
    if (fabsf(hdr[0] - 2) > 0.01f || fabsf(hdr[1] - 0.5f) > 0.01f) WRONG("16F target holds %.3f %.3f, not 2.000 0.500", hdr[0], hdr[1]);

    const Target second = target(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false);
    const GLuint copy = program(kVertex410, kSample410);
    glUniform1i(glGetUniformLocation(copy, "picture"), 0);
    glBindTexture(GL_TEXTURE_2D, first.color);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glOk("second pass");
    static Pixel image[kSide * kSide];
    readBack(image);
    const Pixel warm = {{255, 128, 0, 255}}, grey = {{64, 64, 64, 255}};
    expectPixel("render to texture, lower left", image, 4, 4, warm, 1);
    expectPixel("render to texture, upper left", image, 4, 60, grey, 1);
    expectPixel("render to texture, lower right", image, 60, 4, grey, 1);

    const Target third = target(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, second.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, third.fbo);
    glBlitFramebuffer(0, 0, kSide, kSide, 0, kSide, kSide, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, third.fbo);
    readBack(image);
    expectPixel("turned copy, upper left", image, 4, 60, warm, 1);
    expectPixel("turned copy, lower left", image, 4, 4, grey, 1);

    glBindTexture(GL_TEXTURE_2D, second.color);
    glGenerateMipmap(GL_TEXTURE_2D);
    Pixel small = {{0, 0, 0, 0}};
    glGetTexImage(GL_TEXTURE_2D, 6, GL_RGBA, GL_UNSIGNED_BYTE, &small);      // 64 -> 1
    glOk("mipmaps");
    if (!near(small, (Pixel){{112, 80, 48, 255}}, 3)) WRONG("smallest mipmap is %02x%02x%02x%02x, not 705030ff", small.c[0], small.c[1], small.c[2], small.c[3]);
    say("16F and 8 bit targets, a turned copy, mipmaps");
}

// Depth, and OpenGL's own range for it: -1 to 1, where Metal has 0 to 1. A renderer that forgets this cuts away the nearer half.
static void checkDepth(void) {
    context(kCGLOGLPVersion_GL4_Core);
    vertexArray();
    target(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, true);
    const GLuint p = program(kPlace410, kPaint410);
    const GLint place = glGetUniformLocation(p, "place"), paint = glGetUniformLocation(p, "paint");
    float square[18];
    const struct { float z, left; float color[4]; } sheets[3] = {
        {-0.9f, -0.5f, {0, 1, 0, 1}},   // near, left half
        {0.8f, 0, {0, 0, 1, 1}},        // far, everywhere: must stay behind the first
        {-0.2f, 0.5f, {1, 0, 0, 1}},    // middle, right half: must cover the second
    };
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glClearColor(0, 0, 0, 1);
    glClearDepth(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    for (int i = 0; i < 3; ++i) {
        memcpy(square, kSquare, sizeof square);
        for (int k = 0; k < 6; ++k) square[k * 3 + 2] = sheets[i].z;
        corners(square, 6);
        glUniform4f(place, sheets[i].left, 0, sheets[i].left != 0 ? 0.5f : 1, 1);
        glUniform4fv(paint, 1, sheets[i].color);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    glOk("draw");
    static Pixel image[kSide * kSide];
    readBack(image);
    expectPixel("near sheet", image, 8, 32, (Pixel){{0, 255, 0, 255}}, 1);
    expectPixel("middle sheet", image, 56, 32, (Pixel){{255, 0, 0, 255}}, 1);
    float depth[2] = {-1, -1};
    glReadPixels(8, 32, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth[0]);
    glReadPixels(56, 32, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth[1]);
    glOk("read depth");
    if (fabsf(depth[0] - 0.05f) > 0.002f || fabsf(depth[1] - 0.4f) > 0.002f)
        WRONG("depth is %.4f and %.4f, not 0.0500 and 0.4000", depth[0], depth[1]);
    say("3 sheets in order, depth %.3f and %.3f", depth[0], depth[1]);
}

// Textures over an IOSurface are how CAOpenGLLayer, video and browsers get a picture out of OpenGL.
static void checkSurface(void) {
    CGLContextObj gl = context(kCGLOGLPVersion_GL4_Core);
    const int side = kSide, bytes = 4, format = 'BGRA';
    const void *keys[4] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat};
    const void *values[4];
    const int numbers[4] = {side, side, bytes, format};
    for (int i = 0; i < 4; ++i) values[i] = CFNumberCreate(NULL, kCFNumberIntType, &numbers[i]);
    CFDictionaryRef wanted = CFDictionaryCreate(NULL, keys, values, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    IOSurfaceRef surface = IOSurfaceCreate(wanted);
    if (!surface) fail("IOSurfaceCreate");
    GLuint texture = 0, fbo = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_RECTANGLE, texture);
    const CGLError error = CGLTexImageIOSurface2D(gl, GL_TEXTURE_RECTANGLE, GL_RGBA8, side, side, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, surface, 0);
    if (error != kCGLNoError) fail("CGLTexImageIOSurface2D: %s", CGLErrorString(error));
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE, texture, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) fail("framebuffer over the surface: 0x%04x", status);
    glViewport(0, 0, side, side);
    vertexArray();
    const GLuint p = program(kPlace410, kPaint410);
    corners(kSquare, 6);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform4f(glGetUniformLocation(p, "place"), 0, -0.5f, 1, 0.5f);      // GL's lower half is the surface's first half
    glUniform4f(glGetUniformLocation(p, "paint"), 1, 0.5f, 0, 1);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    glOk("draw");
    if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL) != KERN_SUCCESS) fail("IOSurfaceLock");
    const unsigned char *base = IOSurfaceGetBaseAddress(surface);
    const size_t row = IOSurfaceGetBytesPerRow(surface);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            const unsigned char *b = base + (size_t)y * row + x * 4;
            const Pixel have = {{b[2], b[1], b[0], b[3]}}, want = y < side / 2 ? (Pixel){{255, 128, 0, 255}} : (Pixel){{0, 0, 255, 255}};
            if (!near(have, want, 1)) WRONG("surface pixel %d,%d is %02x%02x%02x%02x", x, y, have.c[0], have.c[1], have.c[2], have.c[3]);
        }
    IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
    say("drawn by OpenGL, read by the processor, %d pixels right", side * side);
}

// A thousand draws, each with its own uniforms into its own cell, so that none can be missing. Three frames, the last one counts:
// the first one also builds the pipelines.
static void checkDraws(void) {
    context(kCGLOGLPVersion_GL4_Core);
    vertexArray();
    target(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false);
    const GLuint p = program(kPlace410, kPaint410);
    const GLint place = glGetUniformLocation(p, "place"), paint = glGetUniformLocation(p, "paint");
    corners(kSquare, 6);
    enum { kAcross = 32, kDraws = 1000 };
    double cost[3] = {0, 0, 0}, submit = 0;
    for (int frame = 0; frame < 3; ++frame) {
        const double start = now();
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        for (int i = 0; i < kDraws; ++i) {
            const int x = i % kAcross, y = i / kAcross;
            glUniform4f(place, ((float)x + 0.5f) / 16 - 1, ((float)y + 0.5f) / 16 - 1, 1.0f / 32, 1.0f / 32);
            glUniform4f(paint, (float)(x * 8) / 255, (float)(y * 8) / 255, (float)(255 - frame) / 255, 1);
            glDrawArrays(GL_TRIANGLES, 0, 6);
        }
        submit = now() - start;
        glFinish();
        cost[frame] = now() - start;
    }
    glOk("draws");
    static Pixel image[kSide * kSide];
    readBack(image);
    for (int i = 0; i < kDraws; ++i) {
        const int x = i % kAcross, y = i / kAcross;
        const Pixel want = {{(unsigned char)(x * 8), (unsigned char)(y * 8), 253, 255}};
        expectPixel("cell", image, x * 2, y * 2, want, 1);
        expectPixel("cell", image, x * 2 + 1, y * 2 + 1, want, 1);
    }
    say("%d draws in %.2f ms (%.2f us each; handed over after %.2f ms; first frame %.1f ms)", kDraws, cost[2] * 1e3, cost[2] * 1e6 / kDraws, submit * 1e3, cost[0] * 1e3);
}

// ---------------------------------------------------------------- the parent

static const struct Check { const char *name; void (*run)(void); bool draws; } kChecks[] = {
    {"registry", checkRegistry, false},     {"renderers", checkRenderers, false},
    {"context-2.1", checkLegacy, true},     {"context-3.2", checkCore32, true},
    {"context-4.1", checkCore41, true},     {"clear-2.1", checkClear21, true},
    {"clear-4.1", checkClear41, true},      {"triangle-2.1", checkTriangle21, true},
    {"triangle-4.1", checkTriangle41, true}, {"fixed-2.1", checkFixed21, true},
    {"framebuffer", checkFbo, true},        {"depth", checkDepth, true},
    {"iosurface", checkSurface, true},      {"draws", checkDraws, true},
};
enum { kCount = sizeof kChecks / sizeof kChecks[0] };

extern char **environ;

typedef enum { kPassed, kPassedInSoftware, kFailed, kNoTime } Outcome;

static Outcome runCheck(const char *self, const struct Check *check, double limit) {
    int pipes[2];
    if (pipe(pipes)) { printf("%-13s FAIL  pipe: %s\n", check->name, strerror(errno)); return kFailed; }
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&files, pipes[1], 1);
    posix_spawn_file_actions_adddup2(&files, pipes[1], 2);
    posix_spawn_file_actions_addclose(&files, pipes[0]);
    posix_spawn_file_actions_addclose(&files, pipes[1]);
    char *arguments[6] = {(char *)(uintptr_t)self, "--check", (char *)(uintptr_t)check->name, NULL};
    int count = 3;
    if (gSoftware) arguments[count++] = "--software";
    if (gBlind) arguments[count++] = "--blind";
    pid_t child = 0;
    const double start = now();
    const int error = posix_spawn(&child, self, &files, NULL, arguments, environ);
    posix_spawn_file_actions_destroy(&files);
    close(pipes[1]);
    if (error) {
        close(pipes[0]);
        printf("%-13s FAIL  cannot start: %s\n", check->name, strerror(error));
        return kFailed;
    }
    // Its own words begin with @. Everything else is Apple's or the plug-in's; the last line of that is worth keeping when it dies.
    char text[8192];
    size_t have = 0;
    bool late = false;
    for (;;) {
        const double left = limit - (now() - start);
        struct pollfd wait = {pipes[0], POLLIN, 0};
        const int ready = left > 0 ? poll(&wait, 1, (int)(left * 1000) + 1) : 0;
        if (ready == 0) { late = true; break; }
        if (ready < 0) { if (errno == EINTR) continue; break; }
        if (have > sizeof text / 2) {        // a talkative one: keep the end
            memmove(text, text + have - sizeof text / 4, sizeof text / 4);
            have = sizeof text / 4;
        }
        const ssize_t got = read(pipes[0], text + have, sizeof text - 1 - have);
        if (got <= 0) break;
        have += (size_t)got;
    }
    text[have] = 0;
    close(pipes[0]);
    if (late) kill(child, SIGKILL);
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    const char *result = NULL, *other = "";
    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (*line == '@') result = line + 1;
        else if (*line) other = line;
        line = next;
    }
    const double took = now() - start;
    if (result && WIFEXITED(status) && WEXITSTATUS(status) == 0 && !strncmp(result, "ok ", 3)) {
        printf("%-13s ok    %s [%.2f s]\n", check->name, result + 4, took);
        return result[3] == 'g' ? kPassed : kPassedInSoftware;
    }
    if (late) printf("%-13s FAIL  no answer within %.0f s, stopped%s%s\n", check->name, limit, *other ? "; last words: " : "", other);
    else if (WIFSIGNALED(status))
        printf("%-13s FAIL  died of signal %d (%s)%s%s\n", check->name, WTERMSIG(status), strsignal(WTERMSIG(status)), *other ? "; last words: " : "", other);
    else if (result) printf("%-13s FAIL  %s%s%s\n", check->name, result + (strncmp(result, "FAIL ", 5) ? 0 : 5), *other ? "; also said: " : "", other);
    else printf("%-13s FAIL  ended with status %d%s%s\n", check->name, WEXITSTATUS(status), *other ? "; last words: " : "", other);
    return kFailed;
}

int main(int argc, char **argv) {
    bool chosen[kCount] = {false}, some = false;
    const char *check = NULL;
    for (int i = 1; i < argc; ++i) {
        const char *word = argv[i];
        if (!strcmp(word, "--software")) gSoftware = true;
        else if (!strcmp(word, "--blind")) gBlind = true;
        else if (!strcmp(word, "--check") && i + 1 < argc) check = argv[++i];
        else if (!strcmp(word, "--list")) {
            for (int k = 0; k < kCount; ++k) puts(kChecks[k].name);
            return 0;
        } else if (!strcmp(word, "--only") && i + 1 < argc) {
            ++i;
            bool known = false;
            for (int k = 0; k < kCount; ++k)
                if (!strcmp(kChecks[k].name, argv[i])) chosen[k] = known = some = true;
            if (!known) { fprintf(stderr, "baldur-gl-test: no check \"%s\" (--list)\n", argv[i]); return 64; }
        } else {
            fprintf(stderr, "usage: baldur-gl-test [--software] [--blind] [--only NAME]... | --list\n");
            return 64;
        }
    }
    if (check) {
        for (int k = 0; k < kCount; ++k)
            if (!strcmp(kChecks[k].name, check)) {
                kChecks[k].run();
                printf("@ok %c%s%s\n", gOnGpu ? 'g' : 's', gBlind && kChecks[k].draws ? "NOT LOOKED AT: " : "", gSaid);
                fflush(stdout);
                _exit(0);      // no tidying up: what a renderer does at exit is not what this check is about
            }
        return 64;
    }
    char self[4096];
    uint32_t room = sizeof self;
    if (_NSGetExecutablePath(self, &room)) return 70;
    setvbuf(stdout, NULL, _IOLBF, 0);
    const double start = now();
    int passed = 0, software = 0, failed = 0, skipped = 0, contexts = 0;
    char bad[512] = "";
    for (int k = 0; k < kCount; ++k) {
        if (some && !chosen[k]) continue;
        const double left = kTotalSeconds - (now() - start);
        Outcome outcome = kNoTime;
        if (left > 0.5) outcome = runCheck(self, &kChecks[k], left < kCheckSeconds ? left : kCheckSeconds);
        else printf("%-13s -     left out, the %d s are over\n", kChecks[k].name, kTotalSeconds);
        if (outcome == kNoTime) ++skipped;
        else if (outcome == kFailed) {
            ++failed;
            snprintf(bad + strlen(bad), sizeof bad - strlen(bad), "%s%s", *bad ? ", " : "", kChecks[k].name);
        } else if (kChecks[k].draws) {
            ++*(outcome == kPassed ? &passed : &software);
            ++contexts;
        }
    }
    const double took = now() - start;
    if (failed || skipped) {
        printf("verdict: %s, %d of the drawing checks right on the GPU, %d on the processors, %d failed (%s), %d left out [%.1f s]\n",
               contexts ? "OpenGL DOES NOT WORK FULLY" : "NO OpenGL", passed, software, failed, *bad ? bad : "none", skipped, took);
        return contexts ? 1 : 3;
    }
    if (gBlind) {
        printf("verdict: nothing broke in %d drawing checks; the pictures were NOT looked at (--blind) [%.1f s]\n", passed + software, took);
        return 0;
    }
    if (software) {
        printf("verdict: OpenGL works, but ON THE PROCESSORS (Apple Software Renderer), all %d drawing checks right [%.1f s]\n", passed + software, took);
        return 2;
    }
    printf("verdict: OpenGL works ON THE GPU, all %d drawing checks right [%.1f s]\n", passed, took);
    return 0;
}
