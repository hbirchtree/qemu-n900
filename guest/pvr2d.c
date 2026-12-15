/*
 * Replacement for Imagination's libpvr2d.so, the 2D interface to the SGX GPU.
 *
 * Maemo's X server draws through it. All operations are done here by the CPU
 * and are complete when the function returns. Structure layouts come from
 * the debug information of Maemo's X video driver.
 */

#include "libc.h"
#include <linux/fb.h>

typedef enum { PVR2D_OK = 0, PVR2D_INVALID_PARAMETER = -1,
               PVR2D_MEMORY_UNAVAILABLE = -4, PVR2D_GENERIC_ERROR = -7 } Error;

enum {
    FMT_RGB565 = 1, FMT_ARGB4444 = 2, FMT_RGB888 = 3, FMT_ARGB8888 = 4,
    FMT_ARGB1555 = 5, FMT_ALPHA8 = 6, FMT_UYVY = 12, FMT_YUY2 = 13,
    FMT_YV12 = 14, FMT_I420 = 15,
};

typedef struct MemInfo {
    void *base;
    unsigned long size;
    unsigned long dev_addr;
    unsigned long flags;
    void *private_data;
    void *private_map_data;
} MemInfo;

typedef struct SyncData {
    uint32_t write_ops_pending, write_ops_complete;
    uint32_t read_ops_pending, read_ops_complete;
    uint32_t dump[2];
} SyncData;

typedef struct SyncInfo {
    SyncData *data;
    uint32_t unused[4];
} SyncInfo;

typedef struct ClientMemInfo {
    void *lin_addr;
    uint32_t unused0[5];
    uint32_t alloc_size;
    SyncInfo *sync;
    uint32_t unused1[4];
} ClientMemInfo;

_Static_assert(offsetof(ClientMemInfo, sync) == 28, "layout");

/* What a MemInfo handle really points to */
typedef struct Memory {
    MemInfo info;
    ClientMemInfo client;
    SyncInfo sync;
    SyncData data;
    void *owned;
} Memory;

typedef struct BltInfo {
    unsigned long copy_code;
    unsigned long colour;
    unsigned long colour_key;
    unsigned char global_alpha;
    unsigned char blend_func;
    int flags;
    MemInfo *dst;
    unsigned long dst_offset;
    long dst_stride;
    long dst_x, dst_y, dst_w, dst_h;
    int dst_format;
    unsigned long dst_surf_w, dst_surf_h;
    MemInfo *src;
    unsigned long src_offset;
    long src_stride;
    long src_x, src_y, src_w, src_h;
    int src_format;
    MemInfo *pal;
    unsigned long pal_offset;
    unsigned long src_surf_w, src_surf_h;
    MemInfo *mask;
    unsigned long mask_offset;
    long mask_stride, mask_x, mask_y;
    unsigned long mask_surf_w, mask_surf_h;
    void *alpha;
} BltInfo;

_Static_assert(sizeof(BltInfo) == 140, "layout");

typedef struct SrcSurface {
    MemInfo *mem;
    unsigned long offset;
    long stride;
    int format;
    unsigned long width, height;
    int filter, repeat;
    unsigned long tex_coord;
} SrcSurface;

typedef struct ExtBltInfo {
    int flags;
    MemInfo *dst;
    unsigned long dst_offset;
    long dst_stride;
    long dst_x, dst_y, dst_w, dst_h;
    int dst_format;
    unsigned long dst_surf_w, dst_surf_h;
    SrcSurface src[3];
} ExtBltInfo;

_Static_assert(sizeof(ExtBltInfo) == 152, "layout");

static int bytes_per_pixel(int format)
{
    switch (format) {
    case FMT_ALPHA8:
        return 1;
    case FMT_RGB565:
    case FMT_ARGB4444:
    case FMT_ARGB1555:
        return 2;
    case FMT_RGB888: /* as used by X for depth 24: padded to 32 bits */
    case FMT_ARGB8888:
        return 4;
    }
    return 0;
}

