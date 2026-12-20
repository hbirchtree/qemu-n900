/*
 * What an OpenGL ES 2 driver says about itself, what it refuses, and how much
 * GPU memory it takes for each kind of buffer, texture and surface. Written
 * for Nokia's SGX driver on Maemo; the numbers feed the desktop library in
 * the separate mobile-gpu-workbench repository.
 *
 *   arm-maemo-linux-gnueabi-gcc -std=gnu99 -O1 -rdynamic -o driver_info \
 *       driver_info.c -lEGL -lGLESv2 -lX11 -lXau -lXdmcp -ldl
 *   DISPLAY=:0 ./driver_info
 *
 * The program counts GPU memory by standing in for PVRSRVAllocDeviceMem and
 * PVRSRVFreeDeviceMem, so it must be linked with -rdynamic. With another
 * driver, the memory lines stay at 0.
 */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <X11/Xlib.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

/* total counts what is in the range that each program gets for its
   buffers and textures (see docs/sgx530.md); other is the rest */
static long total, allocs, other;
static struct { void *info; unsigned size; int general; } live[8192];

static int general(void *info)
{
    unsigned a = ((unsigned *)info)[2];     /* sDevVAddr */
    return a >= 0x00400000 && a < 0x05000000;
}

int PVRSRVAllocDeviceMem(void *d, void *heap, unsigned attr, unsigned size,
                         unsigned align, void **info)
{
    static int (*real)(void *, void *, unsigned, unsigned, unsigned, void **);
    int e;

    if (!real)
        real = dlsym(RTLD_NEXT, "PVRSRVAllocDeviceMem");
    e = real(d, heap, attr, size, align, info);
    if (!e) {
        int g = general(*info);
        for (int i = 0; i < 8192; i++)
            if (!live[i].info) {
                live[i].info = *info;
                live[i].size = size;
                live[i].general = g;
                break;
            }
        if (g) {
            total += size;
            allocs++;
        } else
            other += size;
    }
    return e;
}

int PVRSRVFreeDeviceMem(void *d, void *info)
{
    static int (*real)(void *, void *);

    if (!real)
        real = dlsym(RTLD_NEXT, "PVRSRVFreeDeviceMem");
    for (int i = 0; i < 8192; i++)
        if (live[i].info == info) {
            if (live[i].general)
                total -= live[i].size;
            else
                other -= live[i].size;
            live[i].info = NULL;
            break;
        }
    return real(d, info);
}

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec * 1e3 + t.tv_usec / 1e3;
}

static EGLDisplay dpy;
static EGLSurface win;
static GLuint prog, quad;

static GLuint program(const char *v, const char *f)
{
    const char *s[2] = { v, f };
    GLuint p = glCreateProgram();

    for (int i = 0; i < 2; i++) {
        GLuint h = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(h, 1, &s[i], NULL);
        glCompileShader(h);
        glAttachShader(p, h);
    }
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    return p;
}

