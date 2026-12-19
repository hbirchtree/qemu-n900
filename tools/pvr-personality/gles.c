/*
 * The OpenGL ES 2 calls that behave like Nokia's driver instead of the
 * host's. The numbers come from tools/sgx530/driver_info.c, run with Nokia's
 * driver on the emulated SGX530 (see docs/sgx530.md).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "state.h"
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__thread Context *pvr_current;
static Context *contexts;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static __thread GLenum pending_error;

/* Host enums that OpenGL ES 2 headers may lack */
#define GL_HALF_FLOAT_ES3               0x140B
#define GL_RGBA32F                      0x8814
#define GL_RGB32F                       0x8815
#define GL_RGBA16F                      0x881A
#define GL_RGB16F                       0x881B
#define GL_COMPRESSED_RGB8_ETC2         0x9274
#define GL_SAMPLES_PASSED               0x8914
#define GL_MAP_WRITE_BIT                0x0002
#define GL_MAP_READ_BIT                 0x0001

static const char extensions[] =
    "GL_OES_rgb8_rgba8 GL_OES_depth24 GL_OES_vertex_half_float "
    "GL_OES_texture_float GL_OES_texture_half_float "
    "GL_OES_element_index_uint GL_OES_mapbuffer "
    "GL_OES_fragment_precision_high GL_OES_compressed_ETC1_RGB8_texture "
    "GL_OES_EGL_image GL_EXT_multi_draw_arrays "
    "GL_IMG_texture_compression_pvrtc GL_IMG_texture_npot ";

static const GLint compressed_formats[] = {
    GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG, GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG,
    GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG, GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG,
    GL_ETC1_RGB8_OES,
};

/* What Nokia's driver reports, where it differs from the host */
static const struct { GLenum e; GLint v[2]; } limits[] = {
    { GL_MAX_TEXTURE_SIZE, { 2048 } },
    { GL_MAX_CUBE_MAP_TEXTURE_SIZE, { 2048 } },
    { GL_MAX_RENDERBUFFER_SIZE, { 2048 } },
    { GL_MAX_VIEWPORT_DIMS, { 2048, 2048 } },
    { GL_MAX_VERTEX_ATTRIBS, { ATTRIBS } },
    { GL_MAX_VERTEX_UNIFORM_VECTORS, { 128 } },
    { GL_MAX_VARYING_VECTORS, { 8 } },
    { GL_MAX_FRAGMENT_UNIFORM_VECTORS, { 64 } },
    { GL_MAX_TEXTURE_IMAGE_UNITS, { UNITS } },
    { GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, { UNITS } },
    { GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, { UNITS } },
    { GL_NUM_COMPRESSED_TEXTURE_FORMATS, { 5 } },
    { GL_NUM_SHADER_BINARY_FORMATS, { 0 } },
    { GL_SHADER_COMPILER, { 1 } },
    { GL_SUBPIXEL_BITS, { 4 } },
    { GL_IMPLEMENTATION_COLOR_READ_TYPE, { GL_UNSIGNED_SHORT_5_6_5 } },
    { GL_IMPLEMENTATION_COLOR_READ_FORMAT, { GL_RGB } },
};

static const float point_range[2] = { 0, 511 }, line_range[2] = { 1, 16 };

void pvr_error(GLenum e)
{
    if (!pending_error) {
        pending_error = e;
    }
}

GLenum glGetError(void)
{
    GLenum e = pending_error;

    if (e) {
        pending_error = 0;
        return e;
    }
    return host.glGetError();
}

/* Tables */

void *table_get(Table *t, GLuint name, bool make)
{
    if (!name || name > (1u << 22)) {
        return NULL;
    }
    if (name >= t->size) {
        unsigned size = t->size ? t->size : 64;

        if (!make) {
            return NULL;
        }
        while (size <= name) {
            size *= 2;
        }
        t->items = realloc(t->items, size * sizeof(void *));
        memset(t->items + t->size, 0, (size - t->size) * sizeof(void *));
        t->size = size;
    }
    if (!t->items[name] && make) {
        t->items[name] = calloc(1, t->item_size);
    }
    return t->items[name];
}

void table_drop(Table *t, GLuint name)
{
    if (name && name < t->size) {
        free(t->items[name]);
        t->items[name] = NULL;
    }
}

static Shared *shared_new(void)
{
    Shared *s = calloc(1, sizeof(*s));

    s->textures.item_size = sizeof(Texture);
    s->buffers.item_size = sizeof(Buffer);
    s->renderbuffers.item_size = sizeof(Renderbuffer);
    s->shaders.item_size = sizeof(Shader);
    s->programs.item_size = sizeof(Program);
    s->framebuffers.item_size = sizeof(Framebuffer);
    return s;
}

/* Contexts, from EGL */

#define CONTEXT_BYTES 430083     /* what Nokia's driver takes for one */

static Context *find(EGLContext ctx)
{
    for (Context *c = contexts; c; c = c->next) {
        if (c->egl == ctx) {
            return c;
        }
    }
    return NULL;
}

void pvr_context_made(EGLContext ctx, EGLContext share)
{
    Context *c = calloc(1, sizeof(*c)), *other;

    pthread_mutex_lock(&lock);
    other = share ? find(share) : NULL;
    c->egl = ctx;
    c->shared = other ? other->shared : shared_new();
    c->shared->contexts++;
    c->next = contexts;
    contexts = c;
    pthread_mutex_unlock(&lock);
    pvr_alloc(CONTEXT_BYTES, "a context");
}

void pvr_context_destroyed(EGLContext ctx)
{
    Context **p;

    pthread_mutex_lock(&lock);
    for (p = &contexts; *p; p = &(*p)->next) {
        if ((*p)->egl == ctx) {
            Context *c = *p;

            *p = c->next;
            if (pvr_current == c) {
                pvr_current = NULL;
            }
            /* objects stay counted while any context shares them */
            c->shared->contexts--;
            free(c->scene.draws);
            free(c->queries);
            free(c);
            pvr_free(CONTEXT_BYTES);
            break;
        }
    }
    pthread_mutex_unlock(&lock);
}

void pvr_context_current(EGLContext ctx, EGLSurface draw)
{
    Context *c = ctx ? find(ctx) : NULL;

    pvr_current = c;
    if (c && draw) {
        EGLDisplay d = host.eglGetCurrentDisplay();
        EGLint w = 0, h = 0, id = 0, size = 16;
        EGLConfig config;
        EGLint n;
        EGLint want[] = { EGL_CONFIG_ID, 0, EGL_NONE };

        host.eglQuerySurface(d, draw, EGL_WIDTH, &w);
        host.eglQuerySurface(d, draw, EGL_HEIGHT, &h);
        host.eglQuerySurface(d, draw, EGL_CONFIG_ID, &id);
        want[1] = id;
        if (host.eglChooseConfig(d, want, &config, 1, &n) && n) {
            host.eglGetConfigAttrib(d, config, EGL_BUFFER_SIZE, &size);
        }
        c->surface_width = w;
        c->surface_height = h;
        c->surface_bpp = size > 16 ? 4 : 2;
        if (!c->scene.id) {
            pvr_scene_begin(c);
        }
    }
}

/* Strings and numbers */

const GLubyte *glGetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR:
        return (const GLubyte *)"Imagination Technologies";
    case GL_RENDERER:
        return (const GLubyte *)"PowerVR SGX 530";
    case GL_VERSION:
        return (const GLubyte *)"OpenGL ES 2.0";
    case GL_SHADING_LANGUAGE_VERSION:
        return (const GLubyte *)"OpenGL ES GLSL ES 1.00";
    case GL_EXTENSIONS:
        return (const GLubyte *)extensions;
    }
    return host.glGetString(name);
}

