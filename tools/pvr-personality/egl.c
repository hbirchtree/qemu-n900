/*
 * The EGL calls that behave like Nokia's: its names, version 1.4, configs
 * that the SGX530 has, a swap interval of 1, and the end of each frame for
 * the timing model.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "pvr.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

/* Nokia's EGL extensions that the host may have too */
static const char *nokia_extensions[] = {
    "EGL_KHR_image", "EGL_KHR_gl_texture_2D_image",
    "EGL_KHR_gl_texture_cubemap_image", "EGL_KHR_gl_renderbuffer_image",
    NULL,
};

static __thread EGLint pvr_egl_error;

EGLint eglGetError(void)
{
    EGLint e = pvr_egl_error;

    pvr_load();
    if (e) {
        pvr_egl_error = 0;
        host.eglGetError();
        return e;
    }
    return host.eglGetError();
}

static bool has(const char *all, const char *name)
{
    size_t n = strlen(name);

    for (const char *p = all; p && (p = strstr(p, name)); p += n) {
        if ((p == all || p[-1] == ' ') && (p[n] == ' ' || !p[n])) {
            return true;
        }
    }
    return false;
}

const char *eglQueryString(EGLDisplay dpy, EGLint name)
{
    static char extensions[512];
    const char *theirs;

    pvr_load();
    theirs = host.eglQueryString(dpy, name);
    switch (name) {
    case EGL_VENDOR:
        return theirs ? "Imagination Technologies" : NULL;
    case EGL_VERSION:
        return theirs ? "1.4 build 1.3.13.1607" : NULL;
    case EGL_CLIENT_APIS:
        return theirs ? "OpenGL_ES" : NULL;
    case EGL_EXTENSIONS:
        if (!theirs) {
            return NULL;
        }
        extensions[0] = 0;
        /* Not Nokia's, but SDL will not ask for any version without it;
           eglCreateContext refuses all but 2.0 */
        if (has(theirs, "EGL_KHR_create_context")) {
            strcat(extensions, "EGL_KHR_create_context ");
        }
        for (int i = 0; nokia_extensions[i]; i++) {
            if (has(theirs, nokia_extensions[i]) ||
                (!strcmp(nokia_extensions[i], "EGL_KHR_image") &&
                 has(theirs, "EGL_KHR_image_base"))) {
                strcat(extensions, nokia_extensions[i]);
                strcat(extensions, " ");
            }
        }
        return extensions;
    }
    return theirs;
}

/* Configs like the SGX530's: 16 or 32 bits of colour, a depth of 0 or 24
   with 8 of stencil, and no more than 4 samples */
static bool like_sgx(EGLDisplay dpy, EGLConfig c)
{
    EGLint size = 0, depth = 0, stencil = 0, samples = 0, red = 0;
    EGLint type = 0;

    host.eglGetConfigAttrib(dpy, c, EGL_BUFFER_SIZE, &size);
    host.eglGetConfigAttrib(dpy, c, EGL_RED_SIZE, &red);
    host.eglGetConfigAttrib(dpy, c, EGL_DEPTH_SIZE, &depth);
    host.eglGetConfigAttrib(dpy, c, EGL_STENCIL_SIZE, &stencil);
    host.eglGetConfigAttrib(dpy, c, EGL_SAMPLES, &samples);
    host.eglGetConfigAttrib(dpy, c, EGL_RENDERABLE_TYPE, &type);
    return (size == 16 || (size == 32 && red == 8) || (size == 24 && red == 8)) &&
           (depth == 0 || depth == 24 || depth == 16) &&
           stencil <= 8 && samples <= 4 && type & EGL_OPENGL_ES2_BIT;
}

static EGLBoolean filter(EGLDisplay dpy, EGLConfig *all, EGLint n,
                         EGLConfig *configs, EGLint size, EGLint *count)
{
    EGLint k = 0;

    for (EGLint i = 0; i < n; i++) {
        if (like_sgx(dpy, all[i])) {
            if (configs && k < size) {
                configs[k] = all[i];
            }
            k++;
        }
    }
    *count = configs && k > size ? size : k;
    free(all);
    return EGL_TRUE;
}

EGLBoolean eglGetConfigs(EGLDisplay dpy, EGLConfig *configs, EGLint size,
                         EGLint *count)
{
    EGLint n = 0;
    EGLConfig *all;

    pvr_load();
    if (!count) {
        return host.eglGetConfigs(dpy, configs, size, count);
    }
    if (!host.eglGetConfigs(dpy, NULL, 0, &n)) {
        return EGL_FALSE;
    }
    all = calloc(n + 1, sizeof(EGLConfig));
    host.eglGetConfigs(dpy, all, n, &n);
    return filter(dpy, all, n, configs, size, count);
}

EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint *attribs,
                           EGLConfig *configs, EGLint size, EGLint *count)
{
    EGLint n = 0;
    EGLConfig *all;

    pvr_load();
    if (!count) {
        return host.eglChooseConfig(dpy, attribs, configs, size, count);
    }
    if (!host.eglChooseConfig(dpy, attribs, NULL, 0, &n)) {
        return EGL_FALSE;
    }
    all = calloc(n + 1, sizeof(EGLConfig));
    host.eglChooseConfig(dpy, attribs, all, n, &n);
    return filter(dpy, all, n, configs, size, count);
}

EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config,
                              EGLint attribute, EGLint *value)
{
    EGLBoolean ok;

    pvr_load();
    ok = host.eglGetConfigAttrib(dpy, config, attribute, value);
    if (!ok) {
        return ok;
    }
    switch (attribute) {
    case EGL_MAX_PBUFFER_WIDTH:
    case EGL_MAX_PBUFFER_HEIGHT:
        *value = *value > 2048 ? 2048 : *value;
        break;
    case EGL_MAX_PBUFFER_PIXELS:
        *value = *value > 2048 * 2048 ? 2048 * 2048 : *value;
        break;
    case EGL_MIN_SWAP_INTERVAL:
    case EGL_MAX_SWAP_INTERVAL:
        *value = 1;
        break;
    case EGL_RENDERABLE_TYPE:
    case EGL_CONFORMANT:
        *value &= EGL_OPENGL_ES_BIT | EGL_OPENGL_ES2_BIT;
        break;
    }
    return ok;
}

EGLBoolean eglSwapInterval(EGLDisplay dpy, EGLint interval)
{
    pvr_load();
    return host.eglSwapInterval(dpy, 1);
}

EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config,
                            EGLContext share, const EGLint *attribs)
{
    EGLContext c;
    EGLint mine[32];
    int n = 0;

    pvr_load();
    /* OpenGL ES 2 is all there is: Nokia's EGL refuses other versions, and
       programs then ask again for less */
    for (int i = 0; attribs && attribs[i] != EGL_NONE && n < 28; i += 2) {
        if ((attribs[i] == EGL_CONTEXT_CLIENT_VERSION && attribs[i + 1] != 2) ||
            (attribs[i] == 0x30FB /* EGL_CONTEXT_MINOR_VERSION */ &&
             attribs[i + 1] != 0)) {
            if (pvr_verbose) {
                pvr_log("eglCreateContext: OpenGL ES %d.x refused; the "
                        "SGX530 has 2.0", attribs[i] == 0x30FB ? 2
                                                                : attribs[i + 1]);
            }
            host.eglGetError();
            pvr_egl_error = EGL_BAD_MATCH;
            return EGL_NO_CONTEXT;
        }
        if (attribs[i] == 0x30FC /* EGL_CONTEXT_FLAGS_KHR */ ||
            attribs[i] == 0x30FD /* EGL_CONTEXT_OPENGL_PROFILE_MASK */) {
            continue;
        }
        mine[n++] = attribs[i];
        mine[n++] = attribs[i + 1];
    }
    mine[n] = EGL_NONE;
    c = host.eglCreateContext(dpy, config, share, mine);
    if (c != EGL_NO_CONTEXT) {
        pvr_context_made(c, share);
    }
    return c;
}

EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx)
{
    pvr_load();
    pvr_context_destroyed(ctx);
    return host.eglDestroyContext(dpy, ctx);
}

EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read,
                          EGLContext ctx)
{
    EGLBoolean ok;

    pvr_load();
    ok = host.eglMakeCurrent(dpy, draw, read, ctx);
    if (ok) {
        pvr_context_current(ctx, draw);
    }
    return ok;
}

EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface)
{
    pvr_load();
    pvr_frame_end(dpy, surface);
    return host.eglSwapBuffers(dpy, surface);
}

/* Ours for OpenGL ES and EGL, the host's for EGL extensions */
__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *name)
{
    void *f;

    pvr_load();
    if (!name) {
        return NULL;
    }
    if (!strncmp(name, "gl", 2)) {
        return (__eglMustCastToProperFunctionPointerType)pvr_gl_proc(name);
    }
    if (!strcmp(name, "eglCreateImageKHR") ||
        !strcmp(name, "eglDestroyImageKHR")) {
        return host.eglGetProcAddress(name);
    }
    {
        Dl_info self;
        void *h;

        dladdr((void *)eglGetProcAddress, &self);
        h = dlopen(self.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
        f = h ? dlsym(h, name) : NULL;
    }
    return (__eglMustCastToProperFunctionPointerType)f;
}
