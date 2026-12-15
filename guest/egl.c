/*
 * Replacement for the SGX driver's libEGL.so.
 *
 * Rendering happens in off-screen surfaces on the host. X pixmaps and back
 * buffers are System V shared memory segments that the X server hands out
 * through the DRI2 extension; the host copies to and from them directly.
 */

#include "gpu.h"

/* Xlib, without its headers */

typedef struct Display Display;
typedef unsigned long XID;

/* Public part of struct _XDisplay, see <X11/Xlib.h> */
struct Display {
    void *ext_data, *private1;
    int fd, private2, proto_major, proto_minor;
    char *vendor;
    XID private3, private4, private5;
    int private6;
    void *resource_alloc;
    int byte_order, bitmap_unit, bitmap_pad, bitmap_bit_order, nformats;
    void *pixmap_format;
    int private8, release;
    void *private9, *private10;
    int qlen;
    unsigned long last_request_read;
    unsigned long request;
};

typedef struct {
    short x, y;
    unsigned short width, height;
} XRectangle;

typedef struct {
    void *visual;
    XID visualid;
    int screen, depth, class;
    unsigned long red_mask, green_mask, blue_mask;
    int colormap_size, bits_per_rgb;
} XVisualInfo;

Display *XOpenDisplay(const char *name);
int XQueryExtension(Display *d, const char *name, int *op, int *ev, int *err);
int XGetGeometry(Display *d, XID drawable, XID *root, int *x, int *y,
                 unsigned int *w, unsigned int *h, unsigned int *border,
                 unsigned int *depth);
int XMatchVisualInfo(Display *d, int screen, int depth, int class,
                     XVisualInfo *info);
int XDefaultScreen(Display *d);
int XSync(Display *d, int discard);
void XLockDisplay(Display *d);
void XUnlockDisplay(Display *d);
void _XSend(Display *d, const char *data, long size);
int _XReply(Display *d, void *reply, int extra, int discard);
int _XRead(Display *d, char *data, long size);
void _XEatData(Display *d, unsigned long size);
XID XFixesCreateRegion(Display *d, XRectangle *rects, int n);
void XFixesDestroyRegion(Display *d, XID region);

void *dlsym(void *handle, const char *name);

/* DRI2 requests */

enum { DRI2_CREATE_DRAWABLE = 3, DRI2_GET_BUFFERS = 5,
       DRI2_COPY_REGION = 6 };
enum { DRI2_FRONT_LEFT = 0, DRI2_BACK_LEFT = 1 };

typedef struct Dri2Buffer {
    uint32_t attachment, name, pitch, cpp, flags;
} Dri2Buffer;

static int dri2_opcode(Display *d)
{
    static int opcode;
    int event, error;

    if (!opcode && !XQueryExtension(d, "DRI2", &opcode, &event, &error)) {
        opcode = 0;
    }
    return opcode;
}

/* @words is the request including room for its header */
static void dri2_send(Display *d, int request, uint32_t *words, int count)
{
    words[0] = dri2_opcode(d) | request << 8 | count << 16;
    d->request++;
    _XSend(d, (char *)words, count * 4);
}

static void dri2_create(Display *d, XID drawable)
{
    uint32_t req[2] = { 0, drawable };

    XLockDisplay(d);
    dri2_send(d, DRI2_CREATE_DRAWABLE, req, 2);
    XUnlockDisplay(d);
}

static int dri2_get_buffer(Display *d, XID drawable, uint32_t attachment,
                           Dri2Buffer *buffer, int *width, int *height)
{
    /* The server can only copy between buffers that were asked for together */
    int count = attachment == DRI2_BACK_LEFT ? 2 : 1;
    uint32_t req[5] = { 0, drawable, count, attachment, DRI2_FRONT_LEFT };
    uint32_t reply[8];
    int ok = 0;

    XLockDisplay(d);
    dri2_send(d, DRI2_GET_BUFFERS, req, 3 + count);
    if (_XReply(d, reply, 0, 0)) {
        *width = reply[2];
        *height = reply[3];
        for (uint32_t i = 0; i < reply[4]; i++) {
            Dri2Buffer b;

            _XRead(d, (char *)&b, sizeof(b));
            if (b.attachment == attachment) {
                *buffer = b;
                ok = 1;
            }
        }
    }
    XUnlockDisplay(d);
    return ok;
}

