#!/usr/bin/env python3
"""Generate both ends of the OpenGL ES forwarding from one description.

    gles_api.py guest  > gles_stubs.c
    gles_api.py header > gpu_ops.h
    gles_api.py host   > ../qemu/hw/arm/n900_gles_api.c.inc

Each line reads "return-type name(parameters)". Parameter kinds:
    i   32-bit integer, enum, boolean or object name
    f   float
    s   NUL-terminated string, read by the host
    <X  memory read by the host, X bytes; NULL is passed on
    >X  memory written by the host, X bytes; NULL is passed on
In size expressions aN is parameter number N, counted from zero, and
gles_count(pname) the number of values of a parameter of OpenGL ES 1.1.

Functions with client-side state or unusual parameters are written by hand
in gles.c, gles1.c, gles2.c (guest) and n900_gles.c (host) and listed under
MANUAL.
"""
import re
import sys
import zlib

# Functions of both versions
COMMON = """
v glActiveTexture(i)
v glBindTexture(i,i)
v glBlendFunc(i,i)
v glBufferData(i,i,<a1,i)
v glBufferSubData(i,i,i,<a2)
v glClear(i)
v glClearColor(f,f,f,f)
v glClearDepthf(f)
v glClearStencil(i)
v glColorMask(i,i,i,i)
v glCopyTexImage2D(i,i,i,i,i,i,i,i)
v glCopyTexSubImage2D(i,i,i,i,i,i,i,i)
v glCullFace(i)
v glDeleteTextures(i,<a0*4)
v glDepthFunc(i)
v glDepthMask(i)
v glDepthRangef(f,f)
v glDisable(i)
v glEnable(i)
v glFlush()
v glFrontFace(i)
v glGenBuffers(i,>a0*4)
v glGetBufferParameteriv(i,i,>4)
i glGetError()
v glGetTexParameterfv(i,i,>gles_count(a1)*4)
v glGetTexParameteriv(i,i,>gles_count(a1)*4)
v glHint(i,i)
i glIsBuffer(i)
i glIsEnabled(i)
i glIsTexture(i)
v glLineWidth(f)
v glPolygonOffset(f,f)
v glSampleCoverage(f,i)
v glScissor(i,i,i,i)
v glStencilFunc(i,i,i)
v glStencilMask(i)
v glStencilOp(i,i,i)
v glTexParameterf(i,i,f)
v glTexParameterfv(i,i,<gles_count(a1)*4)
v glTexParameteri(i,i,i)
v glTexParameteriv(i,i,<gles_count(a1)*4)
v glViewport(i,i,i,i)
"""