/* a 16 by 16 quad in the corner that samples texture unit 0 */
static void draw(void)
{
    glUseProgram(prog);
    glBindBuffer(GL_ARRAY_BUFFER, quad);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glViewport(0, 0, 16, 16);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* memory taken by what f does, then after drawing with it */
#define MEASURE(name, setup)                                               \
    do {                                                                   \
        long t0 = total, a0 = allocs, t1, a1;                              \
        GLenum e;                                                          \
        setup;                                                             \
        e = glGetError();                                                  \
        glFinish();                                                        \
        t1 = total, a1 = allocs;                                           \
        draw();                                                            \
        glFinish();                                                        \
        printf("mem %-34s %9ld %3ld  drawn %9ld %3ld  err %04x\n", name,   \
               t1 - t0, a1 - a0, total - t1, allocs - a1, e);              \
    } while (0)

static void limits(void)
{
    static const struct { GLenum e; const char *n; int count; } ints[] = {
#define I(x, c) { x, #x, c }
        I(GL_MAX_TEXTURE_SIZE, 1), I(GL_MAX_CUBE_MAP_TEXTURE_SIZE, 1),
        I(GL_MAX_RENDERBUFFER_SIZE, 1), I(GL_MAX_VIEWPORT_DIMS, 2),
        I(GL_MAX_VERTEX_ATTRIBS, 1), I(GL_MAX_VERTEX_UNIFORM_VECTORS, 1),
        I(GL_MAX_VARYING_VECTORS, 1), I(GL_MAX_FRAGMENT_UNIFORM_VECTORS, 1),
        I(GL_MAX_TEXTURE_IMAGE_UNITS, 1),
        I(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, 1),
        I(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, 1),
        I(GL_NUM_COMPRESSED_TEXTURE_FORMATS, 1),
        I(GL_NUM_SHADER_BINARY_FORMATS, 1), I(GL_SHADER_COMPILER, 1),
        I(GL_SUBPIXEL_BITS, 1), I(GL_RED_BITS, 1), I(GL_GREEN_BITS, 1),
        I(GL_BLUE_BITS, 1), I(GL_ALPHA_BITS, 1), I(GL_DEPTH_BITS, 1),
        I(GL_STENCIL_BITS, 1), I(GL_SAMPLE_BUFFERS, 1), I(GL_SAMPLES, 1),
        I(GL_IMPLEMENTATION_COLOR_READ_TYPE, 1),
        I(GL_IMPLEMENTATION_COLOR_READ_FORMAT, 1),
        I(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, 1),
#undef I
    };
    static const GLenum shaders[2] = { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER };
    static const GLenum precisions[6] = {
        GL_LOW_FLOAT, GL_MEDIUM_FLOAT, GL_HIGH_FLOAT,
        GL_LOW_INT, GL_MEDIUM_INT, GL_HIGH_INT };
    GLint v[64];
    GLfloat f[2];

    printf("GL_VENDOR %s\nGL_RENDERER %s\nGL_VERSION %s\n"
           "GL_SHADING_LANGUAGE_VERSION %s\nGL_EXTENSIONS %s\n",
           glGetString(GL_VENDOR), glGetString(GL_RENDERER),
           glGetString(GL_VERSION),
           glGetString(GL_SHADING_LANGUAGE_VERSION),
           glGetString(GL_EXTENSIONS));
    for (unsigned i = 0; i < sizeof(ints) / sizeof(*ints); i++) {
        memset(v, 0, sizeof(v));
        glGetIntegerv(ints[i].e, v);
        printf("%s %d", ints[i].n, v[0]);
        if (ints[i].count > 1)
            printf(" %d", v[1]);
        printf("  err %04x\n", glGetError());
    }
    glGetFloatv(GL_ALIASED_POINT_SIZE_RANGE, f);
    printf("GL_ALIASED_POINT_SIZE_RANGE %g %g\n", f[0], f[1]);
    glGetFloatv(GL_ALIASED_LINE_WIDTH_RANGE, f);
    printf("GL_ALIASED_LINE_WIDTH_RANGE %g %g\n", f[0], f[1]);
    glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, v);
    {
        int n = v[0] < 64 ? v[0] : 64;
        glGetIntegerv(GL_COMPRESSED_TEXTURE_FORMATS, v);
        printf("GL_COMPRESSED_TEXTURE_FORMATS");
        for (int i = 0; i < n; i++)
            printf(" 0x%04x", v[i]);
        printf("\n");
    }
    glGetIntegerv(GL_NUM_SHADER_BINARY_FORMATS, v);
    {
        int n = v[0] < 64 ? v[0] : 64;
        glGetIntegerv(GL_SHADER_BINARY_FORMATS, v);
        printf("GL_SHADER_BINARY_FORMATS");
        for (int i = 0; i < n; i++)
            printf(" 0x%04x", v[i]);
        printf("\n");
    }
    for (int s = 0; s < 2; s++)
        for (int p = 0; p < 6; p++) {
            GLint range[2] = { -1, -1 }, precision = -1;
            glGetShaderPrecisionFormat(shaders[s], precisions[p], range,
                                       &precision);
            printf("precision %s %d: range %d %d, precision %d\n",
                   s ? "fragment" : "vertex", p, range[0], range[1],
                   precision);
        }
    glGetError();
}

