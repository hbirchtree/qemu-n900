/*
 * Runs single instructions of the PowerVR SGX530's shader processor on a real
 * one, for chip.py. Needs a board with that GPU, TI's driver and its GBM.
 *
 * Each input line is a program: 64-bit instructions as hexadecimal numbers,
 * the last of which writes o0 and has the "end" bit. The output is the 32 bits
 * that came out of o0, or "failed".
 *
 * With a size as another argument, the output is instead how many microseconds
 * it takes at best to draw that many pixels squared and to read the picture.
 * Only the differences between such times mean something.
 *
 * It lets the driver compile a long shader, finds its code in the memory that
 * the driver shares with this process, and puts the program in its place.
 *
 *   gcc -O1 -o on_chip on_chip.c -L/usr/lib -l:libGLESv2.so.2 \
 *       -l:libEGL.so.1 -l:libgbm.so.2 -Wl,-rpath,/usr/lib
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

#define SIZE            64      /* when not measuring time */
#define ROUNDS          7
#define MAX_WORDS       50
#define MAX_REGIONS     1000
#define MAX_REGION      (4 << 20)

typedef struct Region {
    uint64_t *start;
    size_t words;
    uint64_t *copy;
} Region;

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
                                     gbm_surface_create(gbm, SIZE, SIZE,
                                                        format, 4), NULL);
    if (!eglMakeCurrent(display, surface, surface, context)) {
        fprintf(stderr, "no context on %s\n", device);
        exit(1);
    }
}

/* All 32 bits survive only in a texture; windows may have no alpha */
static void set_target(int size)
{
    static const float corners[] = {
        -1, -1, 0, 1,   3, -1, 0, 1,   -1, 3, 0, 1
    };
    Enum texture, framebuffer;

    glGenTextures(1, &texture);
    glBindTexture(0xde1, texture);
    glTexImage2D(0xde1, 0, 0x1908, size, size, 0, 0x1908, 0x1401, NULL);
    glTexParameteri(0xde1, 0x2801, 0x2600);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(0x8d40, framebuffer);
    glFramebufferTexture2D(0x8d40, 0x8ce0, 0xde1, texture, 0);
    glViewport(0, 0, size, size);
    glVertexAttribPointer(0, 4, 0x1406, 0, 0, corners);
    glEnableVertexAttribArray(0);
}

/* Long and with many values at a time, so that it gets many registers */
static void use_long_shader(int serial)
{
    static const char vertex[] =
        "attribute vec4 p; varying vec4 v;"
        "void main() { gl_Position = p; v = p * .5 + .5; }";
    char pixel[4000];
    const char *texts[2] = { vertex, pixel };
    Enum program = glCreateProgram();
    int at;

    at = sprintf(pixel, "precision highp float; varying vec4 v;"
                 "uniform vec4 u; void main() { vec4 r = v;");
    for (int i = 0; i < 7; i++) {
        at += sprintf(pixel + at, "vec4 a%d = 1.0 / (r * %f + u.%s);"
                      "r = r.yzwx + a%d;", i, serial * 2 + i / 16.0,
                      i & 1 ? "yzwx" : "zwxy", i);
    }
    for (int i = 6; i >= 0; i--) {
        at += sprintf(pixel + at, "r = r * a%d + u;", i);
    }
    sprintf(pixel + at, "gl_FragColor = r; }");
    for (int i = 0; i < 2; i++) {
        Enum shader = glCreateShader(i ? 0x8b30 : 0x8b31);
        int ok;

        glShaderSource(shader, 1, &texts[i], NULL);
        glCompileShader(shader);
        glGetShaderiv(shader, 0x8b81, &ok);
        if (!ok) {
            fprintf(stderr, "the shader does not compile\n");
            exit(1);
        }
        glAttachShader(program, shader);
    }
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    glUseProgram(program);
}

static int find_regions(Region *regions)
{
    FILE *f = fopen("/proc/self/maps", "r");
    char line[500], access[9];
    unsigned long start, end;
    int count = 0;

    while (count < MAX_REGIONS && fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%lx-%lx %8s", &start, &end, access) == 3 &&
            access[1] == 'w' && end - start <= MAX_REGION &&
            (strstr(line, "/dev/dri") || strstr(line, "pvrsrvkm"))) {
            regions[count].start = (uint64_t *)start;
            regions[count].words = (end - start) / 8;
            regions[count++].copy = NULL;
        }
    }
    fclose(f);
    return count;
}

