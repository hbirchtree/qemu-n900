/*
 * PVRTC texture decompression
 *
 * Current GPUs do not support this format of PowerVR GPUs. An image consists
 * of two low-resolution colour images, which are scaled up bilinearly, and a
 * modulation value per pixel that blends between them. Every 64-bit block
 * has one pixel of each colour image and the modulation for 4x4 pixels, or
 * 8x4 with two bits per pixel.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copied from the emulator (hw/arm/pvrtc.c of patches/qemu).
 */

#include "qemu_compat.h"

#define PUNCH_THROUGH   16      /* added to a weight: transparent pixel */

typedef struct Colour {
    int c[4];                   /* RGB have 5 bits, alpha has 4 */
} Colour;

typedef struct Image {
    const uint8_t *data;
    int bw, bh;                 /* block size in pixels */
    int nx, ny;                 /* number of blocks */
} Image;

/* Blocks are stored in Morton order, over the square part of the image */
static const uint8_t *image_block(const Image *im, int x, int y)
{
    int min = MIN(im->nx, im->ny);
    int rest = im->nx > im->ny ? x : y;
    uint32_t index = 0;
    int shift = 0;

    for (int bit = 1; bit < min; bit <<= 1, shift++) {
        index |= (y & bit) << shift | (x & bit) << (shift + 1);
    }
    index |= (uint32_t)(rest >> shift) << (2 * shift);
    return im->data + index * 8;
}

static Colour colour_a(uint32_t v)
{
    int b;

    if (v & 0x8000) {
        b = v >> 1 & 0xf;
        return (Colour) { { v >> 10 & 0x1f, v >> 5 & 0x1f, b << 1 | b >> 3,
                            0xf } };
    }
    b = v >> 1 & 0x7;
    return (Colour) { { (v >> 8 & 0xf) << 1 | (v >> 11 & 1),
                        (v >> 4 & 0xf) << 1 | (v >> 7 & 1),
                        b << 2 | b >> 1, (v >> 12 & 0x7) << 1 } };
}

static Colour colour_b(uint32_t v)
{
    v >>= 16;
    if (v & 0x8000) {
        return (Colour) { { v >> 10 & 0x1f, v >> 5 & 0x1f, v & 0x1f, 0xf } };
    }
    return (Colour) { { (v >> 8 & 0xf) << 1 | (v >> 11 & 1),
                        (v >> 4 & 0xf) << 1 | (v >> 7 & 1),
                        (v & 0xf) << 1 | (v >> 3 & 1),
                        (v >> 12 & 0x7) << 1 } };
}

/* Weight of colour B, in eighths, for each pixel of a block */
static void block_weights(const Image *im, int x, int y, int8_t w[4][8],
                          int *interpolate)
{
    static const int8_t normal[] = { 0, 3, 5, 8 };
    static const int8_t punch[] = { 0, 4, 4 + PUNCH_THROUGH, 8 };
    const uint8_t *block = image_block(im, x, y);
    uint32_t bits = ldl_le_p(block);
    bool mode = ldl_le_p(block + 4) & 1;

    *interpolate = 0;
    if (im->bw == 4) {
        for (int i = 0; i < 16; i++, bits >>= 2) {
            w[i / 4][i % 4] = mode ? punch[bits & 3] : normal[bits & 3];
        }
        return;
    }
    if (!mode) {
        for (int i = 0; i < 32; i++, bits >>= 1) {
            w[i / 8][i % 8] = bits & 1 ? 8 : 0;
        }
        return;
    }
    /*
     * Only every other pixel is stored, as in a checkerboard. The rest is
     * interpolated from its neighbours: 1 = all four, 2 = left and right,
     * 3 = above and below. The low bits of two pixels tell which.
     */
    *interpolate = 1;
    if (bits & 1) {
        *interpolate = bits & (1 << 20) ? 3 : 2;
        bits = deposit32(bits, 20, 1, extract32(bits, 21, 1));
    }
    bits = deposit32(bits, 0, 1, extract32(bits, 1, 1));
    for (int i = 0; i < 32; i++) {
        int px = i % 8, py = i / 8;

        if (((px ^ py) & 1) == 0) {
            w[py][px] = normal[bits & 3];
            bits >>= 2;
        }
    }
}

