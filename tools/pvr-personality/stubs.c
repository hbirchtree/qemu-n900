/*
 * Every OpenGL ES 2 call goes to the host's, unless gles.c has its own.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "pvr.h"

#define CALL(ret, name, params, args) \
    __attribute__((weak)) ret name params { return host.name args; }
#include "gl_calls.h"
#undef CALL
