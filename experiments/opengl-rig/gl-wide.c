// SPDX-License-Identifier: BSD-2-Clause-Patent
// gl-wide: many OpenGL features, each once and each in a process of its own. It does not look at the pictures: it finds what the renderer asks of the
// Metal device that the device lacks, shaders that do not compile, crashes and OpenGL errors. For the rig (tests/README in notes.md); also runs on
// the tablet. usage: gl-wide [NAME]...
#define GL_SILENCE_DEPRECATION 1
#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED 1
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <OpenGL/gl3.h>
#include <OpenGL/gl3ext.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum { S = 64 };
static void die(const char *f, ...) { va_list a; va_start(a, f); printf("@FAIL "); vprintf(f, a); puts(""); fflush(stdout); _exit(1); }
static void ok(const char *w) { GLenum e = glGetError(); if (e) die("%s: glGetError 0x%04x", w, e); }

static CGLContextObj ctx(int profile) {
    CGLPixelFormatAttribute a[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAllowOfflineRenderers, kCGLPFAOpenGLProfile, profile ? profile : kCGLOGLPVersion_Legacy, 0};
    CGLPixelFormatObj p = NULL; GLint n = 0; CGLContextObj c = NULL;
    CGLError e = CGLChoosePixelFormat(a, &p, &n);
    if (e || !p) die("CGLChoosePixelFormat %s", CGLErrorString(e));
    if ((e = CGLCreateContext(p, NULL, &c))) die("CGLCreateContext %s", CGLErrorString(e));
    CGLSetCurrentContext(c);
    return c;
}
static GLuint sh(GLenum k, const char *t) {
    GLuint s = glCreateShader(k); glShaderSource(s, 1, &t, NULL); glCompileShader(s);
    GLint y = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &y);
    if (!y) { char l[600] = ""; glGetShaderInfoLog(s, 600, NULL, l); die("shader 0x%x: %s", k, l); }
    return s;
}
static GLuint link_(GLuint p) {
    glLinkProgram(p); GLint y = 0; glGetProgramiv(p, GL_LINK_STATUS, &y);
    if (!y) { char l[600] = ""; glGetProgramInfoLog(p, 600, NULL, l); die("link: %s", l); }
    glUseProgram(p); ok("program"); return p;
}
static GLuint prog(const char *v, const char *f) { GLuint p = glCreateProgram(); glAttachShader(p, sh(GL_VERTEX_SHADER, v)); glAttachShader(p, sh(GL_FRAGMENT_SHADER, f)); return link_(p); }
static GLuint tex2(GLenum in, GLenum f, GLenum t, const void *d) {
    GLuint x; glGenTextures(1, &x); glBindTexture(GL_TEXTURE_2D, x);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, in, S, S, 0, f, t, d); ok("texture"); return x;
}
static GLuint fbo(GLuint color, GLenum depth) {
    GLuint f, r; glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f);
    if (color) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    if (depth) {
        glGenRenderbuffers(1, &r); glBindRenderbuffer(GL_RENDERBUFFER, r); glRenderbufferStorage(GL_RENDERBUFFER, depth, S, S);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, depth == GL_DEPTH_COMPONENT32F || depth == GL_DEPTH_COMPONENT16 ? GL_DEPTH_ATTACHMENT : GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, r);
    }
    GLenum s = glCheckFramebufferStatus(GL_FRAMEBUFFER); if (s != GL_FRAMEBUFFER_COMPLETE) die("framebuffer 0x%x", s);
    glViewport(0, 0, S, S); ok("framebuffer"); return f;
}
static void look(void) { static unsigned char b[S * S * 16]; glReadPixels(0, 0, S, S, GL_RGBA, GL_UNSIGNED_BYTE, b); glFinish(); ok("end"); }
static GLuint quad(void) {
    static const float q[] = {-1, -1, .1f, 1, -1, .1f, -1, 1, .1f, -1, 1, .1f, 1, -1, .1f, 1, 1, .1f};
    GLuint a, b; glGenVertexArrays(1, &a); glBindVertexArray(a); glGenBuffers(1, &b); glBindBuffer(GL_ARRAY_BUFFER, b);
    glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_STATIC_DRAW); glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, 0, 0, 0); return b;
}
static GLuint bright(GLenum f, GLenum t) { static unsigned char d[S * S * 16]; for (size_t i = 0; i < sizeof d; ++i) d[i] = (unsigned char)(i * 37); return tex2(f == GL_RED ? GL_R8 : GL_RGBA8, f, t, d); }

#define V "#version 410 core\nlayout(location=0) in vec3 at; out vec2 uv; void main(){uv=at.xy*.5+.5;gl_Position=vec4(at,1);}"
#define F "#version 410 core\nin vec2 uv; layout(location=0) out vec4 c; void main(){c=vec4(uv,.5,1);}"
#define FT "#version 410 core\nin vec2 uv; uniform sampler2D t; layout(location=0) out vec4 c; void main(){c=texture(t,uv);}"
#define CORE ctx(kCGLOGLPVersion_GL4_Core)
#define BASIC CORE; quad(); fbo(tex2(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, NULL), GL_DEPTH24_STENCIL8); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)
#define DRAW glDrawArrays(GL_TRIANGLES, 0, 6)