static int ends_program(uint64_t instruction)
{
    uint32_t high = instruction >> 32;
    int operation = high >> 27;

    return high & 0x40000 && high & 0x800000 &&
           (operation <= 5 || operation == 8);
}

/* The longest run of code that appears when the shader is used */
static uint64_t *find_code(int serial)
{
    static Region before[MAX_REGIONS], after[MAX_REGIONS];
    int num_before = find_regions(before), num_after, longest = 0;
    uint64_t *code = NULL;

    for (int i = 0; i < num_before; i++) {
        before[i].copy = malloc(before[i].words * 8);
        memcpy(before[i].copy, before[i].start, before[i].words * 8);
    }
    use_long_shader(serial);
    glDrawArrays(4, 0, 3);
    glFinish();
    num_after = find_regions(after);
    for (int i = 0; i < num_after; i++) {
        const uint64_t *old = NULL;
        int run = 0;

        for (int j = 0; j < num_before; j++) {
            if (before[j].start == after[i].start &&
                before[j].words == after[i].words) {
                old = before[j].copy;
            }
        }
        for (size_t k = 0; k < after[i].words; k++) {
            uint64_t word = after[i].start[k];

            if (!word || (old && old[k] == word)) {
                run = 0;
                continue;
            }
            run++;
            if (ends_program(word)) {
                if (run > longest) {
                    longest = run;
                    code = after[i].start + k - run + 1;
                }
                run = 0;
            }
        }
    }
    for (int i = 0; i < num_before; i++) {
        free(before[i].copy);
    }
    return longest >= MAX_WORDS ? code : NULL;
}

/* Pictures are drawn when somebody reads them; glFinish() is not enough */
static double draw_time(void)
{
    double best = 1e9;
    uint32_t pixel;

    for (int i = 0; i < ROUNDS; i++) {
        struct timespec start, end;
        double t;

        glFinish();
        glClear(0x4000);
        glDrawArrays(4, 0, 3);
        clock_gettime(CLOCK_MONOTONIC, &start);
        glReadPixels(0, 0, 1, 1, 0x1908, 0x1401, &pixel);
        clock_gettime(CLOCK_MONOTONIC, &end);
        t = (end.tv_sec - start.tv_sec) * 1e6 +
            (end.tv_nsec - start.tv_nsec) / 1e3;
        best = t < best ? t : best;
    }
    return best;
}

int main(int argc, char **argv)
{
    int size = argc > 2 ? atoi(argv[2]) : 0;
    static char line[MAX_WORDS * 20];
    static uint32_t pixels[SIZE * SIZE];
    uint64_t *code;

    start_egl(argc > 1 ? argv[1] : "/dev/dri/card1");
    set_target(size ? size : SIZE);
    /* The first time, code of the driver's own appears as well */
    find_code(1);
    code = find_code(2);
    if (!code) {
        fprintf(stderr, "cannot find the shader's code\n");
        return 1;
    }
    while (fgets(line, sizeof(line), stdin)) {
        int count = 0;
        uint32_t v;

        for (char *word = strtok(line, " \n"); word && count < MAX_WORDS;
             word = strtok(NULL, " \n")) {
            code[count++] = strtoull(word, NULL, 16);
        }
        if (!count || !ends_program(code[count - 1])) {
            printf("failed\n");
            continue;
        }
        if (size) {
            printf("%.1f\n", draw_time());
            fflush(stdout);
            continue;
        }
        glClear(0x4000);
        glDrawArrays(4, 0, 3);
        glReadPixels(0, 0, SIZE, SIZE, 0x1908, 0x1401, pixels);
        v = pixels[SIZE * SIZE / 2 + SIZE / 2];
        /* The target has red and blue the other way around than o0 */
        printf("%08x\n", (v & 0xff00ff00) | (v & 0xff) << 16 |
               (v >> 16 & 0xff));
    }
    return 0;
}
