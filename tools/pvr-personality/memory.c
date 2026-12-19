/*
 * GPU memory as Nokia's driver has it: each program gets the addresses from
 * 0x00400000 to 0x04fff000 for its buffers, textures and render buffers, and
 * calls fail with GL_OUT_OF_MEMORY when that is full. Deleted textures are
 * freed only when the next texture is given memory.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "state.h"
#include <pthread.h>
#include <stdlib.h>

#define LIMIT (0x04fff000L - 0x00400000L)
#define EGL_BYTES 264520         /* what eglInitialize takes there */

Memory pvr_memory;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void init(void)
{
    if (!pvr_memory.limit) {
        const char *mb = getenv("PVR_MEMORY_MB");

        pvr_memory.limit = mb ? atol(mb) << 20 : LIMIT;
        pvr_memory.used = EGL_BYTES;
    }
}

bool pvr_alloc(long bytes, const char *what)
{
    bool ok;

    pthread_mutex_lock(&lock);
    init();
    ok = pvr_memory.used + bytes <= pvr_memory.limit;
    if (ok) {
        pvr_memory.used += bytes;
        if (pvr_memory.used > pvr_memory.peak) {
            pvr_memory.peak = pvr_memory.used;
        }
    } else {
        pvr_stats.out_of_memory++;
    }
    pthread_mutex_unlock(&lock);
    if (!ok) {
        pvr_log("out of GPU memory: %ld bytes for %s, with %.1f of %.1f MB "
                "in use", bytes, what, pvr_memory.used / 1048576.0,
                pvr_memory.limit / 1048576.0);
    } else if (pvr_verbose > 2) {
        pvr_log("%ld bytes for %s, %.1f MB in use", bytes, what,
                pvr_memory.used / 1048576.0);
    }
    return ok;
}

void pvr_free(long bytes)
{
    pthread_mutex_lock(&lock);
    pvr_memory.used -= bytes;
    pthread_mutex_unlock(&lock);
}

void pvr_free_later(long bytes)
{
    pthread_mutex_lock(&lock);
    pvr_memory.pending_free += bytes;
    pthread_mutex_unlock(&lock);
}

void pvr_textures_allocating(void)
{
    pthread_mutex_lock(&lock);
    pvr_memory.used -= pvr_memory.pending_free;
    pvr_memory.pending_free = 0;
    pthread_mutex_unlock(&lock);
}