static void mipmaps(void) {     // small and large, square and not, with and without content drawn by the GPU, compressed sizes of the sides
    BASIC; prog(V, FT);
    static const struct { GLenum in, f, t; int w, h; } k[] = {{GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 64, 64}, {GL_RGBA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 256, 128}, {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 100, 60},
        {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 1024, 1024}, {GL_R8, GL_RED, GL_UNSIGNED_BYTE, 32, 32}, {GL_RGBA16F, GL_RGBA, GL_FLOAT, 64, 64}, {GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, 128, 128}, {GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE, 64, 64}};
    void *d = calloc(1024 * 1024, 16);
    for (size_t i = 0; i < sizeof k / sizeof *k; ++i) {
        GLuint x; glGenTextures(1, &x); glBindTexture(GL_TEXTURE_2D, x);
        glTexImage2D(GL_TEXTURE_2D, 0, k[i].in, k[i].w, k[i].h, 0, k[i].f, k[i].t, d);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glGenerateMipmap(GL_TEXTURE_2D); DRAW; glGenerateMipmap(GL_TEXTURE_2D); DRAW;
        printf("mipmaps %zu\n", i); fflush(stdout);
    }
    look();
}
static void mipcube(void) {
    BASIC; GLuint x; glGenTextures(1, &x); glBindTexture(GL_TEXTURE_CUBE_MAP, x); void *d = calloc(S * S, 4);
    for (int i = 0; i < 6; ++i) glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_RGBA8, S, S, 0, GL_RGBA, GL_UNSIGNED_BYTE, d);
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP); glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR); glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
    prog(V, "#version 410 core\nin vec2 uv; uniform samplerCube t; layout(location=0) out vec4 c; void main(){c=texture(t,vec3(uv,1));}"); DRAW; look();
}
static void mip3d(void) {
    BASIC; void *d = calloc(32 * 32 * 32, 4); GLuint x[2]; glGenTextures(2, x);
    glBindTexture(GL_TEXTURE_3D, x[0]); glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 32, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, d); glGenerateMipmap(GL_TEXTURE_3D);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D_ARRAY, x[1]); glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 32, 32, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, d); glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
    GLuint p = prog(V, "#version 410 core\nin vec2 uv; uniform sampler3D a; uniform sampler2DArray b; layout(location=0) out vec4 c; void main(){c=texture(a,vec3(uv,.5))+texture(b,vec3(uv,3));}");
    glUniform1i(glGetUniformLocation(p, "b"), 1); DRAW; look();
}
static void targets(void) {
    CORE; quad(); GLuint p = prog(V, F);
    static const struct { GLenum in, f, t; } k[] = {{GL_R8, GL_RED, GL_UNSIGNED_BYTE}, {GL_RG8, GL_RG, GL_UNSIGNED_BYTE}, {GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE}, {GL_RGBA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV}, {GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE},
        {GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV}, {GL_R11F_G11F_B10F, GL_RGB, GL_FLOAT}, {GL_R16F, GL_RED, GL_FLOAT}, {GL_RG16F, GL_RG, GL_FLOAT}, {GL_RGBA16F, GL_RGBA, GL_FLOAT}, {GL_R32F, GL_RED, GL_FLOAT}, {GL_RG32F, GL_RG, GL_FLOAT},
        {GL_RGBA32F, GL_RGBA, GL_FLOAT}, {GL_RGBA16, GL_RGBA, GL_UNSIGNED_SHORT}, {GL_R16, GL_RED, GL_UNSIGNED_SHORT}, {GL_RGBA8_SNORM, GL_RGBA, GL_BYTE}, {GL_RGB5_A1, GL_RGBA, GL_UNSIGNED_BYTE}, {GL_RGBA4, GL_RGBA, GL_UNSIGNED_BYTE}};
    for (size_t i = 0; i < sizeof k / sizeof *k; ++i) {
        printf("target 0x%x\n", k[i].in); fflush(stdout);
        fbo(tex2(k[i].in, k[i].f, k[i].t, NULL), i % 3 ? GL_DEPTH_COMPONENT32F : GL_DEPTH24_STENCIL8); glEnable(GL_BLEND); glUseProgram(p); glClear(GL_COLOR_BUFFER_BIT); DRAW; look();
    }
}
static void integers(void) {
    CORE; quad(); GLuint u = tex2(GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT, NULL); fbo(u, 0);
    GLuint z[4] = {1, 2, 3, 4}; glClearBufferuiv(GL_COLOR, 0, z);
    prog(V, "#version 410 core\nin vec2 uv; layout(location=0) out uvec4 c; void main(){c=uvec4(uv*100.,7u,bitfieldReverse(5u));}"); DRAW;
    GLuint b[4]; glReadPixels(1, 1, 1, 1, GL_RGBA_INTEGER, GL_UNSIGNED_INT, b); ok("integers");
    fbo(tex2(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, NULL), 0); glBindTexture(GL_TEXTURE_2D, u);
    prog(V, "#version 410 core\nin vec2 uv; uniform usampler2D t; layout(location=0) out vec4 c; void main(){c=vec4(texelFetch(t,ivec2(uv*63.),0));}"); DRAW; look();
}
static void mrt(void) {
    CORE; quad(); GLuint t[4], f; for (int i = 0; i < 4; ++i) t[i] = tex2(i & 1 ? GL_RGBA16F : GL_RGBA8, GL_RGBA, i & 1 ? GL_FLOAT : GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f); GLenum d[4];
    for (int i = 0; i < 4; ++i) { d[i] = GL_COLOR_ATTACHMENT0 + i; glFramebufferTexture2D(GL_FRAMEBUFFER, d[i], GL_TEXTURE_2D, t[i], 0); }
    glDrawBuffers(4, d); glViewport(0, 0, S, S); glEnablei(GL_BLEND, 1); glColorMaski(2, 1, 0, 1, 0);
    prog(V, "#version 410 core\nin vec2 uv; layout(location=0) out vec4 a; layout(location=1) out vec4 b; layout(location=2) out vec4 c; layout(location=3) out vec4 d; void main(){a=b=c=d=vec4(uv,0,1);}"); DRAW; look();
}
static void msaa(void) {
    BASIC; GLuint r[2], f, o; GLint now; glGetIntegerv(GL_FRAMEBUFFER_BINDING, &now); o = now;
    glGenRenderbuffers(2, r); glBindRenderbuffer(GL_RENDERBUFFER, r[0]); glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, S, S);
    glBindRenderbuffer(GL_RENDERBUFFER, r[1]); glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_DEPTH24_STENCIL8, S, S);
    glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f); glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, r[0]);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, r[1]); ok("msaa"); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); glEnable(GL_DEPTH_TEST); glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE); prog(V, F); DRAW;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, f); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, o); glBlitFramebuffer(0, 0, S, S, 0, 0, S, S, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBlitFramebuffer(0, 0, S, S, 0, 0, S, S, GL_DEPTH_BUFFER_BIT, GL_NEAREST); glBindFramebuffer(GL_FRAMEBUFFER, o); look();
}
static void msaatex(void) {
    BASIC; GLint o; glGetIntegerv(GL_FRAMEBUFFER_BINDING, &o); GLuint t, f; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t); glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, S, S, 1);
    glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, t, 0); prog(V, F); DRAW; glBindFramebuffer(GL_FRAMEBUFFER, o);
    prog(V, "#version 410 core\nin vec2 uv; uniform sampler2DMS t; layout(location=0) out vec4 c; void main(){c=texelFetch(t,ivec2(uv*63.),2);}"); DRAW; look();
}
static void geometry(void) {
    BASIC; GLuint p = glCreateProgram(); glAttachShader(p, sh(GL_VERTEX_SHADER, "#version 410 core\nlayout(location=0) in vec3 at; void main(){gl_Position=vec4(at,1);}"));
    glAttachShader(p, sh(GL_GEOMETRY_SHADER, "#version 410 core\nlayout(triangles) in; layout(triangle_strip,max_vertices=6) out; out vec2 uv; void main(){for(int k=0;k<2;++k){for(int i=0;i<3;++i){uv=gl_in[i].gl_Position.xy;gl_Position=gl_in[i].gl_Position*vec4(.5,.5,1,1)+vec4(k,0,0,0);EmitVertex();}EndPrimitive();}}"));
    glAttachShader(p, sh(GL_FRAGMENT_SHADER, F)); link_(p); DRAW; look();
}
static void tessellation(void) {
    BASIC; GLuint p = glCreateProgram(); glAttachShader(p, sh(GL_VERTEX_SHADER, "#version 410 core\nlayout(location=0) in vec3 at; void main(){gl_Position=vec4(at,1);}"));
    glAttachShader(p, sh(GL_TESS_CONTROL_SHADER, "#version 410 core\nlayout(vertices=3) out; void main(){gl_out[gl_InvocationID].gl_Position=gl_in[gl_InvocationID].gl_Position; gl_TessLevelOuter[0]=gl_TessLevelOuter[1]=gl_TessLevelOuter[2]=4.;gl_TessLevelInner[0]=3.;}"));
    glAttachShader(p, sh(GL_TESS_EVALUATION_SHADER, "#version 410 core\nlayout(triangles,equal_spacing,ccw) in; out vec2 uv; void main(){vec4 a=gl_TessCoord.x*gl_in[0].gl_Position+gl_TessCoord.y*gl_in[1].gl_Position+gl_TessCoord.z*gl_in[2].gl_Position; uv=a.xy; gl_Position=a;}"));
    glAttachShader(p, sh(GL_FRAGMENT_SHADER, F)); link_(p); glPatchParameteri(GL_PATCH_VERTICES, 3); glDrawArrays(GL_PATCHES, 0, 6); look();
}
static void feedback(void) {
    BASIC; GLuint p = glCreateProgram(), b, q; glAttachShader(p, sh(GL_VERTEX_SHADER, "#version 410 core\nlayout(location=0) in vec3 at; out vec4 o; void main(){o=vec4(at*2.,1);gl_Position=vec4(at,1);}"));
    const char *n[] = {"o"}; glTransformFeedbackVaryings(p, 1, n, GL_INTERLEAVED_ATTRIBS); link_(p); glGenBuffers(1, &b); glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b); glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 4096, NULL, GL_DYNAMIC_COPY);
    glGenQueries(1, &q); glEnable(GL_RASTERIZER_DISCARD); glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q); glBeginTransformFeedback(GL_TRIANGLES); DRAW; glEndTransformFeedback(); glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN); glDisable(GL_RASTERIZER_DISCARD);
    GLuint r = 0; glGetQueryObjectuiv(q, GL_QUERY_RESULT, &r); float v[4]; glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 16, v); printf("primitives %u, first %.1f %.1f %.1f %.1f\n", r, v[0], v[1], v[2], v[3]); ok("feedback");
}
static void uniforms(void) {
    BASIC; GLuint p = prog(V, "#version 410 core\nlayout(std140) uniform B{vec4 a[8]; mat4 m;}; uniform float k[40]; in vec2 uv; layout(location=0) out vec4 c; void main(){int i=int(uv.x*7.); c=a[i]*m+k[i];}"), b;
    glGenBuffers(1, &b); glBindBuffer(GL_UNIFORM_BUFFER, b); static float d[4096]; glBufferData(GL_UNIFORM_BUFFER, sizeof d, d, GL_DYNAMIC_DRAW); GLint al; glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &al);
    glUniformBlockBinding(p, glGetUniformBlockIndex(p, "B"), 2); for (int i = 0; i < 4; ++i) { glBindBufferRange(GL_UNIFORM_BUFFER, 2, b, i * (al > 256 ? al : 256), 192); glBufferSubData(GL_UNIFORM_BUFFER, i * 256, 64, d); DRAW; }
    printf("offset alignment %d\n", al); look();
}
static void indexed(void) {
    BASIC; prog(V, F); GLuint e; glGenBuffers(1, &e); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, e);
    static const unsigned short i16[] = {0, 1, 2, 0xffff, 2, 1, 5, 0, 3, 4}; glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof i16, i16, GL_STATIC_DRAW);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0); glEnable(GL_PRIMITIVE_RESTART); glPrimitiveRestartIndex(0xffff); glDrawElements(GL_TRIANGLE_STRIP, 10, GL_UNSIGNED_SHORT, 0); glDrawElements(GL_TRIANGLE_FAN, 7, GL_UNSIGNED_SHORT, 0); glDrawElements(GL_LINE_LOOP, 7, GL_UNSIGNED_SHORT, 0);
    glPrimitiveRestartIndex(3); glDrawElements(GL_TRIANGLE_STRIP, 10, GL_UNSIGNED_SHORT, 0); glDisable(GL_PRIMITIVE_RESTART);
    glDrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (void *)14, 1); glDrawElementsInstanced(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0, 5);
    static const unsigned char i8[] = {0, 1, 2, 3, 4, 5}; glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof i8, i8, GL_STATIC_DRAW); glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, 0);
    GLint fi[] = {0, 3}; GLsizei ct[] = {3, 3}; glMultiDrawArrays(GL_TRIANGLES, fi, ct, 2); glDrawRangeElements(GL_TRIANGLES, 0, 5, 6, GL_UNSIGNED_BYTE, 0); look();
}
static void indirect(void) {
    BASIC; prog(V, F); GLuint b, e; glGenBuffers(1, &b); glBindBuffer(GL_DRAW_INDIRECT_BUFFER, b); GLuint c[] = {6, 2, 0, 0, 6, 1, 0, 0, 0}; glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof c, c, GL_STATIC_DRAW); glDrawArraysIndirect(GL_TRIANGLES, 0);
    GLuint i[] = {0, 1, 2, 3, 4, 5}; glGenBuffers(1, &e); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, e); glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof i, i, GL_STATIC_DRAW); glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, (void *)16); look();
}
static void vertexformats(void) {
    BASIC; prog("#version 410 core\nlayout(location=0) in vec3 at; layout(location=1) in vec4 a; layout(location=2) in vec4 b; layout(location=3) in ivec4 c; layout(location=4) in vec4 d; out vec2 uv; void main(){uv=a.xy+b.xy+vec2(c.xy)+d.xy;gl_Position=vec4(at,1);}", F);
    GLuint b; glGenBuffers(1, &b); glBindBuffer(GL_ARRAY_BUFFER, b); glBufferData(GL_ARRAY_BUFFER, 4096, NULL, GL_STREAM_DRAW); for (int i = 1; i < 5; ++i) glEnableVertexAttribArray(i);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, 1, 7, (void *)1); glVertexAttribPointer(2, 3, GL_SHORT, 1, 6, 0); glVertexAttribIPointer(3, 2, GL_UNSIGNED_BYTE, 4, 0); glVertexAttribPointer(4, 4, GL_INT_2_10_10_10_REV, 1, 0, 0); glVertexAttribDivisor(4, 1); DRAW;
    glVertexAttribPointer(1, 3, GL_BYTE, 1, 3, 0); glVertexAttribPointer(2, 3, GL_HALF_FLOAT, 0, 6, 0); glVertexAttribPointer(4, 2, GL_DOUBLE, 0, 0, 0); glDrawArraysInstanced(GL_TRIANGLES, 0, 6, 4);
    glVertexAttribPointer(1, 3, GL_UNSIGNED_SHORT, 0, 0, 0); glVertexAttribPointer(2, 4, GL_BYTE, 0, 0, 0); glDisableVertexAttribArray(4); glVertexAttrib4f(4, 1, 2, 3, 4); DRAW; look();
}
static void queries(void) {
    BASIC; prog(V, F); GLuint q[3]; glGenQueries(3, q); glBeginQuery(GL_SAMPLES_PASSED, q[0]); DRAW; glEndQuery(GL_SAMPLES_PASSED); glBeginQuery(GL_ANY_SAMPLES_PASSED, q[1]); DRAW; glEndQuery(GL_ANY_SAMPLES_PASSED); glBeginQuery(GL_TIME_ELAPSED, q[2]); DRAW; glEndQuery(GL_TIME_ELAPSED);
    glBeginConditionalRender(q[0], GL_QUERY_WAIT); DRAW; glEndConditionalRender(); GLuint r[3]; for (int i = 0; i < 3; ++i) glGetQueryObjectuiv(q[i], GL_QUERY_RESULT, &r[i]);
    GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0); GLenum w = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 2000000000ull); printf("samples %u any %u ns %u sync 0x%x\n", r[0], r[1], r[2], w); if (w == GL_TIMEOUT_EXPIRED) die("fence sync timed out"); look();
}
static void pixelbuffers(void) {
    BASIC; GLuint b[2]; glGenBuffers(2, b); glBindBuffer(GL_PIXEL_UNPACK_BUFFER, b[0]); glBufferData(GL_PIXEL_UNPACK_BUFFER, S * S * 4, NULL, GL_STREAM_DRAW); void *m = glMapBufferRange(GL_PIXEL_UNPACK_BUFFER, 0, S * S * 4, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT | GL_MAP_UNSYNCHRONIZED_BIT); if (!m) die("map"); memset(m, 80, S * S * 4); glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
    tex2(GL_RGBA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 0); glTexSubImage2D(GL_TEXTURE_2D, 0, 8, 8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, 0); glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0); prog(V, FT); DRAW;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, b[1]); glBufferData(GL_PIXEL_PACK_BUFFER, S * S * 4, NULL, GL_STREAM_READ); glReadPixels(0, 0, S, S, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 0); if (!glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY)) die("map"); glUnmapBuffer(GL_PIXEL_PACK_BUFFER); glBindBuffer(GL_COPY_READ_BUFFER, b[0]); glBindBuffer(GL_COPY_WRITE_BUFFER, b[1]); glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 64, 1024); glBindBuffer(GL_PIXEL_PACK_BUFFER, 0); look();
}
static void compressed(void) {
    BASIC; prog(V, FT); static unsigned char d[S * S]; static const struct { GLenum f; int b; } k[] = {{0x83F0, 8}, {0x83F1, 8}, {0x83F2, 16}, {0x83F3, 16}, {0x8C4D, 8}, {0x8C4F, 16}, {GL_COMPRESSED_RED_RGTC1, 8}, {GL_COMPRESSED_RG_RGTC2, 16}, {0x8E8C, 16}, {0x8E8E, 16}};
    for (size_t i = 0; i < sizeof k / sizeof *k; ++i) { GLuint x; glGenTextures(1, &x); glBindTexture(GL_TEXTURE_2D, x); for (int l = 0, s = S; s; ++l, s /= 2) { int n = (s + 3) / 4; glCompressedTexImage2D(GL_TEXTURE_2D, l, k[i].f, s, s, 0, n * n * k[i].b, d); } GLenum e = glGetError(); printf("0x%x: %s\n", k[i].f, e ? "refused" : "ok"); if (!e) DRAW; } look();
}
static void textures(void) {
    BASIC; void *d = calloc(S * S * 12, 4); GLuint x[5], b; glGenTextures(5, x); glBindTexture(GL_TEXTURE_1D, x[0]); glTexImage1D(GL_TEXTURE_1D, 0, GL_RGBA8, S, 0, GL_RGBA, GL_UNSIGNED_BYTE, d); glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_RECTANGLE, x[1]); glTexImage2D(GL_TEXTURE_RECTANGLE, 0, GL_RGBA8, S, 48, 0, GL_RGBA, GL_UNSIGNED_BYTE, d);
    glActiveTexture(GL_TEXTURE2); glGenBuffers(1, &b); glBindBuffer(GL_TEXTURE_BUFFER, b); glBufferData(GL_TEXTURE_BUFFER, 1024, d, GL_STATIC_DRAW); glBindTexture(GL_TEXTURE_BUFFER, x[2]); glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, b);
    glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, x[3]); glTexImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, 0, GL_RGBA8, 16, 16, 12, 0, GL_RGBA, GL_UNSIGNED_BYTE, d); glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_1D_ARRAY, x[4]); glTexImage2D(GL_TEXTURE_1D_ARRAY, 0, GL_RGBA8, S, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, d); glTexParameteri(GL_TEXTURE_1D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    GLuint p = prog(V, "#version 410 core\nin vec2 uv; uniform sampler1D a; uniform sampler2DRect b; uniform samplerBuffer c_; uniform samplerCubeArray e; uniform sampler1DArray g; layout(location=0) out vec4 c; void main(){c=texture(a,uv.x)+texture(b,uv*40.)+texelFetch(c_,3)+texture(e,vec4(uv,1,1))+texture(g,uv)+textureOffset(a,uv.x,1);}");
    glUniform1i(glGetUniformLocation(p, "b"), 1); glUniform1i(glGetUniformLocation(p, "c_"), 2); glUniform1i(glGetUniformLocation(p, "e"), 3); glUniform1i(glGetUniformLocation(p, "g"), 4); DRAW; look();
}
static void samplers(void) {
    BASIC; bright(GL_RGBA, GL_UNSIGNED_BYTE); glGenerateMipmap(GL_TEXTURE_2D); GLuint s; glGenSamplers(1, &s); glBindSampler(0, s); float bc[] = {.3f, .5f, .7f, 1}; prog(V, "#version 410 core\nin vec2 uv; uniform sampler2D t; layout(location=0) out vec4 c; void main(){c=texture(t,uv*3.-1.)+textureLod(t,uv,2.)+textureGrad(t,uv,dFdx(uv),dFdy(uv))+textureGather(t,uv,1)+vec4(textureQueryLod(t,uv),0,0);}");
    GLenum w[] = {GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_BORDER}; for (int i = 0; i < 4; ++i) { glSamplerParameteri(s, GL_TEXTURE_WRAP_S, w[i]); glSamplerParameteri(s, GL_TEXTURE_WRAP_T, w[3 - i]); glSamplerParameterfv(s, GL_TEXTURE_BORDER_COLOR, bc); glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR); glSamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8); glSamplerParameterf(s, GL_TEXTURE_LOD_BIAS, .5f); glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, 1); DRAW; } ok("samplers");
    GLint sw[] = {GL_BLUE, GL_ONE, GL_ZERO, GL_RED}; glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, sw); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 3); DRAW; look();
}
static void shadow(void) {
    CORE; quad(); GLuint d = tex2(GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, NULL), f; glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, d, 0); glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE); glViewport(0, 0, S, S); glClear(GL_DEPTH_BUFFER_BIT); glEnable(GL_DEPTH_TEST); glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(2, 4); glEnable(GL_DEPTH_CLAMP);
    prog("#version 410 core\nlayout(location=0) in vec3 at; void main(){gl_Position=vec4(at,1);}", "#version 410 core\nvoid main(){}"); DRAW; ok("depth only"); glDisable(GL_DEPTH_TEST); fbo(tex2(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, NULL), 0); glBindTexture(GL_TEXTURE_2D, d); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    prog(V, "#version 410 core\nin vec2 uv; uniform sampler2DShadow t; layout(location=0) out vec4 c; void main(){c=vec4(texture(t,vec3(uv,.5))+textureGather(t,uv,.3).x);}"); DRAW; look();
}
static void pointslines(void) {
    BASIC; glEnable(GL_PROGRAM_POINT_SIZE); prog("#version 410 core\nlayout(location=0) in vec3 at; void main(){gl_PointSize=9.;gl_Position=vec4(at*.5,1);}", "#version 410 core\nlayout(location=0) out vec4 c; void main(){c=vec4(gl_PointCoord,0,1);}"); glDrawArrays(GL_POINTS, 0, 6);
    prog(V, F); glDrawArrays(GL_LINES, 0, 6); glDrawArrays(GL_LINE_STRIP, 0, 6); glDrawArrays(GL_LINE_LOOP, 0, 6); glDrawArrays(GL_TRIANGLE_FAN, 0, 6); glPolygonMode(GL_FRONT_AND_BACK, GL_LINE); DRAW; glPolygonMode(GL_FRONT_AND_BACK, GL_POINT); glPointSize(4); DRAW; glPolygonMode(GL_FRONT_AND_BACK, GL_FILL); glEnable(GL_LINE_SMOOTH); glDrawArrays(GL_LINES, 0, 6); look();
}
static void states(void) {
    BASIC; prog(V, F); glEnable(GL_STENCIL_TEST); glStencilFuncSeparate(GL_FRONT, GL_ALWAYS, 1, 255); glStencilFuncSeparate(GL_BACK, GL_EQUAL, 2, 15); glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_INCR_WRAP, GL_REPLACE); DRAW; glDisable(GL_STENCIL_TEST); glEnable(GL_BLEND); GLenum e[] = {GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX};
    for (int i = 0; i < 5; ++i) { glBlendEquation(e[i]); glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_CONSTANT_COLOR, GL_ONE_MINUS_DST_COLOR); glBlendColor(.1f, .2f, .3f, .4f); DRAW; } glDisable(GL_BLEND); ok("blend"); glEnable(GL_COLOR_LOGIC_OP); glLogicOp(GL_XOR); DRAW; glDisable(GL_COLOR_LOGIC_OP); ok("logic");
    glEnable(GL_CULL_FACE); glCullFace(GL_FRONT_AND_BACK); DRAW; glCullFace(GL_FRONT); glFrontFace(GL_CW); DRAW; glDisable(GL_CULL_FACE); glColorMask(1, 0, 0, 1); glEnable(GL_SCISSOR_TEST); glScissor(4, 5, 20, 21); DRAW; glClear(GL_COLOR_BUFFER_BIT); glDepthRange(.9, .1); glEnable(GL_DEPTH_TEST); glDepthMask(0); DRAW; look();
}
static void clip(void) {
    BASIC; glEnable(GL_CLIP_DISTANCE0); glEnable(GL_CLIP_DISTANCE1); prog("#version 410 core\nlayout(location=0) in vec3 at; out vec2 uv; out float gl_ClipDistance[2]; void main(){uv=at.xy;gl_ClipDistance[0]=at.x+.3;gl_ClipDistance[1]=at.y;gl_Position=vec4(at,1);}", F); DRAW; look();
}
static void dualsource(void) {
    BASIC; GLuint p = glCreateProgram(); glAttachShader(p, sh(GL_VERTEX_SHADER, V)); glAttachShader(p, sh(GL_FRAGMENT_SHADER, "#version 410 core\nin vec2 uv; layout(location=0,index=0) out vec4 a; layout(location=0,index=1) out vec4 b; void main(){a=vec4(uv,0,1);b=vec4(.5);}")); link_(p); glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC1_COLOR); DRAW; look();
}
static void layered(void) {
    CORE; quad(); GLuint t, f; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D_ARRAY, t); glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, S, S, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL); glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f); glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0); glViewport(0, 0, S, S); glClear(GL_COLOR_BUFFER_BIT);
    GLuint p = glCreateProgram(); glAttachShader(p, sh(GL_VERTEX_SHADER, "#version 410 core\nlayout(location=0) in vec3 at; void main(){gl_Position=vec4(at,1);}")); glAttachShader(p, sh(GL_GEOMETRY_SHADER, "#version 410 core\nlayout(triangles,invocations=4) in; layout(triangle_strip,max_vertices=3) out; out vec2 uv; void main(){for(int i=0;i<3;++i){gl_Layer=gl_InvocationID;gl_ViewportIndex=gl_InvocationID;uv=vec2(i);gl_Position=gl_in[i].gl_Position;EmitVertex();}EndPrimitive();}")); glAttachShader(p, sh(GL_FRAGMENT_SHADER, F)); link_(p);
    for (int i = 0; i < 4; ++i) glViewportIndexedf(i, 0, 0, 16 * (i + 1), 32); DRAW; glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0, 2); look();
}
static void separable(void) {
    BASIC; const char *v = "#version 410 core\nlayout(location=0) in vec3 at; layout(location=0) out vec2 uv; out gl_PerVertex{vec4 gl_Position;}; void main(){uv=at.xy;gl_Position=vec4(at,1);}", *f = "#version 410 core\nlayout(location=0) in vec2 uv; subroutine vec4 K(); subroutine uniform K k; subroutine(K) vec4 a(){return vec4(1);} subroutine(K) vec4 b(){return vec4(uv,0,1);} layout(location=0) out vec4 c; void main(){c=k();}";
    GLuint a = glCreateShaderProgramv(GL_VERTEX_SHADER, 1, &v), b = glCreateShaderProgramv(GL_FRAGMENT_SHADER, 1, &f), l; glUseProgram(0); glGenProgramPipelines(1, &l); glUseProgramStages(l, GL_VERTEX_SHADER_BIT, a); glUseProgramStages(l, GL_FRAGMENT_SHADER_BIT, b); glBindProgramPipeline(l); GLuint z = 1; glUniformSubroutinesuiv(GL_FRAGMENT_SHADER, 1, &z); glGetError(); DRAW; look();
}
static void doubles(void) { BASIC; prog(V, "#version 410 core\nin vec2 uv; uniform double k; layout(location=0) out vec4 c; void main(){double a=double(uv.x)*k+1.0LF; c=vec4(float(a*a));}"); DRAW; look(); }
static void shaders(void) {
    BASIC; prog(V, "#version 410 core\nin vec2 uv; uniform int n; layout(location=0) out vec4 c; mat3 r(float a){return mat3(cos(a),sin(a),0,-sin(a),cos(a),0,0,0,1);}\nvoid main(){vec3 p=vec3(uv,1); float s=0.; for(int i=0;i<n+4;++i){p=r(float(i))*p; if(p.x>9.)break; s+=length(p)*fwidth(p.x);} if(s>1e6)discard; int k=int(s)%7; uint u=uint(k)<<3; switch(k){case 0:s=1.;break;case 1:s=pow(s,2.2);break;default:s=exp2(-s)+atan(p.y,p.x);} c=vec4(inverse(r(s))*p,float(u)+fract(gl_FragCoord.x)+float(gl_FrontFacing)+intBitsToFloat(floatBitsToInt(s))+float(findMSB(u))+unpackUnorm2x16(u).x+noise1(s));}"); DRAW; look();
    glClear(GL_DEPTH_BUFFER_BIT); prog(V, "#version 410 core\nin vec2 uv; layout(location=0) out vec4 c; void main(){gl_FragDepth=uv.x; c=vec4(gl_PrimitiveID,gl_SampleID,0,1);}"); glEnable(GL_DEPTH_TEST); DRAW; look();
}
static void flat_(void) { BASIC; const char *v = "#version 410 core\nlayout(location=0) in vec3 at; flat out int k; void main(){k=gl_VertexID;gl_Position=vec4(at,1);}", *f = "#version 410 core\nflat in int k; layout(location=0) out vec4 c; void main(){c=vec4(float(k)/6.);}"; prog(v, f); DRAW; glDrawArrays(GL_TRIANGLE_STRIP, 0, 6); glProvokingVertex(GL_FIRST_VERTEX_CONVENTION); DRAW; look(); }
static void copies(void) {
    BASIC; prog(V, F); DRAW; GLuint x; glGenTextures(1, &x); glBindTexture(GL_TEXTURE_2D, x); glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 32, 32, 0); glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 2, 2, 8, 8, 8, 8); void *d = malloc(32 * 32 * 16); glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, d); glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, d); ok("copies");
    GLint o; glGetIntegerv(GL_FRAMEBUFFER_BINDING, &o); GLuint f = fbo(tex2(GL_RGBA16F, GL_RGBA, GL_FLOAT, NULL), 0); glBindFramebuffer(GL_READ_FRAMEBUFFER, o); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, f); glBlitFramebuffer(0, 0, S, S, 48, 40, 0, 0, GL_COLOR_BUFFER_BIT, GL_LINEAR); glBindFramebuffer(GL_FRAMEBUFFER, f); float z; glReadPixels(1, 1, 1, 1, GL_RED, GL_FLOAT, &z); look();
}
static void streaming(void) {   // what games do: orphaned buffers, sub-updates between draws, many small textures, deletes in flight
    BASIC; GLuint b = 0; prog(V, FT); glGenBuffers(1, &b); glBindBuffer(GL_ARRAY_BUFFER, b); glVertexAttribPointer(0, 3, GL_FLOAT, 0, 0, 0); static float v[18];
    for (int i = 0; i < 300; ++i) { glBufferData(GL_ARRAY_BUFFER, sizeof v, NULL, GL_STREAM_DRAW); glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v); GLuint x = tex2(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, NULL); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, v); DRAW; glDeleteTextures(1, &x); if (i % 50 == 49) glFlush(); } look();
}
static void sharing(void) { CGLContextObj a = CORE, b = NULL; (void)bright(GL_RGBA, GL_UNSIGNED_BYTE); glFlush(); CGLError e = CGLCreateContext(CGLGetPixelFormat(a), a, &b); if (e) die("shared context %s", CGLErrorString(e)); CGLSetCurrentContext(b); quad(); fbo(tex2(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, NULL), 0); glBindTexture(GL_TEXTURE_2D, 1); prog(V, FT); DRAW; look(); CGLSetCurrentContext(NULL); CGLReleaseContext(b); CGLReleaseContext(a); }

