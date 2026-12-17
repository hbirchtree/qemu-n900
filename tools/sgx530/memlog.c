/*
 * LD_PRELOAD for programs that use an SGX driver: logs the GPU memory that the
 * driver allocates and frees, 256 KB or more, with the running total, to $MEMLOG
 * (/tmp/mem.log by default). Build with the Maemo toolchain:
 *   gcc -O2 -std=gnu99 -shared -fPIC -o memlog.so memlog.c -ldl
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>

static FILE *out;
static long total, peak;
static struct { void *info; unsigned size; } live[4096];

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec * 1e3 + t.tv_usec / 1e3;
}

static void say(const char *f, ...)
{
    va_list a;
    if (!out) {
        out = fopen(getenv("MEMLOG") ? getenv("MEMLOG") : "/tmp/mem.log", "w");
        setvbuf(out, NULL, _IOLBF, 0);
    }
    fprintf(out, "%.1f ", now());
    va_start(a, f);
    vfprintf(out, f, a);
    va_end(a);
}

int PVRSRVAllocDeviceMem(void *d, void *heap, unsigned attr, unsigned size,
                         unsigned align, void **info)
{
    static int (*real)(void *, void *, unsigned, unsigned, unsigned, void **);
    int e;

    if (!real)
        real = dlsym(RTLD_NEXT, "PVRSRVAllocDeviceMem");
    e = real(d, heap, attr, size, align, info);
    if (!e) {
        for (int i = 0; i < 4096; i++)
            if (!live[i].info) {
                live[i].info = *info;
                live[i].size = size;
                break;
            }
        total += size;
        peak = total > peak ? total : peak;
    }
    if (e || size >= 256 * 1024)
        say("alloc %u -> %d, total %ld peak %ld\n", size, e, total, peak);
    return e;
}

int PVRSRVFreeDeviceMem(void *d, void *info)
{
    static int (*real)(void *, void *);
    unsigned size = 0;

    if (!real)
        real = dlsym(RTLD_NEXT, "PVRSRVFreeDeviceMem");
    for (int i = 0; i < 4096; i++)
        if (live[i].info == info) {
            size = live[i].size;
            live[i].info = NULL;
            break;
        }
    total -= size;
    if (size >= 256 * 1024)
        say("free %u, total %ld\n", size, total);
    return real(d, info);
}

void say_mark(const char *what)
{
    say("mark %s, total %ld peak %ld\n", what, total, peak);
}
