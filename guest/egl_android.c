/*
 * Window system of Android 2.3 for egl.c.
 *
 * A window hands out its buffers one after the other. They are ordinary
 * memory, as Android's gralloc.default.so makes them, which the host accesses
 * directly.
 *
 * Android's compositor makes textures of these buffers as EGLImages. Here they
 * are copies, so the host loads the buffer again whenever such a texture is
 * bound.
 */

#include "egl.h"

/* From Android's <hardware/gralloc.h> and <ui/egl/android_natives.h> */

typedef struct NativeBase {
    int magic, version;
    void *reserved[4];
    void (*inc_ref)(struct NativeBase *base);
    void (*dec_ref)(struct NativeBase *base);
} NativeBase;

typedef struct Buffer {
    NativeBase common;
    int width, height, stride;  /* in pixels */
    int format, usage;
    void *reserved[2];
    const void *handle;
} Buffer;

typedef struct Window {
    NativeBase common;
    unsigned int flags;
    int min_swap_interval, max_swap_interval;
    float xdpi, ydpi;
    long oem[4];
    int (*set_swap_interval)(struct Window *w, int interval);
    int (*dequeue_buffer)(struct Window *w, Buffer **buffer);
    int (*lock_buffer)(struct Window *w, Buffer *buffer);
    int (*queue_buffer)(struct Window *w, Buffer *buffer);
    int (*query)(struct Window *w, int what, int *value);
    int (*perform)(struct Window *w, int operation, ...);
} Window;

enum { WINDOW_MAGIC = '_' << 24 | 'w' << 16 | 'n' << 8 | 'd' };
enum { BUFFER_MAGIC = '_' << 24 | 'b' << 16 | 'f' << 8 | 'r' };
enum { QUERY_WIDTH, QUERY_HEIGHT, QUERY_FORMAT };
enum { PERFORM_SET_USAGE };
enum { FORMAT_RGBA_8888 = 1, FORMAT_RGBX_8888 = 2, FORMAT_RGB_565 = 4,
       FORMAT_BGRA_8888 = 5, FORMAT_RGBA_5551 = 6, FORMAT_RGBA_4444 = 7 };
enum { USAGE_SW_READ_OFTEN = 0x03, USAGE_SW_WRITE_OFTEN = 0x30 };

typedef struct Gralloc {
    long module[32];
    int (*register_buffer)(const struct Gralloc *g, const void *handle);
    int (*unregister_buffer)(const struct Gralloc *g, const void *handle);
    int (*lock)(const struct Gralloc *g, const void *handle, int usage, int x,
                int y, int width, int height, void **address);
    int (*unlock)(const struct Gralloc *g, const void *handle);
} Gralloc;

int hw_get_module(const char *id, const Gralloc **module);
int __android_log_print(int priority, const char *tag, const char *fmt, ...);
void *dlopen(const char *path, int flags);
void *dlsym(void *handle, const char *name);

typedef struct WindowSurface {
    Surface s;
    Window *window;
    Buffer *buffer;             /* for the next frame */
} WindowSurface;

const char native_extensions[] =
    "EGL_KHR_image EGL_KHR_image_base EGL_ANDROID_image_native_buffer";
const char native_version[] = "1.4 build 1.5.15.2766";
const int native_surface_types = SURFACE_PBUFFER | SURFACE_WINDOW;

static const Gralloc *gralloc;

void native_log(const char *message)
{
    __android_log_print(6 /* error */, "libGLES_n900", "%s", message);
}

int native_open(void *display)
{
    return !display && (gralloc || !hw_get_module("gralloc", &gralloc));
}

/* Windows get buffers of this format */
int native_visual_id(const Config *config)
{
    return config->a ? FORMAT_RGBA_8888 : FORMAT_RGB_565;
}

int native_visual_type(void)
{
    return 0;
}

void *eglCreateWindowSurface(void *dpy, const Config *config, Window *window,
                             const EGLint *attribs)
{
    WindowSurface *s;
    int width, height;

    if (!window || window->common.magic != WINDOW_MAGIC ||
        window->query(window, QUERY_WIDTH, &width) ||
        window->query(window, QUERY_HEIGHT, &height)) {
        egl_fail(EGL_BAD_NATIVE_WINDOW);
        return NULL;
    }
    s = surface_new(sizeof(*s), SURFACE_WINDOW, config, width, height);
    if (s) {
        window->common.inc_ref(&window->common);
        window->perform(window, PERFORM_SET_USAGE,
                        USAGE_SW_READ_OFTEN | USAGE_SW_WRITE_OFTEN);
        s->window = window;
    }
    return s;
}

