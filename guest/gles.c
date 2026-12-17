/*
 * Replacement for the SGX driver's libGLES_CM.so and libGLESv2.so, or of both
 * in one for Android: functions of both versions that need more than passing
 * their parameters on. The simple ones are in gles_stubs.c.
 */

#include "gles.h"

/* Limits of the SGX530, which are lower than those of any current GPU */
static int sgx_limit(unsigned int pname, int *value)
{
    switch (pname) {
    case 0x0d33: /* MAX_TEXTURE_SIZE */
    case 0x851c: /* MAX_CUBE_MAP_TEXTURE_SIZE */
    case 0x84e8: /* MAX_RENDERBUFFER_SIZE */
        value[0] = 2048;
        return 1;
    case 0x0d3a: /* MAX_VIEWPORT_DIMS */
        value[0] = value[1] = 2048;
        return 2;
#if GLES != 2
    case 0x84e2: /* MAX_TEXTURE_UNITS */
        value[0] = 4;
        return 1;
#endif
    case 0x8869: /* MAX_VERTEX_ATTRIBS */
    case 0x8dfc: /* MAX_VARYING_VECTORS */
    case 0x8872: /* MAX_TEXTURE_IMAGE_UNITS */
    case 0x8b4c: /* MAX_VERTEX_TEXTURE_IMAGE_UNITS */
    case 0x8b4d: /* MAX_COMBINED_TEXTURE_IMAGE_UNITS */
        value[0] = 8;
        return 1;
    case 0x8dfb: /* MAX_VERTEX_UNIFORM_VECTORS */
        value[0] = 128;
        return 1;
    case 0x8dfd: /* MAX_FRAGMENT_UNIFORM_VECTORS */
        value[0] = 64;
        return 1;
    case 0x86a2: /* NUM_COMPRESSED_TEXTURE_FORMATS */
        value[0] = 5;
        return 1;
    case 0x86a3: /* COMPRESSED_TEXTURE_FORMATS */
        value[0] = GL_ETC1_RGB8_OES;
        for (int i = 0; i < 4; i++) {
            value[1 + i] = 0x8c00 + i; /* PVRTC */
        }
        return 5;
    case 0x8df8: /* SHADER_BINARY_FORMATS */
        return 1;
    case 0x8df9: /* NUM_SHADER_BINARY_FORMATS */
        value[0] = 0;
        return 1;
    }
    return 0;
}

void glGetIntegerv(unsigned int pname, int *out)
{
    if (!sgx_limit(pname, out)) {
        gpu_prefault(out, 4);
        CALL(glGetIntegerv, pname, P(out));
    }
}

void glGetFloatv(unsigned int pname, float *out)
{
    int limit[5], n = sgx_limit(pname, limit);

    for (int i = 0; i < n; i++) {
        out[i] = limit[i];
    }
    if (!n) {
        gpu_prefault(out, 4);
        CALL(glGetFloatv, pname, P(out));
    }
}

void glGetBooleanv(unsigned int pname, unsigned char *out)
{
    gpu_prefault(out, 1);
    CALL(glGetBooleanv, pname, P(out));
}

const unsigned char *glGetString(unsigned int name)
{
#if GLES == 1
    return gles1_get_string(name);
#elif GLES == 2
    return gles2_get_string(name);
#else
    return gpu_thread.version == 2 ? gles2_get_string(name) :
           gles1_get_string(name);
#endif
}

unsigned char glIsTexture(unsigned int texture);

/*
 * The real driver numbers textures in steps of 70001, and some games rely on
 * it: they pass a texture's name to glUniform1i in place of its unit, which
 * has no effect as long as names are not valid units. OpenGL ES lets programs
 * choose names, so the host need not know about the ones handed out here.
 */
void glGenTextures(int n, unsigned int *textures)
{
    static unsigned int last;

    for (int i = 0; i < n; i++) {
        do {
            textures[i] = __sync_add_and_fetch(&last, 70001);
        } while (!textures[i] || glIsTexture(textures[i]));
    }
}

void glBindTexture(unsigned int target, unsigned int texture)
{
    CALL(glBindTexture, target, texture);
#ifdef ANDROID
    image_texture_bound(target, texture);
#endif
}

void glDeleteTextures(int n, const unsigned int *textures)
{
#ifdef ANDROID
    image_textures_deleted(n, textures);
#endif
    CALL(glDeleteTextures, n, P(textures));
}

void glFinish(void)
{
    CALL(glFinish, 0);
    if (gpu_finish_hook) {
        gpu_finish_hook();
    }
}

/* Buffers mapped with GL_OES_mapbuffer; the host gets the data on unmap */
typedef struct Mapping {
    unsigned int context, buffer;
    void *data;
    int size;
    struct Mapping *next;
} Mapping;

static Mapping *mappings;

/* With the lock held */
static Mapping **find_mapping(unsigned int buffer)
{
    Mapping **m = &mappings;

    while (*m && ((*m)->context != gpu_thread.context ||
                  (*m)->buffer != buffer)) {
        m = &(*m)->next;
    }
    return m;
}