/* Nokia's numbers for this, in v: how many, or 0 if the host's stand */
static int ours(GLenum e, GLint *v)
{
    for (size_t i = 0; i < sizeof(limits) / sizeof(*limits); i++) {
        if (limits[i].e == e) {
            v[0] = limits[i].v[0];
            v[1] = limits[i].v[1];
            return e == GL_MAX_VIEWPORT_DIMS ? 2 : 1;
        }
    }
    if (e == GL_COMPRESSED_TEXTURE_FORMATS) {
        memcpy(v, compressed_formats, sizeof(compressed_formats));
        return 5;
    }
    if (e == GL_SHADER_BINARY_FORMATS) {
        return -1;              /* none */
    }
    return 0;
}

void glGetIntegerv(GLenum e, GLint *data)
{
    GLint v[8];
    int n = ours(e, v);

    if (n > 0) {
        memcpy(data, v, n * sizeof(GLint));
    } else if (!n) {
        if (e == GL_ALIASED_POINT_SIZE_RANGE || e == GL_ALIASED_LINE_WIDTH_RANGE) {
            const float *r = e == GL_ALIASED_POINT_SIZE_RANGE ? point_range
                                                               : line_range;
            data[0] = r[0];
            data[1] = r[1];
            return;
        }
        host.glGetIntegerv(e, data);
    }
}

void glGetFloatv(GLenum e, GLfloat *data)
{
    GLint v[8];
    int n = ours(e, v);

    if (e == GL_ALIASED_POINT_SIZE_RANGE || e == GL_ALIASED_LINE_WIDTH_RANGE) {
        memcpy(data, e == GL_ALIASED_POINT_SIZE_RANGE ? point_range
                                                       : line_range,
               2 * sizeof(float));
    } else if (n > 0) {
        for (int i = 0; i < n; i++) {
            data[i] = v[i];
        }
    } else if (!n) {
        host.glGetFloatv(e, data);
    }
}

void glGetBooleanv(GLenum e, GLboolean *data)
{
    GLint v[8];
    int n = ours(e, v);

    if (n > 0) {
        for (int i = 0; i < n; i++) {
            data[i] = v[i] != 0;
        }
    } else if (!n) {
        host.glGetBooleanv(e, data);
    }
}

void glGetShaderPrecisionFormat(GLenum shader, GLenum precision, GLint *range,
                                GLint *bits)
{
    /* low, medium and high float, then int; the same in both shaders */
    static const GLint ranges[6] = { 1, 14, 126, 8, 11, 24 };
    static const GLint precisions[6] = { 8, 10, 23, 0, 0, 0 };
    int i = precision - GL_LOW_FLOAT;

    if ((shader != GL_VERTEX_SHADER && shader != GL_FRAGMENT_SHADER) ||
        i < 0 || i > 5) {
        pvr_error(GL_INVALID_ENUM);
        return;
    }
    range[0] = range[1] = ranges[i];
    *bits = precisions[i];
}

void glShaderBinary(GLsizei count, const GLuint *shaders, GLenum format,
                    const void *binary, GLsizei length)
{
    pvr_error(GL_INVALID_ENUM);
}

/* Textures */

static Shared *shared(void)
{
    return pvr_current ? pvr_current->shared : NULL;
}

static bool pow2(int v)
{
    return v > 0 && !(v & (v - 1));
}

/* Bytes of one level as Nokia's driver stores it: a texture that is not a
   power of two both ways is padded to a multiple of 32 pixels each way */
static long level_bytes(int w, int h, int bpp)
{
    if (!pow2(w) || !pow2(h)) {
        w = (w + 31) & ~31;
        h = (h + 31) & ~31;
    }
    return (long)w * h * bpp;
}

static int texel_bytes(GLenum format, GLenum type)
{
    int channels = format == GL_LUMINANCE || format == GL_ALPHA ? 1
                 : format == GL_LUMINANCE_ALPHA ? 2 : 4;

    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5:
    case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_5_5_5_1:
        return 2;
    case GL_FLOAT:
        return channels * 4;
    case GL_HALF_FLOAT_OES:
        return channels * 2;
    }
    return channels;            /* RGB is stored with four bytes */
}

static bool format_ok(GLenum format, GLenum type)
{
    switch (format) {
    case GL_RGBA:
        return type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT_4_4_4_4 ||
               type == GL_UNSIGNED_SHORT_5_5_5_1 || type == GL_FLOAT ||
               type == GL_HALF_FLOAT_OES;
    case GL_RGB:
        return type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT_5_6_5 ||
               type == GL_FLOAT || type == GL_HALF_FLOAT_OES;
    case GL_LUMINANCE:
    case GL_ALPHA:
    case GL_LUMINANCE_ALPHA:
        return type == GL_UNSIGNED_BYTE || type == GL_FLOAT ||
               type == GL_HALF_FLOAT_OES;
    }
    return false;
}

static GLuint bound_texture(GLenum target)
{
    Context *c = pvr_current;

    return c ? c->textures[c->unit][target == GL_TEXTURE_2D ? 0 : 1] : 0;
}

static Texture *texture_for(GLenum target)
{
    GLuint name = bound_texture(target == GL_TEXTURE_2D ? GL_TEXTURE_2D
                                                        : GL_TEXTURE_CUBE_MAP);

    return shared() ? table_get(&shared()->textures, name, true) : NULL;
}

/* The texture's storage is set again: what it had is freed later */
static void texture_respecified(Texture *t)
{
    if (t->bytes) {
        pvr_free_later(t->bytes);
        t->bytes = 0;
    }
}

static long texture_size(const Texture *t)
{
    long sum = 0;

    for (int i = 0; i < 14; i++) {
        sum += t->level_bytes[i];
    }
    return sum;
}

/* Nokia's driver makes room for a texture when a draw first uses it */
static bool texture_allocate(Texture *t, const char *what)
{
    long bytes;

    if (t->bytes) {
        return true;
    }
    bytes = texture_size(t);
    if (!bytes) {
        return true;
    }
    pvr_textures_allocating();
    if (!pvr_alloc(bytes, what)) {
        return false;
    }
    t->bytes = bytes;
    return true;
}

static bool level_ok(GLenum target, GLint level, GLsizei w, GLsizei h)
{
    int max = 2048 >> (level < 0 ? 0 : level);

    if (level < 0 || level > 11 || w < 0 || h < 0 || w > max || h > max) {
        pvr_error(GL_INVALID_VALUE);
        return false;
    }
    if (target != GL_TEXTURE_2D && w != h) {
        pvr_error(GL_INVALID_VALUE);
        return false;
    }
    return true;
}

static void record_level(Texture *t, GLenum target, GLint level, int w, int h,
                         long bytes)
{
    int faces = target == GL_TEXTURE_2D ? 1 : 6;

    texture_respecified(t);
    if (level == 0) {
        t->width = w;
        t->height = h;
    }
    t->level_bytes[level] = bytes * faces;
}

