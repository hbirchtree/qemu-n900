/* Shared by the replacements for libGLES_CM.so (GLES=1) and libGLESv2.so */

#ifndef N900_GUEST_GLES_H
#define N900_GUEST_GLES_H

#include "gpu.h"

/* As reported by the real driver, so that software takes the same paths */
#define GL_VENDOR_STRING    "Imagination Technologies"
#define GL_RENDERER_STRING  "PowerVR SGX 530"

#define GL_ETC1_RGB8_OES    0x8d64

#define CALL(name, ...) \
    GpuCall c = { .op = OP_##name, .arg = { __VA_ARGS__ } }; \
    gpu_call(&c)

#define P(p) ((unsigned long)(p))

#endif
