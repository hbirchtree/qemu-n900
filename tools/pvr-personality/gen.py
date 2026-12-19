#!/usr/bin/env python3
"""Writes the calls of a Khronos header as X-macro entries:
    python3 gen.py /usr/include/GLES2/gl2.h > gl_calls.h
    python3 gen.py /usr/include/EGL/egl.h > egl_calls.h
EGL stops at version 1.4, which is what Nokia's driver has."""
import re
import sys

name = sys.argv[1].split("/")[-2] + "/" + sys.argv[1].split("/")[-1]
print("/* Made by gen.py from Khronos' %s: the calls as" % name)
print(" * CALL(return type, name, (parameters), (arguments)) */")
for line in open(sys.argv[1]):
    if line.startswith("#ifndef EGL_VERSION_1_5"):
        break
    m = re.match(r"(?:GL_APICALL|EGLAPI) (.+?) ?(?:GL_APIENTRY|EGLAPIENTRY) "
                 r"((?:gl|egl)\w+) \((.*)\);", line)
    if not m:
        continue
    ret, name, params = m.groups()
    args = []
    if params.strip() != "void":
        for p in params.split(","):
            args.append(re.search(r"(\w+)\s*(\[\d*\])?$", p.strip()).group(1))
    print("CALL(%s, %s, (%s), (%s))" % (ret.strip(), name, params,
                                        ", ".join(args)))
