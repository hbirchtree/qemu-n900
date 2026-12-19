/*
 * How long the SGX530 would take: the cost model of the emulator's
 * "beaglebone" profile (see docs/sgx530.md), fed with what the host can
 * count. The host counts the pixels of each draw with an occlusion query;
 * what the shaders cost is estimated from their source in shader.c.
 *
 * Like the chip, vertices and pixels are two stages: the vertices of a scene
 * overlap the pixels of the one before. eglSwapBuffers lets the program run
 * one frame ahead of the modelled GPU, and the calls that Nokia's driver
 * waits in wait until the modelled GPU is done.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "state.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define GL_SAMPLES_PASSED 0x8914
#define GL_QUERY_RESULT 0x8866

static const Profile profiles[] = {
    {
        .name = "beaglebone", .clock = 5, .pipes = 2, .interpolate = 3.1,
        .hidden = 1, .late = 15, .vertex = 15, .triangle = 240,
        .store = 7.4, .picture = 200000, .sample = 5, .dependent = 20,
    },
};

const Profile *pvr_profile;
Stats pvr_stats;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t geometry_until, pixels_until, last_frame_done;
static uint64_t next_scene = 1;
static long frames;
static int counts = -1;         /* whether the host counts samples */
static double slowdown = 1;
static int64_t last_cpu;

/* Submitted scenes and when the modelled GPU finishes them */
#define RING 256
static struct { uint64_t id; int64_t done; long frame; } ring[RING];

int64_t pvr_now(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

void pvr_sleep_until(int64_t t)
{
    struct timespec ts = { t / 1000000000LL, t % 1000000000LL };

    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL)) {
    }
}