static void dri2_copy(Display *d, XID drawable, XID region, uint32_t dest,
                      uint32_t src)
{
    uint32_t req[5] = { 0, drawable, region, dest, src };
    uint32_t reply[8];

    XLockDisplay(d);
    dri2_send(d, DRI2_COPY_REGION, req, 5);
    _XReply(d, reply, 0, 0);
    XUnlockDisplay(d);
}

/* EGL */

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
    EGL_BACK_BUFFER = 0x3084, EGL_NO_TEXTURE = 0x305c, EGL_TEXTURE_RGB,
    EGL_TEXTURE_RGBA, EGL_TEXTURE_2D, EGL_OPENGL_ES_API = 0x30a0,
    EGL_DONT_CARE = -1,
};

enum { SURFACE_PBUFFER = 1, SURFACE_PIXMAP = 2, SURFACE_WINDOW = 4 };
enum { RENDER_ES1 = 1, RENDER_ES2 = 4 };

typedef struct Config {
    int id, r, g, b, a, depth, stencil, samples;
} Config;

static const Config configs[] = {
    { 1, 5, 6, 5, 0, 24, 8, 0 },
    { 2, 5, 6, 5, 0, 24, 8, 4 },
    { 3, 8, 8, 8, 8, 24, 8, 0 },
    { 4, 8, 8, 8, 8, 24, 8, 4 },
};

#define NUM_CONFIGS ((int)(sizeof(configs) / sizeof(configs[0])))

typedef struct Surface {
    int type;
    const Config *config;
    XID drawable;
    int width, height, depth;
    unsigned int host;
    int texture_format;
    /* X server's shared memory */
    Dri2Buffer buffer;
    void *map;
    XID region;
} Surface;

typedef struct Context {
    unsigned int host;
    const Config *config;
    int version;
    struct Context *next;
} Context;

static struct EglDisplay {
    Display *x;
    int initialized;
} display;

static Context *contexts;
static __thread int last_error = EGL_SUCCESS;
static __thread Context *current_context;
static __thread Surface *current_draw, *current_read;

#define P(p) ((unsigned long)(p))

static int fail(int error)
{
    last_error = error;
    return 0;
}

#define CALL(name, ...) ({ \
        GpuCall c_ = { .op = OP_##name, .arg = { __VA_ARGS__ } }; \
        gpu_call(&c_); \
        c_.status == GPU_OK ? c_.ret : 0; \
    })

EGLint eglGetError(void)
{
    int error = last_error;

    last_error = EGL_SUCCESS;
    return error;
}

void *eglGetDisplay(void *native)
{
    if (native) {
        display.x = native;
    } else if (!display.x) {
        display.x = XOpenDisplay(NULL);
    }
    return display.x ? &display : NULL;
}

EGLBoolean eglInitialize(void *dpy, EGLint *major, EGLint *minor)
{
    if (dpy != &display) {
        return fail(EGL_BAD_DISPLAY);
    }
    if (!display.initialized && !CALL(EglInit, 0)) {
        dprintf(2, "libEGL: QEMU has no OpenGL ES support\n");
        return fail(EGL_NOT_INITIALIZED);
    }
    display.initialized = 1;
    if (major) {
        *major = 1;
    }
    if (minor) {
        *minor = 4;
    }
    return EGL_TRUE;
}

EGLBoolean eglTerminate(void *dpy)
{
    return EGL_TRUE;
}

const char *eglQueryString(void *dpy, EGLint name)
{
    switch (name) {
    case EGL_VENDOR:
        return "Imagination Technologies";
    case EGL_VERSION:
        return "1.4 build 1.3.13.1607";
    case EGL_CLIENT_APIS:
        return "OpenGL_ES";
    case EGL_EXTENSIONS:
        return "EGL_NOKIA_texture_from_pixmap";
    }
    fail(EGL_BAD_PARAMETER);
    return NULL;
}

