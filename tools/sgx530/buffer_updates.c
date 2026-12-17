/*
 * How Nokia's GLES 2 driver treats updates of a buffer that the GPU may still
 * need: buffer_updates MODE [frames] [layers] [early]
 *   orphan  glBufferData(NULL) on a 5 MB buffer, then glBufferSubData of 64 KB
 *   sub     only glBufferSubData of 64 KB
 *   ring2, ring3  that many 5 MB buffers in turn, glBufferSubData
 *   client  a client-side array of 64 KB, no buffer
 *   unused  glBufferSubData into a buffer that is never drawn from, and the
 *           tiny triangles from a client-side array
 * Each frame also draws "layers" blended full-screen quads, so that the GPU
 * is busy and frames are in flight. With "early" as a fourth argument, the
 * update comes before those, at the start of the frame.
 *
 * Build with the Maemo toolchain, then run in the desktop session, ideally with
 * memlog.so preloaded:
 *   gcc -O2 -std=gnu99 -o buffer_updates buffer_updates.c -lGLESv2 -lEGL \
 *       -lX11 -lXau -lXdmcp -ldl
 *   DISPLAY=:0 LD_PRELOAD=./memlog.so ./buffer_updates orphan
 */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <X11/Xlib.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#define BIG (5 << 20)
#define SMALL (64 << 10)

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec * 1e3 + t.tv_usec / 1e3;
}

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
    glUseProgram(p);
    return p;
}

static int cmp(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "orphan";
    int frames = argc > 2 ? atoi(argv[2]) : 60;
    int layers = argc > 3 ? atoi(argv[3]) : 20;
    int ring = !strncmp(mode, "ring", 4) ? atoi(mode + 4) : 1;
    int early = argc > 4 && !strcmp(argv[4], "early");
    int uses_buffer = strcmp(mode, "client") && strcmp(mode, "unused");
    void (*mark)(const char *) = dlsym(RTLD_DEFAULT, "say_mark");
    static const float quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static float small[SMALL / 4];
    static double update[1000], frame[1000];
    GLuint buffers[8], quad_buffer;
    Display *x = XOpenDisplay(NULL);
    Window w = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, 800, 480,
                                   0, 0, 0);
    EGLDisplay d = eglGetDisplay((EGLNativeDisplayType)x);
    EGLConfig c;
    EGLint n;
    static const EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                   EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_NONE };
    static const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLSurface s;
    double start, last;

    XMapWindow(x, w);
    XFlush(x);
    eglInitialize(d, NULL, NULL);
    eglChooseConfig(d, want, &c, 1, &n);
    s = eglCreateWindowSurface(d, c, (EGLNativeWindowType)w, NULL);
    eglMakeCurrent(d, s, s, eglCreateContext(d, c, EGL_NO_CONTEXT, version));

    program("attribute vec4 p; void main() { gl_Position = p; }",
            "void main() { gl_FragColor = vec4(0.1, 0.2, 0.3, 0.1); }");
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnableVertexAttribArray(0);
    glGenBuffers(1, &quad_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, quad_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    if (strcmp(mode, "client")) {
        glGenBuffers(ring, buffers);
        for (int i = 0; i < ring; i++) {
            glBindBuffer(GL_ARRAY_BUFFER, buffers[i]);
            glBufferData(GL_ARRAY_BUFFER, BIG, NULL, GL_DYNAMIC_DRAW);
        }
    }
    printf("mode %s, %d frames, %d layers, error %x\n", mode, frames, layers,
           glGetError());
    if (mark)
        mark("start");

    start = last = now();
    for (int f = 0; f < frames && f < 1000; f++) {
        double t;

        for (int i = 0; i < SMALL / 4; i++)     /* tiny triangles */
            small[i] = (i & 1 ? 0.9f : -0.9f) + (f + i) % 7 * 1e-4f;
        if (early) {
            t = now();
            if (!strcmp(mode, "client")) {
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, small);
            } else {
                glBindBuffer(GL_ARRAY_BUFFER, buffers[f % ring]);
                if (!strcmp(mode, "orphan"))
                    glBufferData(GL_ARRAY_BUFFER, BIG, NULL, GL_DYNAMIC_DRAW);
                glBufferSubData(GL_ARRAY_BUFFER, 0, SMALL, small);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
            }
            update[f] = now() - t;
        }
        glClear(GL_COLOR_BUFFER_BIT);
        glBindBuffer(GL_ARRAY_BUFFER, quad_buffer);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
        for (int l = 0; l < layers; l++)
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        if (!early) {
            t = now();
            if (!strcmp(mode, "client")) {
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, small);
            } else {
                glBindBuffer(GL_ARRAY_BUFFER, buffers[f % ring]);
                if (!strcmp(mode, "orphan"))
                    glBufferData(GL_ARRAY_BUFFER, BIG, NULL, GL_DYNAMIC_DRAW);
                glBufferSubData(GL_ARRAY_BUFFER, 0, SMALL, small);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
            }
            update[f] = now() - t;
        }
        glBindBuffer(GL_ARRAY_BUFFER, uses_buffer ? buffers[f % ring] : 0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0,
                              uses_buffer ? NULL : small);
        glDrawArrays(GL_TRIANGLES, 0, SMALL / 8 / 3 * 3);
        eglSwapBuffers(d, s);
        t = now();
        frame[f] = t - last;
        last = t;
    }
    if (mark)
        mark("end");
    qsort(update, frames, sizeof(double), cmp);
    qsort(frame, frames, sizeof(double), cmp);
    printf("update: median %.2f ms, max %.2f; frame: median %.1f ms, "
           "max %.1f; all %.0f ms; error %x\n", update[frames / 2],
           update[frames - 1], frame[frames / 2], frame[frames - 1],
           now() - start, glGetError());
    return 0;
}