void glTexImage2D(GLenum target, GLint level, GLint internalformat,
                  GLsizei width, GLsizei height, GLint border, GLenum format,
                  GLenum type, const void *pixels)
{
    Texture *t;

    if (!level_ok(target, level, width, height)) {
        return;
    }
    if (!format_ok(format, type)) {
        pvr_error(GL_INVALID_ENUM);
        return;
    }
    if ((GLenum)internalformat != format) {
        pvr_error(GL_INVALID_OPERATION);
        return;
    }
    t = texture_for(target);
    if (t) {
        record_level(t, target, level, width, height,
                     level_bytes(width, height, texel_bytes(format, type)));
        t->format = format;
        t->type = type;
        t->compressed = false;
    }
    /* The host wants sized formats for floats */
    if (type == GL_HALF_FLOAT_OES || type == GL_FLOAT) {
        bool half = type == GL_HALF_FLOAT_OES;

        if (format == GL_RGBA) {
            internalformat = half ? GL_RGBA16F : GL_RGBA32F;
        } else if (format == GL_RGB) {
            internalformat = half ? GL_RGB16F : GL_RGB32F;
        }
        if (half && (format == GL_RGBA || format == GL_RGB)) {
            type = GL_HALF_FLOAT_ES3;
        }
    }
    host.glTexImage2D(target, level, internalformat, width, height, border,
                      format, type, pixels);
}

/* Nokia's driver copies the whole texture when part of it changes */
static void texture_copied(Texture *t)
{
    if (t && t->bytes) {
        if (pvr_alloc(t->bytes, "a copy of a changed texture")) {
            pvr_free_later(t->bytes);
        }
    }
}

void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y,
                     GLsizei width, GLsizei height, GLenum format, GLenum type,
                     const void *pixels)
{
    Texture *t = texture_for(target);

    if (!format_ok(format, type)) {
        pvr_error(GL_INVALID_ENUM);
        return;
    }
    texture_copied(t);
    if (type == GL_HALF_FLOAT_OES && format != GL_LUMINANCE &&
        format != GL_ALPHA && format != GL_LUMINANCE_ALPHA) {
        type = GL_HALF_FLOAT_ES3;
    }
    host.glTexSubImage2D(target, level, x, y, width, height, format, type,
                         pixels);
}

void glCopyTexImage2D(GLenum target, GLint level, GLenum internalformat,
                      GLint x, GLint y, GLsizei width, GLsizei height,
                      GLint border)
{
    Texture *t;

    if (!level_ok(target, level, width, height)) {
        return;
    }
    t = texture_for(target);
    if (t) {
        record_level(t, target, level, width, height,
                     level_bytes(width, height,
                                 texel_bytes(internalformat,
                                             GL_UNSIGNED_BYTE)));
        t->format = internalformat;
        t->type = GL_UNSIGNED_BYTE;
    }
    pvr_scene_submit(pvr_current);
    pvr_gpu_wait("glCopyTexImage2D");
    host.glCopyTexImage2D(target, level, internalformat, x, y, width, height,
                          border);
}

void glCopyTexSubImage2D(GLenum target, GLint level, GLint xoffset,
                         GLint yoffset, GLint x, GLint y, GLsizei width,
                         GLsizei height)
{
    texture_copied(texture_for(target));
    pvr_scene_submit(pvr_current);
    pvr_gpu_wait("glCopyTexSubImage2D");
    host.glCopyTexSubImage2D(target, level, xoffset, yoffset, x, y, width,
                             height);
}

static int pvrtc_bpp(GLenum format)
{
    switch (format) {
    case GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG:
    case GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG:
        return 4;
    case GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG:
    case GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG:
        return 2;
    }
    return 0;
}

static long pvrtc_bytes(int w, int h, int bpp)
{
    return (long)(w > (bpp == 2 ? 16 : 8) ? w : (bpp == 2 ? 16 : 8)) *
           (h > 8 ? h : 8) * bpp / 8;
}

static long etc1_bytes(int w, int h)
{
    return (long)((w + 3) / 4) * ((h + 3) / 4) * 8;
}

static bool host_has(const char *extension)
{
    const char *all = (const char *)host.glGetString(GL_EXTENSIONS);
    size_t n = strlen(extension);

    for (const char *p = all; p && (p = strstr(p, extension)); p += n) {
        if ((p == all || p[-1] == ' ') && (p[n] == ' ' || !p[n])) {
            return true;
        }
    }
    return false;
}

void glCompressedTexImage2D(GLenum target, GLint level, GLenum format,
                            GLsizei width, GLsizei height, GLint border,
                            GLsizei size, const void *data)
{
    int bpp = pvrtc_bpp(format);
    Texture *t;
    long bytes;

    if (!level_ok(target, level, width, height)) {
        return;
    }
    if (bpp) {
        bytes = pvrtc_bytes(width, height, bpp);
        if (!pow2(width) || !pow2(height)) {
            pvr_error(GL_INVALID_VALUE);
            return;
        }
    } else if (format == GL_ETC1_RGB8_OES) {
        bytes = etc1_bytes(width, height);
    } else {
        pvr_error(GL_INVALID_ENUM);
        return;
    }
    if (size != bytes) {
        pvr_error(GL_INVALID_VALUE);
        return;
    }
    t = texture_for(target);
    if (t) {
        record_level(t, target, level, width, height, bytes);
        t->format = format;
        t->compressed = true;
    }
    if (bpp) {
        /* The host cannot read PVRTC, so it gets the pixels */
        uint32_t *pixels;

        if (!data) {
            host.glTexImage2D(target, level, GL_RGBA, width, height, 0,
                              GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            return;
        }
        pixels = malloc((size_t)width * height * 4);
        pvrtc_decode(data, width, height, bpp, pixels);
        host.glTexImage2D(target, level, GL_RGBA, width, height, 0, GL_RGBA,
                          GL_UNSIGNED_BYTE, pixels);
        free(pixels);
        return;
    }
    if (!host_has("GL_OES_compressed_ETC1_RGB8_texture")) {
        format = GL_COMPRESSED_RGB8_ETC2;       /* reads ETC1 as well */
    }
    host.glCompressedTexImage2D(target, level, format, width, height, border,
                                size, data);
}

/* PVRTC may be replaced a whole level at a time, ETC1 not at all */
void glCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y,
                               GLsizei width, GLsizei height, GLenum format,
                               GLsizei size, const void *data)
{
    Texture *t = texture_for(target);
    int bpp = pvrtc_bpp(format);
    int w, h;
    uint32_t *pixels;

    if (!bpp || !t || level < 0 || level > 13) {
        pvr_error(GL_INVALID_OPERATION);
        return;
    }
    w = t->width >> level ? t->width >> level : 1;
    h = t->height >> level ? t->height >> level : 1;
    if (x || y || width != w || height != h) {
        pvr_error(GL_INVALID_OPERATION);
        return;
    }
    if (size != pvrtc_bytes(width, height, bpp) || !data) {
        pvr_error(GL_INVALID_VALUE);
        return;
    }
    texture_copied(t);
    pixels = malloc((size_t)width * height * 4);
    pvrtc_decode(data, width, height, bpp, pixels);
    host.glTexSubImage2D(target, level, 0, 0, width, height, GL_RGBA,
                         GL_UNSIGNED_BYTE, pixels);
    free(pixels);
}

void glGenerateMipmap(GLenum target)
{
    Texture *t = texture_for(target);

    if (t && (!pow2(t->width) || !pow2(t->height))) {
        pvr_error(GL_INVALID_OPERATION);
        return;
    }
    if (t && !t->compressed) {
        int w = t->width, h = t->height, bpp = texel_bytes(t->format, t->type);

        for (int level = 1; level < 14 && (w > 1 || h > 1); level++) {
            w = w > 1 ? w / 2 : 1;
            h = h > 1 ? h / 2 : 1;
            record_level(t, target, level, w, h, level_bytes(w, h, bpp));
        }
    }
    host.glGenerateMipmap(target);
}

static void texture_parameter(GLenum target, GLenum pname, GLint v)
{
    Texture *t = texture_for(target);

    if (t && pname == GL_TEXTURE_MIN_FILTER) {
        t->min_filter = v;
    }
}

void glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    texture_parameter(target, pname, param);
    host.glTexParameteri(target, pname, param);
}

void glTexParameterf(GLenum target, GLenum pname, GLfloat param)
{
    texture_parameter(target, pname, (GLint)param);
    host.glTexParameterf(target, pname, param);
}

void glTexParameteriv(GLenum target, GLenum pname, const GLint *params)
{
    texture_parameter(target, pname, params[0]);
    host.glTexParameteriv(target, pname, params);
}

void glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params)
{
    texture_parameter(target, pname, (GLint)params[0]);
    host.glTexParameterfv(target, pname, params);
}

void glActiveTexture(GLenum unit)
{
    if (unit < GL_TEXTURE0 || unit >= GL_TEXTURE0 + UNITS) {
        pvr_error(GL_INVALID_ENUM);
        return;
    }
    if (pvr_current) {
        pvr_current->unit = unit - GL_TEXTURE0;
    }
    host.glActiveTexture(unit);
}

void glBindTexture(GLenum target, GLuint name)
{
    Context *c = pvr_current;

    if (c && (target == GL_TEXTURE_2D || target == GL_TEXTURE_CUBE_MAP)) {
        Texture *t = table_get(&c->shared->textures, name, true);

        if (t && t->target && t->target != target) {
            pvr_error(GL_INVALID_OPERATION);
            return;
        }
        if (t) {
            t->target = target;
            if (!t->min_filter) {
                t->min_filter = GL_NEAREST_MIPMAP_LINEAR;
            }
        }
        c->textures[c->unit][target == GL_TEXTURE_2D ? 0 : 1] = name;
    } else if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) {
        pvr_error(GL_INVALID_ENUM);
        return;
    }
    host.glBindTexture(target, name);
}

void glDeleteTextures(GLsizei n, const GLuint *names)
{
    Context *c = pvr_current;

    for (int i = 0; c && i < n; i++) {
        Texture *t = table_get(&c->shared->textures, names[i], false);

        if (t) {
            texture_respecified(t);
            table_drop(&c->shared->textures, names[i]);
        }
        for (int u = 0; u < UNITS; u++) {
            for (int k = 0; k < 2; k++) {
                if (c->textures[u][k] == names[i]) {
                    c->textures[u][k] = 0;
                }
            }
        }
    }
    host.glDeleteTextures(n, names);
}

/* Buffers */

static Buffer *buffer_for(GLenum target, GLuint *name)
{
    Context *c = pvr_current;

    if (!c) {
        return NULL;
    }
    *name = target == GL_ARRAY_BUFFER ? c->array_buffer
          : target == GL_ELEMENT_ARRAY_BUFFER ? c->element_buffer : 0;
    return table_get(&c->shared->buffers, *name, true);
}

void glBindBuffer(GLenum target, GLuint name)
{
    Context *c = pvr_current;

    if (c && target == GL_ARRAY_BUFFER) {
        c->array_buffer = name;
    } else if (c && target == GL_ELEMENT_ARRAY_BUFFER) {
        c->element_buffer = name;
    }
    host.glBindBuffer(target, name);
}

/* Nokia's driver neither copies a buffer that the GPU still needs nor
   waits only for that: it waits until the GPU is done with everything */
static void buffer_changing(Buffer *b, const char *call)
{
    if (b && b->used && pvr_gpu_busy_with(b->used)) {
        if (pvr_current && b->used == pvr_current->scene.id) {
            pvr_scene_submit(pvr_current);
        }
        pvr_gpu_wait(call);
    }
}

void glBufferData(GLenum target, GLsizeiptr size, const void *data,
                  GLenum usage)
{
    GLuint name;
    Buffer *b = buffer_for(target, &name);

    if (b) {
        long bytes = (size + 31) & ~31L;

        buffer_changing(b, "glBufferData");
        if (bytes != b->bytes) {
            pvr_free(b->bytes);
            b->bytes = 0;
            b->failed = false;
            if (bytes && !pvr_alloc(bytes, "a buffer")) {
                b->failed = true;
                b->size = 0;
                pvr_error(GL_OUT_OF_MEMORY);
                /* the host gets none either, so nothing reads past it */
                host.glBufferData(target, 0, NULL, usage);
                return;
            }
            b->bytes = bytes;
        }
        b->size = size;
    }
    host.glBufferData(target, size, data, usage);
}

void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size,
                     const void *data)
{
    GLuint name;

    buffer_changing(buffer_for(target, &name), "glBufferSubData");
    host.glBufferSubData(target, offset, size, data);
}

void glDeleteBuffers(GLsizei n, const GLuint *names)
{
    Context *c = pvr_current;

    for (int i = 0; c && i < n; i++) {
        Buffer *b = table_get(&c->shared->buffers, names[i], false);

        if (b) {
            pvr_free(b->bytes);
            table_drop(&c->shared->buffers, names[i]);
        }
        if (c->array_buffer == names[i]) {
            c->array_buffer = 0;
        }
        if (c->element_buffer == names[i]) {
            c->element_buffer = 0;
        }
        for (int a = 0; a < ATTRIBS; a++) {
            if (c->attribs[a].buffer == names[i]) {
                c->attribs[a].buffer = 0;
            }
        }
    }
    host.glDeleteBuffers(n, names);
}

void *glMapBufferOES(GLenum target, GLenum access)
{
    GLuint name;
    Buffer *b = buffer_for(target, &name);

    if (!b || !host.glMapBufferRange || access != GL_WRITE_ONLY_OES) {
        pvr_error(b ? GL_INVALID_ENUM : GL_INVALID_OPERATION);
        return NULL;
    }
    buffer_changing(b, "glMapBufferOES");
    b->mapped = host.glMapBufferRange(target, 0, b->size, GL_MAP_WRITE_BIT);
    return b->mapped;
}

GLboolean glUnmapBufferOES(GLenum target)
{
    GLuint name;
    Buffer *b = buffer_for(target, &name);

    if (b) {
        b->mapped = NULL;
    }
    return host.glUnmapBuffer ? host.glUnmapBuffer(target) : GL_FALSE;
}

void glGetBufferPointervOES(GLenum target, GLenum pname, void **params)
{
    GLuint name;
    Buffer *b = buffer_for(target, &name);

    *params = b && pname == GL_BUFFER_MAP_POINTER_OES ? b->mapped : NULL;
}

/* Vertex attributes */

void glVertexAttribPointer(GLuint index, GLint size, GLenum type,
                           GLboolean normalized, GLsizei stride,
                           const void *pointer)
{
    if (index >= ATTRIBS) {
        pvr_error(GL_INVALID_VALUE);
        return;
    }
    if (pvr_current) {
        pvr_current->attribs[index].buffer = pvr_current->array_buffer;
    }
    if (type == GL_HALF_FLOAT_OES) {
        type = GL_HALF_FLOAT_ES3;
    }
    host.glVertexAttribPointer(index, size, type, normalized, stride, pointer);
}

void glEnableVertexAttribArray(GLuint index)
{
    if (index >= ATTRIBS) {
        pvr_error(GL_INVALID_VALUE);
        return;
    }
    if (pvr_current) {
        pvr_current->attribs[index].enabled = true;
    }
    host.glEnableVertexAttribArray(index);
}

void glDisableVertexAttribArray(GLuint index)
{
    if (index >= ATTRIBS) {
        pvr_error(GL_INVALID_VALUE);
        return;
    }
    if (pvr_current) {
        pvr_current->attribs[index].enabled = false;
    }
    host.glDisableVertexAttribArray(index);
}

