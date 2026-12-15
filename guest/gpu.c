/*
 * Core of the GPU forwarding, shared by the EGL and GLES libraries. Takes
 * the place of the SGX driver's libIMGegl.so, which they also have in common.
 */

#include "gpu.h"

__thread unsigned int gpu_context;
void (*gpu_finish_hook)(void);

void gpu_call(GpuCall *call)
{
    call->ctx = gpu_context;
    for (;;) {
        call->status = 0;
        asm volatile("mcr p7, 0, %0, c0, c0, 0" : : "r"(call) : "memory");
        if (call->status != GPU_FAULT) {
            return;
        }
        /* The host needs a page that is not mapped yet: have Linux load it */
        (void)*(volatile char *)(unsigned long)call->ret;
    }
}
