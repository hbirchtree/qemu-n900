/*
 * A rough estimate of what a GLSL ES shader costs on the SGX530, from its
 * source: the USSE does one component of an operation in a clock, so each
 * operation counts as wide as what it makes, built-in functions count as
 * the instructions that they become, calls count their function's body, and
 * loops count their body as often as they run, when that is a number.
 * Branches count both ways. The SGX530's compiler does better and worse in
 * places, so this is a guide, not a measurement.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "pvr.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_NAMES 512
#define MAX_DEPTH 32

typedef struct Name {
    char name[48];
    int width;                  /* components; matrices: columns * rows */
    int columns;                /* for matrices, else 0 */
    float cost;                 /* for functions */
    bool function;
    bool varying;
} Name;

typedef struct Macro {
    char name[48], value[64];
} Macro;

typedef struct Parser {
    const char *p;
    Macro macros[64];
    int num_macros;
    char token[64];
    Name names[MAX_NAMES];
    int count;
    float multiplier[MAX_DEPTH];
    int depth;
    ShaderInfo *out;
    bool fragment;
    bool half;                  /* float precision is not high */
} Parser;

static const struct { const char *name; int width, columns; } types[] = {
    { "float", 1, 0 }, { "int", 1, 0 }, { "bool", 1, 0 },
    { "vec2", 2, 0 }, { "vec3", 3, 0 }, { "vec4", 4, 0 },
    { "ivec2", 2, 0 }, { "ivec3", 3, 0 }, { "ivec4", 4, 0 },
    { "bvec2", 2, 0 }, { "bvec3", 3, 0 }, { "bvec4", 4, 0 },
    { "mat2", 4, 2 }, { "mat3", 9, 3 }, { "mat4", 16, 4 },
    { "sampler2D", 0, 0 }, { "samplerCube", 0, 0 }, { "void", 0, 0 },
};

/* Clocks of built-in functions: for each component, or fixed (negative) */
static const struct { const char *name; float cost; bool sample; } builtins[] = {
    { "texture2D", -1, true }, { "texture2DProj", -2, true },
    { "texture2DLod", -1, true }, { "texture2DProjLod", -2, true },
    { "textureCube", -1, true }, { "textureCubeLod", -1, true },
    { "dot", -3 }, { "cross", -6 }, { "normalize", -6 }, { "length", -4 },
    { "distance", -5 }, { "reflect", -7 }, { "refract", -12 },
    { "faceforward", -5 }, { "pow", 3 }, { "exp", 4 }, { "exp2", 2 },
    { "log", 4 }, { "log2", 2 }, { "sqrt", 4 }, { "inversesqrt", 2 },
    { "sin", 8 }, { "cos", 8 }, { "tan", 12 }, { "asin", 10 },
    { "acos", 10 }, { "atan", 10 }, { "radians", 1 }, { "degrees", 1 },
    { "abs", 1 }, { "sign", 2 }, { "floor", 1 }, { "ceil", 1 },
    { "fract", 1 }, { "mod", 3 }, { "min", 1 }, { "max", 1 },
    { "clamp", 2 }, { "mix", 2 }, { "step", 1 }, { "smoothstep", 4 },
    { "matrixCompMult", 1 }, { "lessThan", 1 }, { "greaterThan", 1 },
    { "equal", 1 }, { "notEqual", 1 }, { "any", 1 }, { "all", 1 },
};

/* Object-like macros of one token, such as "#define P highp" */
static void define(Parser *r, const char *line)
{
    Macro *m = &r->macros[r->num_macros];

    if (r->num_macros < 64 &&
        sscanf(line, "#define %47[A-Za-z0-9_] %63[A-Za-z0-9_.]", m->name,
               m->value) == 2) {
        r->num_macros++;
    }
}

static const char *skip_space(Parser *r, const char *p)
{
    for (;;) {
        while (isspace((unsigned char)*p)) {
            p++;
        }
        if (p[0] == '/' && p[1] == '/') {
            p += strcspn(p, "\n");
        } else if (p[0] == '/' && p[1] == '*') {
            const char *end = strstr(p + 2, "*/");
            p = end ? end + 2 : p + strlen(p);
        } else if (*p == '#') {
            define(r, p);
            p += strcspn(p, "\n");
        } else {
            return p;
        }
    }
}