void glBindAttribLocation(GLuint program, GLuint index, const GLchar *name)
{
    if (index >= ATTRIBS) {
        pvr_error(GL_INVALID_VALUE);
        return;
    }
    host.glBindAttribLocation(program, index, name);
}

/* Render buffers and frame buffers */

void glBindRenderbuffer(GLenum target, GLuint name)
{
    if (pvr_current) {
        pvr_current->renderbuffer = name;
    }
    host.glBindRenderbuffer(target, name);
}

void glRenderbufferStorage(GLenum target, GLenum format, GLsizei width,
                           GLsizei height)
{
    Context *c = pvr_current;
    Renderbuffer *r;
    int bpp;

    switch (format) {
    case GL_RGB565:
    case GL_RGBA4:
    case GL_RGB5_A1:
        bpp = 2;
        break;
    case GL_STENCIL_INDEX8:
        bpp = 1;
        break;
    case GL_DEPTH_COMPONENT16:      /* kept as 32-bit floats */
    case GL_DEPTH_COMPONENT24_OES:
    case GL_RGB8_OES:
    case GL_RGBA8_OES:
        bpp = 4;
        break;
    default:
        pvr_error(GL_INVALID_ENUM);
        return;
    }
    if (width > 2048 || height > 2048 || width < 0 || height < 0) {
        pvr_error(GL_INVALID_VALUE);
        return;
    }
    r = c ? table_get(&c->shared->renderbuffers, c->renderbuffer, true) : NULL;
    if (r) {
        pvr_free(r->bytes);
        r->bytes = 0;
        if (!pvr_alloc((long)width * height * bpp, "a render buffer")) {
            pvr_error(GL_OUT_OF_MEMORY);
            return;
        }
        r->bytes = (long)width * height * bpp;
        r->width = width;
        r->height = height;
        r->bpp = bpp;
    }
    host.glRenderbufferStorage(target, format, width, height);
}

void glDeleteRenderbuffers(GLsizei n, const GLuint *names)
{
    Context *c = pvr_current;

    for (int i = 0; c && i < n; i++) {
        Renderbuffer *r = table_get(&c->shared->renderbuffers, names[i], false);

        if (r) {
            pvr_free(r->bytes);
            table_drop(&c->shared->renderbuffers, names[i]);
        }
    }
    host.glDeleteRenderbuffers(n, names);
}

void glBindFramebuffer(GLenum target, GLuint name)
{
    Context *c = pvr_current;

    if (c && name != c->framebuffer) {
        /* the scene so far is drawn before another one starts */
        pvr_scene_submit(c);
        c->framebuffer = name;
        host.glBindFramebuffer(target, name);
        pvr_scene_begin(c);
        return;
    }
    host.glBindFramebuffer(target, name);
}

void glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget,
                            GLuint texture, GLint level)
{
    Context *c = pvr_current;

    if (c && texture) {
        Texture *t = table_get(&c->shared->textures, texture, false);

        if (t && !texture_allocate(t, "a texture to draw into")) {
            pvr_error(GL_OUT_OF_MEMORY);
            return;
        }
        if (t && attachment == GL_COLOR_ATTACHMENT0 && c->framebuffer) {
            Framebuffer *f = table_get(&c->shared->framebuffers,
                                       c->framebuffer, true);

            f->width = t->width;
            f->height = t->height;
            f->bpp = texel_bytes(t->format, t->type);
            f->texture = texture;
        }
    }
    host.glFramebufferTexture2D(target, attachment, textarget, texture, level);
    if (c && c->framebuffer) {
        pvr_scene_begin(c);
    }
}

void glFramebufferRenderbuffer(GLenum target, GLenum attachment,
                               GLenum rbtarget, GLuint renderbuffer)
{
    Context *c = pvr_current;

    if (c && renderbuffer && attachment == GL_COLOR_ATTACHMENT0 &&
        c->framebuffer) {
        Renderbuffer *r = table_get(&c->shared->renderbuffers, renderbuffer,
                                    false);
        Framebuffer *f = table_get(&c->shared->framebuffers, c->framebuffer,
                                   true);

        if (r) {
            f->width = r->width;
            f->height = r->height;
            f->bpp = r->bpp;
            f->texture = 0;
        }
    }
    host.glFramebufferRenderbuffer(target, attachment, rbtarget, renderbuffer);
    if (c && c->framebuffer) {
        pvr_scene_begin(c);
    }
}

void glDeleteFramebuffers(GLsizei n, const GLuint *names)
{
    Context *c = pvr_current;

    for (int i = 0; c && i < n; i++) {
        if (names[i] == c->framebuffer) {
            pvr_scene_submit(c);
            c->framebuffer = 0;
            pvr_scene_begin(c);
        }
        table_drop(&c->shared->framebuffers, names[i]);
    }
    host.glDeleteFramebuffers(n, names);
}

/* Waits */

void glFlush(void)
{
    pvr_scene_submit(pvr_current);
    if (pvr_current) {
        pvr_scene_begin(pvr_current);
    }
    host.glFlush();
}

void glFinish(void)
{
    pvr_scene_submit(pvr_current);
    if (pvr_current) {
        pvr_scene_begin(pvr_current);
    }
    pvr_gpu_wait(NULL);
    host.glFinish();
}

void glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height,
                  GLenum format, GLenum type, void *pixels)
{
    pvr_scene_submit(pvr_current);
    if (pvr_current) {
        pvr_scene_begin(pvr_current);
    }
    pvr_gpu_wait(NULL);
    host.glReadPixels(x, y, width, height, format, type, pixels);
}

void glClear(GLbitfield mask)
{
    Context *c = pvr_current;

    /* a clear before any drawing means nothing is loaded from memory */
    if (c && mask & GL_COLOR_BUFFER_BIT && !c->scene.count) {
        c->scene.cleared = true;
    }
    host.glClear(mask);
}

/* Shaders and programs */

static const char *unsupported_extensions[] = {
    "GL_OES_standard_derivatives", "GL_EXT_shader_texture_lod",
    "GL_EXT_frag_depth", "GL_OES_texture_3D", "GL_EXT_draw_buffers",
    "GL_EXT_shadow_samplers", "GL_OES_EGL_image_external",
    "GL_EXT_shader_framebuffer_fetch", NULL,
};

/* Words that Nokia's compiler does not know without an extension */
static const char *unsupported_words[] = {
    "dFdx", "dFdy", "fwidth", "texture2DLodEXT", "texture2DProjLodEXT",
    "textureCubeLodEXT", "texture2DGradEXT", "gl_FragDepthEXT", "sampler3D",
    "texture3D", "samplerExternalOES", "gl_LastFragData", NULL,
};

static bool has_word(const char *s, const char *word)
{
    size_t n = strlen(word);

    for (const char *p = s; (p = strstr(p, word)); p += n) {
        bool before = p == s || !(p[-1] == '_' || (p[-1] >= '0' && p[-1] <= '9') ||
                                  ((p[-1] | 32) >= 'a' && (p[-1] | 32) <= 'z'));
        char c = p[n];
        bool after = !(c == '_' || (c >= '0' && c <= '9') ||
                       ((c | 32) >= 'a' && (c | 32) <= 'z'));

        if (before && after) {
            return true;
        }
    }
    return false;
}

/* How often a word is in the active code; a use is more than one, the
   declaration being the first */
static int count_active_word(const char *src, const char *word)
{
    int n = 0;
    char *copy = strdup(src);

    for (char *line = strtok(copy, "\n"); line; line = strtok(NULL, "\n")) {
        for (const char *p = line; (p = strstr(p, word)); p += strlen(word)) {
            char before = p == line ? ' ' : p[-1], after = p[strlen(word)];

            if (!(before == '_' || isalnum((unsigned char)before)) &&
                !(after == '_' || isalnum((unsigned char)after))) {
                n++;
            }
        }
    }
    free(copy);
    return n;
}