// ---- 2.1
#define OLD ctx(0); { GLuint r[2], f; glGenFramebuffersEXT(1, &f); glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f); glGenRenderbuffersEXT(2, r); glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, r[0]); glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, S, S); glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, r[0]); \
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, r[1]); glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH24_STENCIL8_EXT, S, S); glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, r[1]); glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, r[1]); glViewport(0, 0, S, S); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); ok("old target"); }
static void shape(GLenum m) { glBegin(m); for (int i = 0; i < 12; ++i) { glNormal3f(0, 0, 1); glTexCoord2f(i & 1, i / 12.f); glColor4f(i / 12.f, .5f, 1, .7f); glVertex3f((i & 1) - .5f, i / 6.f - 1, .1f); } glEnd(); }
static void old_shapes(void) { OLD; GLenum m[] = {GL_POINTS, GL_LINES, GL_LINE_STRIP, GL_LINE_LOOP, GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN, GL_QUADS, GL_QUAD_STRIP, GL_POLYGON}; for (int i = 0; i < 10; ++i) shape(m[i]); glLineWidth(3); glEnable(GL_LINE_STIPPLE); glLineStipple(2, 0x5555); shape(GL_LINES); static GLubyte p[128] = {1, 2, 3}; glEnable(GL_POLYGON_STIPPLE); glPolygonStipple(p); shape(GL_QUADS); look(); }
static void old_light(void) { OLD; glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_LIGHT1); GLfloat pos[] = {0, 0, 1, 1}, am[] = {.2f, .2f, .2f, 1}; glLightfv(GL_LIGHT0, GL_POSITION, pos); glLightf(GL_LIGHT1, GL_SPOT_CUTOFF, 30); glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, am); glMaterialf(GL_FRONT, GL_SHININESS, 20); glEnable(GL_COLOR_MATERIAL); glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, 1); glEnable(GL_NORMALIZE); glEnable(GL_DEPTH_TEST); glMatrixMode(GL_PROJECTION); glFrustum(-1, 1, -1, 1, 1, 10); glMatrixMode(GL_MODELVIEW); glTranslatef(0, 0, -2); glRotatef(30, 0, 1, 0); shape(GL_QUADS); GLenum f[] = {GL_LINEAR, GL_EXP, GL_EXP2}; glEnable(GL_FOG); for (int i = 0; i < 3; ++i) { glFogi(GL_FOG_MODE, f[i]); shape(GL_QUADS); } glShadeModel(GL_FLAT); shape(GL_QUADS); look(); }
static void old_texture(void) { OLD; bright(GL_RGBA, GL_UNSIGNED_BYTE); glEnable(GL_TEXTURE_2D); GLint e[] = {GL_MODULATE, GL_DECAL, GL_BLEND, GL_REPLACE, GL_ADD}; for (int i = 0; i < 5; ++i) { glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, e[i]); shape(GL_QUADS); } glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE); glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_INTERPOLATE); glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, .3f); glActiveTexture(GL_TEXTURE1); bright(GL_RED, GL_UNSIGNED_BYTE); glEnable(GL_TEXTURE_2D); glEnable(GL_TEXTURE_GEN_S); glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP); shape(GL_QUADS); glMatrixMode(GL_TEXTURE); glScalef(2, 2, 1); shape(GL_QUADS); look();
    GLenum f[] = {GL_LUMINANCE, GL_ALPHA, GL_LUMINANCE_ALPHA, GL_INTENSITY}; static char d[S * S * 4]; for (int i = 0; i < 4; ++i) { glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, i & 1); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexImage2D(GL_TEXTURE_2D, 0, f[i], S, S, 0, i == 3 ? GL_LUMINANCE : f[i], GL_UNSIGNED_BYTE, d); shape(GL_QUADS); } look(); }
