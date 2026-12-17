/*
 * Measures how long the parts of drawing take on a real SGX530, with ordinary
 * OpenGL ES 2. Needs the same board as on_chip.c, which has the instructions.
 *
 *   timing DEVICE [SIZE] [x]
 *
 * draws into a texture of SIZE x SIZE pixels (512 by default) and prints how
 * long each part takes, in nanoseconds a pixel or a triangle, or microseconds
 * for whole pictures. A third argument skips the textures. The driver only
 * finishes a picture in a texture when it is read, so each time includes
 * glReadPixels, and only differences between times count.
 *
 *   gcc -O1 -o timing timing.c -L/usr/lib -l:libGLESv2.so.2 -l:libEGL.so.1 \
 *       -l:libgbm.so.2 -Wl,-rpath,/usr/lib -lm
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Boards often lack the headers */
typedef void *Handle;
typedef unsigned int Enum;

Handle gbm_create_device(int fd);
Handle gbm_surface_create(Handle gbm, uint32_t w, uint32_t h, uint32_t format,
                          uint32_t flags);
Handle eglGetDisplay(Handle native);
int eglInitialize(Handle display, int *major, int *minor);
int eglBindAPI(Enum api);
int eglChooseConfig(Handle display, const int *attributes, Handle *configs,
                    int size, int *count);
int eglGetConfigAttrib(Handle display, Handle config, int name, int *value);
Handle eglCreateContext(Handle display, Handle config, Handle share,
                        const int *attributes);
Handle eglCreateWindowSurface(Handle display, Handle config, Handle window,
                              const int *attributes);
int eglMakeCurrent(Handle display, Handle draw, Handle read, Handle context);
Enum glCreateShader(Enum type);
void glShaderSource(Enum shader, int count, const char **text, const int *len);
void glCompileShader(Enum shader);
void glGetShaderiv(Enum shader, Enum name, int *value);
Enum glCreateProgram(void);
void glAttachShader(Enum program, Enum shader);
void glBindAttribLocation(Enum program, Enum index, const char *name);
void glLinkProgram(Enum program);
void glUseProgram(Enum program);
void glVertexAttribPointer(Enum index, int size, Enum type, int normalized,
                           int stride, const void *data);
void glEnableVertexAttribArray(Enum index);
void glViewport(int x, int y, int w, int h);
void glClear(Enum mask);
void glDrawArrays(Enum mode, int first, int count);
void glFinish(void);
void glReadPixels(int x, int y, int w, int h, Enum format, Enum type,
                  void *data);
void glGenTextures(int count, Enum *names);
void glBindTexture(Enum target, Enum name);
void glTexImage2D(Enum target, int level, int internal, int w, int h,
                  int border, Enum format, Enum type, const void *data);
void glTexParameteri(Enum target, Enum name, int value);
void glGenFramebuffers(int count, Enum *names);
void glBindFramebuffer(Enum target, Enum name);
void glFramebufferTexture2D(Enum target, Enum attachment, Enum texture_target,
                            Enum texture, int level);

void glGenBuffers(int count, Enum *names);
void glBindBuffer(Enum target, Enum name);
void glBufferData(Enum target, long size, const void *data, Enum usage);
void glEnable(Enum what);
void glDisable(Enum what);
void glBlendFunc(Enum source, Enum target);
void glDepthFunc(Enum function);
void glCompressedTexImage2D(Enum target, int level, Enum format, int w, int h,
                            int border, int size, const void *data);
void glGenerateMipmap(Enum target);
void glUniform4f(int location, float x, float y, float z, float w);
int glGetUniformLocation(Enum program, const char *name);
void glDeleteTextures(int count, const Enum *names);
Enum glGetError(void);

#define ROUNDS 7

