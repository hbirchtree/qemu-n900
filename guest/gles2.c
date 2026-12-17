/*
 * Replacement for the SGX driver's libGLESv2.so: the functions that version
 * 1.1 does not have and that need more than passing their parameters on. The
 * others are in gles.c and gles_stubs.c.
 */

#include "gles.h"

#define GL_VERSION_STRING   "OpenGL ES 2.0"
#define GLSL_VERSION_STRING "OpenGL ES GLSL ES 1.00"
/*
 * Missing from the real list: GL_IMG_shader_binary, GL_IMG_texture_stream2
 * and, except on Android, GL_OES_EGL_image.
 */
#define GL_EXTENSIONS_STRING \
    "GL_OES_rgb8_rgba8 GL_OES_depth24 GL_OES_vertex_half_float " \
    "GL_OES_texture_float GL_OES_texture_half_float " \
    "GL_OES_element_index_uint GL_OES_fragment_precision_high " \
    "GL_OES_compressed_ETC1_RGB8_texture " \
    "GL_IMG_texture_compression_pvrtc " \
    "GL_OES_required_internalformat GL_OES_mapbuffer " \
    "GL_EXT_multi_draw_arrays GL_IMG_texture_npot" GL_EGL_IMAGE

const unsigned char *gles2_get_string(unsigned int name)
{
    switch (name) {
    case 0x1f00:
        return (const unsigned char *)GL_VENDOR_STRING;
    case 0x1f01:
        return (const unsigned char *)GL_RENDERER_STRING;
    case 0x1f02:
        return (const unsigned char *)GL_VERSION_STRING;
    case 0x1f03:
        return (const unsigned char *)GL_EXTENSIONS_STRING;
    case 0x8b8c:
        return (const unsigned char *)GLSL_VERSION_STRING;
    }
    return NULL;
}

void glShaderSource(unsigned int shader, int count, const char **string,
                    const int *length)
{
    size_t total = 0;
    char *source, *p;

    for (int i = 0; i < count; i++) {
        total += length && length[i] >= 0 ? length[i] : strlen(string[i]);
    }
    p = source = malloc(total + 1);
    if (!p) {
        return;
    }
    for (int i = 0; i < count; i++) {
        size_t n = length && length[i] >= 0 ? length[i] : strlen(string[i]);

        memcpy(p, string[i], n);
        p += n;
    }
    *p = 0;
    CALL(glShaderSource, shader, P(source), total);
    free(source);
}

void glShaderBinary(int n, const unsigned int *shaders, unsigned int format,
                    const void *binary, int length)
{
}

void glEnableVertexAttribArray(unsigned int index)
{
    CALL(glEnableVertexAttribArray, index);
}

void glDisableVertexAttribArray(unsigned int index)
{
    CALL(glDisableVertexAttribArray, index);
}

void glVertexAttribPointer(unsigned int index, int size, unsigned int type,
                           unsigned char normalized, int stride,
                           const void *pointer)
{
    CALL(glVertexAttribPointer, index, size, type, normalized, stride,
         P(pointer));
}

void glGetVertexAttribfv(unsigned int index, unsigned int pname, float *out)
{
    gpu_prefault(out, 4);
    CALL(glGetVertexAttribfv, index, pname, P(out));
}

void glGetVertexAttribiv(unsigned int index, unsigned int pname, int *out)
{
    gpu_prefault(out, 4);
    CALL(glGetVertexAttribiv, index, pname, P(out));
}

void glGetVertexAttribPointerv(unsigned int index, unsigned int pname,
                               void **pointer)
{
    CALL(glGetVertexAttribiv, index, pname, P(pointer));
}

void glGetUniformfv(unsigned int program, int location, float *params)
{
    gpu_prefault(params, 4);
    CALL(glGetUniformfv, program, location, P(params));
}

void glGetUniformiv(unsigned int program, int location, int *params)
{
    gpu_prefault(params, 4);
    CALL(glGetUniformiv, program, location, P(params));
}