ES2 = """
v glAttachShader(i,i)
v glBindAttribLocation(i,i,s)
v glBindRenderbuffer(i,i)
v glBlendColor(f,f,f,f)
v glBlendEquation(i)
v glBlendEquationSeparate(i,i)
v glBlendFuncSeparate(i,i,i,i)
v glBindFramebuffer(i,i)
i glCheckFramebufferStatus(i)
v glCompileShader(i)
i glCreateProgram()
i glCreateShader(i)
v glDeleteFramebuffers(i,<a0*4)
v glDeleteProgram(i)
v glDeleteRenderbuffers(i,<a0*4)
v glDeleteShader(i)
v glDetachShader(i,i)
v glFramebufferRenderbuffer(i,i,i,i)
v glFramebufferTexture2D(i,i,i,i,i)
v glGenerateMipmap(i)
v glGenFramebuffers(i,>a0*4)
v glGenRenderbuffers(i,>a0*4)
v glGetActiveAttrib(i,i,i,>4,>4,>4,>a2)
v glGetActiveUniform(i,i,i,>4,>4,>4,>a2)
v glGetAttachedShaders(i,i,>4,>a1*4)
i glGetAttribLocation(i,s)
v glGetFramebufferAttachmentParameteriv(i,i,i,>4)
v glGetProgramiv(i,i,>4)
v glGetProgramInfoLog(i,i,>4,>a1)
v glGetRenderbufferParameteriv(i,i,>4)
v glGetShaderiv(i,i,>4)
v glGetShaderInfoLog(i,i,>4,>a1)
v glGetShaderPrecisionFormat(i,i,>8,>4)
v glGetShaderSource(i,i,>4,>a1)
i glGetUniformLocation(i,s)
i glIsFramebuffer(i)
i glIsProgram(i)
i glIsRenderbuffer(i)
i glIsShader(i)
v glLinkProgram(i)
v glReleaseShaderCompiler()
v glRenderbufferStorage(i,i,i,i)
v glStencilFuncSeparate(i,i,i,i)
v glStencilMaskSeparate(i,i)
v glStencilOpSeparate(i,i,i,i)
v glUniform1f(i,f)
v glUniform2f(i,f,f)
v glUniform3f(i,f,f,f)
v glUniform4f(i,f,f,f,f)
v glUniform1i(i,i)
v glUniform2i(i,i,i)
v glUniform3i(i,i,i,i)
v glUniform4i(i,i,i,i,i)
v glUniform1fv(i,i,<a1*4)
v glUniform2fv(i,i,<a1*8)
v glUniform3fv(i,i,<a1*12)
v glUniform4fv(i,i,<a1*16)
v glUniform1iv(i,i,<a1*4)
v glUniform2iv(i,i,<a1*8)
v glUniform3iv(i,i,<a1*12)
v glUniform4iv(i,i,<a1*16)
v glUniformMatrix2fv(i,i,i,<a1*16)
v glUniformMatrix3fv(i,i,i,<a1*36)
v glUniformMatrix4fv(i,i,i,<a1*64)
v glUseProgram(i)
v glValidateProgram(i)
v glVertexAttrib1f(i,f)
v glVertexAttrib2f(i,f,f)
v glVertexAttrib3f(i,f,f,f)
v glVertexAttrib4f(i,f,f,f,f)
v glVertexAttrib1fv(i,<4)
v glVertexAttrib2fv(i,<8)
v glVertexAttrib3fv(i,<12)
v glVertexAttrib4fv(i,<16)
"""

