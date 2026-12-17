/*
 * Replacement for the SGX driver's libGLES_CM.so (OpenGL ES 1.1): the
 * functions that version 2.0 does not have and that need more than passing
 * their parameters on. The others are in gles.c and gles_stubs.c.
 */

#include "gles.h"

/*
 * Missing from the real list: GL_OES_matrix_palette and
 * GL_OES_extended_matrix_palette, GL_OES_query_matrix, GL_OES_EGL_image (only
 * Android has it), GL_IMG_texture_stream and GL_IMG_vertex_program.
 */
#define GL_EXTENSIONS_STRING \
    "GL_OES_byte_coordinates GL_OES_fixed_point GL_OES_single_precision " \
    "GL_OES_matrix_get GL_OES_read_format " \
    "GL_OES_compressed_paletted_texture GL_OES_point_sprite " \
    "GL_OES_point_size_array GL_OES_draw_texture " \
    "GL_OES_texture_env_crossbar GL_OES_texture_mirrored_repeat " \
    "GL_OES_texture_cube_map GL_OES_blend_subtract " \
    "GL_OES_blend_func_separate GL_OES_blend_equation_separate " \
    "GL_OES_stencil_wrap GL_OES_framebuffer_object GL_OES_rgb8_rgba8 " \
    "GL_OES_depth24 GL_OES_stencil8 GL_OES_compressed_ETC1_RGB8_texture " \
    "GL_OES_mapbuffer GL_EXT_multi_draw_arrays GL_IMG_read_format " \
    "GL_IMG_texture_compression_pvrtc GL_IMG_texture_format_BGRA8888" \
    GL_EGL_IMAGE

const unsigned char *gles1_get_string(unsigned int name)
{
    switch (name) {
    case 0x1f00:
        return (const unsigned char *)GL_VENDOR_STRING;
    case 0x1f01:
        return (const unsigned char *)GL_RENDERER_STRING;
    case 0x1f02:
        return (const unsigned char *)"OpenGL ES-CM 1.1";
    case 0x1f03:
        return (const unsigned char *)GL_EXTENSIONS_STRING;
    }
    return NULL;
}

void glGetFixedv(unsigned int pname, int *out)
{
    gpu_prefault(out, 4);
    CALL(glGetFixedv, pname, P(out));
}

/* Vertex arrays; all pointers travel as size, type, stride, address */

void glEnableClientState(unsigned int array)
{
    CALL(glEnableClientState, array);
}

void glDisableClientState(unsigned int array)
{
    CALL(glDisableClientState, array);
}

void glClientActiveTexture(unsigned int texture)
{
    CALL(glClientActiveTexture, texture);
}

void glVertexPointer(int size, unsigned int type, int stride, const void *p)
{
    CALL(glVertexPointer, size, type, stride, P(p));
}

void glColorPointer(int size, unsigned int type, int stride, const void *p)
{
    CALL(glColorPointer, size, type, stride, P(p));
}

void glTexCoordPointer(int size, unsigned int type, int stride, const void *p)
{
    CALL(glTexCoordPointer, size, type, stride, P(p));
}

void glNormalPointer(unsigned int type, int stride, const void *p)
{
    CALL(glNormalPointer, 3, type, stride, P(p));
}

void glPointSizePointerOES(unsigned int type, int stride, const void *p)
{
    CALL(glPointSizePointerOES, 1, type, stride, P(p));
}

void glGetPointerv(unsigned int pname, void **out)
{
    gpu_prefault(out, 4);
    CALL(glGetPointerv, pname, P(out));
}
