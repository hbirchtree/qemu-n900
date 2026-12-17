/*
 * Shared by the parts of the replacement for the SGX driver's EGL library:
 * egl.c has what does not depend on the window system, egl_x11.c is for
 * Maemo and egl_android.c for Android.
 */

#ifndef N900_GUEST_EGL_H
#define N900_GUEST_EGL_H

#include "gpu.h"

typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;

enum {
    EGL_FALSE, EGL_TRUE,
    EGL_SUCCESS = 0x3000, EGL_NOT_INITIALIZED, EGL_BAD_ACCESS, EGL_BAD_ALLOC,
    EGL_BAD_ATTRIBUTE, EGL_BAD_CONFIG, EGL_BAD_CONTEXT,
    EGL_BAD_CURRENT_SURFACE, EGL_BAD_DISPLAY, EGL_BAD_MATCH,
    EGL_BAD_NATIVE_PIXMAP, EGL_BAD_NATIVE_WINDOW, EGL_BAD_PARAMETER,
    EGL_BAD_SURFACE,
    EGL_BUFFER_SIZE = 0x3020, EGL_ALPHA_SIZE, EGL_BLUE_SIZE, EGL_GREEN_SIZE,
    EGL_RED_SIZE, EGL_DEPTH_SIZE, EGL_STENCIL_SIZE, EGL_CONFIG_CAVEAT,
    EGL_CONFIG_ID, EGL_LEVEL, EGL_MAX_PBUFFER_HEIGHT, EGL_MAX_PBUFFER_PIXELS,
    EGL_MAX_PBUFFER_WIDTH, EGL_NATIVE_RENDERABLE, EGL_NATIVE_VISUAL_ID,
    EGL_NATIVE_VISUAL_TYPE, EGL_SAMPLES = 0x3031, EGL_SAMPLE_BUFFERS,
    EGL_SURFACE_TYPE, EGL_TRANSPARENT_TYPE, EGL_TRANSPARENT_BLUE_VALUE,
    EGL_TRANSPARENT_GREEN_VALUE, EGL_TRANSPARENT_RED_VALUE, EGL_NONE = 0x3038,
    EGL_BIND_TO_TEXTURE_RGB = 0x3039, EGL_BIND_TO_TEXTURE_RGBA,
    EGL_MIN_SWAP_INTERVAL, EGL_MAX_SWAP_INTERVAL, EGL_LUMINANCE_SIZE,
    EGL_ALPHA_MASK_SIZE, EGL_COLOR_BUFFER_TYPE, EGL_RENDERABLE_TYPE,
    EGL_CONFORMANT = 0x3042, EGL_VENDOR = 0x3053, EGL_VERSION,
    EGL_EXTENSIONS, EGL_HEIGHT, EGL_WIDTH, EGL_LARGEST_PBUFFER,
    EGL_DRAW = 0x3059, EGL_READ, EGL_TEXTURE_FORMAT = 0x3080,
    EGL_TEXTURE_TARGET, EGL_RENDER_BUFFER = 0x3086,
    EGL_CLIENT_APIS = 0x308d, EGL_RGB_BUFFER = 0x308e,
    EGL_CONTEXT_CLIENT_TYPE = 0x3097, EGL_CONTEXT_CLIENT_VERSION,
    EGL_SWAP_BEHAVIOR = 0x3093, EGL_BUFFER_PRESERVED,
    EGL_BACK_BUFFER = 0x3084, EGL_NO_TEXTURE = 0x305c, EGL_TEXTURE_RGB,
    EGL_TEXTURE_RGBA, EGL_TEXTURE_2D, EGL_OPENGL_ES_API = 0x30a0,
    EGL_DONT_CARE = -1,
};

enum { SURFACE_PBUFFER = 1, SURFACE_PIXMAP = 2, SURFACE_WINDOW = 4 };
enum { RENDER_ES1 = 1, RENDER_ES2 = 4 };

typedef struct Config {
    int id, r, g, b, a, depth, stencil, samples;
} Config;

typedef struct Surface {
    int type;
    const Config *config;
    int width, height;
    unsigned int host;
    int texture_format;
} Surface;

#define P(p) ((unsigned long)(p))

#define CALL(name, ...) ({ \
        GpuCall c_ = { .op = OP_##name, .arg = { __VA_ARGS__ } }; \
        gpu_call(&c_); \
        c_.status == GPU_OK ? c_.ret : 0; \
    })

/* Remember an error for eglGetError; returns zero */
int egl_fail(int error);

int egl_config_size(const Config *config);

/*
 * Make a surface in @size bytes, which begin with a Surface. The host's part
 * of it is made later if it is only needed for rendering.
 */
void *surface_new(size_t size, int type, const Config *config, int width,
                  int height);

EGLBoolean eglDestroySurface(void *dpy, Surface *s);

/* Give the surface another size; what was drawn is lost */
void surface_resize(Surface *s, int width, int height);

/* Provided by the window system */

extern const char native_extensions[], native_version[];
extern const int native_surface_types;

/* Returns zero if there is no such display */
int native_open(void *display);
int native_visual_id(const Config *config);
int native_visual_type(void);
/* Called when the surface is to be drawn to */
void native_make_current(Surface *s);
/* Make what was rendered visible to others, for surfaces without a swap */
void native_flush(Surface *s);
void native_destroy(Surface *s);
void native_log(const char *message);

#endif