/* The next token into r->token; false at the end */
static bool next(Parser *r)
{
    const char *p = skip_space(r, r->p);
    int n = 0;

    if (!*p) {
        r->token[0] = 0;
        r->p = p;
        return false;
    }
    if (isalpha((unsigned char)*p) || *p == '_') {
        while ((isalnum((unsigned char)p[n]) || p[n] == '_') && n < 63) {
            n++;
        }
    } else if (isdigit((unsigned char)*p) ||
               (*p == '.' && isdigit((unsigned char)p[1]))) {
        while ((isalnum((unsigned char)p[n]) || p[n] == '.') && n < 63) {
            n++;
        }
    } else if (strchr("+-*/<>=!&|^", *p) && (p[1] == '=' ||
               ((*p == '&' || *p == '|' || *p == '^' || *p == '+' ||
                 *p == '-') && p[1] == *p))) {
        n = 2;
    } else {
        n = 1;
    }
    memcpy(r->token, p, n);
    r->token[n] = 0;
    r->p = p + n;
    for (int i = 0; i < r->num_macros; i++) {
        if (!strcmp(r->token, r->macros[i].name)) {
            strcpy(r->token, r->macros[i].value);
            break;
        }
    }
    return true;
}

/* The token after this one, leaving this one in r->token */
static const char *peek(Parser *r)
{
    static char saved[64];
    char token[64];
    const char *p = r->p;

    strcpy(token, r->token);
    next(r);
    strcpy(saved, r->token);
    strcpy(r->token, token);
    r->p = p;
    return saved;
}

static int type_of(const char *t, int *columns)
{
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++) {
        if (!strcmp(t, types[i].name)) {
            *columns = types[i].columns;
            return types[i].width;
        }
    }
    return -1;
}

static Name *lookup(Parser *r, const char *t)
{
    for (int i = r->count - 1; i >= 0; i--) {
        if (!strcmp(r->names[i].name, t)) {
            return &r->names[i];
        }
    }
    return NULL;
}

static Name *declare(Parser *r, const char *t, int width, int columns)
{
    Name *n;

    if (r->count == MAX_NAMES) {
        return NULL;
    }
    n = &r->names[r->count++];
    snprintf(n->name, sizeof(n->name), "%s", t);
    n->width = width;
    n->columns = columns;
    n->cost = 0;
    n->function = false;
    n->varying = false;
    return n;
}

static bool is_name(const char *t)
{
    return isalpha((unsigned char)t[0]) || t[0] == '_';
}

static bool is_qualifier(const char *t)
{
    static const char *q[] = {
        "const", "uniform", "attribute", "varying", "lowp", "mediump",
        "highp", "precision", "in", "out", "inout", "invariant", NULL,
    };

    for (int i = 0; q[i]; i++) {
        if (!strcmp(t, q[i])) {
            return true;
        }
    }
    return false;
}

static float scale(Parser *r)
{
    float m = 1;

    for (int i = 0; i < r->depth; i++) {
        m *= r->multiplier[i];
    }
    return m;
}

/* The width of what a statement makes, from its start */
static int statement_width(Parser *r, const char *first)
{
    int columns, w = type_of(first, &columns);
    Name *n;

    if (w >= 0) {
        return w ? w : 1;
    }
    if (!strcmp(first, "gl_FragColor") || !strcmp(first, "gl_Position") ||
        !strcmp(first, "gl_FragData")) {
        w = 4;
    } else if ((n = lookup(r, first)) && !n->function) {
        w = n->width ? n->width : 1;
    } else {
        w = 1;
    }
    if (!strcmp(peek(r), ".")) {
        const char *save = r->p;

        next(r);
        next(r);
        if (strlen(r->token) <= 4) {
            w = strlen(r->token);
        }
        r->p = save;
    }
    return w;
}

/* Clocks of an operation that makes "width" components: the USSE does two
   components of half precision in a clock, and transcendental functions
   take about half as long */
static float clocks(Parser *r, float per_component, int width)
{
    return r->half ? per_component * (width + 1) / 2 : per_component * width;
}

/*
 * Whether a texture read, its '(' next, takes its coordinates straight from
 * a varying: the SGX fetches those before the shader runs. Others, which
 * are computed, wait for the fetch.
 */
