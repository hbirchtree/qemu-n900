/*
 * What the personality keeps about GL objects and contexts.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef STATE_H
#define STATE_H

#include "pvr.h"

#define UNITS 8                 /* texture units of the SGX530 */
#define ATTRIBS 8               /* vertex attributes */

typedef struct Texture {
    GLenum target;              /* 0 until first bound */
    int width, height;          /* of level 0 */
    GLenum format, type;
    long level_bytes[14];       /* of each level, all faces */
    long bytes;                 /* allocated in GPU memory, 0 if not yet */
    GLenum min_filter;
    bool compressed;
} Texture;

typedef struct Buffer {
    long bytes;                 /* allocated */
    bool failed;                /* glBufferData ran out of memory */
    uint64_t used;              /* scene that last read it */
    void *mapped;
    long size;                  /* as the program asked */
} Buffer;

typedef struct Renderbuffer {
    long bytes;
    int width, height, bpp;
} Renderbuffer;

typedef struct Shader {
    GLenum type;
    char *source;
    char *log;                  /* ours, when we refuse it */
    bool deleted;
} Shader;

typedef struct Sampler {
    GLint location;
    GLenum type;
} Sampler;

typedef struct Program {
    GLuint shaders[2];          /* vertex, fragment */
    ShaderInfo vertex, fragment;
    char *log;                  /* ours, when we refuse it */
    bool linked;                /* by the host, and by us */
    Sampler samplers[UNITS * 2];
    int num_samplers;
} Program;

typedef struct Framebuffer {
    int width, height, bpp;     /* of the colour attachment */
    GLuint texture;
} Framebuffer;

/* Objects by name, in a growing array */
typedef struct Table {
    void **items;
    unsigned size;
    size_t item_size;
} Table;

void *table_get(Table *t, GLuint name, bool make);
void table_drop(Table *t, GLuint name);

/* Contexts that share objects share one of these */
typedef struct Shared {
    Table textures, buffers, renderbuffers, shaders, programs, framebuffers;
    int contexts;
} Shared;

/* What a draw costs on the modelled GPU */
typedef struct DrawCost {
    GLuint query;               /* samples that passed, if counting */
    float pixel;                /* ns for each pixel */
    uint8_t kind;               /* OPAQUE, BLENDED or LATE */
} DrawCost;

enum { OPAQUE, BLENDED, LATE };

typedef struct Scene {
    DrawCost *draws;
    int count, capacity;
    double geometry;            /* ns of vertex and triangle work */
    bool cleared;               /* colour cleared first, so not loaded */
    uint64_t id;
    int width, height, bpp;     /* render target */
} Scene;

typedef struct Context {
    EGLContext egl;
    Shared *shared;
    GLuint unit;                /* active texture unit */
    GLuint textures[UNITS][2];  /* 2D and cube map */
    GLuint array_buffer, element_buffer, renderbuffer, framebuffer;
    GLuint program;
    struct { GLuint buffer; bool enabled; } attribs[ATTRIBS];
    GLuint black[2];            /* stands for incomplete textures */
    GLuint *queries;
    int num_queries;
    Scene scene;
    int surface_width, surface_height, surface_bpp;
    struct Context *next;
} Context;

extern __thread Context *pvr_current;

/* timing.c */
void pvr_scene_begin(Context *c);
void pvr_scene_submit(Context *c);
void pvr_gpu_wait(const char *why);
bool pvr_gpu_busy_with(uint64_t scene);
void pvr_draw_cost_begin(Context *c, Program *p, GLenum mode, GLsizei count);
void pvr_draw_cost_end(Context *c);
void pvr_report(void);

/* statistics for the report */
typedef struct Stats {
    long frames, waits, out_of_memory;
    double waited_ms, gpu_ms;
} Stats;
extern Stats pvr_stats;

#endif
