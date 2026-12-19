/*
 * Every EGL call goes to the host's, unless egl.c has its own.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "pvr.h"

#define CALL(ret, name, params, args) \
    __attribute__((weak)) ret name params { pvr_load(); return host.name args; }
#include "egl_calls.h"
#undef CALL