static void start_egl(const char *device)
{
    static const int config_attributes[] = {
        0x3033, 4, 0x3040, 4, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8,
        0x3038
    };
    static const int context_attributes[] = { 0x3098, 2, 0x3038 };
    Handle gbm = gbm_create_device(open(device, O_RDWR));
    Handle display = eglGetDisplay(gbm), config, context, surface;
    int major, minor, count = 0, format;

    if (!gbm || !eglInitialize(display, &major, &minor) ||
        !eglBindAPI(0x30a0) ||
        !eglChooseConfig(display, config_attributes, &config, 1, &count) ||
        !count) {
        fprintf(stderr, "no OpenGL ES 2 on %s\n", device);
        exit(1);
    }
    eglGetConfigAttrib(display, config, 0x302e, &format);
    context = eglCreateContext(display, config, NULL, context_attributes);
    surface = eglCreateWindowSurface(display, config,
                                     gbm_surface_create(gbm, 64, 64,
                                                        format, 4), NULL);
    if (!eglMakeCurrent(display, surface, surface, context)) {
        fprintf(stderr, "no context on %s\n", device);
        exit(1);
    }
}

static int target_size;

static void set_target(int size)
{
    Enum texture, framebuffer;

    glGenTextures(1, &texture);
    glBindTexture(0xde1, texture);
    glTexImage2D(0xde1, 0, 0x1908, size, size, 0, 0x1908, 0x1401, NULL);
    glTexParameteri(0xde1, 0x2801, 0x2600);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(0x8d40, framebuffer);
    glFramebufferTexture2D(0x8d40, 0x8ce0, 0xde1, texture, 0);
    glViewport(0, 0, size, size);
    target_size = size;
}

static Enum use_shaders(const char *vertex, const char *pixel)
{
    const char *texts[2] = { vertex, pixel };
    Enum program = glCreateProgram();

    for (int i = 0; i < 2; i++) {
        Enum shader = glCreateShader(i ? 0x8b30 : 0x8b31);
        int ok;

        glShaderSource(shader, 1, &texts[i], NULL);
        glCompileShader(shader);
        glGetShaderiv(shader, 0x8b81, &ok);
        if (!ok) {
            fprintf(stderr, "does not compile: %s\n", texts[i]);
            exit(1);
        }
        glAttachShader(program, shader);
    }
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    glUseProgram(program);
    glUniform4f(glGetUniformLocation(program, "c"), .1, .2, .3, .5);
    return program;
}

/* Draws "count" times "vertices" vertices and waits. Best of some rounds. */
/* The shortest of some tries, in microseconds */
static double draw_time(int count, int vertices)
{
    double best = 1e9;
    uint32_t pixel;

    for (int i = 0; i < ROUNDS; i++) {
        struct timespec start, end;
        double t;

        clock_gettime(CLOCK_MONOTONIC, &start);
        glClear(0x4000);
        for (int k = 0; k < count; k++) {
            glDrawArrays(4, 0, vertices);
        }
        glReadPixels(0, 0, 1, 1, 0x1908, 0x1401, &pixel);
        clock_gettime(CLOCK_MONOTONIC, &end);
        t = (end.tv_sec - start.tv_sec) * 1e6 +
            (end.tv_nsec - start.tv_nsec) / 1e3;
        best = t < best ? t : best;
    }
    return best;
}

static const float full[] = { -1, -1, 0, 1,   3, -1, 0, 1,   -1, 3, 0, 1 };
static const char plain[] =
    "attribute vec4 p; void main() { gl_Position = p; }";
static const char flat_colour[] =
    "precision mediump float; uniform vec4 c;"
    "void main() { gl_FragColor = c; }";

/* Nanoseconds for a pixel of one more layer */
static void layers(const char *name)
{
    double few = draw_time(4, 3), some = draw_time(12, 3),
           many = draw_time(20, 3);
    double pixels = (double)target_size * target_size;

    printf("%-34s %8.2f ns a pixel (%.2f, %.2f), error %x\n", name,
           (many - few) * 1e3 / 16 / pixels, (some - few) * 1e3 / 8 / pixels,
           (many - some) * 1e3 / 8 / pixels, glGetError());
    fflush(stdout);
}