static void configs(void)
{
    static const struct { EGLint a; const char *n; } attrs[] = {
#define A(x) { x, #x }
        A(EGL_CONFIG_ID), A(EGL_BUFFER_SIZE), A(EGL_RED_SIZE),
        A(EGL_GREEN_SIZE), A(EGL_BLUE_SIZE), A(EGL_ALPHA_SIZE),
        A(EGL_DEPTH_SIZE), A(EGL_STENCIL_SIZE), A(EGL_SAMPLE_BUFFERS),
        A(EGL_SAMPLES), A(EGL_SURFACE_TYPE), A(EGL_RENDERABLE_TYPE),
        A(EGL_CONFORMANT), A(EGL_CONFIG_CAVEAT), A(EGL_NATIVE_VISUAL_ID),
        A(EGL_NATIVE_RENDERABLE), A(EGL_BIND_TO_TEXTURE_RGB),
        A(EGL_BIND_TO_TEXTURE_RGBA), A(EGL_MAX_PBUFFER_WIDTH),
        A(EGL_MAX_PBUFFER_HEIGHT), A(EGL_MIN_SWAP_INTERVAL),
        A(EGL_MAX_SWAP_INTERVAL), A(EGL_LEVEL), A(EGL_TRANSPARENT_TYPE),
#undef A
    };
    EGLConfig c[64];
    EGLint n;

    printf("EGL_VENDOR %s\nEGL_VERSION %s\nEGL_CLIENT_APIS %s\n"
           "EGL_EXTENSIONS %s\n",
           eglQueryString(dpy, EGL_VENDOR), eglQueryString(dpy, EGL_VERSION),
           eglQueryString(dpy, EGL_CLIENT_APIS),
           eglQueryString(dpy, EGL_EXTENSIONS));
    eglGetConfigs(dpy, c, 64, &n);
    for (int i = 0; i < n; i++) {
        printf("config");
        for (unsigned j = 0; j < sizeof(attrs) / sizeof(*attrs); j++) {
            EGLint v = -1;
            eglGetConfigAttrib(dpy, c[i], attrs[j].a, &v);
            printf(" %s=%d", attrs[j].n + 4, v);
        }
        printf("\n");
    }
}

static GLuint texture(GLenum target)
{
    GLuint t;

    glGenTextures(1, &t);
    glBindTexture(target, t);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    return t;
}

/* uploads of size w by h in a format, then a delete */
static void tex(const char *name, GLenum format, GLenum type, int w, int h,
                int mips)
{
    static unsigned char pixels[2048 * 2048 * 4];
    GLuint t;
    long before = total;

    MEASURE(name, {
        t = texture(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0, format, type, pixels);
        if (mips) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                            GL_LINEAR_MIPMAP_LINEAR);
            glGenerateMipmap(GL_TEXTURE_2D);
        }
    });
    glDeleteTextures(1, &t);
    glFinish();
    printf("    left %ld\n", total - before);
}

static void ctex(const char *name, GLenum format, int w, int h, int size)
{
    static unsigned char data[2048 * 2048];
    GLuint t;

    MEASURE(name, {
        t = texture(GL_TEXTURE_2D);
        glCompressedTexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0, size, data);
    });
    glDeleteTextures(1, &t);
}

static void buf(const char *name, GLenum target, int size, GLenum usage)
{
    GLuint b;
    long before = total;

    MEASURE(name, {
        glGenBuffers(1, &b);
        glBindBuffer(target, b);
        glBufferData(target, size, NULL, usage);
    });
    glDeleteBuffers(1, &b);
    glFinish();
    printf("    left %ld\n", total - before);
}

static void rb(const char *name, GLenum format, int w, int h)
{
    GLuint r;

    MEASURE(name, {
        glGenRenderbuffers(1, &r);
        glBindRenderbuffer(GL_RENDERBUFFER, r);
        glRenderbufferStorage(GL_RENDERBUFFER, format, w, h);
    });
    glDeleteRenderbuffers(1, &r);
}

/* a framebuffer with a w by h colour texture and maybe a depth buffer,
   cleared and drawn into */