static char *refusal(const char *fmt, const char *what)
{
    char *s;

    if (asprintf(&s, fmt, what) < 0) {
        s = NULL;
    }
    return s;
}


/* Whether a directive line names an extension that Nokia's driver lacks */
static const char *unsupported_in(const char *line, size_t n)
{
    for (int i = 0; unsupported_extensions[i]; i++) {
        const char *p = memmem(line, n, unsupported_extensions[i],
                               strlen(unsupported_extensions[i]));
        if (p) {
            return unsupported_extensions[i];
        }
    }
    return NULL;
}

/*
 * The source as Nokia's compiler sees it: the macros of extensions that it
 * lacks are not defined there, so conditions on them are renamed to names
 * that the host does not define either.
 */
static char *nokia_source(const char *src)
{
    size_t size = strlen(src) * 2 + 64, at = 0;
    char *out = malloc(size);

    for (const char *line = src; *line;) {
        size_t n = strcspn(line, "\n");
        const char *p = line + strspn(line, " \t");
        bool directive = *p == '#' && !strstr(p, "#extension") &&
                         (p - line) < (ptrdiff_t)n;

        if (directive && unsupported_in(line, n)) {
            for (size_t i = 0; i < n;) {
                const char *name = NULL;

                for (int k = 0; unsupported_extensions[k]; k++) {
                    size_t len = strlen(unsupported_extensions[k]);
                    if (i + len <= n &&
                        !memcmp(line + i, unsupported_extensions[k], len)) {
                        name = unsupported_extensions[k];
                    }
                }
                if (name) {
                    at += sprintf(out + at, "PVR_NO_%s", name);
                    i += strlen(name);
                } else {
                    out[at++] = line[i++];
                }
            }
        } else {
            memcpy(out + at, line, n);
            at += n;
        }
        line += n;
        if (*line == '\n') {
            out[at++] = *line++;
        }
    }
    out[at] = 0;
    return out;
}

/*
 * Whether a word is in code that Nokia's compiler would compile: blocks under
 * a condition on an extension that it lacks are left out, or, after #else,
 * kept. Other conditions are not evaluated, so both sides count.
 */
static bool has_active_word(const char *src, const char *word)
{
    bool skip[32] = { false }, ours[32] = { false };
    int depth = 0;
    char *copy = strdup(src);
    bool found = false;

    for (char *line = strtok(copy, "\n"); line && !found;
         line = strtok(NULL, "\n")) {
        const char *p = line + strspn(line, " \t");
        bool skipping = false;

        if (*p == '#') {
            const char *name = unsupported_in(p, strlen(p));
            bool negated = strstr(p, "!defined") || !strncmp(p, "#ifndef", 7);

            if (!strncmp(p, "#if", 3) && depth < 31) {
                depth++;
                ours[depth] = name != NULL;
                skip[depth] = name && !negated;
            } else if (!strncmp(p, "#else", 5) && depth > 0 && ours[depth]) {
                skip[depth] = !skip[depth];
            } else if (!strncmp(p, "#elif", 5) && depth > 0 && ours[depth]) {
                skip[depth] = false;
                ours[depth] = false;
            } else if (!strncmp(p, "#endif", 6) && depth > 0) {
                depth--;
            }
            continue;
        }
        for (int i = 1; i <= depth; i++) {
            skipping |= skip[i];
        }
        if (!skipping && has_word(line, word)) {
            found = true;
        }
    }
    free(copy);
    return found;
}

GLuint glCreateShader(GLenum type)
{
    GLuint name = host.glCreateShader(type);
    Shader *s = shared() ? table_get(&shared()->shaders, name, true) : NULL;

    if (s) {
        s->type = type;
    }
    return name;
}

void glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string,
                    const GLint *length)
{
    Shader *s = shared() ? table_get(&shared()->shaders, shader, false) : NULL;

    if (s) {
        size_t total = 0, at = 0;

        for (int i = 0; i < count; i++) {
            total += length && length[i] >= 0 ? (size_t)length[i]
                                              : strlen(string[i]);
        }
        free(s->source);
        s->source = malloc(total + 1);
        for (int i = 0; i < count; i++) {
            size_t n = length && length[i] >= 0 ? (size_t)length[i]
                                                : strlen(string[i]);
            memcpy(s->source + at, string[i], n);
            at += n;
        }
        s->source[at] = 0;
        {
            char *nokia = nokia_source(s->source);
            const char *one = nokia;

            host.glShaderSource(shader, 1, &one, NULL);
            free(nokia);
        }
        return;
    }
    host.glShaderSource(shader, count, string, length);
}

void glCompileShader(GLuint shader)
{
    Shader *s = shared() ? table_get(&shared()->shaders, shader, false) : NULL;

    host.glCompileShader(shader);
    if (!s || !s->source) {
        return;
    }
    free(s->log);
    s->log = NULL;
    for (const char *line = s->source; line; line = strchr(line, '\n')) {
        char name[64], behaviour[16];

        line += *line == '\n';
        if (sscanf(line, " #extension %63[A-Za-z0-9_] : %15[a-z]", name,
                   behaviour) != 2 || strcmp(behaviour, "require")) {
            continue;
        }
        for (int i = 0; unsupported_extensions[i]; i++) {
            if (!strcmp(name, unsupported_extensions[i])) {
                s->log = refusal("ERROR: extension %s is not supported by the "
                                 "SGX530 driver\n", name);
                return;
            }
        }
    }
    for (int i = 0; unsupported_words[i]; i++) {
        if (has_active_word(s->source, unsupported_words[i])) {
            s->log = refusal("ERROR: '%s' is not known to the SGX530 driver "
                             "(its extension is missing)\n",
                             unsupported_words[i]);
            return;
        }
    }
}

void glGetShaderiv(GLuint shader, GLenum pname, GLint *params)
{
    Shader *s = shared() ? table_get(&shared()->shaders, shader, false) : NULL;

    host.glGetShaderiv(shader, pname, params);
    if (s && s->log) {
        if (pname == GL_COMPILE_STATUS) {
            *params = GL_FALSE;
        } else if (pname == GL_INFO_LOG_LENGTH) {
            *params = strlen(s->log) + 1;
        }
    }
}

static void give_log(const char *log, GLsizei size, GLsizei *length,
                     GLchar *out)
{
    GLsizei n = strlen(log);

    if (size <= 0) {
        if (length) {
            *length = 0;
        }
        return;
    }
    n = n < size - 1 ? n : size - 1;
    memcpy(out, log, n);
    out[n] = 0;
    if (length) {
        *length = n;
    }
}

void glGetShaderInfoLog(GLuint shader, GLsizei size, GLsizei *length,
                        GLchar *log)
{
    Shader *s = shared() ? table_get(&shared()->shaders, shader, false) : NULL;

    if (s && s->log) {
        give_log(s->log, size, length, log);
        return;
    }
    host.glGetShaderInfoLog(shader, size, length, log);
}

void glDeleteShader(GLuint shader)
{
    Shader *s = shared() ? table_get(&shared()->shaders, shader, false) : NULL;

    if (s) {
        free(s->source);
        free(s->log);
        table_drop(&shared()->shaders, shader);
    }
    host.glDeleteShader(shader);
}

GLuint glCreateProgram(void)
{
    GLuint name = host.glCreateProgram();

    if (shared()) {
        table_get(&shared()->programs, name, true);
    }
    return name;
}

