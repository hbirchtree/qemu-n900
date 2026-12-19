# The PVR personality: libEGL.so.1 and libGLESv2.so.2 for x86-64 Linux that
# behave like Nokia's SGX530 driver. See README.md.
CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu11 -fPIC -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
OUT ?= build

GLES_OBJS = host.o stubs.o gles.o memory.o timing.o shader.o pvrtc.o
EGL_OBJS = egl_stubs.o egl.o

all: $(OUT)/libGLESv2.so.2 $(OUT)/libEGL.so.1

$(OUT)/%.o: %.c pvr.h state.h gl_calls.h egl_calls.h | $(OUT)
	$(CC) $(CFLAGS) -c -o $@ $<

# Each library needs the other, so that loading either loads both of ours
# before the host's, which have the same names: a later dlopen() by name,
# as SDL does, would otherwise get the host's library that ours opened.
$(OUT)/libEGL.so.1: $(addprefix $(OUT)/,$(EGL_OBJS)) $(OUT)/libGLESv2-first.so
	$(CC) -shared -Wl,-soname,libEGL.so.1 -o $@ $(addprefix $(OUT)/,$(EGL_OBJS)) \
		-Wl,--no-as-needed $(OUT)/libGLESv2-first.so -Wl,-rpath,'$$ORIGIN' -ldl
	ln -sf libEGL.so.1 $(OUT)/libEGL.so

$(OUT)/libGLESv2.so.2: $(addprefix $(OUT)/,$(GLES_OBJS)) $(OUT)/libEGL.so.1
	$(CC) -shared -Wl,-soname,libGLESv2.so.2 -o $@ $(addprefix $(OUT)/,$(GLES_OBJS)) \
		-Wl,--no-as-needed $(OUT)/libEGL.so.1 -Wl,-rpath,'$$ORIGIN' -ldl -lpthread
	ln -sf libGLESv2.so.2 $(OUT)/libGLESv2.so

# libGLESv2 once without libEGL, for libEGL to name
$(OUT)/libGLESv2-first.so: $(addprefix $(OUT)/,$(GLES_OBJS))
	$(CC) -shared -Wl,-soname,libGLESv2.so.2 -o $@ $^ -ldl -lpthread

$(OUT):
	mkdir -p $@

# The call lists come from Khronos' headers; they are kept in git
calls:
	python3 gen.py /usr/include/GLES2/gl2.h > gl_calls.h
	python3 gen.py /usr/include/EGL/egl.h > egl_calls.h

clean:
	rm -rf $(OUT)

.PHONY: all calls clean test

$(OUT)/test: test.c $(OUT)/libGLESv2.so.2 $(OUT)/libEGL.so.1
	$(CC) -O1 -g -Wall -o $@ $< -L$(OUT) -l:libEGL.so.1 -l:libGLESv2.so.2

test: $(OUT)/test
	LD_LIBRARY_PATH=$(OUT) $(OUT)/test
	LD_LIBRARY_PATH=$(OUT) PVR_GPU_SPEED=beaglebone $(OUT)/test