size_t pvrtc_size(int width, int height, int bpp)
{
    return (size_t)MAX(width, bpp == 2 ? 16 : 8) * MAX(height, 8) * bpp / 8;
}

void pvrtc_decode(const uint8_t *data, int width, int height, int bpp,
                  uint32_t *out)
{
    int bw = bpp == 2 ? 8 : 4, bh = 4;
    Image im = {
        data, bw, bh, MAX(width / bw, 2), MAX(height / bh, 2),
    };
    int full_w = im.nx * bw, full_h = im.ny * bh;
    g_autofree int8_t *weight = g_malloc(full_w * full_h);
    g_autofree int8_t *inter = g_malloc(im.nx * im.ny);

    for (int by = 0; by < im.ny; by++) {
        for (int bx = 0; bx < im.nx; bx++) {
            int8_t w[4][8] = { };
            int mode;

            block_weights(&im, bx, by, w, &mode);
            inter[by * im.nx + bx] = mode;
            for (int y = 0; y < bh; y++) {
                memcpy(weight + (by * bh + y) * full_w + bx * bw, w[y], bw);
            }
        }
    }

#define W(x, y) weight[((y) + full_h) % full_h * full_w + \
                       ((x) + full_w) % full_w]

    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            /* Colour samples are in the middle of their blocks */
            int sx = x + full_w - bw / 2, sy = y + full_h - bh / 2;
            int fx = sx % bw, fy = sy % bh;
            int x0 = sx / bw % im.nx, y0 = sy / bh % im.ny;
            int mode = inter[y / bh * im.nx + x / bw];
            int w = W(x, y);
            Colour a[4], b[4];
            uint32_t pixel = 0;
            bool transparent;

            for (int i = 0; i < 4; i++) {
                uint32_t v = ldl_le_p(image_block(&im,
                                                  (x0 + (i & 1)) % im.nx,
                                                  (y0 + (i >> 1)) % im.ny) +
                                      4);

                a[i] = colour_a(v);
                b[i] = colour_b(v);
            }
            if (mode && ((x ^ y) & 1)) {
                switch (mode) {
                case 1:
                    w = (W(x - 1, y) + W(x + 1, y) + W(x, y - 1) +
                         W(x, y + 1) + 2) / 4;
                    break;
                case 2:
                    w = (W(x - 1, y) + W(x + 1, y) + 1) / 2;
                    break;
                case 3:
                    w = (W(x, y - 1) + W(x, y + 1) + 1) / 2;
                    break;
                }
            }
            transparent = w >= PUNCH_THROUGH;
            w &= PUNCH_THROUGH - 1;

            for (int c = 0; c < 4; c++) {
                int va = ((a[0].c[c] * (bw - fx) + a[1].c[c] * fx) *
                          (bh - fy) +
                          (a[2].c[c] * (bw - fx) + a[3].c[c] * fx) * fy);
                int vb = ((b[0].c[c] * (bw - fx) + b[1].c[c] * fx) *
                          (bh - fy) +
                          (b[2].c[c] * (bw - fx) + b[3].c[c] * fx) * fy);

                /* Scale 5 bits (4 for alpha) times block area to 8 bits */
                if (bw == 8) {
                    va >>= 1;
                    vb >>= 1;
                }
                if (c < 3) {
                    va = (va >> 1) + (va >> 6);
                    vb = (vb >> 1) + (vb >> 6);
                } else {
                    va += va >> 4;
                    vb += vb >> 4;
                }
                pixel |= (uint32_t)((va * (8 - w) + vb * w) / 8) << (c * 8);
            }
            out[y * width + x] = transparent ? pixel & 0xffffff : pixel;
        }
    }
#undef W
}