static bool direct_read(Parser *r)
{
    const char *save = r->p;
    char token[64];
    int depth = 0, count = 0;
    bool direct = true, after_comma = false;
    Name *n;

    snprintf(token, sizeof(token), "%s", r->token);
    while (next(r)) {
        if (!strcmp(r->token, "(")) {
            depth++;
            if (depth > 1) {
                direct = false;
            }
        } else if (!strcmp(r->token, ")")) {
            if (!--depth) {
                break;
            }
        } else if (depth == 1 && !strcmp(r->token, ",")) {
            after_comma = true;
        } else if (after_comma) {
            count++;
            if (count == 1) {
                direct = is_name(r->token) && (n = lookup(r, r->token)) &&
                         n->varying;
            } else if (count == 2) {
                direct = direct && !strcmp(r->token, ".");
            } else if (count == 3) {
                direct = direct && (!strcmp(r->token, "xy") ||
                                    !strcmp(r->token, "st") ||
                                    !strcmp(r->token, "rg"));
            } else {
                direct = false;
            }
        }
    }
    r->p = save;
    snprintf(r->token, sizeof(r->token), "%s", token);
    return direct && count >= 1;
}

/*
 * One statement or declaration, to its ';' or '{'. Returns its cost; "end"
 * is the token that ended it.
 */
static bool is_swizzle(const char *t)
{
    return strlen(t) <= 4 && strspn(t, "xyzwrgbastpq") == strlen(t);
}

/* The width of what a call or constructor gives, 0 if as wide as its use */
static int call_width(Parser *r, const char *name)
{
    int columns, w = type_of(name, &columns);
    Name *n;

    if (w > 0) {
        return w;
    }
    if (!strncmp(name, "texture", 7)) {
        return 4;
    }
    if (!strcmp(name, "dot") || !strcmp(name, "length") ||
        !strcmp(name, "distance") || !strcmp(name, "any") ||
        !strcmp(name, "all")) {
        return 1;
    }
    if ((n = lookup(r, name)) && n->function) {
        return n->width;
    }
    return 0;
}

/* The width of the operand that starts with the next token, 0 if unknown */
static int operand_width(Parser *r)
{
    const char *save = r->p;
    char token[64];
    int w = 0;
    Name *n;

    snprintf(token, sizeof(token), "%s", r->token);
    if (next(r)) {
        if (isdigit((unsigned char)r->token[0]) || r->token[0] == '.') {
            w = 1;
        } else if (is_name(r->token) && strcmp(peek(r), "(") &&
                   (n = lookup(r, r->token)) && !n->function) {
            w = n->width;
            if (!strcmp(peek(r), ".")) {
                next(r);
                next(r);
                if (is_swizzle(r->token)) {
                    w = strlen(r->token);
                }
            }
        }
    }
    r->p = save;
    snprintf(r->token, sizeof(r->token), "%s", token);
    return w;
}

/*
 * One statement or declaration, to its ';' or '{'. Returns its cost; "end"
 * is the token that ended it. Operations count as wide as their widest
 * operand, where that is known, else as the statement.
 */