static uint32_t to_argb(int format, uint32_t v)
{
    uint32_t r, g, b;

    switch (format) {
    case FMT_RGB565:
        r = v >> 11;
        g = v >> 5 & 0x3f;
        b = v & 0x1f;
        return 0xff000000 | (r << 3 | r >> 2) << 16 |
               (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
    case FMT_ARGB1555:
        r = v >> 10 & 0x1f;
        g = v >> 5 & 0x1f;
        b = v & 0x1f;
        return (v & 0x8000 ? 0xff000000 : 0) | (r << 3 | r >> 2) << 16 |
               (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
    case FMT_ARGB4444:
        return (v >> 12) * 0x11000000 | (v >> 8 & 15) * 0x110000 |
               (v >> 4 & 15) * 0x1100 | (v & 15) * 0x11;
    case FMT_ALPHA8:
        return v << 24;
    case FMT_RGB888:
        return v | 0xff000000;
    }
    return v;
}

static uint32_t from_argb(int format, uint32_t c)
{
    switch (format) {
    case FMT_RGB565:
        return (c >> 8 & 0xf800) | (c >> 5 & 0x7e0) | (c >> 3 & 0x1f);
    case FMT_ARGB1555:
        return (c >> 16 & 0x8000) | (c >> 9 & 0x7c00) | (c >> 6 & 0x3e0) |
               (c >> 3 & 0x1f);
    case FMT_ARGB4444:
        return (c >> 16 & 0xf000) | (c >> 12 & 0xf00) | (c >> 8 & 0xf0) |
               (c >> 4 & 0xf);
    case FMT_ALPHA8:
        return c >> 24;
    }
    return c;
}

static uint32_t load(const uint8_t *p, int bpp)
{
    return bpp == 4 ? *(uint32_t *)p : bpp == 2 ? *(uint16_t *)p : *p;
}

static void store(uint8_t *p, int bpp, uint32_t v)
{
    if (bpp == 4) {
        *(uint32_t *)p = v;
    } else if (bpp == 2) {
        *(uint16_t *)p = v;
    } else {
        *p = v;
    }
}

static MemInfo *memory_new(void *base, size_t size, void *owned)
{
    Memory *m = calloc(1, sizeof(*m));

    if (!m) {
        return NULL;
    }
    m->info.base = base;
    m->info.size = size;
    m->info.dev_addr = (unsigned long)base;
    m->info.private_data = &m->client;
    m->client.lin_addr = base;
    m->client.alloc_size = size;
    m->client.sync = &m->sync;
    m->sync.data = &m->data;
    m->owned = owned;
    return &m->info;
}

static void memory_written(MemInfo *info)
{
    Memory *m = (Memory *)info;

    m->data.write_ops_pending++;
    m->data.write_ops_complete++;
}

/* Device and context */

void PVR2DGetAPIRev(long *major, long *minor)
{
    *major = 3;
    *minor = 5;
}

int PVR2DEnumerateDevices(void *devices)
{
    struct {
        unsigned long id;
        char name[20];
    } *d = devices;

    if (!d) {
        return 1;
    }
    d->id = 1;
    strcpy(d->name, "QEMU");
    return PVR2D_OK;
}

Error PVR2DCreateDeviceContext(unsigned long id, void **context,
                               unsigned long flags)
{
    static int dummy;

    *context = &dummy;
    return PVR2D_OK;
}

Error PVR2DDestroyDeviceContext(void *context)
{
    return PVR2D_OK;
}

Error PVR2DGetDeviceInfo(void *context, void *info)
{
    memset(info, 0, 8);
    return PVR2D_OK;
}

/* Frame buffer */

static int fb_fd = -1;
static MemInfo *fb_mem;

static int fb_open(void)
{
    if (fb_fd < 0) {
        fb_fd = open("/dev/fb0", O_RDWR);
    }
    return fb_fd;
}

Error PVR2DGetScreenMode(void *context, int *format, long *width,
                         long *height, long *stride, int *refresh)
{
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;

    if (fb_open() < 0 || ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) ||
        ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix)) {
        return PVR2D_GENERIC_ERROR;
    }
    *format = var.bits_per_pixel == 16 ? FMT_RGB565 : FMT_ARGB8888;
    *width = var.xres;
    *height = var.yres;
    *stride = fix.line_length;
    *refresh = 60;
    return PVR2D_OK;
}