static void old_pixels(void) { OLD; static GLubyte d[S * S * 4]; glRasterPos2f(-.5f, -.5f); glDrawPixels(16, 16, GL_RGBA, GL_UNSIGNED_BYTE, d); glPixelZoom(2, -1); glDrawPixels(16, 16, GL_LUMINANCE, GL_UNSIGNED_BYTE, d); glPixelZoom(1, 1); glBitmap(16, 16, 0, 0, 16, 0, d); glCopyPixels(0, 0, 16, 16, GL_COLOR); glPixelTransferf(GL_RED_SCALE, .5f); glDrawPixels(8, 8, GL_BGRA, GL_UNSIGNED_BYTE, d); GLfloat z[256]; glReadPixels(0, 0, 16, 16, GL_DEPTH_COMPONENT, GL_FLOAT, z); GLubyte s[256]; glReadPixels(0, 0, 16, 16, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, s); look(); }
static void old_lists(void) { OLD; GLuint l = glGenLists(3); for (int i = 0; i < 3; ++i) { glNewList(l + i, i == 2 ? GL_COMPILE_AND_EXECUTE : GL_COMPILE); glPushMatrix(); glRotatef(20 * i, 0, 0, 1); shape(GL_TRIANGLE_STRIP); glPopMatrix(); glEndList(); } for (int i = 0; i < 20; ++i) glCallList(l + i % 3); glPushAttrib(GL_ALL_ATTRIB_BITS); glEnable(GL_CLIP_PLANE0); GLdouble q[] = {1, 0, 0, .2}; glClipPlane(GL_CLIP_PLANE0, q); glCallList(l); glPopAttrib();
    static const GLfloat v[] = {0, 0, 1, 0, 0, 1, 1, 1}; glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(2, GL_FLOAT, 0, v); glDrawArrays(GL_QUADS, 0, 4); static const GLubyte ix[] = {0, 1, 3, 2}; glDrawElements(GL_QUADS, 4, GL_UNSIGNED_BYTE, ix); static const GLdouble dv[] = {0, 0, 1, 0, 0, 1}; glVertexPointer(2, GL_DOUBLE, 0, dv); glDrawArrays(GL_TRIANGLES, 0, 3); static const GLshort sv[] = {0, 0, 1, 0, 0, 1}; glVertexPointer(2, GL_SHORT, 0, sv); glDrawArrays(GL_TRIANGLES, 0, 3); look(); }
