/*
 * Replacement for the SGX driver's EGL library, without the window system:
 * see egl_x11.c for Maemo and egl_android.c for Android. Rendering happens in
 * off-screen surfaces on the host.
 */

#include "egl.h"

static const Config configs[] = {
#ifdef ANDROID
    /* Without depth buffer, all depth tests pass; some programs need that */
    { 5, 5, 6, 5, 0, 0, 0, 0 },
#endif
    { 1, 5, 6, 5, 0, 24, 8, 0 },
    { 2, 5, 6, 5, 0, 24, 8, 4 },
#ifdef ANDROID
    { 6, 8, 8, 8, 8, 0, 0, 0 },
#endif
    { 3, 8, 8, 8, 8, 24, 8, 0 },
    { 4, 8, 8, 8, 8, 24, 8, 4 },
};

#define NUM_CONFIGS ((int)(sizeof(configs) / sizeof(configs[0])))

typedef struct Context {
    unsigned int host;
    const Config *config;
    int version;
    struct Context *next;
} Context;

/* Programs only see its address */
static int display;

static Context *contexts;
static int contexts_owner;      /* process that made them */

int egl_fail(int error)
{
    gpu_thread.error = error;
    return 0;
}

EGLint eglGetError(void)
{
    int error = gpu_thread.error;

    gpu_thread.error = 0;
    return error ? error : EGL_SUCCESS;
}

void *eglGetDisplay(void *native)
{
    return native_open(native) ? &display : NULL;
}

/* Processes that were killed leave their contexts and surfaces behind */
static void free_orphans(void)
{
    int owners[64], n;

    gpu_prefault(owners, sizeof(owners));
    n = CALL(EglGetOwners, P(owners), 64);
    for (int i = 0; i < n; i++) {
        if (!gpu_process_exists(owners[i])) {
            CALL(EglFreeOwner, owners[i]);
        }
    }
}

EGLBoolean eglInitialize(void *dpy, EGLint *major, EGLint *minor)
{
    static int initialized;

    if (dpy != &display) {
        return egl_fail(EGL_BAD_DISPLAY);
    }
    if (!initialized) {
        if (!CALL(EglInit, GPU_API)) {
            native_log("QEMU has no OpenGL ES, or of another version");
            return egl_fail(EGL_NOT_INITIALIZED);
        }
        free_orphans();
        initialized = 1;
    }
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
        return native_version;
    case EGL_CLIENT_APIS:
        return "OpenGL_ES";
    case EGL_EXTENSIONS:
        return native_extensions;
    }
    egl_fail(EGL_BAD_PARAMETER);
    return NULL;
}

/* Configurations */

int egl_config_size(const Config *c)
{
    return c->r + c->g + c->b + c->a;
}

static int config_attrib(const Config *c, EGLint attrib)
{
    switch (attrib) {
    case EGL_BUFFER_SIZE:
        return egl_config_size(c);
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
    case EGL_NATIVE_VISUAL_ID:
        return native_visual_id(c);
    case EGL_NATIVE_VISUAL_TYPE:
        return native_visual_type();
    case EGL_SURFACE_TYPE:
        return native_surface_types;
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
        return egl_fail(EGL_BAD_PARAMETER);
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
        return egl_fail(EGL_BAD_PARAMETER);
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
        return egl_fail(EGL_BAD_ATTRIBUTE);
    }
    *value = v;
    return EGL_TRUE;
}

/* Surfaces */

static void flush_current(void)
{
    if (gpu_thread.draw) {
        native_flush(gpu_thread.draw);
    }
}

static unsigned int host_surface(const Surface *s)
{
    return CALL(EglCreateSurface, s->width, s->height, gpu_getpid(),
                s->config->depth);
}

void *surface_new(size_t size, int type, const Config *config, int width,
                  int height)
{
    Surface *s = calloc(1, size);

    if (!s) {
        egl_fail(EGL_BAD_ALLOC);
        return NULL;
    }
    s->type = type;
    s->config = config;
    s->width = width;
    s->height = height;
    s->texture_format = EGL_NO_TEXTURE;
    /* A pixmap only needs rendering resources if it is rendered to */
    if (type != SURFACE_PIXMAP) {
        s->host = host_surface(s);
        if (!s->host) {
            free(s);
            egl_fail(EGL_BAD_ALLOC);
            return NULL;
        }
    }
    return s;
}

static int make_current(unsigned int context, Surface *draw, Surface *read)
{
    return CALL(EglMakeCurrent, context, draw ? draw->host : 0,
                read ? read->host : 0);
}