void glAttachShader(GLuint program, GLuint shader)
{
    Program *p = shared() ? table_get(&shared()->programs, program, false) : NULL;
    Shader *s = shared() ? table_get(&shared()->shaders, shader, false) : NULL;

    if (p && s) {
        p->shaders[s->type == GL_FRAGMENT_SHADER] = shader;
    }
    host.glAttachShader(program, shader);
}

/* Rows of four that a uniform takes: one an element, matrices one a column */
static int uniform_rows(GLenum type, GLint size)
{
    switch (type) {
    case GL_FLOAT_MAT2:
        return 2 * size;
    case GL_FLOAT_MAT3:
        return 3 * size;
    case GL_FLOAT_MAT4:
        return 4 * size;
    case GL_SAMPLER_2D:
    case GL_SAMPLER_CUBE:
        return 0;
    }
    return size;
}

static int uniform_components(GLenum type, GLint size)
{
    switch (type) {
    case GL_FLOAT: case GL_INT: case GL_BOOL:
        return size;
    case GL_FLOAT_VEC2: case GL_INT_VEC2: case GL_BOOL_VEC2:
        return 2 * size;
    case GL_FLOAT_VEC3: case GL_INT_VEC3: case GL_BOOL_VEC3:
        return 3 * size;
    }
    return 4 * uniform_rows(type, size);
}

/* Whether the program fits the SGX530; the reason if not */
static char *check_program(GLuint program, Program *p, const Shader *vs,
                           const Shader *fs)
{
    GLint count = 0, max = 0;
    int rows[2] = { 0, 0 }, components[2] = { 0, 0 }, attribs = 0;
    char *name, *why = NULL;

    if (vs && vs->log) {
        return strdup(vs->log);
    }
    if (fs && fs->log) {
        return strdup(fs->log);
    }
    host.glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
    host.glGetProgramiv(program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &max);
    name = malloc(max + 1);
    p->num_samplers = 0;
    for (int i = 0; i < count; i++) {
        GLint size;
        GLenum type;
        char *bracket;

        host.glGetActiveUniform(program, i, max + 1, NULL, &size, &type, name);
        if ((bracket = strchr(name, '['))) {
            *bracket = 0;
        }
        if (type == GL_SAMPLER_2D || type == GL_SAMPLER_CUBE) {
            for (int k = 0; k < size && p->num_samplers < UNITS * 2; k++) {
                char element[300];

                snprintf(element, sizeof(element), size > 1 ? "%s[%d]" : "%s",
                         name, k);
                p->samplers[p->num_samplers].type = type;
                p->samplers[p->num_samplers++].location =
                    host.glGetUniformLocation(program, element);
            }
            continue;
        }
        for (int stage = 0; stage < 2; stage++) {
            const Shader *s = stage ? fs : vs;

            if (s && s->source && count_active_word(s->source, name) > 1) {
                rows[stage] += uniform_rows(type, size);
                components[stage] += uniform_components(type, size);
                if (pvr_verbose > 3) {
                    pvr_log("program %u %s uniform %s: type 0x%x size %d",
                            program, stage ? "fragment" : "vertex", name,
                            type, size);
                }
            }
        }
    }
    free(name);
    host.glGetProgramiv(program, GL_ACTIVE_ATTRIBUTES, &attribs);
    if (attribs > ATTRIBS) {
        why = refusal("ERROR: %s vertex attributes; the SGX530 has 8\n",
                      "more than 8");
    } else if ((components[0] + 3) / 4 > 128 || (components[1] + 3) / 4 > 64) {
        char n[64];
        bool vertex = (components[0] + 3) / 4 > 128;

        snprintf(n, sizeof(n), "%d", (components[!vertex] + 3) / 4);
        why = refusal(vertex ? "ERROR: %s uniform vectors at least in the "
                               "vertex shader; the SGX530 has 128\n"
                             : "ERROR: %s uniform vectors at least in the "
                               "fragment shader; the SGX530 has 64\n", n);
    } else if (p->fragment.varying_rows > 8) {
        why = refusal("ERROR: %s varying vectors; the SGX530 has 8\n",
                      "more than 8");
    }
    if (!why && rows[0] > 128) {
        pvr_warn_once("vertex uniforms", "a vertex shader has %d uniform "
                      "vectors unpacked; the SGX530 has 128, and Nokia's "
                      "compiler may not pack them", rows[0]);
    }
    if (!why && rows[1] > 64) {
        pvr_warn_once("fragment uniforms", "a fragment shader has %d uniform "
                      "vectors unpacked; the SGX530 has 64, and Nokia's "
                      "compiler may not pack them", rows[1]);
    }
    return why;
}

void glLinkProgram(GLuint program)
{
    Shared *sh = shared();
    Program *p = sh ? table_get(&sh->programs, program, false) : NULL;
    GLint ok = GL_FALSE;

    host.glLinkProgram(program);
    if (!p) {
        return;
    }
    host.glGetProgramiv(program, GL_LINK_STATUS, &ok);
    free(p->log);
    p->log = NULL;
    p->linked = ok;
    if (ok) {
        Shader *vs = table_get(&sh->shaders, p->shaders[0], false);
        Shader *fs = table_get(&sh->shaders, p->shaders[1], false);

        memset(&p->vertex, 0, sizeof(p->vertex));
        memset(&p->fragment, 0, sizeof(p->fragment));
        if (vs && vs->source) {
            pvr_shader_analyse(vs->source, false, &p->vertex);
        }
        if (fs && fs->source) {
            pvr_shader_analyse(fs->source, true, &p->fragment);
        }
        p->log = check_program(program, p, vs, fs);
        p->linked = !p->log;
        if (p->log && pvr_verbose) {
            pvr_log("program %u refused: %s", program, p->log);
        }
        if (getenv("PVR_SHADER_DIR")) {
            /* the sources, for a look at what was estimated or refused */
            for (int stage = 0; stage < 2; stage++) {
                Shader *sh = stage ? fs : vs;
                char path[4096];
                FILE *f;

                snprintf(path, sizeof(path), "%s/%u.%s",
                         getenv("PVR_SHADER_DIR"), program,
                         stage ? "frag" : "vert");
                if (sh && sh->source && (f = fopen(path, "w"))) {
                    fputs(sh->source, f);
                    fclose(f);
                }
            }
        }
        if (pvr_verbose > 1) {
            pvr_log("program %u: vertex %d clocks, fragment %d clocks, "
                    "%d samples, %d varying values", program,
                    p->vertex.instructions, p->fragment.instructions,
                    p->fragment.samples, p->fragment.varyings);
        }
    }
}

void glGetProgramiv(GLuint program, GLenum pname, GLint *params)
{
    Program *p = shared() ? table_get(&shared()->programs, program, false)
                          : NULL;

    host.glGetProgramiv(program, pname, params);
    if (p && p->log) {
        if (pname == GL_LINK_STATUS) {
            *params = GL_FALSE;
        } else if (pname == GL_INFO_LOG_LENGTH) {
            *params = strlen(p->log) + 1;
        }
    }
}

void glGetProgramInfoLog(GLuint program, GLsizei size, GLsizei *length,
                         GLchar *log)
{
    Program *p = shared() ? table_get(&shared()->programs, program, false)
                          : NULL;

    if (p && p->log) {
        give_log(p->log, size, length, log);
        return;
    }
    host.glGetProgramInfoLog(program, size, length, log);
}

void glUseProgram(GLuint program)
{
    Program *p = shared() ? table_get(&shared()->programs, program, false)
                          : NULL;

    if (p && p->log) {
        pvr_error(GL_INVALID_OPERATION);
        return;
    }
    if (pvr_current) {
        pvr_current->program = program;
    }
    host.glUseProgram(program);
}