static Enum make_texture(Enum format, int size, Enum filter, int bits)
{
    static uint8_t data[2048 * 2048 * 4];
    Enum texture;

    for (int i = 0; i < size * size * bits / 8; i++) {
        data[i] = i * 2654435761u >> 24;
    }
    glGenTextures(1, &texture);
    glBindTexture(0xde1, texture);
    if (bits == 4) {
        glCompressedTexImage2D(0xde1, 0, format, size, size, 0,
                               size * size / 2, data);
    } else {
        glTexImage2D(0xde1, 0, format, size, size, 0, format,
                     bits == 16 ? 0x8363 : 0x1401, data);
    }
    if (filter >= 0x2700) {
        glGenerateMipmap(0xde1);
    }
    glTexParameteri(0xde1, 0x2801, filter);
    glTexParameteri(0xde1, 0x2800, filter & 1 ? 0x2601 : 0x2600);
    return texture;
}

static void textures(void)
{
    static const struct {
        const char *name;
        Enum format;
        int bits;
    } formats[] = {
        { "RGBA8", 0x1908, 32 }, { "RGB565", 0x1907, 16 }, { "L8", 0x1909, 8 },
        { "PVRTC 4", 0x8c02, 4 },
    };
    static const struct {
        const char *name;
        Enum filter;
    } filters[] = {
        { "nearest", 0x2600 }, { "linear", 0x2601 },
        { "linear, mipmap", 0x2701 }, { "trilinear", 0x2703 },
    };

    for (int f = 0; f < 4; f++) {
        for (int k = 0; k < 4; k++) {
            for (int scale = 1; scale <= 16; scale *= 4) {
                char vertex[300], name[100];
                Enum texture;

                if (formats[f].bits == 4 && k >= 2) {
                    continue;       /* cannot make the smaller ones */
                }
                /* "scale" texels for a pixel in both directions */
                sprintf(vertex, "attribute vec4 p; varying vec2 t; void main()"
                        "{ gl_Position = p; t = p.xy * %f; }",
                        .5 * target_size * scale / 512);
                use_shaders(vertex, "precision mediump float;"
                            "varying highp vec2 t; uniform sampler2D s;"
                            "void main() { gl_FragColor = texture2D(s, t); }");
                texture = make_texture(formats[f].format, 512,
                                       filters[k].filter, formats[f].bits);
                sprintf(name, "%s, %s, %d:1", formats[f].name, filters[k].name,
                        scale);
                layers(name);
                glDeleteTextures(1, &texture);
            }
        }
    }
}