static void fbo(const char *name, int w, int h, GLenum depth)
{
    GLuint f, t, r = 0;
    GLenum status;
    long t0 = total, a0 = allocs, t1;

    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    t = texture(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, t, 0);
    if (depth) {
        glGenRenderbuffers(1, &r);
        glBindRenderbuffer(GL_RENDERBUFFER, r);
        glRenderbufferStorage(GL_RENDERBUFFER, depth, w, h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                  GL_RENDERBUFFER, r);
    }
    status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glFinish();
    t1 = total;
    glViewport(0, 0, w, h);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glBindTexture(GL_TEXTURE_2D, 0);
    draw();
    glFinish();
    printf("mem %-34s %9ld  drawn %9ld  allocs %ld  status %04x\n", name,
           t1 - t0, total - t1, allocs - a0, status);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &f);
    glDeleteTextures(1, &t);
    if (r)
        glDeleteRenderbuffers(1, &r);
    glFinish();
    printf("    left %ld\n", total - t0);
}

/* is the texture copied or waited for when it changes while in use? */
static void texture_in_use(void)
{
    static unsigned char pixels[1024 * 1024 * 4];
    double a;
    long t0;

    texture(GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1024, 1024, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, pixels);
    draw();
    glFinish();
    for (int i = 0; i < 3; i++) {
        /* a slow frame that uses the texture */
        glViewport(0, 0, 800, 480);
        glUseProgram(prog);
        glEnable(GL_BLEND);
        for (int l = 0; l < 20; l++)
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisable(GL_BLEND);
        eglSwapBuffers(dpy, win);
        t0 = total;
        a = now();
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RGBA,
                        GL_UNSIGNED_BYTE, pixels);
        printf("texture in use: glTexSubImage2D 64x64 %.1f ms, mem %ld\n",
               now() - a, total - t0);
        glViewport(0, 0, 800, 480);
        for (int l = 0; l < 20; l++)
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        eglSwapBuffers(dpy, win);
        t0 = total;
        a = now();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1024, 1024, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, pixels);
        printf("texture in use: glTexImage2D 1024x1024 %.1f ms, mem %ld\n",
               now() - a, total - t0);
    }
    glFinish();
    printf("texture in use: mem after glFinish %ld\n", total);
    for (int i = 0; i < 2; i++) {
        draw();
        glFinish();
        t0 = total;
        a = now();
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RGBA,
                        GL_UNSIGNED_BYTE, pixels);
        printf("texture idle: glTexSubImage2D 64x64 %.1f ms, mem %ld\n",
               now() - a, total - t0);
        draw();
        glFinish();
        printf("texture idle: mem after drawing %ld\n", total);
    }
    /* Nokia's driver frees something twice when a texture that was
       replaced like this is deleted, so it is left alone */
}