/* Configurations */

static int config_attrib(const Config *c, EGLint attrib)
{
    int size = c->r + c->g + c->b + c->a;

    switch (attrib) {
    case EGL_BUFFER_SIZE:
        return size;
    case EGL_RED_SIZE:
        return c->r;
    case EGL_GREEN_SIZE:
        return c->g;
    case EGL_BLUE_SIZE:
        return c->b;
    case EGL_ALPHA_SIZE:
        return c->a;
    case EGL_DEPTH_SIZE:
        return c->depth;
    case EGL_STENCIL_SIZE:
        return c->stencil;
    case EGL_SAMPLES:
        return c->samples;
    case EGL_SAMPLE_BUFFERS:
        return c->samples ? 1 : 0;
    case EGL_CONFIG_ID:
        return c->id;
    case EGL_CONFIG_CAVEAT:
    case EGL_TRANSPARENT_TYPE:
        return EGL_NONE;
    case EGL_MAX_PBUFFER_WIDTH:
    case EGL_MAX_PBUFFER_HEIGHT:
        return 2048;
    case EGL_MAX_PBUFFER_PIXELS:
        return 2048 * 2048;
    case EGL_NATIVE_VISUAL_ID: {
        XVisualInfo info;

        return XMatchVisualInfo(display.x, XDefaultScreen(display.x), size,
                                4 /* TrueColor */, &info) ? info.visualid : 0;
    }
    case EGL_NATIVE_VISUAL_TYPE:
        return 4;
    case EGL_SURFACE_TYPE:
        return SURFACE_PBUFFER | SURFACE_PIXMAP | SURFACE_WINDOW;
    case EGL_RENDERABLE_TYPE:
    case EGL_CONFORMANT:
        return RENDER_ES1 | RENDER_ES2;
    case EGL_BIND_TO_TEXTURE_RGB:
        return EGL_TRUE;
    case EGL_BIND_TO_TEXTURE_RGBA:
        return c->a ? EGL_TRUE : EGL_FALSE;
    case EGL_MAX_SWAP_INTERVAL:
        return 1;
    case EGL_COLOR_BUFFER_TYPE:
        return EGL_RGB_BUFFER;
    case EGL_LEVEL:
    case EGL_MIN_SWAP_INTERVAL:
    case EGL_NATIVE_RENDERABLE:
    case EGL_LUMINANCE_SIZE:
    case EGL_ALPHA_MASK_SIZE:
    case EGL_TRANSPARENT_RED_VALUE:
    case EGL_TRANSPARENT_GREEN_VALUE:
    case EGL_TRANSPARENT_BLUE_VALUE:
        return 0;
    }
    return -1;
}

static int config_matches(const Config *c, const EGLint *attribs)
{
    int surface_type = SURFACE_WINDOW;

    for (; attribs && attribs[0] != EGL_NONE; attribs += 2) {
        int want = attribs[1];
        int have = config_attrib(c, attribs[0]);

        if (attribs[0] == EGL_SURFACE_TYPE) {
            surface_type = want == EGL_DONT_CARE ? 0 : want;
            continue;
        }
        if (want == EGL_DONT_CARE) {
            continue;
        }
        switch (attribs[0]) {
        case EGL_RENDERABLE_TYPE:
        case EGL_CONFORMANT:
            if ((have & want) != want) {
                return 0;
            }
            break;
        case EGL_CONFIG_ID:
        case EGL_CONFIG_CAVEAT:
        case EGL_LEVEL:
        case EGL_NATIVE_RENDERABLE:
        case EGL_NATIVE_VISUAL_TYPE:
        case EGL_TRANSPARENT_TYPE:
        case EGL_COLOR_BUFFER_TYPE:
        case EGL_BIND_TO_TEXTURE_RGB:
        case EGL_BIND_TO_TEXTURE_RGBA:
            if (have != want) {
                return 0;
            }
            break;
        default:
            if (have < want) {
                return 0;
            }
        }
    }
    return (config_attrib(c, EGL_SURFACE_TYPE) & surface_type) ==
           (surface_type & 7);
}