Error PVR2DGetFrameBuffer(void *context, int index, MemInfo **mem)
{
    struct fb_fix_screeninfo fix;
    void *map;

    if (fb_mem) {
        *mem = fb_mem;
        return PVR2D_OK;
    }
    if (fb_open() < 0 || ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix)) {
        return PVR2D_GENERIC_ERROR;
    }
    map = mmap(NULL, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED,
               fb_fd, 0);
    if (map == MAP_FAILED) {
        return PVR2D_GENERIC_ERROR;
    }
    fb_mem = memory_new(map, fix.smem_len, NULL);
    if (!fb_mem) {
        munmap(map, fix.smem_len);
        return PVR2D_MEMORY_UNAVAILABLE;
    }
    *mem = fb_mem;
    return PVR2D_OK;
}

Error PVR2DFreeFrameBuffer(void *context, int index)
{
    if (fb_mem) {
        munmap(fb_mem->base, fb_mem->size);
        free(fb_mem);
        fb_mem = NULL;
    }
    return PVR2D_OK;
}

/* Memory */

Error PVR2DMemAlloc(void *context, unsigned long bytes, unsigned long align,
                    unsigned long flags, MemInfo **mem)
{
    void *p;

    if (align < 16) {
        align = 16;
    }
    p = malloc(bytes + align);
    if (!p) {
        return PVR2D_MEMORY_UNAVAILABLE;
    }
    *mem = memory_new((void *)(((uintptr_t)p + align - 1) & -align), bytes, p);
    if (!*mem) {
        free(p);
        return PVR2D_MEMORY_UNAVAILABLE;
    }
    return PVR2D_OK;
}

Error PVR2DMemWrap(void *context, void *base, unsigned long contiguous,
                   unsigned long bytes, unsigned long *pages, MemInfo **mem)
{
    *mem = memory_new(base, bytes, NULL);
    return *mem ? PVR2D_OK : PVR2D_MEMORY_UNAVAILABLE;
}

Error PVR2DMemFree(void *context, MemInfo *mem)
{
    if (!mem) {
        return PVR2D_INVALID_PARAMETER;
    }
    free(((Memory *)mem)->owned);
    free(mem);
    return PVR2D_OK;
}

Error PVR2DQueryBlitsComplete(void *context, const MemInfo *mem,
                              unsigned int wait)
{
    return PVR2D_OK;
}

Error PVR2DCacheFlushDRI(void *context, unsigned int type,
                         unsigned long virt, unsigned int length)
{
    return PVR2D_OK;
}

/* Drawing */

static int clip(long *pos, long *other, long *len, long limit)
{
    if (*pos < 0) {
        *len += *pos;
        if (other) {
            *other -= *pos;
        }
        *pos = 0;
    }
    if (*pos + *len > limit) {
        *len = limit - *pos;
    }
    return *len > 0;
}