static Mapping *get_mapping(unsigned int buffer)
{
    Mapping *m;

    gpu_lock();
    m = *find_mapping(buffer);
    gpu_unlock();
    return m;
}

static void drop_mapping(unsigned int buffer)
{
    Mapping **m, *old;

    gpu_lock();
    m = find_mapping(buffer);
    old = *m;
    if (old) {
        *m = old->next;
    }
    gpu_unlock();
    if (old) {
        free(old->data);
        free(old);
    }
}

static unsigned int get_bound_buffer(unsigned int target)
{
    int value = 0;

    glGetIntegerv(target == 0x8893 ? 0x8895 : 0x8894, &value);
    return value;
}

void glBindBuffer(unsigned int target, unsigned int buffer)
{
    CALL(glBindBuffer, target, buffer);
}

void glDeleteBuffers(int n, const unsigned int *buffers)
{
    for (int i = 0; mappings && i < n; i++) {
        drop_mapping(buffers[i]);
    }
    CALL(glDeleteBuffers, n, P(buffers));
}

void glGetBufferParameteriv(unsigned int target, unsigned int pname,
                            int *params);
void glBufferSubData(unsigned int target, unsigned int offset,
                     unsigned int size, const void *data);

void *glMapBufferOES(unsigned int target, unsigned int access)
{
    unsigned int buffer = get_bound_buffer(target);
    Mapping *m;
    int size = 0;

    if (!buffer || get_mapping(buffer)) {
        return NULL;
    }
    glGetBufferParameteriv(target, 0x8764 /* BUFFER_SIZE */, &size);
    m = calloc(1, sizeof(*m));
    if (!m || !size || !(m->data = malloc(size))) {
        free(m);
        return NULL;
    }
    m->context = gpu_thread.context;
    m->buffer = buffer;
    m->size = size;
    gpu_lock();
    m->next = mappings;
    mappings = m;
    gpu_unlock();
    return m->data;
}

unsigned char glUnmapBufferOES(unsigned int target)
{
    unsigned int buffer = get_bound_buffer(target);
    Mapping *m = get_mapping(buffer);

    if (!m) {
        return 0;
    }
    glBufferSubData(target, 0, m->size, m->data);
    drop_mapping(buffer);
    return 1;
}

void glGetBufferPointervOES(unsigned int target, unsigned int pname,
                            void **params)
{
    Mapping *m = get_mapping(get_bound_buffer(target));

    *params = m ? m->data : NULL;
}

void glDrawArrays(unsigned int mode, int first, int count)
{
    CALL(glDrawArrays, mode, first, count);
}

void glDrawElements(unsigned int mode, int count, unsigned int type,
                    const void *indices)
{
    CALL(glDrawElements, mode, count, type, P(indices));
}

void glMultiDrawArraysEXT(unsigned int mode, const int *first,
                          const int *count, int n)
{
    for (int i = 0; i < n; i++) {
        glDrawArrays(mode, first[i], count[i]);
    }
}

void glMultiDrawElementsEXT(unsigned int mode, const int *count,
                            unsigned int type, const void **indices, int n)
{
    for (int i = 0; i < n; i++) {
        glDrawElements(mode, count[i], type, indices[i]);
    }
}

void glPixelStorei(unsigned int pname, int param)
{
    CALL(glPixelStorei, pname, param);
}

void glTexImage2D(unsigned int target, int level, int internal_format,
                  int width, int height, int border, unsigned int format,
                  unsigned int type, const void *pixels)
{
    CALL(glTexImage2D, target, level, internal_format, width, height, border,
         format, type, P(pixels));
}

void glTexSubImage2D(unsigned int target, int level, int x, int y, int width,
                     int height, unsigned int format, unsigned int type,
                     const void *pixels)
{
    CALL(glTexSubImage2D, target, level, x, y, width, height, format, type,
         P(pixels));
}

void glCompressedTexImage2D(unsigned int target, int level,
                            unsigned int internal_format, int width,
                            int height, int border, int size,
                            const void *data)
{
    CALL(glCompressedTexImage2D, target, level, internal_format, width,
         height, border, size, P(data));
}

void glCompressedTexSubImage2D(unsigned int target, int level, int x, int y,
                               int width, int height, unsigned int format,
                               int size, const void *data)
{
    CALL(glCompressedTexSubImage2D, target, level, x, y, width, height,
         format, size, P(data));
}

void glReadPixels(int x, int y, int width, int height, unsigned int format,
                  unsigned int type, void *pixels)
{
    /* The host reports pages that are not mapped; make them writable here */
    if (pixels && width > 0 && height > 0) {
        gpu_prefault(pixels, width * height *
                     (type == 0x1401 && format == 0x1908 ? 4 : 1));
    }
    CALL(glReadPixels, x, y, width, height, format, type, P(pixels));
}
