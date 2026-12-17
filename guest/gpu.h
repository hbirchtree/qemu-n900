/*
 * Calls from guest user space to the GPU model in QEMU (hw/arm/n900_gles.c)
 *
 * Writing the address of a GpuCall to a register of coprocessor 7 runs the
 * call before the next instruction. The host reads and writes the memory of
 * the calling process directly, through its current page tables.
 */

#ifndef N900_GUEST_GPU_H
#define N900_GUEST_GPU_H

#include "libc.h"
#include "gpu_ops.h"

enum { GPU_OK = 1, GPU_FAULT = 2 };

typedef struct GpuCall {
    unsigned int op;
    /* From the host; before that, the number of addresses without memory */
    unsigned int status;
    /* Result, or address that was not mapped; before that, their list */
    unsigned int ret;
    unsigned int ctx;           /* host context, zero for none */
    unsigned int arg[12];
} GpuCall;

typedef struct GpuThread {
    unsigned int context;       /* on the host */
    int version;                /* of OpenGL ES */
    /* For libEGL */
    int error;
    struct Context *egl_context;
    struct Surface *draw, *read;
} GpuThread;

#ifdef ANDROID
/* Its linker has no thread-local variables */
GpuThread *gpu_get_thread(void);
#define gpu_thread (*gpu_get_thread())
#else
extern __thread GpuThread gpu_thread;
#endif

void gpu_call(GpuCall *call);

/* Called by glFinish, set by libEGL */
extern void (*gpu_finish_hook)(void);

/* Protects lists that the threads of a process share */
void gpu_lock(void);
void gpu_unlock(void);

int gpu_getpid(void);
int gpu_process_exists(int pid);

/* Make sure that the host can write to a buffer */
static inline void gpu_prefault(void *p, size_t len)
{
    volatile char *c = p;

    if (c && len) {
        for (size_t i = 0; i < len; i += 4096) {
            c[i] = c[i];
        }
        c[len - 1] = c[len - 1];
    }
}

static inline unsigned int gpu_float(float f)
{
    union {
        float f;
        unsigned int i;
    } u = { f };

    return u.i;
}

#endif
