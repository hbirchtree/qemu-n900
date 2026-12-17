/*
 * Window system of Maemo for egl.c.
 *
 * X pixmaps and back buffers are System V shared memory segments that the X
 * server hands out through the DRI2 extension; the host copies to and from
 * them directly.
 */

#include "egl.h"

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

typedef struct XSurface {
    Surface s;
    XID drawable;
    int depth;
    /* X server's shared memory */
    Dri2Buffer buffer;
    void *map;
    XID region;
} XSurface;

const char native_extensions[] = "EGL_NOKIA_texture_from_pixmap";
const char native_version[] = "1.4 build 1.3.13.1607";
const int native_surface_types =
    SURFACE_PBUFFER | SURFACE_PIXMAP | SURFACE_WINDOW;

static Display *display;

int native_open(void *native)
{
    if (native) {
        display = native;
    } else if (!display) {
        display = XOpenDisplay(NULL);
    }
    return display != NULL;
}

int native_visual_id(const Config *config)
{
    XVisualInfo info;

    return XMatchVisualInfo(display, XDefaultScreen(display),
                            egl_config_size(config), 4 /* TrueColor */,
                            &info) ? info.visualid : 0;
}

int native_visual_type(void)
{
    return 4;
}

void native_log(const char *message)
{
    dprintf(2, "libEGL: %s\n", message);
}

static void surface_unmap(XSurface *s)
{
    if (s->map) {
        shmdt(s->map);
        s->map = NULL;
    }
}

/* Map the X server's buffer for a drawable; its identity may change */
static int surface_map(XSurface *s, uint32_t attachment, int *width,
                       int *height)
{
    uint32_t old = s->buffer.name;
    void *p;

    if (!dri2_get_buffer(display, s->drawable, attachment, &s->buffer,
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

static void read_surface(XSurface *s)
{
    CALL(EglReadSurface, s->s.host, P(s->map), s->buffer.pitch, s->buffer.cpp);
}

/*
 * Copy what was rendered to a pixmap into the X server's buffer. Must be
 * current for drawing; does nothing for other kinds of surface.
 */
void native_flush(Surface *surface)
{
    XSurface *s = (XSurface *)surface;
    int width, height;

    if (s->s.type != SURFACE_PIXMAP || !s->s.host) {
        return;
    }
    if (!s->map) {
        if (!surface_map(s, DRI2_FRONT_LEFT, &width, &height)) {
            return;
        }
    }
    gpu_prefault(s->map, s->buffer.pitch * s->s.height);
    read_surface(s);
}

static XSurface *drawable_surface(int type, const Config *config, XID drawable)
{
    unsigned int width, height, border, depth;
    int x, y;
    XID root;
    XSurface *s;

    if (!XGetGeometry(display, drawable, &root, &x, &y, &width, &height,
                      &border, &depth)) {
        egl_fail(type == SURFACE_PIXMAP ? EGL_BAD_NATIVE_PIXMAP :
                 EGL_BAD_NATIVE_WINDOW);
        return NULL;
    }
    if ((depth == 16) != (egl_config_size(config) == 16)) {
        egl_fail(EGL_BAD_MATCH);
        return NULL;
    }
    s = surface_new(sizeof(*s), type, config, width, height);
    if (s) {
        s->drawable = drawable;
        s->depth = depth;
        dri2_create(display, drawable);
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
    XSurface *s = drawable_surface(SURFACE_PIXMAP, config, pixmap);

    for (; s && attribs && attribs[0] != EGL_NONE; attribs += 2) {
        if (attribs[0] == EGL_TEXTURE_FORMAT) {
            s->s.texture_format = attribs[1];
        }
    }
    return s;
}

void native_make_current(Surface *s)
{
}

void native_destroy(Surface *surface)
{
    XSurface *s = (XSurface *)surface;

    if (surface->type == SURFACE_PBUFFER) {
        return;
    }
    surface_unmap(s);
    /*
     * The server drops its DRI2 state along with the drawable. Asking for
     * that here would raise an X error if the drawable is already gone.
     */
    if (s->region) {
        XFixesDestroyRegion(display, s->region);
    }
}

EGLBoolean eglSwapBuffers(void *dpy, XSurface *s)
{
    int width, height;

    if (!s) {
        return egl_fail(EGL_BAD_SURFACE);
    }
    if (s->s.type != SURFACE_WINDOW) {
        return EGL_TRUE;
    }
    if (!surface_map(s, DRI2_BACK_LEFT, &width, &height)) {
        return egl_fail(EGL_BAD_NATIVE_WINDOW);
    }
    if (width != s->s.width || height != s->s.height) {
        /* Resized: this frame is lost, the next one will fit */
        surface_resize(&s->s, width, height);
        if (s->region) {
            XFixesDestroyRegion(display, s->region);
            s->region = 0;
        }
        return EGL_TRUE;
    }
    read_surface(s);
    if (!s->region) {
        XRectangle rect = { 0, 0, width, height };

        s->region = XFixesCreateRegion(display, &rect, 1);
    }
    dri2_copy(display, s->drawable, s->region, DRI2_FRONT_LEFT,
              DRI2_BACK_LEFT);
    return EGL_TRUE;
}

EGLBoolean eglCopyBuffers(void *dpy, Surface *s, XID pixmap)
{
    XSurface *target;
    int width, height, ok = 0;

    if (!s || s != gpu_thread.draw) {
        return egl_fail(EGL_BAD_SURFACE);
    }
    target = drawable_surface(SURFACE_PIXMAP, s->config, pixmap);
    if (!target) {
        return EGL_FALSE;
    }
    if (target->s.width != s->width || target->s.height != s->height) {
        egl_fail(EGL_BAD_MATCH);
    } else if (!surface_map(target, DRI2_FRONT_LEFT, &width, &height)) {
        egl_fail(EGL_BAD_NATIVE_PIXMAP);
    } else {
        gpu_prefault(target->map, target->buffer.pitch * height);
        CALL(EglReadSurface, s->host, P(target->map), target->buffer.pitch,
             target->buffer.cpp);
        ok = 1;
    }
    eglDestroySurface(dpy, &target->s);
    return ok;
}

EGLBoolean eglBindTexImage(void *dpy, XSurface *s, EGLint buffer)
{
    int width, height;

    if (!s || s->s.type != SURFACE_PIXMAP) {
        return egl_fail(EGL_BAD_SURFACE);
    }
    if (!s->map && !surface_map(s, DRI2_FRONT_LEFT, &width, &height)) {
        return egl_fail(EGL_BAD_NATIVE_PIXMAP);
    }
    if (&s->s == gpu_thread.draw) {
        native_flush(&s->s);
    }
    CALL(EglBindTexImage, P(s->map), s->s.width, s->s.height, s->buffer.pitch,
         s->depth, s->s.texture_format == EGL_TEXTURE_RGBA);
    return EGL_TRUE;
}

EGLBoolean eglWaitNative(EGLint engine)
{
    if (display) {
        XSync(display, 0);
    }
    return EGL_TRUE;
}

void *eglGetProcAddress(const char *name)
{
    return dlsym(NULL, name);
}