Error PVR2DBlt(void *context, const BltInfo *blt)
{
    int dbpp = bytes_per_pixel(blt->dst_format);
    long dx = blt->dst_x, dy = blt->dst_y, w = blt->dst_w, h = blt->dst_h;
    int fill = (blt->copy_code & 0xff) == 0xf0;
    long sx = blt->src_x, sy = blt->src_y;
    uint8_t *dst;

    if (!blt->dst || !dbpp) {
        return PVR2D_INVALID_PARAMETER;
    }
    if (!clip(&dx, &sx, &w, blt->dst_surf_w) ||
        !clip(&dy, &sy, &h, blt->dst_surf_h)) {
        return PVR2D_OK;
    }

    if (fill) {
        uint32_t colour = blt->dst_format == FMT_ALPHA8 ? blt->colour :
                          from_argb(blt->dst_format, blt->colour);

        dst = (uint8_t *)blt->dst->base + blt->dst_offset +
              dy * blt->dst_stride + dx * dbpp;
        for (long x = 0; x < w; x++) {
            store(dst + x * dbpp, dbpp, colour);
        }
        for (long y = 1; y < h; y++) {
            memcpy(dst + y * blt->dst_stride, dst, w * dbpp);
        }
    } else {
        int sbpp = bytes_per_pixel(blt->src_format);
        const uint8_t *src;
        long step = 1, y = 0;

        if (!blt->src || !sbpp) {
            return PVR2D_INVALID_PARAMETER;
        }
        if (!clip(&sx, &dx, &w, blt->src_surf_w) ||
            !clip(&sy, &dy, &h, blt->src_surf_h)) {
            return PVR2D_OK;
        }
        dst = (uint8_t *)blt->dst->base + blt->dst_offset +
              dy * blt->dst_stride + dx * dbpp;
        src = (uint8_t *)blt->src->base + blt->src_offset +
              sy * blt->src_stride + sx * sbpp;
        if (dst > src) { /* may overlap: go from the bottom up */
            y = h - 1;
            step = -1;
        }
        for (long i = 0; i < h; i++, y += step) {
            uint8_t *d = dst + y * blt->dst_stride;
            const uint8_t *s = src + y * blt->src_stride;

            if (blt->src_format == blt->dst_format) {
                memmove(d, s, w * dbpp);
                continue;
            }
            for (long x = 0; x < w; x++) {
                store(d + x * dbpp, dbpp,
                      from_argb(blt->dst_format,
                                to_argb(blt->src_format,
                                        load(s + x * sbpp, sbpp))));
            }
        }
    }
    memory_written(blt->dst);
    return PVR2D_OK;
}

static int clamp8(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* Scaled video with colour conversion (ITU-R BT.601) */
Error PVR2DVideoBlt(void *context, const ExtBltInfo *blt, const float *coords,
                    const unsigned long *filter)
{
    const SrcSurface *s = blt->src;
    int bpp = bytes_per_pixel(blt->dst_format);
    long sw = s[0].width, sh = s[0].height;

    if (!bpp || blt->dst_w <= 0 || blt->dst_h <= 0) {
        return PVR2D_INVALID_PARAMETER;
    }
    for (long y = 0; y < blt->dst_h; y++) {
        long dy = blt->dst_y + y, sy = y * sh / blt->dst_h;
        uint8_t *d = (uint8_t *)blt->dst->base + blt->dst_offset +
                     dy * blt->dst_stride + blt->dst_x * bpp;
        const uint8_t *l0 = (uint8_t *)s[0].mem->base + sy * s[0].stride;

        if (dy < 0) {
            continue;
        }
        for (long x = 0; x < blt->dst_w; x++) {
            long sx = x * sw / blt->dst_w;
            int lum, u, v, c;

            if (s[0].format == FMT_YUY2 || s[0].format == FMT_UYVY) {
                const uint8_t *pair = l0 + (sx & ~1) * 2;
                int first = s[0].format == FMT_YUY2 ? 0 : 1;

                lum = pair[(sx & 1) * 2 + first];
                u = pair[1 - first];
                v = pair[3 - first];
            } else {
                const uint8_t *a = (uint8_t *)s[1].mem->base +
                                   sy / 2 * s[1].stride + sx / 2;
                const uint8_t *b = (uint8_t *)s[2].mem->base +
                                   sy / 2 * s[2].stride + sx / 2;

                lum = l0[sx];
                u = s[0].format == FMT_I420 ? *a : *b;
                v = s[0].format == FMT_I420 ? *b : *a;
            }
            c = (lum - 16) * 298 + 128;
            u -= 128;
            v -= 128;
            if (blt->dst_x + x < 0) {
                continue;
            }
            store(d + x * bpp, bpp, from_argb(blt->dst_format, 0xff000000 |
                  clamp8((c + 409 * v) >> 8) << 16 |
                  clamp8((c - 100 * u - 208 * v) >> 8) << 8 |
                  clamp8((c + 516 * u) >> 8)));
        }
    }
    memory_written(blt->dst);
    return PVR2D_OK;
}