EGLBoolean eglGetConfigs(void *dpy, const Config **out, EGLint size,
                         EGLint *count)
{
    if (!count) {
        return fail(EGL_BAD_PARAMETER);
    }
    if (!out) {
        *count = NUM_CONFIGS;
        return EGL_TRUE;
    }
    for (*count = 0; *count < size && *count < NUM_CONFIGS; ++*count) {
        out[*count] = &configs[*count];
    }
    return EGL_TRUE;
}

EGLBoolean eglChooseConfig(void *dpy, const EGLint *attribs,
                           const Config **out, EGLint size, EGLint *count)
{
    const Config *match[NUM_CONFIGS];
    int wanted = 0, n = 0;

    if (!count) {
        return fail(EGL_BAD_PARAMETER);
    }
    for (const EGLint *a = attribs; a && a[0] != EGL_NONE; a += 2) {
        wanted |= a[0] >= EGL_ALPHA_SIZE && a[0] <= EGL_RED_SIZE && a[1] > 0;
    }
    /*
     * The table is sorted by increasing buffer size and then samples, which
     * is the order the specification asks for unless a colour size was given:
     * then deeper colours come first.
     */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < NUM_CONFIGS; i++) {
            int deep = configs[i].r == 8;

            if (deep == (wanted ? !pass : pass) &&
                config_matches(&configs[i], attribs)) {
                match[n++] = &configs[i];
            }
        }
    }
    *count = !out || n < size ? n : size;
    for (int i = 0; out && i < *count; i++) {
        out[i] = match[i];
    }
    return EGL_TRUE;
}

EGLBoolean eglGetConfigAttrib(void *dpy, const Config *config, EGLint attrib,
                              EGLint *value)
{
    int v = config_attrib(config, attrib);

    if (v == -1) {
        return fail(EGL_BAD_ATTRIBUTE);
    }
    *value = v;
    return EGL_TRUE;
}

/* Surfaces */

static void surface_unmap(Surface *s)
{
    if (s->map) {
        shmdt(s->map);
        s->map = NULL;
    }
}

/* Map the X server's buffer for a drawable; its identity may change */
static int surface_map(Surface *s, uint32_t attachment, int *width,
                       int *height)
{
    uint32_t old = s->buffer.name;
    void *p;

    if (!dri2_get_buffer(display.x, s->drawable, attachment, &s->buffer,
                         width, height)) {
        return 0;
    }
    if (s->map && s->buffer.name == old) {
        return 1;
    }
    surface_unmap(s);
    p = shmat(s->buffer.name, NULL, 0);
    if (p == (void *)-1) {
        return 0;
    }
    if (attachment == DRI2_BACK_LEFT) {
        gpu_prefault(p, s->buffer.pitch * *height);
    }
    s->map = p;
    return 1;
}

/*
 * Copy what was rendered to a pixmap into the X server's buffer. Must be
 * current for drawing; does nothing for other kinds of surface.
 */
static void pixmap_flush(Surface *s)
{
    int width, height;

    if (!s || s->type != SURFACE_PIXMAP || !s->host) {
        return;
    }
    if (!s->map) {
        if (!surface_map(s, DRI2_FRONT_LEFT, &width, &height)) {
            return;
        }
    }
    gpu_prefault(s->map, s->buffer.pitch * s->height);
    CALL(EglReadSurface, s->host, P(s->map), s->buffer.pitch, s->buffer.cpp);
}

static void flush_current(void)
{
    pixmap_flush(current_draw);
}