static float statement(Parser *r, const char *first, int width, char *end)
{
    float cost = 0;
    char prev[64] = "";
    int parens = 0, last = 0, pending = 0;
    int widths[MAX_DEPTH];
    char token[64];

    snprintf(token, sizeof(token), "%s", first);
    for (;;) {
        Name *n;
        int columns;

        if ((!strcmp(token, ";") && !parens) || (!strcmp(token, "{") && !parens) ||
            (!strcmp(token, "}") && !parens) || !token[0]) {
            strcpy(end, token);
            return cost;
        }
        if (!strcmp(token, "(")) {
            if (parens < MAX_DEPTH) {
                widths[parens] = pending;
            }
            parens++;
            pending = 0;
        } else if (!strcmp(token, ")")) {
            parens--;
            if (parens >= 0 && parens < MAX_DEPTH && widths[parens]) {
                last = widths[parens];
            }
        } else if (!strcmp(token, "discard")) {
            r->out->discards = true;
        } else if (!strcmp(prev, ".") && is_swizzle(token)) {
            last = strlen(token);
        } else if (isdigit((unsigned char)token[0])) {
            last = 1;
        } else if (strchr("+-/", token[0]) && token[1] != '+' &&
                   token[1] != '-' && prev[0] &&
                   (is_name(prev) || isdigit((unsigned char)prev[0]) ||
                    !strcmp(prev, ")") || !strcmp(prev, "]"))) {
            /* binary operator, or "+=" and the like */
            int right = token[1] == '=' ? width : operand_width(r);
            int w = last ? last : width;

            w = right > w ? right : w;
            cost += clocks(r, 1, w);
        } else if (token[0] == '*') {
            Name *left = is_name(prev) ? lookup(r, prev) : NULL;
            const char *right = peek(r);
            Name *rn = is_name(right) ? lookup(r, right) : NULL;

            if (left && left->columns) {
                /* a matrix times a vector or matrix: dot products */
                cost += clocks(r, left->columns, rn && rn->columns
                                                 ? left->width
                                                 : left->columns);
            } else if (rn && rn->columns) {
                cost += clocks(r, 1, rn->width);
            } else {
                int rw = token[1] == '=' ? width : operand_width(r);
                int w = last ? last : width;

                w = rw > w ? rw : w;
                cost += clocks(r, 1, w);
            }
        } else if (!strcmp(token, "<") || !strcmp(token, ">") ||
                   !strcmp(token, "<=") || !strcmp(token, ">=") ||
                   !strcmp(token, "==") || !strcmp(token, "!=") ||
                   !strcmp(token, "&&") || !strcmp(token, "||") ||
                   !strcmp(token, "?")) {
            cost += 1;
        } else if (is_name(token) && !strcmp(peek(r), "(")) {
            bool found = false;

            pending = call_width(r, token);
            for (size_t i = 0; i < sizeof(builtins) / sizeof(*builtins); i++) {
                if (!strcmp(token, builtins[i].name)) {
                    float times = scale(r) > 16 ? 16 : scale(r);

                    if (builtins[i].sample) {
                        r->out->samples += times;
                        if (!direct_read(r)) {
                            r->out->dependent += times;
                            cost += 1;
                        }
                    } else {
                        /* fixed, or for each component; half precision
                           is about twice as fast */
                        cost += (builtins[i].cost < 0 ? -builtins[i].cost
                                                      : builtins[i].cost *
                                                        width) *
                                (r->half ? 0.5f : 1);
                    }
                    found = true;
                    break;
                }
            }
            if (!found && (n = lookup(r, token)) && n->function) {
                cost += n->cost;
            } else if (!found && type_of(token, &columns) < 0) {
                cost += 2;      /* not known */
            }
        } else if (is_name(token)) {
            n = lookup(r, token);
            last = n && !n->function && n->width ? n->width : width;
        }
        snprintf(prev, sizeof(prev), "%s", token);
        if (!next(r)) {
            token[0] = 0;
        } else {
            snprintf(token, sizeof(token), "%s", r->token);
        }
    }
}

/* Declarations after a type: "a, b[2], c = ...", and what they cost */
static float declarations(Parser *r, int width, int columns, bool varying)
{
    float cost = 0;

    while (next(r)) {
        if (is_name(r->token)) {
            Name *n = declare(r, r->token, width, columns);
            int size = 1;

            if (!strcmp(peek(r), "[")) {
                next(r);
                next(r);
                size = atoi(r->token) > 0 ? atoi(r->token) : 1;
                next(r);
            }
            if (n) {
                n->width = width;
                n->varying = varying;
            }
            if (varying && r->fragment) {
                r->out->varyings += width * size;
            }
        } else if (!strcmp(r->token, ";")) {
            return cost;
        } else if (!strcmp(r->token, "=")) {
            char end[64];

            next(r);
            cost += statement(r, r->token, width, end);
            if (!strcmp(end, ";")) {
                return cost;
            }
        }
    }
    return cost;
}

/* A loop's count, when its header reads "for (int i = A; i < B; i++)" */
static float loop_count(Parser *r)
{
    const char *p = r->p;
    char token[64];
    float from = 0, to = 4;
    int depth = 0;
    char compare[4] = "";

    snprintf(token, sizeof(token), "%s", r->token);
    while (next(r)) {
        if (!strcmp(r->token, "(")) {
            depth++;
        } else if (!strcmp(r->token, ")") && !--depth) {
            break;
        } else if (!strcmp(r->token, "=") && !compare[0]) {
            next(r);
            from = atof(r->token);
        } else if (!compare[0] && (!strcmp(r->token, "<") ||
                                   !strcmp(r->token, "<="))) {
            strcpy(compare, r->token);
            next(r);
            to = isdigit((unsigned char)r->token[0]) ? atof(r->token)
                                                     : from + 4;
            to += !strcmp(compare, "<=");
        }
    }
    r->p = p;
    snprintf(r->token, sizeof(r->token), "%s", token);
    return to - from > 0 ? to - from : 1;
}