# The host looks these up when the first OpenGL ES 1.1 context is created
ES1 = """
v glAlphaFunc(i,f)
v glAlphaFuncx(i,i)
v glClearColorx(i,i,i,i)
v glClearDepthx(i)
v glClipPlanef(i,<16)
v glClipPlanex(i,<16)
v glColor4f(f,f,f,f)
v glColor4ub(i,i,i,i)
v glColor4x(i,i,i,i)
v glDepthRangex(i,i)
v glFogf(i,f)
v glFogfv(i,<gles_count(a0)*4)
v glFogx(i,i)
v glFogxv(i,<gles_count(a0)*4)
v glFrustumf(f,f,f,f,f,f)
v glFrustumx(i,i,i,i,i,i)
v glGetClipPlanef(i,>16)
v glGetClipPlanex(i,>16)
v glGetLightfv(i,i,>gles_count(a1)*4)
v glGetLightxv(i,i,>gles_count(a1)*4)
v glGetMaterialfv(i,i,>gles_count(a1)*4)
v glGetMaterialxv(i,i,>gles_count(a1)*4)
v glGetTexEnvfv(i,i,>gles_count(a1)*4)
v glGetTexEnviv(i,i,>gles_count(a1)*4)
v glGetTexEnvxv(i,i,>gles_count(a1)*4)
v glGetTexParameterxv(i,i,>gles_count(a1)*4)
v glLightModelf(i,f)
v glLightModelfv(i,<gles_count(a0)*4)
v glLightModelx(i,i)
v glLightModelxv(i,<gles_count(a0)*4)
v glLightf(i,i,f)
v glLightfv(i,i,<gles_count(a1)*4)
v glLightx(i,i,i)
v glLightxv(i,i,<gles_count(a1)*4)
v glLineWidthx(i)
v glLoadIdentity()
v glLoadMatrixf(<64)
v glLoadMatrixx(<64)
v glLogicOp(i)
v glMaterialf(i,i,f)
v glMaterialfv(i,i,<gles_count(a1)*4)
v glMaterialx(i,i,i)
v glMaterialxv(i,i,<gles_count(a1)*4)
v glMatrixMode(i)
v glMultMatrixf(<64)
v glMultMatrixx(<64)
v glMultiTexCoord4f(i,f,f,f,f)
v glMultiTexCoord4x(i,i,i,i,i)
v glNormal3f(f,f,f)
v glNormal3x(i,i,i)
v glOrthof(f,f,f,f,f,f)
v glOrthox(i,i,i,i,i,i)
v glPointParameterf(i,f)
v glPointParameterfv(i,<gles_count(a0)*4)
v glPointParameterx(i,i)
v glPointParameterxv(i,<gles_count(a0)*4)
v glPointSize(f)
v glPointSizex(i)
v glPolygonOffsetx(i,i)
v glPopMatrix()
v glPushMatrix()
v glRotatef(f,f,f,f)
v glRotatex(i,i,i,i)
v glSampleCoveragex(i,i)
v glScalef(f,f,f)
v glScalex(i,i,i)
v glShadeModel(i)
v glTexEnvf(i,i,f)
v glTexEnvfv(i,i,<gles_count(a1)*4)
v glTexEnvi(i,i,i)
v glTexEnviv(i,i,<gles_count(a1)*4)
v glTexEnvx(i,i,i)
v glTexEnvxv(i,i,<gles_count(a1)*4)
v glTexParameterx(i,i,i)
v glTexParameterxv(i,i,<gles_count(a1)*4)
v glTranslatef(f,f,f)
v glTranslatex(i,i,i)
v glBindFramebufferOES(i,i)
v glBindRenderbufferOES(i,i)
v glBlendEquationOES(i)
v glBlendEquationSeparateOES(i,i)
v glBlendFuncSeparateOES(i,i,i,i)
i glCheckFramebufferStatusOES(i)
v glDeleteFramebuffersOES(i,<a0*4)
v glDeleteRenderbuffersOES(i,<a0*4)
v glDrawTexfOES(f,f,f,f,f)
v glDrawTexfvOES(<20)
v glDrawTexiOES(i,i,i,i,i)
v glDrawTexivOES(<20)
v glDrawTexxOES(i,i,i,i,i)
v glDrawTexxvOES(<20)
v glFramebufferRenderbufferOES(i,i,i,i)
v glFramebufferTexture2DOES(i,i,i,i,i)
v glGenFramebuffersOES(i,>a0*4)
v glGenRenderbuffersOES(i,>a0*4)
v glGenerateMipmapOES(i)
v glGetFramebufferAttachmentParameterivOES(i,i,i,>4)
v glGetRenderbufferParameterivOES(i,i,>4)
i glIsFramebufferOES(i)
i glIsRenderbufferOES(i)
v glRenderbufferStorageOES(i,i,i,i)
"""

MANUAL = """
EglInit EglCreateContext EglDestroyContext EglCreateSurface EglDestroySurface
EglMakeCurrent EglReadSurface EglBindTexImage EglGetOwners EglFreeOwner
EglLoadImage
glBindBuffer glDeleteBuffers glCompressedTexImage2D glCompressedTexSubImage2D
glDisableVertexAttribArray glDrawArrays glDrawElements
glEnableVertexAttribArray glGetBooleanv glGetFloatv glGetIntegerv
glGetUniformfv glGetUniformiv glGetVertexAttribfv glGetVertexAttribiv
glPixelStorei glReadPixels glShaderSource glTexImage2D glTexSubImage2D
glVertexAttribPointer glFinish
glClientActiveTexture glColorPointer glDisableClientState
glEnableClientState glGetFixedv glGetPointerv glNormalPointer
glPointSizePointerOES glTexCoordPointer glVertexPointer
""".split()

# The host's side is simple, but the guest's is in gles.c
MANUAL_GUEST = ["glBindTexture", "glDeleteTextures"]

HEADER = "/* Generated by guest/gles_api.py; do not edit */\n"