static Surface *surface_new(int type, const Config *config, int width,
                            int height)
{
    Surface *s = calloc(1, sizeof(*s));

    if (!s) {
        last_error = EGL_BAD_ALLOC;
        return NULL;
    }
    s->type = type;
    s->config = config;
    s->width = width;
    s->height = height;
    s->texture_format = EGL_NO_TEXTURE;
    /* A pixmap only needs rendering resources if it is rendered to */
    if (type != SURFACE_PIXMAP) {
        s->host = CALL(EglCreateSurface, width, height);
        if (!s->host) {
            free(s);
            last_error = EGL_BAD_ALLOC;
            return NULL;
        }
    }
    return s;
}

static Surface *drawable_surface(int type, const Config *config, XID drawable)
{
    unsigned int width, height, border, depth;
    int x, y;
    XID root;
    Surface *s;

    if (!XGetGeometry(display.x, drawable, &root, &x, &y, &width, &height,
                      &border, &depth)) {
        last_error = type == SURFACE_PIXMAP ? EGL_BAD_NATIVE_PIXMAP :
                     EGL_BAD_NATIVE_WINDOW;
        return NULL;
    }
    if ((depth == 16) != (config_attrib(config, EGL_BUFFER_SIZE) == 16)) {
        last_error = EGL_BAD_MATCH;
        return NULL;
    }
    s = surface_new(type, config, width, height);
    if (s) {
        s->drawable = drawable;
        s->depth = depth;
        dri2_create(display.x, drawable);
    }
    return s;
}

void *eglCreateWindowSurface(void *dpy, const Config *config, XID window,
                             const EGLint *attribs)
{
    return drawable_surface(SURFACE_WINDOW, config, window);
}

void *eglCreatePixmapSurface(void *dpy, const Config *config, XID pixmap,
                             const EGLint *attribs)
{
    Surface *s = drawable_surface(SURFACE_PIXMAP, config, pixmap);

    for (; s && attribs && attribs[0] != EGL_NONE; attribs += 2) {
        if (attribs[0] == EGL_TEXTURE_FORMAT) {
            s->texture_format = attribs[1];
        }
    }
    return s;
}

void *eglCreatePbufferSurface(void *dpy, const Config *config,
                              const EGLint *attribs)
{
    int width = 0, height = 0;

    for (; attribs && attribs[0] != EGL_NONE; attribs += 2) {
        if (attribs[0] == EGL_WIDTH) {
            width = attribs[1];
        } else if (attribs[0] == EGL_HEIGHT) {
            height = attribs[1];
        }
    }
    return surface_new(SURFACE_PBUFFER, config, width, height);
}

void *eglCreatePbufferFromClientBuffer(void *dpy, EGLenum type, void *buffer,
                                       const Config *config,
                                       const EGLint *attribs)
{
    last_error = EGL_BAD_PARAMETER;
    return NULL;
}

EGLBoolean eglDestroySurface(void *dpy, Surface *s)
{
    if (!s) {
        return fail(EGL_BAD_SURFACE);
    }
    surface_unmap(s);
    if (s->region) {
        XFixesDestroyRegion(display.x, s->region);
    }
    /*
     * The server drops its DRI2 state along with the drawable. Asking for
     * that here would raise an X error if the drawable is already gone.
     */
    if (s->host) {
        CALL(EglDestroySurface, s->host);
    }
    if (current_draw == s) {
        current_draw = NULL;
    }
    if (current_read == s) {
        current_read = NULL;
    }
    free(s);
    return EGL_TRUE;
}

EGLBoolean eglQuerySurface(void *dpy, Surface *s, EGLint attrib, EGLint *value)
{
    if (!s) {
        return fail(EGL_BAD_SURFACE);
    }
    switch (attrib) {
    case EGL_WIDTH:
        *value = s->width;
        break;
    case EGL_HEIGHT:
        *value = s->height;
        break;
    case EGL_CONFIG_ID:
        *value = s->config->id;
        break;
    case EGL_TEXTURE_FORMAT:
        *value = s->texture_format;
        break;
    case EGL_TEXTURE_TARGET:
        *value = s->texture_format == EGL_NO_TEXTURE ? EGL_NO_TEXTURE :
                 EGL_TEXTURE_2D;
        break;
    case EGL_RENDER_BUFFER:
        *value = EGL_BACK_BUFFER;
        break;
    case EGL_LARGEST_PBUFFER:
        *value = EGL_FALSE;
        break;
    default:
        return fail(EGL_BAD_ATTRIBUTE);
    }
    return EGL_TRUE;
}