/* what the driver refuses */
static void refusals(void)
{
    static unsigned char pixels[4096 * 4];
    static const GLenum formats[][2] = {
        { GL_RGBA, GL_UNSIGNED_BYTE }, { GL_RGB, GL_UNSIGNED_BYTE },
        { GL_RGB, GL_UNSIGNED_SHORT_5_6_5 },
        { GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4 },
        { GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1 },
        { GL_LUMINANCE, GL_UNSIGNED_BYTE }, { GL_ALPHA, GL_UNSIGNED_BYTE },
        { GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE },
        { 0x80E1 /* GL_BGRA_EXT */, GL_UNSIGNED_BYTE }, { GL_RGBA, GL_FLOAT },
        { GL_RGBA, GL_HALF_FLOAT_OES }, { GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT },
        { GL_DEPTH_COMPONENT, GL_UNSIGNED_INT },
        { GL_DEPTH_STENCIL_OES, GL_UNSIGNED_INT_24_8_OES },
        { 0x1903 /* GL_RED */, GL_UNSIGNED_BYTE },
    };
    static const GLenum rbs[] = {
        GL_RGBA4, GL_RGB5_A1, GL_RGB565, GL_DEPTH_COMPONENT16,
        GL_STENCIL_INDEX8, GL_RGBA8_OES, GL_RGB8_OES, GL_DEPTH_COMPONENT24_OES,
        GL_DEPTH24_STENCIL8_OES,
    };
    GLuint t = texture(GL_TEXTURE_2D);

    for (unsigned i = 0; i < sizeof(formats) / sizeof(*formats); i++) {
        glTexImage2D(GL_TEXTURE_2D, 0, formats[i][0], 4, 4, 0, formats[i][0],
                     formats[i][1], pixels);
        printf("teximage 0x%04x 0x%04x err %04x\n", formats[i][0],
               formats[i][1], glGetError());
    }
    for (int s = 2048; s <= 4096; s *= 2) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, s, 1, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, NULL);
        printf("teximage width %d err %04x\n", s, glGetError());
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGB,
                 GL_UNSIGNED_BYTE, pixels);
    printf("teximage RGBA from RGB err %04x\n", glGetError());
    glDeleteTextures(1, &t);
    for (unsigned i = 0; i < sizeof(rbs) / sizeof(*rbs); i++) {
        GLuint r, f;
        glGenRenderbuffers(1, &r);
        glBindRenderbuffer(GL_RENDERBUFFER, r);
        glRenderbufferStorage(GL_RENDERBUFFER, rbs[i], 64, 64);
        printf("renderbuffer 0x%04x err %04x", rbs[i], glGetError());
        glGenFramebuffers(1, &f);
        glBindFramebuffer(GL_FRAMEBUFFER, f);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER,
            rbs[i] == GL_DEPTH_COMPONENT16 || rbs[i] == GL_DEPTH_COMPONENT24_OES
                || rbs[i] == GL_DEPTH24_STENCIL8_OES ? GL_DEPTH_ATTACHMENT
            : rbs[i] == GL_STENCIL_INDEX8 ? GL_STENCIL_ATTACHMENT
            : GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, r);
        printf(" alone status %04x\n", glCheckFramebufferStatus(GL_FRAMEBUFFER));
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &f);
        glDeleteRenderbuffers(1, &r);
        glGetError();
    }
    /* texture formats as colour attachments */
    for (unsigned i = 0; i < 7; i++) {
        GLuint f, c = texture(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, formats[i][0], 64, 64, 0,
                     formats[i][0], formats[i][1], NULL);
        glGenFramebuffers(1, &f);
        glBindFramebuffer(GL_FRAMEBUFFER, f);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, c, 0);
        printf("colour texture 0x%04x 0x%04x status %04x\n", formats[i][0],
               formats[i][1], glCheckFramebufferStatus(GL_FRAMEBUFFER));
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &f);
        glDeleteTextures(1, &c);
        glGetError();
    }
}

/* NPOT textures with REPEAT or mipmaps: drawn, or black? */
static void npot(void)
{
    static unsigned char white[100 * 100 * 4];
    static const struct { const char *n; GLenum wrap, min; } cases[] = {
        { "npot clamp linear", GL_CLAMP_TO_EDGE, GL_LINEAR },
        { "npot repeat linear", GL_REPEAT, GL_LINEAR },
        { "npot clamp mipmap", GL_CLAMP_TO_EDGE, GL_LINEAR_MIPMAP_LINEAR },
    };
    GLuint t = texture(GL_TEXTURE_2D);
    unsigned char px[4];

    memset(white, 255, sizeof(white));
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 100, 100, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, white);
    for (int i = 0; i < 3; i++) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, cases[i].wrap);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, cases[i].wrap);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, cases[i].min);
        glClearColor(0.5f, 0.5f, 0.5f, 1);
        glViewport(0, 0, 800, 480);
        glClear(GL_COLOR_BUFFER_BIT);
        draw();
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        printf("%s: pixel %d %d %d %d err %04x\n", cases[i].n, px[0], px[1],
               px[2], px[3], glGetError());
    }
    glGenerateMipmap(GL_TEXTURE_2D);
    printf("npot glGenerateMipmap err %04x\n", glGetError());
    glDeleteTextures(1, &t);
}