static void old_arb(void) { OLD; const char *v = "!!ARBvp1.0\nMOV result.position, vertex.position;\nMOV result.color, vertex.color;\nMOV result.texcoord[0], vertex.texcoord[0];\nEND", *f = "!!ARBfp1.0\nTEMP a;\nTEX a, fragment.texcoord[0], texture[0], 2D;\nMUL result.color, a, fragment.color;\nEND"; GLuint p[2]; glGenProgramsARB(2, p); glBindProgramARB(GL_VERTEX_PROGRAM_ARB, p[0]); glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(v), v); glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, p[1]); glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(f), f); ok("arb"); glEnable(GL_VERTEX_PROGRAM_ARB); glEnable(GL_FRAGMENT_PROGRAM_ARB); bright(GL_RGBA, GL_UNSIGNED_BYTE); shape(GL_QUADS); look(); }
static void old_glsl(void) { OLD; prog("#version 120\nvarying vec3 n; void main(){n=gl_NormalMatrix*gl_Normal;gl_FrontColor=gl_Color;gl_BackColor=vec4(1);gl_TexCoord[0]=gl_TextureMatrix[0]*gl_MultiTexCoord0;gl_ClipVertex=gl_ModelViewMatrix*gl_Vertex;gl_FogFragCoord=1.;gl_Position=ftransform();}", "#version 120\n#extension GL_ARB_texture_rectangle:enable\nuniform sampler2D t; varying vec3 n; void main(){gl_FragData[0]=gl_Color*texture2D(t,gl_TexCoord[0].st)+vec4(n,0)+gl_LightSource[0].diffuse+gl_Fog.color+texture2DProj(t,gl_TexCoord[0]);}"); bright(GL_RGBA, GL_UNSIGNED_BYTE); glEnable(GL_VERTEX_PROGRAM_TWO_SIDE); shape(GL_QUADS); glEnable(GL_POINT_SPRITE); glPointSize(8); glTexEnvi(GL_POINT_SPRITE, GL_COORD_REPLACE, 1); shape(GL_POINTS); look(); }
static void old_accum(void) { ctx(0); CGLPixelFormatAttribute a[] = {kCGLPFAAccelerated, kCGLPFAOffScreen, 0}; (void)a; glClearAccum(0, 0, 0, 0); glGetError(); printf("strings %s\n", glGetString(GL_EXTENSIONS) ? "ok" : "none"); GLint m[4]; glGetIntegerv(GL_MAX_TEXTURE_SIZE, m); glGetIntegerv(GL_MAX_SAMPLES_EXT, m + 1); glGetIntegerv(GL_MAX_DRAW_BUFFERS, m + 2); printf("texture %d samples %d buffers %d\n", m[0], m[1], m[2]); ok("limits"); }

