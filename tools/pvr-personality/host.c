/*
 * Finding the host's EGL and OpenGL ES libraries, which have the same names
 * as these, and taking their functions.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "pvr.h"
#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

Host host;
int pvr_verbose;
static void *gles, *egl;

void pvr_log(const char *fmt, ...)
{
    va_list a;

    fprintf(stderr, "pvr: ");
    va_start(a, fmt);
    vfprintf(stderr, fmt, a);
    va_end(a);
    fputc('\n', stderr);
}

void pvr_warn_once(const char *key, const char *fmt, ...)
{
    static char seen[64][64];
    static int count;
    va_list a;

    for (int i = 0; i < count; i++) {
        if (!strcmp(seen[i], key)) {
            return;
        }
    }
    if (count < 64) {
        snprintf(seen[count++], sizeof(seen[0]), "%s", key);
    }
    fprintf(stderr, "pvr: ");
    va_start(a, fmt);
    vfprintf(stderr, fmt, a);
    va_end(a);
    fputc('\n', stderr);
}

/* The host's library of that name, not this one */
static void *open_host(const char *variable, const char *soname)
{
    static const char *dirs[] = {
        "/usr/lib/x86_64-linux-gnu", "/lib/x86_64-linux-gnu", "/usr/lib64",
        "/lib64", "/usr/lib", "/lib",
    };
    const char *given = getenv(variable);
    Dl_info self;
    struct stat own, other;
    char path[PATH_MAX];
    void *h;

    if (given) {
        h = dlopen(given, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);
        if (!h) {
            pvr_log("cannot open %s=%s: %s", variable, given, dlerror());
            exit(1);
        }
        return h;
    }
    dladdr((void *)open_host, &self);
    stat(self.dli_fname, &own);
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) {
        snprintf(path, sizeof(path), "%s/%s", dirs[i], soname);
        if (stat(path, &other) || (other.st_dev == own.st_dev &&
                                   other.st_ino == own.st_ino)) {
            continue;
        }
        h = dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);
        if (h) {
            return h;
        }
    }
    pvr_log("cannot find the host's %s; give its path in %s", soname,
            variable);
    exit(1);
}

void *pvr_host_proc(const char *name)
{
    void *f = dlsym(gles, name);

    if (!f) {
        f = dlsym(egl, name);
    }
    if (!f && host.eglGetProcAddress) {
        f = (void *)host.eglGetProcAddress(name);
    }
    return f;
}

static void load(void)
{
    const char *v = getenv("PVR_VERBOSE");

    pvr_verbose = v ? atoi(v) : 0;
    egl = open_host("PVR_HOST_EGL", "libEGL.so.1");
    gles = open_host("PVR_HOST_GLES", "libGLESv2.so.2");
    host.eglGetProcAddress = dlsym(egl, "eglGetProcAddress");
#define CALL(ret, name, params, args) \
    host.name = (ret (*) params)pvr_host_proc(#name);
#include "gl_calls.h"
#include "egl_calls.h"
#undef CALL
    host.glGenQueries = pvr_host_proc("glGenQueries");
    host.glDeleteQueries = pvr_host_proc("glDeleteQueries");
    host.glBeginQuery = pvr_host_proc("glBeginQuery");
    host.glEndQuery = pvr_host_proc("glEndQuery");
    host.glGetQueryObjectuiv = pvr_host_proc("glGetQueryObjectuiv");
    host.glMapBufferRange = pvr_host_proc("glMapBufferRange");
    host.glUnmapBuffer = pvr_host_proc("glUnmapBuffer");
    host.glEGLImageTargetTexture2DOES =
        pvr_host_proc("glEGLImageTargetTexture2DOES");
    host.glEGLImageTargetRenderbufferStorageOES =
        pvr_host_proc("glEGLImageTargetRenderbufferStorageOES");
    host.loaded = true;
}

void pvr_load(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;

    pthread_once(&once, load);
}