COUNT = """\
/* Number of values of a parameter of OpenGL ES 1.1 */
static inline int gles_count(unsigned int pname)
{
    switch (pname) {
    case 0x0b53: /* LIGHT_MODEL_AMBIENT */
    case 0x0b66: /* FOG_COLOR */
    case 0x1200: /* AMBIENT */
    case 0x1201: /* DIFFUSE */
    case 0x1202: /* SPECULAR */
    case 0x1203: /* POSITION */
    case 0x1600: /* EMISSION */
    case 0x1602: /* AMBIENT_AND_DIFFUSE */
    case 0x2201: /* TEXTURE_ENV_COLOR */
    case 0x8b9d: /* TEXTURE_CROP_RECT_OES */
        return 4;
    case 0x1204: /* SPOT_DIRECTION */
    case 0x8129: /* POINT_DISTANCE_ATTENUATION */
        return 3;
    }
    return 1;
}
"""


def parse(api=COMMON + ES2 + ES1):
    for line in api.split("\n"):
        if not line:
            continue
        ret, name, params = re.fullmatch(r"(\w) (\w+)\((.*)\)", line).groups()
        yield ret, name, params.split(",") if params else []


def opcodes():
    names = MANUAL + [name for _, name, _ in parse()]
    with open(__file__, "rb") as f:
        version = zlib.crc32(f.read())
    print("/* Tells whether both ends come from the same description */")
    print(f"#define GPU_API 0x{version:08x}\n")
    print("enum {")
    for i, name in enumerate(names):
        print(f"    OP_{name} = {i + 1},")
    print("};\n")


def guest():
    print(HEADER)
    print('#include "gpu.h"\n')
    print(COUNT)
    guest_stubs(COMMON)
    print("#if GLES != 2\n")
    guest_stubs(ES1)
    print("#endif\n\n#if GLES != 1\n")
    guest_stubs(ES2)
    print("#endif")


def guest_stubs(api):
    for ret, name, params in parse(api):
        if name in MANUAL_GUEST:
            continue
        types = {"f": "float", "i": "unsigned int"}
        decl = ", ".join(f"{types.get(p, 'void *')} a{i}"
                         for i, p in enumerate(params)) or "void"
        print(f"{'unsigned int' if ret == 'i' else 'void'} {name}({decl})\n{{")
        print(f"    GpuCall c = {{ .op = OP_{name} }};\n")
        for i, p in enumerate(params):
            if p == "f":
                print(f"    c.arg[{i}] = gpu_float(a{i});")
            elif p == "i":
                print(f"    c.arg[{i}] = a{i};")
            else:
                if p[0] == ">":
                    print(f"    gpu_prefault(a{i}, {p[1:]});")
                print(f"    c.arg[{i}] = (unsigned long)a{i};")
        print("    gpu_call(&c);")
        if ret == "i":
            print("    return c.ret;")
        print("}\n")


MANUAL_ARGS = {
    "EglInit": "i",
    "EglCreateContext": "iii",
    "EglDestroyContext": "i",
    "EglCreateSurface": "iiii",
    "EglDestroySurface": "i",
    "EglMakeCurrent": "iii",
    "EglReadSurface": "iiiiii",
    "EglBindTexImage": "iiiiii",
    "EglGetOwners": "pi",
    "EglFreeOwner": "i",
    "EglLoadImage": "iiiiiiii",
    "glBindBuffer": "ii",
    "glDeleteBuffers": "ip",
    "glCompressedTexImage2D": "iiiiiiip",
    "glCompressedTexSubImage2D": "iiiiiiiip",
    "glDisableVertexAttribArray": "i",
    "glDrawArrays": "iii",
    "glDrawElements": "iiip",
    "glEnableVertexAttribArray": "i",
    "glGetBooleanv": "ip",
    "glGetFloatv": "ip",
    "glGetIntegerv": "ip",
    "glGetUniformfv": "iip",
    "glGetUniformiv": "iip",
    "glGetVertexAttribfv": "iip",
    "glGetVertexAttribiv": "iip",
    "glPixelStorei": "ii",
    "glReadPixels": "iiiiiip",
    "glShaderSource": "ipi",
    "glTexImage2D": "iiiiiiiip",
    "glTexSubImage2D": "iiiiiiiip",
    "glVertexAttribPointer": "iiiiip",
    "glFinish": "",
    "glClientActiveTexture": "i",
    "glColorPointer": "iiip",
    "glDisableClientState": "i",
    "glEnableClientState": "i",
    "glGetFixedv": "ip",
    "glGetPointerv": "ip",
    "glNormalPointer": "iiip",
    "glPointSizePointerOES": "iiip",
    "glTexCoordPointer": "iiip",
    "glVertexPointer": "iiip",
}