static const struct { const char *n; void (*f)(void); } K[] = {{"mipmaps", mipmaps}, {"mipmaps-cube", mipcube}, {"mipmaps-3d", mip3d}, {"targets", targets}, {"integers", integers}, {"mrt", mrt}, {"msaa", msaa}, {"msaa-texture", msaatex}, {"geometry", geometry}, {"tessellation", tessellation}, {"feedback", feedback}, {"uniform-blocks", uniforms}, {"indexed", indexed}, {"indirect", indirect}, {"vertex-formats", vertexformats}, {"queries", queries}, {"pixel-buffers", pixelbuffers}, {"compressed", compressed}, {"textures", textures}, {"samplers", samplers}, {"shadow", shadow}, {"points-lines", pointslines}, {"states", states}, {"clip", clip}, {"dual-source", dualsource}, {"layered", layered}, {"separable", separable}, {"doubles", doubles}, {"shaders", shaders}, {"flat", flat_}, {"copies", copies}, {"streaming", streaming}, {"sharing", sharing}, {"old-shapes", old_shapes}, {"old-light", old_light}, {"old-texture", old_texture}, {"old-pixels", old_pixels}, {"old-lists", old_lists}, {"old-arb", old_arb}, {"old-glsl", old_glsl}, {"old-limits", old_accum}};
enum { N = sizeof K / sizeof *K };
extern char **environ;
int main(int c, char **v) {
    if (c == 3 && !strcmp(v[1], "--in")) { for (int i = 0; i < N; ++i) if (!strcmp(K[i].n, v[2])) { K[i].f(); puts("@ok"); fflush(stdout); _exit(0); } return 64; }
    char self[4096]; uint32_t n = sizeof self; _NSGetExecutablePath(self, &n); int bad = 0, all = 0; setvbuf(stdout, NULL, _IOLBF, 0);
    for (int i = 0; i < N; ++i) {
        if (c > 1) { bool w = false; for (int k = 1; k < c; ++k) w |= !strcmp(v[k], K[i].n); if (!w) continue; }
        printf("== %s\n", K[i].n); char *a[] = {self, "--in", (char *)(uintptr_t)K[i].n, NULL}; pid_t p; int s = 0, t = 0; ++all;
        if (posix_spawn(&p, self, NULL, NULL, a, environ)) { ++bad; puts("cannot start"); continue; }
        while (!waitpid(p, &s, WNOHANG)) { usleep(20000); if (++t > 1000) { kill(p, SIGKILL); waitpid(p, &s, 0); puts("-> HANGS"); break; } }
        if (WIFSIGNALED(s)) printf("-> %s SIGNAL %d\n", K[i].n, WTERMSIG(s)); else if (WEXITSTATUS(s)) printf("-> %s FAILED\n", K[i].n); if (s) ++bad;
    }
    printf("%d of %d without an error\n", all - bad, all); return bad != 0;
}
