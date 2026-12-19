/*
 * Draws the same scenes with several fragment shaders, so that the time that
 * the PVR personality estimates can be held against the emulator, which runs
 * the code of Nokia's own compiler: each case is 8 frames of 10 blended
 * layers over 800x480, with a second's pause before the next case.
 *
 * On the host, with the personality:
 *   cc -o compare compare.c -lEGL -lGLESv2
 *   LD_LIBRARY_PATH=build PVR_GPU_SPEED=beaglebone PVR_VERBOSE=3 ./compare
 * In Maemo, under the emulator with gpu_speed: beaglebone and the trace
 * event sgx530_time (a number as argument draws only that case):
 *   arm-maemo-linux-gnueabi-gcc -std=gnu99 -DMAEMO -o compare compare.c \
 *       -lEGL -lGLESv2 -lX11 -lXau -lXdmcp
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef MAEMO
#include <X11/Xlib.h>
#endif

static const char vertex[] =
    "attribute vec4 p; varying vec2 uv; varying vec3 n; varying vec4 col;"
    "void main() { gl_Position = p; uv = p.xy * 0.5 + 0.5;"
    " n = vec3(p.xy, 1.0); col = p * 0.5 + 0.5; }";

static const struct { const char *name, *fragment; } cases[] = {
    { "clear only", NULL },
    { "colour",
      "precision mediump float;"
      "void main() { gl_FragColor = vec4(0.2, 0.3, 0.4, 0.1); }" },
    { "texture",
      "precision mediump float; uniform sampler2D s; varying vec2 uv;"
      "void main() { gl_FragColor = texture2D(s, uv) * 0.1; }" },
    { "three textures",
      "precision mediump float; uniform sampler2D a, b, c; uniform float k;"
      "varying vec2 uv; varying vec3 n;"
      "void main() { vec3 base = texture2D(a, uv).rgb;"
      " vec3 micro = texture2D(b, uv * 4.0).rgb;"
      " vec3 light = mix(vec3(1.0), texture2D(c, n.xy).rgb, k);"
      " gl_FragColor = vec4(base * micro * light, 0.1); }" },
    { "lighting",
      "precision mediump float; uniform vec3 l; varying vec3 n; varying vec4 col;"
      "void main() { vec3 m = normalize(n); float d = max(dot(m, l), 0.0);"
      " float s = pow(max(dot(reflect(-l, m), vec3(0.0, 0.0, 1.0)), 0.0),"
      " 16.0);"
      " gl_FragColor = vec4(col.rgb * d + s, 0.1); }" },
    { "loop",
      "precision mediump float; uniform sampler2D s; varying vec2 uv;"
      "void main() { vec4 sum = vec4(0.0);"
      " for (int i = 0; i < 4; i++) {"
      "  sum += texture2D(s, uv + float(i) * 0.01); }"
      " gl_FragColor = sum * 0.025; }" },
    { "discard",
      "precision mediump float; uniform sampler2D s; varying vec2 uv;"
      "void main() { vec4 c = texture2D(s, uv);"
      " if (c.a < 0.5) discard; gl_FragColor = c * 0.1; }" },
    { "varyings",
      "precision mediump float; varying vec2 uv; varying vec3 n;"
      " varying vec4 col;"
      "void main() { gl_FragColor = vec4(uv, n.z, 1.0) * col * 0.1; }" },
    { "math",
      "precision highp float; varying vec2 uv;"
      "void main() { float a = sin(uv.x * 6.0) * cos(uv.y * 6.0);"
      " float b = exp(-uv.x) + sqrt(uv.y);"
      " gl_FragColor = vec4(a, b, a * b, 0.1); }" },
};

int main(int argc, char **argv)
{
    int only = argc > 1 ? atoi(argv[1]) : -1;

    static const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 2,
                                      EGL_NONE };
    static const float quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static unsigned char pixels[256 * 256 * 4];
    EGLConfig config;
    EGLSurface surface;
    EGLint n;
    GLuint t;
#ifdef MAEMO
    static const EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                   EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                   EGL_NONE };
    Display *x = XOpenDisplay(NULL);
    Window w = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, 800, 480,
                                   0, 0, 0);
    EGLDisplay d = eglGetDisplay((EGLNativeDisplayType)x);

    XMapWindow(x, w);
    XFlush(x);
    eglInitialize(d, NULL, NULL);
    eglChooseConfig(d, want, &config, 1, &n);
    surface = eglCreateWindowSurface(d, config, (EGLNativeWindowType)w, NULL);
#else
    static const EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                   EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                   EGL_RED_SIZE, 5, EGL_NONE };
    static const EGLint size[] = { EGL_WIDTH, 800, EGL_HEIGHT, 480,
                                   EGL_NONE };
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);

    eglInitialize(d, NULL, NULL);
    eglChooseConfig(d, want, &config, 1, &n);
    surface = eglCreatePbufferSurface(d, config, size);
#endif
    eglMakeCurrent(d, surface, surface,
                   eglCreateContext(d, config, EGL_NO_CONTEXT, version));

    for (int i = 0; i < 256 * 256 * 4; i++) {
        pixels[i] = i * 7 + (i >> 10);
    }
    for (int u = 0; u < 3; u++) {
        glActiveTexture(GL_TEXTURE0 + u);
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        GL_LINEAR_MIPMAP_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, pixels);
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glViewport(0, 0, 800, 480);

    for (size_t c = 0; c < sizeof(cases) / sizeof(*cases); c++) {
        GLuint p = 0;

        if (only >= 0 && (size_t)only != c) {
            continue;
        }
        if (cases[c].fragment) {
            const char *s[2] = { vertex, cases[c].fragment };
            GLint ok;

            p = glCreateProgram();
            for (int i = 0; i < 2; i++) {
                GLuint h = glCreateShader(i ? GL_FRAGMENT_SHADER
                                            : GL_VERTEX_SHADER);
                glShaderSource(h, 1, &s[i], NULL);
                glCompileShader(h);
                glAttachShader(p, h);
            }
            glBindAttribLocation(p, 0, "p");
            glLinkProgram(p);
            glGetProgramiv(p, GL_LINK_STATUS, &ok);
            if (!ok) {
                printf("%s: does not link\n", cases[c].name);
                continue;
            }
            glUseProgram(p);
            for (int u = 0; u < 3; u++) {
                char name[2] = { "abc"[u], 0 };
                glUniform1i(glGetUniformLocation(p, name), u);
            }
            glUniform1i(glGetUniformLocation(p, "s"), 0);
            glUniform1f(glGetUniformLocation(p, "k"), 0.5f);
            glUniform3f(glGetUniformLocation(p, "l"), 0.3f, 0.5f, 0.8f);
        }
        printf("case %s\n", cases[c].name);
        fflush(stdout);
        for (int f = 0; f < 8; f++) {
            glClear(GL_COLOR_BUFFER_BIT);
            for (int l = 0; p && l < 10; l++) {
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }
            eglSwapBuffers(d, surface);
        }
        glFinish();
        sleep(1);
    }
    return 0;
}