/* Something like a game, to see whether the parts add up */
static void mixed_scene(int size)
{
    static float mesh[6 * 4 * 60 * 60];
    Enum texture = make_texture(0x1907, 512, 0x2701, 16), buffer;
    double all = 1e9, reading = 1e9;
    Enum ground, water;

    for (int i = 0; i < 60 * 60 * 6; i++) {
        static const int corner[6][2] = {
            { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 }
        };
        int x = i / 6 % 60 + corner[i % 6][0];
        int y = i / 360 + corner[i % 6][1];

        mesh[i * 4] = x / 30.0f - 1;
        mesh[i * 4 + 1] = y / 30.0f - 1;
        mesh[i * 4 + 2] = (x * 7 + y * 13) % 11 / 11.0f;
        mesh[i * 4 + 3] = 1;
    }
    glGenBuffers(1, &buffer);
    ground = use_shaders(
        "attribute vec4 p; uniform vec4 c; varying vec2 t; varying vec3 light;"
        "void main() { vec3 n = normalize(vec3(p.z, p.x * p.z, 1.0));"
        "float d = max(dot(n, normalize(c.xyz)), 0.0);"
        "light = vec3(d, d * d, 0.2 + d) + pow(d, 8.0); t = p.xy * 2.0;"
        "gl_Position = vec4(p.x, p.y * 0.7 + p.z * 0.1, p.z * 0.1, 1.0); }",
        "precision mediump float; varying vec2 t; varying vec3 light;"
        "uniform sampler2D s; void main() {"
        "vec3 a = texture2D(s, t).rgb, b = texture2D(s, t * 8.0).rgb;"
        "gl_FragColor = vec4(a * b * 2.0 * light, 1.0); }");
    water = use_shaders(
        "attribute vec4 p; varying vec2 t;"
        "void main() { gl_Position = vec4(p.xy * 0.5 - 0.3, -0.5, 1.0);"
        "t = p.xy; }",
        "precision mediump float; varying vec2 t; uniform vec4 c;"
        "uniform sampler2D s; void main() {"
        "vec2 o = texture2D(s, t * 3.0).xy * 0.1;"
        "gl_FragColor = vec4(texture2D(s, t + o).rgb, 0.5 * c.w); }");
    for (int i = 0; i < ROUNDS; i++) {
        struct timespec start, end;
        uint32_t pixel;
        double t;

        clock_gettime(CLOCK_MONOTONIC, &start);
        glClear(0x4000);
        glDisable(0xbe2);
        glUseProgram(ground);
        glBindBuffer(0x8892, buffer);
        glBufferData(0x8892, sizeof(mesh), mesh, 0x88e4);
        glVertexAttribPointer(0, 4, 0x1406, 0, 0, NULL);
        glDrawArrays(4, 0, 60 * 60 * 6);
        glBindBuffer(0x8892, 0);
        glVertexAttribPointer(0, 4, 0x1406, 0, 0, full);
        glEnable(0xbe2);
        glBlendFunc(0x302, 0x303);
        glUseProgram(water);
        glDrawArrays(4, 0, 3);
        glDrawArrays(4, 0, 3);
        for (int k = 0; k < 2; k++) {
            glReadPixels(0, 0, 1, 1, 0x1908, 0x1401, &pixel);
            clock_gettime(CLOCK_MONOTONIC, &end);
            t = (end.tv_sec - start.tv_sec) * 1e6 +
                (end.tv_nsec - start.tv_nsec) / 1e3;
            if (k) {
                reading = t < reading ? t : reading;
            } else {
                all = t < all ? t : all;
            }
            clock_gettime(CLOCK_MONOTONIC, &start);
        }
    }
    printf("mixed scene of %d x %d: %.0f us, error %x\n", size, size,
           all - reading, glGetError());
    glDeleteTextures(1, &texture);
}