void *eglCreatePixmapSurface(void *dpy, const Config *config, void *pixmap,
                             const EGLint *attribs)
{
    egl_fail(EGL_BAD_MATCH);
    return NULL;
}

void native_flush(Surface *s)
{
}

/* Take the window's next buffer, which tells the window's present size */
static int take_buffer(WindowSurface *s)
{
    Window *w = s->window;
    Buffer *b;

    if (w->dequeue_buffer(w, &b)) {
        return 0;
    }
    b->common.inc_ref(&b->common);
    w->lock_buffer(w, b);
    s->buffer = b;
    if (s->s.width != b->width || s->s.height != b->height) {
        surface_resize(&s->s, b->width, b->height);
    }
    return 1;
}

static void fill_buffer(const WindowSurface *s)
{
    const Buffer *b = s->buffer;
    int cpp = b->format == FORMAT_RGB_565 ? 2 : 4;
    void *address;

    if (b->format != FORMAT_RGB_565 && b->format != FORMAT_RGBA_8888 &&
        b->format != FORMAT_RGBX_8888) {
        native_log("unknown format of a window's buffer");
        return;
    }
    if (gralloc->lock(gralloc, b->handle, USAGE_SW_WRITE_OFTEN, 0, 0,
                      b->width, b->height, &address)) {
        return;
    }
    gpu_prefault(address, b->stride * b->height * cpp);
    CALL(EglReadSurface, s->s.host, P(address), b->stride * cpp, cpp,
         cpp == 4, !s->s.config->a);
    gralloc->unlock(gralloc, b->handle);
}

static void show_buffer(WindowSurface *s)
{
    Buffer *b = s->buffer;

    s->buffer = NULL;
    s->window->queue_buffer(s->window, b);
    b->common.dec_ref(&b->common);
}

void native_make_current(Surface *surface)
{
    WindowSurface *s = (WindowSurface *)surface;

    if (surface->type == SURFACE_WINDOW && !s->buffer) {
        take_buffer(s);
    }
}

void native_destroy(Surface *surface)
{
    WindowSurface *s = (WindowSurface *)surface;

    if (surface->type == SURFACE_WINDOW) {
        /* The only way to give it back, for the window's next surface */
        if (s->buffer) {
            fill_buffer(s);
            show_buffer(s);
        }
        s->window->common.dec_ref(&s->window->common);
    }
}

EGLBoolean eglSwapBuffers(void *dpy, WindowSurface *s)
{
    if (!s) {
        return egl_fail(EGL_BAD_SURFACE);
    }
    if (s->s.type != SURFACE_WINDOW) {
        return EGL_TRUE;
    }
    if (s->buffer) {
        fill_buffer(s);
        show_buffer(s);
    }
    return take_buffer(s) ? EGL_TRUE : egl_fail(EGL_BAD_NATIVE_WINDOW);
}

EGLBoolean eglCopyBuffers(void *dpy, Surface *s, void *pixmap)
{
    return egl_fail(EGL_BAD_NATIVE_PIXMAP);
}

EGLBoolean eglBindTexImage(void *dpy, Surface *s, EGLint buffer)
{
    return egl_fail(EGL_BAD_SURFACE);
}

EGLBoolean eglWaitNative(EGLint engine)
{
    return EGL_TRUE;
}

void *eglGetProcAddress(const char *name)
{
    static void *self;

    if (!self) {
        self = dlopen("/system/lib/egl/libGLES_n900.so", 2 /* RTLD_NOW */);
    }
    return self ? dlsym(self, name) : NULL;
}

/* Images */

enum { EGL_NATIVE_BUFFER_ANDROID = 0x3140 };
enum { GL_TEXTURE_2D = 0x0de1, GL_TEXTURE_BINDING_2D = 0x8069 };

typedef struct Image {
    Buffer *buffer;
    unsigned int format, type;  /* for OpenGL ES */
    int cpp;
    int references;             /* the image itself and its textures */
} Image;

typedef struct ImageTexture {
    unsigned int texture;
    Image *image;
    struct ImageTexture *next;
} ImageTexture;

static ImageTexture *image_textures;

void glGetIntegerv(unsigned int pname, int *out);

