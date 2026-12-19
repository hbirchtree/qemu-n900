/*
 * The PVR personality: OpenGL ES 2 and EGL for x86-64 Linux that pass drawing
 * on to the host's own drivers, but behave like Nokia's driver for the
 * PowerVR SGX530 of the N900: the same names, limits and formats, 76 MB of
 * GPU memory, waits when a buffer changes that the GPU still needs, and,
 * optionally, a frame time like the real chip's.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PVR_H
#define PVR_H

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define PVR_EXPORT __attribute__((visibility("default")))

/* The host's functions */
typedef struct Host {
#define CALL(ret, name, params, args) ret (*name) params;
#include "gl_calls.h"
#include "egl_calls.h"
#undef CALL
    /* from OpenGL ES 3 and extensions, if there */
    void (*glGenQueries)(GLsizei, GLuint *);
    void (*glDeleteQueries)(GLsizei, const GLuint *);
    void (*glBeginQuery)(GLenum, GLuint);
    void (*glEndQuery)(GLenum);
    void (*glGetQueryObjectuiv)(GLuint, GLenum, GLuint *);
    void *(*glMapBufferRange)(GLenum, GLintptr, GLsizeiptr, GLbitfield);
    GLboolean (*glUnmapBuffer)(GLenum);
    void (*glEGLImageTargetTexture2DOES)(GLenum, void *);
    void (*glEGLImageTargetRenderbufferStorageOES)(GLenum, void *);
    bool sample_counts;         /* GL_NV_occlusion_query_samples */
    bool loaded;
} Host;

#define host pvr_host
extern Host host;

void pvr_load(void);
void *pvr_host_proc(const char *name);
void pvr_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void pvr_warn_once(const char *key, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
extern int pvr_verbose;

/* Errors of our own, given out by glGetError before the host's */
void pvr_error(GLenum e);

/*
 * GPU memory, in the range that Nokia's driver gives each program for its
 * buffers, textures and render buffers. All contexts of a program share it.
 */
typedef struct Memory {
    long used, peak, limit;
    long pending_free;          /* deleted textures, freed at the next */
} Memory;

extern Memory pvr_memory;
bool pvr_alloc(long bytes, const char *what);
void pvr_free(long bytes);
void pvr_free_later(long bytes);
void pvr_textures_allocating(void);

/* The modelled GPU, in nanoseconds of CLOCK_MONOTONIC */
typedef struct Profile {
    const char *name;
    float clock, pipes, interpolate, hidden, late, vertex, triangle;
    float store, picture, sample, dependent;
} Profile;

extern const Profile *pvr_profile;     /* NULL: no frame time model */
int64_t pvr_now(void);
void pvr_sleep_until(int64_t t);

/* Shader analysis */
typedef struct ShaderInfo {
    int instructions;           /* estimated USSE clocks per run */
    int samples;                /* texture reads per run */
    int dependent;              /* of those, with computed coordinates */
    int varyings;               /* components read in the fragment shader */
    int varying_rows;           /* rows of 4 that they need, at least */
    bool discards;
    bool writes_depth;
} ShaderInfo;

void pvr_shader_analyse(const char *source, bool fragment, ShaderInfo *out);

/* Frame accounting, called from both libraries */
PVR_EXPORT void pvr_frame_end(EGLDisplay dpy, EGLSurface surface);
PVR_EXPORT void pvr_context_made(EGLContext ctx, EGLContext share);
PVR_EXPORT void pvr_context_destroyed(EGLContext ctx);
PVR_EXPORT void pvr_context_current(EGLContext ctx, EGLSurface draw);
PVR_EXPORT const char *pvr_egl_extensions(const char *host_extensions);
PVR_EXPORT void *pvr_gl_proc(const char *name);

/* PVRTC, from the emulator */
void pvrtc_decode(const uint8_t *data, int width, int height, int bpp,
                  uint32_t *out);

#endif