EGLBoolean eglSurfaceAttrib(void *dpy, Surface *s, EGLint attrib, EGLint value)
{
    return EGL_TRUE;
}

EGLBoolean eglSwapInterval(void *dpy, EGLint interval)
{
    return EGL_TRUE;
}

EGLBoolean eglSwapBuffers(void *dpy, Surface *s)
{
    int width, height;

    if (!s) {
        return fail(EGL_BAD_SURFACE);
    }
    if (s->type != SURFACE_WINDOW) {
        return EGL_TRUE;
    }
    if (!surface_map(s, DRI2_BACK_LEFT, &width, &height)) {
        return fail(EGL_BAD_NATIVE_WINDOW);
    }
    if (width != s->width || height != s->height) {
        /* Resized: this frame is lost, the next one will fit */
        s->width = width;
        s->height = height;
        CALL(EglDestroySurface, s->host);
        s->host = CALL(EglCreateSurface, width, height);
        if (s->region) {
            XFixesDestroyRegion(display.x, s->region);
            s->region = 0;
        }
        CALL(EglMakeCurrent, gpu_context,
             current_draw ? current_draw->host : 0,
             current_read ? current_read->host : 0);
        return EGL_TRUE;
    }
    CALL(EglReadSurface, s->host, P(s->map), s->buffer.pitch, s->buffer.cpp);
    if (!s->region) {
        XRectangle rect = { 0, 0, width, height };

        s->region = XFixesCreateRegion(display.x, &rect, 1);
    }
    dri2_copy(display.x, s->drawable, s->region, DRI2_FRONT_LEFT,
              DRI2_BACK_LEFT);
    return EGL_TRUE;
}

EGLBoolean eglCopyBuffers(void *dpy, Surface *s, XID pixmap)
{
    Surface *target;
    int width, height, ok = 0;

    if (!s || s != current_draw) {
        return fail(EGL_BAD_SURFACE);
    }
    target = drawable_surface(SURFACE_PIXMAP, s->config, pixmap);
    if (!target) {
        return EGL_FALSE;
    }
    if (target->width != s->width || target->height != s->height) {
        last_error = EGL_BAD_MATCH;
    } else if (!surface_map(target, DRI2_FRONT_LEFT, &width, &height)) {
        last_error = EGL_BAD_NATIVE_PIXMAP;
    } else {
        gpu_prefault(target->map, target->buffer.pitch * height);
        CALL(EglReadSurface, s->host, P(target->map), target->buffer.pitch,
             target->buffer.cpp);
        ok = 1;
    }
    eglDestroySurface(dpy, target);
    return ok;
}

EGLBoolean eglBindTexImage(void *dpy, Surface *s, EGLint buffer)
{
    int width, height;

    if (!s || s->type != SURFACE_PIXMAP) {
        return fail(EGL_BAD_SURFACE);
    }
    if (!s->map && !surface_map(s, DRI2_FRONT_LEFT, &width, &height)) {
        return fail(EGL_BAD_NATIVE_PIXMAP);
    }
    if (s == current_draw) {
        pixmap_flush(s);
    }
    CALL(EglBindTexImage, P(s->map), s->width, s->height, s->buffer.pitch,
         s->depth, s->texture_format == EGL_TEXTURE_RGBA);
    return EGL_TRUE;
}

EGLBoolean eglReleaseTexImage(void *dpy, Surface *s, EGLint buffer)
{
    return EGL_TRUE;
}

/* Contexts */