int main(int argc, char **argv)
{
    static const EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                   EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                   EGL_NONE };
    static const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 2,
                                      EGL_NONE };
    static const float corners[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    Display *x = XOpenDisplay(NULL);
    Window w = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, 800, 480,
                                   0, 0, 0);
    EGLConfig c;
    EGLContext ctx;
    EGLint n;
    long t0;

    setvbuf(stdout, NULL, _IOLBF, 0);
    XMapWindow(x, w);
    XFlush(x);
    dpy = eglGetDisplay((EGLNativeDisplayType)x);
    t0 = total;
    eglInitialize(dpy, NULL, NULL);
    printf("mem eglInitialize %ld\n", total - t0);
    configs();
    eglChooseConfig(dpy, want, &c, 1, &n);
    t0 = total;
    ctx = eglCreateContext(dpy, c, EGL_NO_CONTEXT, version);
    printf("mem eglCreateContext %ld\n", total - t0);
    t0 = total;
    win = eglCreateWindowSurface(dpy, c, (EGLNativeWindowType)w, NULL);
    printf("mem eglCreateWindowSurface 800x480 %ld\n", total - t0);
    t0 = total;
    eglMakeCurrent(dpy, win, win, ctx);
    printf("mem eglMakeCurrent %ld\n", total - t0);
    t0 = total;
    glClear(GL_COLOR_BUFFER_BIT);
    eglSwapBuffers(dpy, win);
    glClear(GL_COLOR_BUFFER_BIT);
    eglSwapBuffers(dpy, win);
    glFinish();
    printf("mem first two frames %ld\n", total - t0);
    printf("mem total now %ld, elsewhere %ld\n", total, other);
    if (argc > 1 && !strcmp(argv[1], "inuse")) {
        prog = program("attribute vec4 p; varying vec2 t;"
                       "void main() { gl_Position = p; t = p.xy; }",
                       "precision mediump float; uniform sampler2D s;"
                       "varying vec2 t;"
                       "void main() { gl_FragColor = texture2D(s, t); }");
        glGenBuffers(1, &quad);
        glBindBuffer(GL_ARRAY_BUFFER, quad);
        glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners,
                     GL_STATIC_DRAW);
        texture_in_use();
        return 0;
    }

    limits();

    t0 = total;
    prog = program("attribute vec4 p; varying vec2 t;"
                   "void main() { gl_Position = p; t = p.xy; }",
                   "precision mediump float; uniform sampler2D s;"
                   "varying vec2 t;"
                   "void main() { gl_FragColor = texture2D(s, t); }");
    printf("mem program %ld\n", total - t0);
    glGenBuffers(1, &quad);
    glBindBuffer(GL_ARRAY_BUFFER, quad);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    draw();
    glFinish();

    buf("buffer 1", GL_ARRAY_BUFFER, 1, GL_STATIC_DRAW);
    buf("buffer 100", GL_ARRAY_BUFFER, 100, GL_STATIC_DRAW);
    buf("buffer 4096", GL_ARRAY_BUFFER, 4096, GL_STATIC_DRAW);
    buf("buffer 4097", GL_ARRAY_BUFFER, 4097, GL_STATIC_DRAW);
    buf("buffer 65536", GL_ARRAY_BUFFER, 65536, GL_STATIC_DRAW);
    buf("buffer 1000000", GL_ARRAY_BUFFER, 1000000, GL_STATIC_DRAW);
    buf("buffer 1000000 dynamic", GL_ARRAY_BUFFER, 1000000, GL_DYNAMIC_DRAW);
    buf("buffer 1000000 stream", GL_ARRAY_BUFFER, 1000000, GL_STREAM_DRAW);
    buf("index buffer 1000000", GL_ELEMENT_ARRAY_BUFFER, 1000000,
        GL_STATIC_DRAW);

    tex("rgba 1x1", GL_RGBA, GL_UNSIGNED_BYTE, 1, 1, 0);
    tex("rgba 8x8", GL_RGBA, GL_UNSIGNED_BYTE, 8, 8, 0);
    tex("rgba 16x16", GL_RGBA, GL_UNSIGNED_BYTE, 16, 16, 0);
    tex("rgba 32x32", GL_RGBA, GL_UNSIGNED_BYTE, 32, 32, 0);
    tex("rgba 64x64", GL_RGBA, GL_UNSIGNED_BYTE, 64, 64, 0);
    tex("rgba 256x256", GL_RGBA, GL_UNSIGNED_BYTE, 256, 256, 0);
    tex("rgba 256x256 mips", GL_RGBA, GL_UNSIGNED_BYTE, 256, 256, 1);
    tex("rgba 256x64", GL_RGBA, GL_UNSIGNED_BYTE, 256, 64, 0);
    tex("rgba 100x100", GL_RGBA, GL_UNSIGNED_BYTE, 100, 100, 0);
    tex("rgba 100x60", GL_RGBA, GL_UNSIGNED_BYTE, 100, 60, 0);
    tex("rgba 129x129", GL_RGBA, GL_UNSIGNED_BYTE, 129, 129, 0);
    tex("rgba 1024x1024", GL_RGBA, GL_UNSIGNED_BYTE, 1024, 1024, 0);
    tex("rgba 1024x1024 mips", GL_RGBA, GL_UNSIGNED_BYTE, 1024, 1024, 1);
    tex("rgba 2048x2048", GL_RGBA, GL_UNSIGNED_BYTE, 2048, 2048, 0);
    tex("rgb 256x256", GL_RGB, GL_UNSIGNED_BYTE, 256, 256, 0);
    tex("rgb565 256x256", GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 256, 256, 0);
    tex("rgba4444 256x256", GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, 256, 256, 0);
    tex("rgba5551 256x256", GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, 256, 256, 0);
    tex("luminance 256x256", GL_LUMINANCE, GL_UNSIGNED_BYTE, 256, 256, 0);
    tex("alpha 256x256", GL_ALPHA, GL_UNSIGNED_BYTE, 256, 256, 0);
    tex("lum alpha 256x256", GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, 256, 256,
        0);
    tex("rgba 256x256 no pixels", GL_RGBA, GL_UNSIGNED_BYTE, 256, 256, 0);
    ctex("pvrtc 4bpp rgba 256x256", GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG, 256,
         256, 256 * 256 / 2);
    ctex("pvrtc 2bpp rgba 256x256", GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG, 256,
         256, 256 * 256 / 4);
    ctex("etc1 256x256", GL_ETC1_RGB8_OES, 256, 256, 256 * 256 / 2);
    {
        static unsigned char pixels[256 * 256 * 4];
        GLuint t;
        MEASURE("cube rgba 256", {
            t = texture(GL_TEXTURE_CUBE_MAP);
            for (int f = 0; f < 6; f++)
                glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA,
                             256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        });
        glDeleteTextures(1, &t);
    }

    printf("mem textures deleted, now %ld\n", total);
    for (int i = 0; i < 3; i++) {
        eglSwapBuffers(dpy, win);
        glFinish();
        printf("mem after a swap %ld\n", total);
    }
    tex("rgba 1024x1024 again", GL_RGBA, GL_UNSIGNED_BYTE, 1024, 1024, 0);
    tex("rgba 512x512", GL_RGBA, GL_UNSIGNED_BYTE, 512, 512, 0);
    tex("rgba 512x512 again", GL_RGBA, GL_UNSIGNED_BYTE, 512, 512, 0);
    {
        static unsigned char pixels[512 * 512 * 4];
        GLuint t[4];
        glGenTextures(4, t);
        for (int i = 0; i < 4; i++) {
            glBindTexture(GL_TEXTURE_2D, t[i]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 512, 512, 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, pixels);
            draw();
        }
        glFinish();
        printf("mem four 512x512 drawn, now %ld\n", total);
        glDeleteTextures(4, t);
        glFinish();
        printf("mem four deleted, now %ld\n", total);
    }
    if (argc > 1 && !strcmp(argv[1], "textures"))
        return 0;

    rb("renderbuffer depth16 800x480", GL_DEPTH_COMPONENT16, 800, 480);
    rb("renderbuffer rgb565 800x480", GL_RGB565, 800, 480);
    rb("renderbuffer rgba4 800x480", GL_RGBA4, 800, 480);
    rb("renderbuffer rgba8 800x480", GL_RGBA8_OES, 800, 480);
    rb("renderbuffer d24s8 800x480", GL_DEPTH24_STENCIL8_OES, 800, 480);
    fbo("fbo rgba 256x256", 256, 256, 0);
    fbo("fbo rgba 512x512 depth16", 512, 512, GL_DEPTH_COMPONENT16);
    fbo("fbo rgba 800x480 depth16", 800, 480, GL_DEPTH_COMPONENT16);
    fbo("fbo rgba 1024x1024 depth16", 1024, 1024, GL_DEPTH_COMPONENT16);

    refusals();
    npot();
    texture_in_use();
    printf("mem total at end %ld, elsewhere %ld\n", total, other);
    return 0;
}
