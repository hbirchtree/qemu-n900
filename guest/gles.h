/*
 * Shared by the replacements for libGLES_CM.so (GLES=1) and libGLESv2.so
 * (GLES=2), which Android has in one library (GLES not defined)
 */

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

/* Textures with the contents of an EGLImage, see egl_android.c */
void image_texture_bound(unsigned int target, unsigned int texture);
void image_textures_deleted(int n, const unsigned int *textures);
#ifdef ANDROID
#define GL_EGL_IMAGE " GL_OES_EGL_image"
#else
#define GL_EGL_IMAGE ""
#endif

const unsigned char *gles1_get_string(unsigned int name);
const unsigned char *gles2_get_string(unsigned int name);

#endif