void glDeleteProgram(GLuint program)
{
    Program *p = shared() ? table_get(&shared()->programs, program, false)
                          : NULL;

    if (p) {
        free(p->log);
        table_drop(&shared()->programs, program);
    }
    host.glDeleteProgram(program);
}

/* Drawing */

static GLuint black(Context *c, int cube)
{
    static const uint8_t pixel[4] = { 0, 0, 0, 255 };

    if (!c->black[cube]) {
        GLint old;

        host.glGenTextures(1, &c->black[cube]);
        host.glGetIntegerv(cube ? GL_TEXTURE_BINDING_CUBE_MAP
                                : GL_TEXTURE_BINDING_2D, &old);
        host.glBindTexture(cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D,
                           c->black[cube]);
        for (int f = 0; f < (cube ? 6 : 1); f++) {
            host.glTexImage2D(cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + f
                                   : GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0,
                              GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        }
        host.glBindTexture(cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D, old);
    }
    return c->black[cube];
}

static bool mipmapped(GLenum filter)
{
    return filter != GL_NEAREST && filter != GL_LINEAR;
}

/* What a draw needs first; false if it cannot be drawn. Units that sample
   what Nokia's driver would find incomplete get a black texture. */
static bool draw_begin(Context *c, Program **program, uint16_t *swapped)
{
    Program *p = table_get(&c->shared->programs, c->program, false);

    *swapped = 0;
    *program = p;
    if (!p || !p->linked) {
        return true;            /* the host decides */
    }
    for (int a = 0; a < ATTRIBS; a++) {
        if (c->attribs[a].enabled && c->attribs[a].buffer) {
            Buffer *b = table_get(&c->shared->buffers, c->attribs[a].buffer,
                                  false);

            if (!b || b->failed || !b->size) {
                pvr_warn_once(b && b->failed ? "crash" : "empty",
                              b && b->failed
                                  ? "drawing from a buffer that ran out of "
                                    "GPU memory: Nokia's driver crashes here"
                                  : "drawing from a buffer that has no data "
                                    "(no glBufferData): the draw is left out");
                return false;
            }
        }
    }
    for (int i = 0; i < p->num_samplers; i++) {
        int cube = p->samplers[i].type == GL_SAMPLER_CUBE;
        GLint unit = 0;
        Texture *t;

        host.glGetUniformiv(c->program, p->samplers[i].location, &unit);
        if (unit < 0 || unit >= UNITS) {
            continue;
        }
        t = table_get(&c->shared->textures, c->textures[unit][cube], false);
        if (!t) {
            continue;
        }
        if (!texture_allocate(t, "a texture")) {
            pvr_error(GL_OUT_OF_MEMORY);
            return false;
        }
        if (!cube && mipmapped(t->min_filter) &&
            (!pow2(t->width) || !pow2(t->height)) && !(*swapped >> unit & 1)) {
            pvr_warn_once("npot mipmap", "a texture that is not a power of "
                          "two has a mipmap filter: the SGX530 draws it "
                          "black");
            host.glActiveTexture(GL_TEXTURE0 + unit);
            host.glBindTexture(GL_TEXTURE_2D, black(c, 0));
            *swapped |= 1 << unit;
        }
    }
    return true;
}

static void draw_end(Context *c, uint16_t swapped)
{
    for (int unit = 0; swapped; unit++, swapped >>= 1) {
        if (swapped & 1) {
            host.glActiveTexture(GL_TEXTURE0 + unit);
            host.glBindTexture(GL_TEXTURE_2D, c->textures[unit][0]);
        }
    }
    if (c->unit < UNITS) {
        host.glActiveTexture(GL_TEXTURE0 + c->unit);
    }
}

static void mark_buffers(Context *c)
{
    uint64_t id = c->scene.id;

    for (int a = 0; a < ATTRIBS; a++) {
        if (c->attribs[a].enabled && c->attribs[a].buffer) {
            Buffer *b = table_get(&c->shared->buffers, c->attribs[a].buffer,
                                  false);
            if (b) {
                b->used = id;
            }
        }
    }
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    Context *c = pvr_current;
    Program *p;
    uint16_t swapped;

    if (!c) {
        host.glDrawArrays(mode, first, count);
        return;
    }
    if (!draw_begin(c, &p, &swapped)) {
        return;
    }
    mark_buffers(c);
    pvr_draw_cost_begin(c, p, mode, count);
    host.glDrawArrays(mode, first, count);
    pvr_draw_cost_end(c);
    draw_end(c, swapped);
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type,
                    const void *indices)
{
    Context *c = pvr_current;
    Program *p;
    uint16_t swapped;

    if (!c) {
        host.glDrawElements(mode, count, type, indices);
        return;
    }
    if (!draw_begin(c, &p, &swapped)) {
        return;
    }
    if (c->element_buffer) {
        Buffer *b = table_get(&c->shared->buffers, c->element_buffer, false);

        if (b && b->failed) {
            pvr_warn_once("crash", "drawing from a buffer that ran out of "
                          "GPU memory: Nokia's driver crashes here");
            draw_end(c, swapped);
            return;
        }
        if (b) {
            b->used = c->scene.id;
        }
    }
    mark_buffers(c);
    pvr_draw_cost_begin(c, p, mode, count);
    host.glDrawElements(mode, count, type, indices);
    pvr_draw_cost_end(c);
    draw_end(c, swapped);
}

void glMultiDrawArraysEXT(GLenum mode, const GLint *first,
                          const GLsizei *count, GLsizei primcount)
{
    for (int i = 0; i < primcount; i++) {
        glDrawArrays(mode, first[i], count[i]);
    }
}

void glMultiDrawElementsEXT(GLenum mode, const GLsizei *count, GLenum type,
                            const void *const *indices, GLsizei primcount)
{
    for (int i = 0; i < primcount; i++) {
        glDrawElements(mode, count[i], type, indices[i]);
    }
}

void glEGLImageTargetTexture2DOES(GLenum target, GLeglImageOES image)
{
    if (host.glEGLImageTargetTexture2DOES) {
        host.glEGLImageTargetTexture2DOES(target, image);
    }
}

void glEGLImageTargetRenderbufferStorageOES(GLenum target, GLeglImageOES image)
{
    if (host.glEGLImageTargetRenderbufferStorageOES) {
        host.glEGLImageTargetRenderbufferStorageOES(target, image);
    }
}

/* eglGetProcAddress gives these, and the core calls, ours */
void *pvr_gl_proc(const char *name)
{
    static const struct { const char *name; void *f; } extra[] = {
        { "glMapBufferOES", (void *)glMapBufferOES },
        { "glUnmapBufferOES", (void *)glUnmapBufferOES },
        { "glGetBufferPointervOES", (void *)glGetBufferPointervOES },
        { "glMultiDrawArraysEXT", (void *)glMultiDrawArraysEXT },
        { "glMultiDrawElementsEXT", (void *)glMultiDrawElementsEXT },
        { "glEGLImageTargetTexture2DOES",
          (void *)glEGLImageTargetTexture2DOES },
        { "glEGLImageTargetRenderbufferStorageOES",
          (void *)glEGLImageTargetRenderbufferStorageOES },
#define CALL(ret, n, params, args) { #n, (void *)n },
#include "gl_calls.h"
#undef CALL
    };

    for (size_t i = 0; i < sizeof(extra) / sizeof(*extra); i++) {
        if (!strcmp(extra[i].name, name)) {
            return extra[i].f;
        }
    }
    return NULL;
}

__attribute__((constructor)) static void start(void)
{
    pvr_load();
}

__attribute__((destructor)) static void stop(void)
{
    pvr_report();
}
