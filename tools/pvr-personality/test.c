/*
 * Checks of the PVR personality, without a window:
 *   make test
 * or by hand, with the libraries first in the search path:
 *   LD_LIBRARY_PATH=build PVR_GPU_SPEED=beaglebone build/test
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        bool ok_ = (cond);                                                  \
        printf("%s ", ok_ ? "ok  " : "FAIL");                               \
        printf(__VA_ARGS__);                                                \
        printf("\n");                                                       \
        failures += !ok_;                                                   \
    } while (0)

static double now(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static GLuint shader(GLenum type, const char *source, GLint *ok)
{
    GLuint s = glCreateShader(type);

    glShaderSource(s, 1, &source, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, ok);
    return s;
}

static GLuint program(const char *v, const char *f, GLint *ok)
{
    GLuint p = glCreateProgram();
    GLint vok, fok;

    glAttachShader(p, shader(GL_VERTEX_SHADER, v, &vok));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, f, &fok));
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, ok);
    return p;
}

int main(void)
{
    static const EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                   EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                   EGL_NONE };
    static const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 2,
                                      EGL_NONE };
    static const EGLint size[] = { EGL_WIDTH, 800, EGL_HEIGHT, 480,
                                   EGL_NONE };
    static const float quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static unsigned char pixels[1024 * 1024 * 4];
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLConfig c;
    EGLSurface s;
    EGLint n, v[2];
    GLint ok;
    GLuint p, t, b, big[40];
    double start, frame;
    const char *speed = getenv("PVR_GPU_SPEED");

    if (!eglInitialize(d, NULL, NULL) ||
        !eglChooseConfig(d, want, &c, 1, &n) || !n) {
        printf("no EGL display or config\n");
        return 1;
    }
    s = eglCreatePbufferSurface(d, c, size);
    eglMakeCurrent(d, s, s, eglCreateContext(d, c, EGL_NO_CONTEXT, version));

    CHECK(!strcmp(eglQueryString(d, EGL_VENDOR), "Imagination Technologies"),
          "EGL vendor %s", eglQueryString(d, EGL_VENDOR));
    CHECK(!strcmp((const char *)glGetString(GL_RENDERER), "PowerVR SGX 530"),
          "renderer %s", glGetString(GL_RENDERER));
    CHECK(strstr((const char *)glGetString(GL_EXTENSIONS),
                 "GL_IMG_texture_compression_pvrtc") &&
          !strstr((const char *)glGetString(GL_EXTENSIONS),
                  "GL_OES_standard_derivatives"),
          "extensions as Nokia's");
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, v);
    CHECK(v[0] == 2048, "GL_MAX_TEXTURE_SIZE %d", v[0]);
    glGetIntegerv(GL_MAX_VARYING_VECTORS, v);
    CHECK(v[0] == 8, "GL_MAX_VARYING_VECTORS %d", v[0]);
    {
        GLint range[2], bits;
        glGetShaderPrecisionFormat(GL_FRAGMENT_SHADER, GL_LOW_FLOAT, range,
                                   &bits);
        CHECK(range[0] == 1 && bits == 8, "lowp float range %d, bits %d",
              range[0], bits);
    }

    /* formats and sizes */
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4096, 4, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    CHECK(glGetError() == GL_INVALID_VALUE, "4096 wide texture refused");
    glTexImage2D(GL_TEXTURE_2D, 0, GL_BGRA_EXT, 4, 4, 0, GL_BGRA_EXT,
                 GL_UNSIGNED_BYTE, pixels);
    CHECK(glGetError() == GL_INVALID_ENUM, "BGRA refused");
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGB,
                 GL_UNSIGNED_BYTE, pixels);
    CHECK(glGetError() == GL_INVALID_OPERATION, "RGBA from RGB refused");
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 100, 100, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, pixels);
    glGenerateMipmap(GL_TEXTURE_2D);
    CHECK(glGetError() == GL_INVALID_OPERATION, "no mipmaps when not a power "
          "of two");
    glDeleteTextures(1, &t);

    /* shaders */
    p = program("attribute vec4 p; void main() { gl_Position = p; }",
                "#extension GL_OES_standard_derivatives : enable\n"
                "precision mediump float; varying vec2 t;"
                "void main() { gl_FragColor = vec4(dFdx(t), 0.0, 1.0); }",
                &ok);
    CHECK(!ok, "dFdx refused");
    p = program("attribute vec4 p; varying vec4 a, b, c, d, e, f, g, h, i;"
                "void main() { gl_Position = p; a = b = c = d = e = f = g = h"
                " = i = p; }",
                "precision mediump float; varying vec4 a, b, c, d, e, f, g, "
                "h, i; void main() { gl_FragColor = a + b + c + d + e + f + g"
                " + h + i; }", &ok);
    CHECK(!ok, "nine varying vectors refused");

    p = program("attribute vec4 p; varying vec2 t;"
                "void main() { gl_Position = p; t = p.xy * 0.5 + 0.5; }",
                "precision mediump float; uniform sampler2D s; varying vec2 t;"
                "void main() { gl_FragColor = texture2D(s, t) * 0.5 + "
                "vec4(t, 0.0, 0.1); }", &ok);
    CHECK(ok, "plain program links");
    glUseProgram(p);

    /* memory: 40 buffers of 2 MB do not fit in 76 MB */
    glGenBuffers(40, big);
    n = 0;
    for (int i = 0; i < 40; i++) {
        glBindBuffer(GL_ARRAY_BUFFER, big[i]);
        glBufferData(GL_ARRAY_BUFFER, 2 << 20, NULL, GL_STATIC_DRAW);
        if (glGetError() == GL_OUT_OF_MEMORY) {
            n++;
        }
    }
    CHECK(n == 3, "%d of 40 buffers of 2 MB out of memory (3 expected)", n);
    glDeleteBuffers(40, big);

    /* a texture's memory is taken when it is drawn */
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1024, 1024, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, pixels);

    glGenBuffers(1, &b);
    glBindBuffer(GL_ARRAY_BUFFER, b);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    /* 20 blended layers a frame, as tools/sgx530/buffer_updates.c, which
       takes 26 ms with Nokia's driver in the emulator */
    p = program("attribute vec4 p; void main() { gl_Position = p; }",
                "void main() { gl_FragColor = vec4(0.1, 0.2, 0.3, 0.1); }",
                &ok);
    glUseProgram(p);
    start = now();
    for (int f = 0; f < 30; f++) {
        glClear(GL_COLOR_BUFFER_BIT);
        for (int l = 0; l < 20; l++) {
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        eglSwapBuffers(d, s);
    }
    frame = (now() - start) / 30;
    printf("     frame %.1f ms\n", frame);
    if (speed && !strcmp(speed, "beaglebone")) {
        CHECK(frame > 18 && frame < 34, "20 blended layers take about 26 ms "
              "with the model");
    }

    /* changing the buffer that the last frame drew from waits */
    glClear(GL_COLOR_BUFFER_BIT);
    for (int l = 0; l < 20; l++) {
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    eglSwapBuffers(d, s);
    start = now();
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(quad), quad);
    frame = now() - start;
    printf("     glBufferSubData waited %.1f ms\n", frame);
    if (speed && !strcmp(speed, "beaglebone")) {
        CHECK(frame > 5, "glBufferSubData waits for the GPU");
    }

    printf("%s\n", failures ? "FAILED" : "all ok");
    return failures != 0;
}