int main(int argc, char **argv)
{
    static float many[3 * 4 * 20000];
    int size = argc > 2 ? atoi(argv[2]) : 512;
    Enum buffer;

    start_egl(argc > 1 ? argv[1] : "/dev/dri/card1");
    set_target(size);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, 0x1406, 0, 0, full);

    use_shaders(plain, flat_colour);
    draw_time(1, 3);
    layers("opaque, hidden");
    glEnable(0xbe2);
    glBlendFunc(0x302, 0x303);
    layers("blended colour");
    glBlendFunc(1, 1);
    layers("added colour");
    use_shaders("attribute vec4 p; varying vec4 v;"
                "void main() { gl_Position = p; v = p; }",
                "precision mediump float; varying vec4 v;"
                "void main() { gl_FragColor = v; }");
    layers("added varying");
    use_shaders("attribute vec4 p; varying vec2 v;"
                "void main() { gl_Position = p; v = p.xy; }",
                "precision mediump float; varying vec2 v;"
                "void main() { gl_FragColor = vec4(v, v); }");
    layers("added varying of two");
    use_shaders("attribute vec4 p; varying vec4 v;"
                "void main() { gl_Position = p; v = p; }",
                "precision highp float; varying vec4 v;"
                "void main() { gl_FragColor = v; }");
    layers("added precise varying");
    use_shaders("attribute vec4 p; varying vec2 v;"
                "void main() { gl_Position = p; v = p.xy; }",
                "precision highp float; varying vec2 v;"
                "void main() { gl_FragColor = vec4(v, v); }");
    layers("added precise varying of two");
    use_shaders("attribute vec4 p; varying vec4 v, w, x, y;"
                "void main() { gl_Position = p; v = p; w = p.yxzw; x = p.zxyw;"
                "y = p.wzyx; }",
                "precision mediump float; varying vec4 v, w, x, y;"
                "void main() { gl_FragColor = v + w + x + y; }");
    layers("added four varyings");
    glDisable(0xbe2);
    use_shaders(plain, "precision mediump float; uniform vec4 c; void main()"
                "{ if (c.x > .5) discard; gl_FragColor = c; }");
    layers("opaque with discard");
    glEnable(0xbe2);
    if (argc <= 3) {
        textures();
    }
    glDisable(0xbe2);

    /* Triangles and vertices */
    glGenBuffers(1, &buffer);
    for (int shape = 0; shape < 4; shape++) {
        static const char *const names[] = {
            "triangles without area", "triangles of a pixel",
            "triangles of 50 pixels", "triangles out of sight"
        };
        float side = shape == 1 ? 2.8f / size : shape == 2 ? 20.0f / size : 0;

        for (int i = 0; i < 20000; i++) {
            float x = (i % 141) / 72.0f - .98f, y = (i / 141) / 72.0f - .98f;
            float *v = many + i * 12;

            x += shape == 3 ? 5 : 0;
            for (int k = 0; k < 3; k++) {
                v[k * 4] = x + (k == 1 ? side : 0);
                v[k * 4 + 1] = y + (k == 2 ? side : 0);
                v[k * 4 + 2] = 0;
                v[k * 4 + 3] = 1;
            }
        }
        glBindBuffer(0x8892, buffer);
        glBufferData(0x8892, sizeof(many), many, 0x88e4);
        glVertexAttribPointer(0, 4, 0x1406, 0, 0, NULL);
        for (int cost = 0; cost < 3; cost++) {
            char vertex[1000];
            int at = sprintf(vertex, "attribute vec4 p; uniform vec4 c;"
                             "varying vec4 v; void main() { vec4 r = p + c;");
            double few, more;

            for (int i = 0; i < cost * 10; i++) {
                at += sprintf(vertex + at, "r = r.yzwx * r + c;");
            }
            sprintf(vertex + at, "gl_Position = p; v = r; }");
            use_shaders(vertex, "precision mediump float; varying vec4 v;"
                        "void main() { gl_FragColor = v; }");
            few = draw_time(1, 3 * 5000);
            more = draw_time(1, 3 * 20000);
            printf("%-24s + %2d vec4 fmad %8.1f ns a triangle (%.0f, %.0f us)\n",
                   names[shape], cost * 10, (more - few) * 1e3 / 15000, few,
                   more);
            fflush(stdout);
        }
    }

    glBindBuffer(0x8892, 0);

    mixed_scene(size);

    /* Whole pictures: only cleared, with something opaque, and blended */
    glVertexAttribPointer(0, 4, 0x1406, 0, 0, full);
    use_shaders(plain, flat_colour);
    for (int i = 16; i <= 1024; i *= 4) {
        double reading = 1e9, all[3];

        set_target(i);
        glDisable(0xbe2);
        all[0] = draw_time(0, 3);
        all[1] = draw_time(1, 3);
        glEnable(0xbe2);
        all[2] = draw_time(1, 3);
        for (int k = 0; k < ROUNDS; k++) {
            struct timespec start, end;
            uint32_t pixel;
            double t;

            clock_gettime(CLOCK_MONOTONIC, &start);
            glReadPixels(0, 0, 1, 1, 0x1908, 0x1401, &pixel);
            clock_gettime(CLOCK_MONOTONIC, &end);
            t = (end.tv_sec - start.tv_sec) * 1e6 +
                (end.tv_nsec - start.tv_nsec) / 1e3;
            reading = t < reading ? t : reading;
        }
        printf("picture of %d x %d: clear %.1f, opaque %.1f, blended %.1f us "
               "(reading %.1f)\n", i, i, all[0] - reading, all[1] - reading,
               all[2] - reading, reading);
        fflush(stdout);
    }
    return 0;
}