void surface_resize(Surface *s, int width, int height)
{
    CALL(EglDestroySurface, s->host);
    s->width = width;
    s->height = height;
    s->host = host_surface(s);
    make_current(gpu_thread.context, gpu_thread.draw, gpu_thread.read);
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
    return surface_new(sizeof(Surface), SURFACE_PBUFFER, config, width,
                       height);
}

void *eglCreatePbufferFromClientBuffer(void *dpy, EGLenum type, void *buffer,
                                       const Config *config,
                                       const EGLint *attribs)
{
    egl_fail(EGL_BAD_PARAMETER);
    return NULL;
}

EGLBoolean eglDestroySurface(void *dpy, Surface *s)
{
    if (!s) {
        return egl_fail(EGL_BAD_SURFACE);
    }
    native_destroy(s);
    if (s->host) {
        CALL(EglDestroySurface, s->host);
    }
    if (gpu_thread.draw == s) {
        gpu_thread.draw = NULL;
    }
    if (gpu_thread.read == s) {
        gpu_thread.read = NULL;
    }
    free(s);
    return EGL_TRUE;
}

EGLBoolean eglQuerySurface(void *dpy, Surface *s, EGLint attrib, EGLint *value)
{
    if (!s) {
        return egl_fail(EGL_BAD_SURFACE);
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
    case EGL_SWAP_BEHAVIOR:
        *value = EGL_BUFFER_PRESERVED;
        break;
    default:
        return egl_fail(EGL_BAD_ATTRIBUTE);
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
        egl_fail(EGL_BAD_ALLOC);
        return NULL;
    }
    c->config = config;
    c->version = version;
    c->host = CALL(EglCreateContext, version, share ? share->host : 0,
                   gpu_getpid());
    if (!c->host) {
        free(c);
        egl_fail(EGL_BAD_ALLOC);
        return NULL;
    }
    gpu_lock();
    c->next = contexts;
    contexts = c;
    contexts_owner = gpu_getpid();
    gpu_unlock();
    return c;
}

EGLBoolean eglDestroyContext(void *dpy, Context *c)
{
    Context **p = &contexts;

    gpu_lock();
    while (*p && *p != c) {
        p = &(*p)->next;
    }
    if (*p) {
        *p = c->next;
    } else {
        c = NULL;
    }
    gpu_unlock();
    if (!c) {
        return egl_fail(EGL_BAD_CONTEXT);
    }
    CALL(EglDestroyContext, c->host);
    if (gpu_thread.egl_context == c) {
        gpu_thread.egl_context = NULL;
        gpu_thread.context = 0;
    }
    free(c);
    return EGL_TRUE;
}

/* Pixmaps that only serve as textures do without a surface on the host */
static int surface_realize(Surface *s)
{
    if (s && !s->host) {
        s->host = host_surface(s);
    }
    return !s || s->host;
}

EGLBoolean eglMakeCurrent(void *dpy, Surface *draw, Surface *read, Context *c)
{
    if (c == gpu_thread.egl_context && draw == gpu_thread.draw &&
        read == gpu_thread.read) {
        return EGL_TRUE;
    }
    if (draw != gpu_thread.draw) {
        flush_current();
    }
    if (c && (!surface_realize(draw) || !surface_realize(read))) {
        return egl_fail(EGL_BAD_ALLOC);
    }
    gpu_finish_hook = flush_current;
    if (c && !make_current(c->host, draw, read)) {
        return egl_fail(EGL_BAD_ALLOC);
    }
    gpu_thread.egl_context = c;
    gpu_thread.draw = draw;
    gpu_thread.read = read;
    gpu_thread.context = c ? c->host : 0;
    gpu_thread.version = c ? c->version : 0;
    if (c && draw) {
        native_make_current(draw);
    }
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
        return egl_fail(EGL_BAD_ATTRIBUTE);
    }
    return EGL_TRUE;
}

void *eglGetCurrentContext(void)
{
    return gpu_thread.egl_context;
}

void *eglGetCurrentSurface(EGLint which)
{
    return which == EGL_READ ? gpu_thread.read : gpu_thread.draw;
}

void *eglGetCurrentDisplay(void)
{
    return gpu_thread.egl_context ? &display : NULL;
}

/* Everything else */

EGLBoolean eglBindAPI(EGLenum api)
{
    return api == EGL_OPENGL_ES_API ? EGL_TRUE : egl_fail(EGL_BAD_PARAMETER);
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

/* Free host resources when the process exits normally */
__attribute__((destructor)) static void cleanup(void)
{
    if (contexts_owner && contexts_owner == gpu_getpid()) {
        CALL(EglFreeOwner, contexts_owner);
    }
}