static int image_format(Image *image)
{
    image->cpp = 2;
    switch (image->buffer->format) {
    case FORMAT_RGBA_8888:
    case FORMAT_RGBX_8888:
        image->cpp = 4;
        image->format = 0x1908; /* RGBA */
        image->type = 0x1401;   /* UNSIGNED_BYTE */
        return 1;
    case FORMAT_BGRA_8888:
        image->cpp = 4;
        image->format = 0x80e1; /* BGRA_EXT */
        image->type = 0x1401;
        return 1;
    case FORMAT_RGB_565:
        image->format = 0x1907; /* RGB */
        image->type = 0x8363;   /* UNSIGNED_SHORT_5_6_5 */
        return 1;
    case FORMAT_RGBA_5551:
        image->format = 0x1908;
        image->type = 0x8034;   /* UNSIGNED_SHORT_5_5_5_1 */
        return 1;
    case FORMAT_RGBA_4444:
        image->format = 0x1908;
        image->type = 0x8033;   /* UNSIGNED_SHORT_4_4_4_4 */
        return 1;
    }
    return 0;
}

static void image_release(Image *image)
{
    if (!__sync_sub_and_fetch(&image->references, 1)) {
        image->buffer->common.dec_ref(&image->buffer->common);
        free(image);
    }
}

/* Copy the buffer to the bound texture */
static void image_load(const Image *image, int define)
{
    const Buffer *b = image->buffer;
    int stride = b->stride * image->cpp;
    void *address;

    if (gralloc->lock(gralloc, b->handle, USAGE_SW_READ_OFTEN, 0, 0, b->width,
                      b->height, &address)) {
        return;
    }
    /* The host would otherwise report one missing page after the other */
    for (int i = 0; i < stride * b->height; i += 4096) {
        (void)*(volatile char *)(address + i);
    }
    CALL(EglLoadImage, P(address), b->width, b->height, stride, image->format,
         image->type, b->format == FORMAT_RGBX_8888, define);
    gralloc->unlock(gralloc, b->handle);
}

/* Remove a texture from the list; returns its image */
static Image *image_texture_remove(unsigned int texture)
{
    ImageTexture **p = &image_textures, *old;
    Image *image = NULL;

    gpu_lock();
    while (*p && (*p)->texture != texture) {
        p = &(*p)->next;
    }
    old = *p;
    if (old) {
        *p = old->next;
        image = old->image;
        free(old);
    }
    gpu_unlock();
    return image;
}

void image_texture_bound(unsigned int target, unsigned int texture)
{
    Image *image = NULL;

    if (!image_textures || target != GL_TEXTURE_2D) {
        return;
    }
    gpu_lock();
    for (ImageTexture *t = image_textures; t; t = t->next) {
        if (t->texture == texture) {
            image = t->image;
            __sync_add_and_fetch(&image->references, 1);
            break;
        }
    }
    gpu_unlock();
    if (image) {
        image_load(image, 0);
        image_release(image);
    }
}

void image_textures_deleted(int n, const unsigned int *textures)
{
    for (int i = 0; image_textures && i < n; i++) {
        Image *image = image_texture_remove(textures[i]);

        if (image) {
            image_release(image);
        }
    }
}

void *eglCreateImageKHR(void *dpy, void *context, EGLenum target,
                        Buffer *buffer, const EGLint *attribs)
{
    Image *image;

    if (target != EGL_NATIVE_BUFFER_ANDROID || !buffer ||
        buffer->common.magic != BUFFER_MAGIC) {
        egl_fail(EGL_BAD_PARAMETER);
        return NULL;
    }
    image = calloc(1, sizeof(*image));
    if (!image) {
        egl_fail(EGL_BAD_ALLOC);
        return NULL;
    }
    image->buffer = buffer;
    image->references = 1;
    if (!image_format(image)) {
        free(image);
        egl_fail(EGL_BAD_PARAMETER);
        return NULL;
    }
    buffer->common.inc_ref(&buffer->common);
    return image;
}

/* Textures keep the buffer */
EGLBoolean eglDestroyImageKHR(void *dpy, Image *image)
{
    if (!image) {
        return egl_fail(EGL_BAD_PARAMETER);
    }
    image_release(image);
    return EGL_TRUE;
}

void glEGLImageTargetTexture2DOES(unsigned int target, Image *image)
{
    ImageTexture *t;
    Image *old;
    int texture = 0;

    if (target != GL_TEXTURE_2D || !image) {
        return;
    }
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    old = image_texture_remove(texture);
    t = calloc(1, sizeof(*t));
    if (t) {
        __sync_add_and_fetch(&image->references, 1);
        t->texture = texture;
        t->image = image;
        gpu_lock();
        t->next = image_textures;
        image_textures = t;
        gpu_unlock();
        image_load(image, 1);
    }
    if (old) {
        image_release(old);
    }
}