void pvr_shader_analyse(const char *source, bool fragment, ShaderInfo *out)
{
    Parser *r = calloc(1, sizeof(*r));
    Name *function = NULL;
    float total = 0;
    int width = 0, columns;
    bool varying = false;

    memset(out, 0, sizeof(*out));
    r->p = source;
    r->out = out;
    r->fragment = fragment;
    r->half = false;            /* vertex shaders are highp; fragment
                                   shaders must say */
    while (next(r)) {
        int w;
        char end[64];
        float cost;

        if (!strcmp(r->token, "varying")) {
            varying = true;
            continue;
        }
        if (!strcmp(r->token, "precision")) {
            next(r);
            if (!strcmp(peek(r), "float")) {
                r->half = strcmp(r->token, "highp");
            }
            continue;
        }
        if (is_qualifier(r->token)) {
            continue;
        }
        if (!strcmp(r->token, "struct")) {
            /* members are not followed; a struct counts as a vec4 */
            while (next(r) && strcmp(r->token, "}")) {
            }
            continue;
        }
        if ((w = type_of(r->token, &columns)) >= 0) {
            const char *name = peek(r);

            if (is_name(name) && r->depth == 0) {
                const char *save = r->p;
                char type[64];

                snprintf(type, sizeof(type), "%s", r->token);
                next(r);
                if (!strcmp(peek(r), "(")) {
                    /* a function: its body is costed on its own */
                    function = declare(r, r->token, w, columns);
                    if (function) {
                        function->function = true;
                    }
                    while (next(r) && strcmp(r->token, ")")) {
                        int pw, pc;

                        if ((pw = type_of(r->token, &pc)) >= 0 &&
                            is_name(peek(r))) {
                            next(r);
                            declare(r, r->token, pw, pc);
                        }
                    }
                    if (!strcmp(peek(r), ";")) {
                        next(r);        /* only a prototype */
                        function = NULL;
                    }
                    width = w;
                    varying = false;
                    continue;
                }
                r->p = save;
                declarations(r, w, columns, varying);
                varying = false;
                continue;
            }
            if (is_name(name)) {
                cost = declarations(r, w ? w : 1, columns, false) * scale(r);
                if (function) {
                    function->cost += cost;
                    if (!strcmp(function->name, "main")) {
                        total += cost;
                    }
                }
                continue;
            }
        }
        varying = false;
        if (!strcmp(r->token, "{")) {
            if (r->depth < MAX_DEPTH) {
                r->multiplier[r->depth] = 1;
            }
            r->depth++;
            continue;
        }
        if (!strcmp(r->token, "}")) {
            if (r->depth > 0) {
                r->depth--;
            }
            if (!r->depth && function) {
                function = NULL;
            }
            continue;
        }
        if (!strcmp(r->token, "for") || !strcmp(r->token, "while")) {
            char word[64];
            float n;

            snprintf(word, sizeof(word), "%s", r->token);
            n = !strcmp(word, "for") ? loop_count(r) : 4;
            /* the header is taken to be unrolled away; the body counts
               as one more level */
            statement(r, word, 1, end);
            cost = 0;
            if (!strcmp(end, "{") && r->depth < MAX_DEPTH) {
                r->multiplier[r->depth] = n;
                r->depth++;
            }
        } else if (!strcmp(r->token, "return")) {
            next(r);
            cost = statement(r, r->token, width ? width : 1, end) * scale(r);
        } else {
            char first[64];

            snprintf(first, sizeof(first), "%s", r->token);
            w = statement_width(r, first);
            cost = statement(r, first, w, end) * scale(r);
            if (!strcmp(end, "{") && r->depth < MAX_DEPTH) {
                r->multiplier[r->depth++] = 1;
            }
        }
        if (function) {
            function->cost += cost;
            if (!strcmp(function->name, "main")) {
                total += cost;
            }
        }
        if (!strcmp(end, "}") && r->depth > 0) {
            r->depth--;
            if (!r->depth) {
                function = NULL;
            }
        }
    }
    if (fragment && strstr(source, "gl_FragColor")) {
        total += 1;             /* packing the colour */
    }
    out->instructions = total < 1 ? 1 : (int)(total + 0.5f);
    out->varying_rows = (out->varyings + 3) / 4;    /* packed tightly */
    free(r);
}