static int64_t thread_cpu(void)
{
    struct timespec t;

    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

__attribute__((constructor)) static void choose(void)
{
    const char *speed = getenv("PVR_GPU_SPEED");
    const char *cpu = getenv("PVR_CPU_SLOWDOWN");

    for (size_t i = 0; speed && i < sizeof(profiles) / sizeof(*profiles);
         i++) {
        if (!strcmp(speed, profiles[i].name)) {
            pvr_profile = &profiles[i];
        }
    }
    if (speed && !pvr_profile && strcmp(speed, "full")) {
        pvr_log("PVR_GPU_SPEED=%s is not known: use full or beaglebone",
                speed);
    }
    if (cpu) {
        slowdown = atof(cpu);
        slowdown = slowdown < 1 ? 1 : slowdown;
    }
}

static void target(Context *c, Scene *s)
{
    Framebuffer *f = c->framebuffer ?
        table_get(&c->shared->framebuffers, c->framebuffer, false) : NULL;

    if (f) {
        s->width = f->width;
        s->height = f->height;
        s->bpp = f->bpp;
    } else {
        s->width = c->surface_width;
        s->height = c->surface_height;
        s->bpp = c->surface_bpp;
    }
}

void pvr_scene_begin(Context *c)
{
    Scene *s = &c->scene;

    s->count = 0;
    s->geometry = 0;
    s->cleared = false;
    pthread_mutex_lock(&lock);
    s->id = next_scene++;
    pthread_mutex_unlock(&lock);
    target(c, s);
}

bool pvr_gpu_busy_with(uint64_t id)
{
    bool busy = false;
    int64_t now = pvr_now();

    pthread_mutex_lock(&lock);
    if (pvr_current && pvr_current->scene.id == id) {
        busy = true;            /* not even sent yet */
    } else {
        int i = id % RING;

        if (ring[i].id == id) {
            /* without a model, the GPU is taken to need a frame */
            busy = pvr_profile ? ring[i].done > now
                               : ring[i].frame >= frames - 1;
        }
    }
    pthread_mutex_unlock(&lock);
    return busy;
}

void pvr_gpu_wait(const char *why)
{
    int64_t until, now = pvr_now();

    pthread_mutex_lock(&lock);
    until = pixels_until;
    if (why) {
        pvr_stats.waits++;
    }
    pthread_mutex_unlock(&lock);
    if (!pvr_profile || until <= now) {
        if (why && pvr_verbose) {
            pvr_log("%s: Nokia's driver waits for the GPU here", why);
        }
        return;
    }
    if (why) {
        pvr_stats.waited_ms += (until - now) / 1e6;
        if (pvr_verbose) {
            pvr_log("%s waits %.1f ms for the GPU", why, (until - now) / 1e6);
        }
    }
    pvr_sleep_until(until);
}

static int triangles(GLenum mode, GLsizei count)
{
    switch (mode) {
    case GL_TRIANGLES:
        return count / 3;
    case GL_TRIANGLE_STRIP:
    case GL_TRIANGLE_FAN:
        return count > 2 ? count - 2 : 0;
    case GL_LINES:
        return count / 2;       /* a line is drawn as two triangles */
    case GL_LINE_STRIP:
        return count > 1 ? 2 * (count - 1) : 0;
    case GL_LINE_LOOP:
        return 2 * count;
    case GL_POINTS:
        return 2 * count;
    }
    return 0;
}

static bool host_counts(void)
{
    if (counts < 0) {
        const char *all = (const char *)host.glGetString(GL_EXTENSIONS);

        counts = all && strstr(all, "GL_NV_occlusion_query_samples") &&
                 host.glBeginQuery;
        if (!counts) {
            pvr_log("the host cannot count pixels "
                    "(GL_NV_occlusion_query_samples): frame times are guessed "
                    "from the area drawn into");
        }
    }
    return counts;
}

void pvr_draw_cost_begin(Context *c, Program *p, GLenum mode, GLsizei count)
{
    const Profile *f = pvr_profile;
    Scene *s = &c->scene;
    ShaderInfo vs = { .instructions = 4 }, fs = { .instructions = 2 };
    DrawCost *d;
    float pixel;

    if (!f) {
        s->count++;
        return;
    }
    if (p && p->linked) {
        vs = p->vertex;
        fs = p->fragment;
    }
    s->geometry += count * (f->vertex + vs.instructions * f->clock / f->pipes) +
                   triangles(mode, count) * f->triangle;
    pixel = fs.instructions * f->clock / f->pipes;
    pixel = pixel > fs.samples * f->sample ? pixel : fs.samples * f->sample;
    pixel = pixel > fs.varyings * f->interpolate ? pixel
                                                 : fs.varyings * f->interpolate;
    pixel += fs.dependent * f->dependent;
    if (s->count == s->capacity) {
        s->capacity = s->capacity ? s->capacity * 2 : 256;
        s->draws = realloc(s->draws, s->capacity * sizeof(*s->draws));
    }
    d = &s->draws[s->count++];
    d->pixel = pixel;
    d->kind = fs.discards || fs.writes_depth ? LATE
            : host.glIsEnabled(GL_BLEND) ? BLENDED : OPAQUE;
    d->query = 0;
    if (host_counts()) {
        if (c->num_queries < s->count) {
            int n = s->capacity;

            c->queries = realloc(c->queries, n * sizeof(GLuint));
            host.glGenQueries(n - c->num_queries, c->queries + c->num_queries);
            c->num_queries = n;
        }
        d->query = c->queries[s->count - 1];
        host.glBeginQuery(GL_SAMPLES_PASSED, d->query);
    }
}

void pvr_draw_cost_end(Context *c)
{
    if (pvr_profile && host_counts()) {
        host.glEndQuery(GL_SAMPLES_PASSED);
    }
}

/* The pixel work of a scene, in ns */
static double pixel_time(Context *c, Scene *s)
{
    const Profile *f = pvr_profile;
    double opaque_samples = 0, opaque = 0, other = 0, area;

    area = (double)s->width * s->height;
    for (int i = 0; i < s->count; i++) {
        DrawCost *d = &s->draws[i];
        GLuint samples = 0;

        if (d->query) {
            host.glGetQueryObjectuiv(d->query, GL_QUERY_RESULT, &samples);
        } else {
            samples = area / 2;
        }
        if (pvr_verbose > 3) {
            pvr_log("  draw %d: %u samples, %.1f ns a pixel, kind %d", i,
                    samples, d->pixel, d->kind);
        }
        if (d->kind == LATE) {
            /* the host does not count what is discarded, which the SGX
               shades all the same: half is taken to be */
            samples *= 2;
        }
        if (d->kind == OPAQUE) {
            /* only what stays visible is shaded */
            opaque_samples += samples;
            opaque += samples * d->pixel;
        } else {
            other += samples * (d->pixel + (d->kind == LATE ? f->late : 0));
        }
    }
    if (opaque_samples > area) {
        opaque *= area / opaque_samples;
    }
    /* clearing or loading, and storing, each pixel of the target */
    return opaque + opaque_samples * f->hidden + other + f->picture +
           f->store * area * (s->cleared || !s->count ? 1 : 2);
}

void pvr_scene_submit(Context *c)
{
    Scene *s;
    double geometry = 0, pixels = 0;
    int64_t now = pvr_now(), done;

    if (!c) {
        return;
    }
    s = &c->scene;
    if (!s->count && !s->cleared) {
        pvr_scene_begin(c);
        return;
    }
    if (pvr_profile) {
        geometry = s->geometry;
        pixels = pixel_time(c, s);
    }
    pthread_mutex_lock(&lock);
    geometry_until = (geometry_until > now ? geometry_until : now) +
                     (int64_t)geometry;
    pixels_until = (pixels_until > geometry_until ? pixels_until
                                                  : geometry_until) +
                   (int64_t)pixels;
    done = pvr_profile ? pixels_until : now;
    ring[s->id % RING].id = s->id;
    ring[s->id % RING].done = done;
    ring[s->id % RING].frame = frames;
    pvr_stats.gpu_ms += (geometry + pixels) / 1e6;
    pthread_mutex_unlock(&lock);
    if (pvr_verbose > 2 && pvr_profile) {
        pvr_log("scene of %d draws, %dx%d: vertices %.0f us, pixels %.0f us",
                s->count, s->width, s->height, geometry / 1e3, pixels / 1e3);
    }
    pvr_scene_begin(c);
}

void pvr_frame_end(EGLDisplay dpy, EGLSurface surface)
{
    Context *c = pvr_current;
    int64_t wait_for;

    if (!c) {
        return;
    }
    pvr_scene_submit(c);
    pthread_mutex_lock(&lock);
    frames++;
    pvr_stats.frames = frames;
    wait_for = last_frame_done;
    last_frame_done = pixels_until;
    pthread_mutex_unlock(&lock);
    if (pvr_profile) {
        /* one frame may wait for the GPU while the next is made */
        if (wait_for > pvr_now()) {
            pvr_sleep_until(wait_for);
        }
    }
    if (slowdown > 1) {
        int64_t cpu = thread_cpu();

        if (last_cpu) {
            pvr_sleep_until(pvr_now() +
                            (int64_t)((cpu - last_cpu) * (slowdown - 1)));
        }
        last_cpu = thread_cpu();
    }
    if (surface) {
        EGLint w, h;

        if (host.eglQuerySurface(dpy, surface, EGL_WIDTH, &w) &&
            host.eglQuerySurface(dpy, surface, EGL_HEIGHT, &h)) {
            c->surface_width = w;
            c->surface_height = h;
            if (!c->framebuffer) {
                c->scene.width = w;
                c->scene.height = h;
            }
        }
    }
}

void pvr_report(void)
{
    const char *quiet = getenv("PVR_QUIET");

    if ((quiet && atoi(quiet)) || !pvr_memory.peak) {
        return;
    }
    fprintf(stderr, "pvr: %ld frames; GPU memory peak %.1f of %.1f MB",
            pvr_stats.frames, pvr_memory.peak / 1048576.0,
            pvr_memory.limit / 1048576.0);
    if (pvr_stats.out_of_memory) {
        fprintf(stderr, ", out of memory %ld times", pvr_stats.out_of_memory);
    }
    if (pvr_stats.waits) {
        fprintf(stderr, "; %ld updates of buffers that the GPU needed",
                pvr_stats.waits);
        if (pvr_profile) {
            fprintf(stderr, " (waited %.0f ms)", pvr_stats.waited_ms);
        }
    }
    if (pvr_profile && pvr_stats.frames) {
        fprintf(stderr, "; modelled GPU %.1f ms a frame",
                pvr_stats.gpu_ms / pvr_stats.frames);
    }
    fputc('\n', stderr);
}