def host():
    print(HEADER)
    opcodes()
    print("static const char *const gles_op_names[] = {")
    for name in MANUAL + [name for _, name, _ in parse()]:
        print(f'    [OP_{name}] = "{name}",')
    print("};\n")
    # For traces: f = float, i = integer, p = guest pointer
    print("static const char *const gles_op_args[] = {")
    for name, args in MANUAL_ARGS.items():
        print(f'    [OP_{name}] = "{args}",')
    for _, name, params in parse():
        kinds = "".join(p if p in "if" else "p" for p in params)
        print(f'    [OP_{name}] = "{kinds}",')
    print("};\n")
    print(COUNT)
    print("/* Functions that only OpenGL ES 1.1 has */\nstatic struct {")
    for ret, name, params in parse(ES1):
        types = ", ".join({"i": "uint32_t", "f": "float"}.get(
            p, "const void *" if p[0] == "<" else "void *")
            for p in params) or "void"
        decl = f"    {'uint32_t' if ret == 'i' else 'void'} (*{name})("
        if len(decl + types) > 77:
            cut = types.rfind(", ", 0, 77 - len(decl)) + 1
            types = types[:cut] + "\n" + " " * 8 + types[cut + 1:]
        print(f"{decl}{types});")
    print("} gles1;\n")
    print("static void gles1_load(void)\n{")
    for _, name, _ in parse(ES1):
        line = f'    gles1.{name} = (void *)eglGetProcAddress("{name}");'
        if len(line) > 79:
            line = line.replace("= ", "=\n        ")
        print(line)
    print("}\n")
    es1 = {name for _, name, _ in parse(ES1)}
    print("static bool gles_dispatch(N900GlesState *s, GpuCall *c)\n{")
    print("    const uint32_t *a = c->arg;\n")
    print("    switch (c->op) {")
    for ret, name, params in parse():
        print(f"    case OP_{name}: {{")
        args, after = [], []
        if name in es1:
            print(f"        if (!gles1.{name}) {{\n"
                  "            return false;\n        }")
        size = lambda e: re.sub(r"a(\d)", r"(size_t)a[\1]", e)
        for i, p in enumerate(params):
            if p == "i":
                args.append(f"a[{i}]")
            elif p == "f":
                args.append(f"gles_float(a[{i}])")
            elif p == "s":
                print(f"        const char *p{i} = gles_string(s, a[{i}]);")
                args.append(f"p{i}")
            elif p[0] == "<":
                print(f"        const void *p{i} = gles_in(s, a[{i}], "
                      f"{size(p[1:])});")
                args.append(f"p{i}")
            else:
                print(f"        void *p{i} = gles_out(s, a[{i}], "
                      f"{size(p[1:])});")
                args.append(f"p{i}")
                after.append(f"        gles_out_done(s, a[{i}], p{i}, "
                             f"{size(p[1:])});")
        if any(p[0] in "s<>" for p in params):
            print("\n        if (s->fault) {\n            return true;\n"
                  "        }")
        call = f"{name}({', '.join(args)});"
        if name in es1:
            call = "gles1." + call
        if ret == "i":
            call = "c->ret = " + call
        indent = "        "
        while len(indent + call) > 79:
            cut = call.rfind(", ", 0, 79 - len(indent)) + 1
            print(indent + call[:cut])
            call = call[cut + 1:]
            indent = "            "
        print(indent + call)
        for line in after:
            print(line)
        print("        return true;\n    }")
    print("    }\n    return false;\n}")


def header():
    print(HEADER)
    opcodes()


if __name__ == "__main__":
    {"guest": guest, "host": host, "header": header}[sys.argv[1]]()