void *eglCreateContext(void *dpy, const Config *config, Context *share,
                       const EGLint *attribs)
{
    Context *c;
    int version = 1;

    for (; attribs && attribs[0] != EGL_NONE; attribs += 2) {
        if (attribs[0] == EGL_CONTEXT_CLIENT_VERSION) {
            version = attribs[1];
        }
    }
    c = calloc(1, sizeof(*c));
    if (!c) {
        last_error = EGL_BAD_ALLOC;
        return NULL;
    }
    c->config = config;
    c->version = version;
    c->host = CALL(EglCreateContext, version, share ? share->host : 0);
    if (!c->host) {
        free(c);
        last_error = EGL_BAD_ALLOC;
        return NULL;
    }
    c->next = contexts;
    contexts = c;
    return c;
}

EGLBoolean eglDestroyContext(void *dpy, Context *c)
{
    for (Context **p = &contexts; *p; p = &(*p)->next) {
        if (*p == c) {
            *p = c->next;
            CALL(EglDestroyContext, c->host);
            if (current_context == c) {
                current_context = NULL;
                gpu_context = 0;
            }
            free(c);
            return EGL_TRUE;
        }
    }
    return fail(EGL_BAD_CONTEXT);
}

/* Pixmaps that only serve as textures do without a surface on the host */
static int surface_realize(Surface *s)
{
    if (s && !s->host) {
        s->host = CALL(EglCreateSurface, s->width, s->height);
    }
    return !s || s->host;
}

EGLBoolean eglMakeCurrent(void *dpy, Surface *draw, Surface *read, Context *c)
{
    if (c == current_context && draw == current_draw && read == current_read) {
        return EGL_TRUE;
    }
    if (draw != current_draw) {
        flush_current();
    }
    if (c && (!surface_realize(draw) || !surface_realize(read))) {
        return fail(EGL_BAD_ALLOC);
    }
    gpu_finish_hook = flush_current;
    if (c && !CALL(EglMakeCurrent, c->host, draw ? draw->host : 0,
                   read ? read->host : 0)) {
        return fail(EGL_BAD_ALLOC);
    }
    current_context = c;
    current_draw = draw;
    current_read = read;
    gpu_context = c ? c->host : 0;
    return EGL_TRUE;
}

EGLBoolean eglQueryContext(void *dpy, Context *c, EGLint attrib, EGLint *value)
{
    switch (attrib) {
    case EGL_CONFIG_ID:
        *value = c->config->id;
        break;
    case EGL_CONTEXT_CLIENT_TYPE:
        *value = EGL_OPENGL_ES_API;
        break;
    case EGL_CONTEXT_CLIENT_VERSION:
        *value = c->version;
        break;
    case EGL_RENDER_BUFFER:
        *value = EGL_BACK_BUFFER;
        break;
    default:
        return fail(EGL_BAD_ATTRIBUTE);
    }
    return EGL_TRUE;
}

void *eglGetCurrentContext(void)
{
    return current_context;
}

void *eglGetCurrentSurface(EGLint which)
{
    return which == EGL_READ ? current_read : current_draw;
}

void *eglGetCurrentDisplay(void)
{
    return current_context ? &display : NULL;
}

/* Everything else */

EGLBoolean eglBindAPI(EGLenum api)
{
    return api == EGL_OPENGL_ES_API ? EGL_TRUE : fail(EGL_BAD_PARAMETER);
}

EGLenum eglQueryAPI(void)
{
    return EGL_OPENGL_ES_API;
}

EGLBoolean eglReleaseThread(void)
{
    return eglMakeCurrent(&display, NULL, NULL, NULL);
}

/* The host finishes each call before it returns */
EGLBoolean eglWaitClient(void)
{
    flush_current();
    return EGL_TRUE;
}

EGLBoolean eglWaitGL(void)
{
    return eglWaitClient();
}

EGLBoolean eglWaitNative(EGLint engine)
{
    if (display.x) {
        XSync(display.x, 0);
    }
    return EGL_TRUE;
}

void *eglGetProcAddress(const char *name)
{
    return dlsym(NULL, name);
}

/* Free host resources when the process exits normally */
__attribute__((destructor)) static void cleanup(void)
{
    for (Context *c = contexts; c; c = c->next) {
        CALL(EglDestroyContext, c->host);
    }
    contexts = NULL;
}
