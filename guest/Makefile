# Guest side of the N900 emulation: an initramfs that overlays Maemo's GPU
# libraries. Needs an Arm cross compiler (gcc-arm-linux-gnueabi) and Python.

CROSS   ?= arm-linux-gnueabi-
CC      := $(CROSS)gcc
PYTHON  ?= python3

CFLAGS  := -O2 -g0 -Wall -Werror -std=gnu11 -march=armv7-a -mfpu=neon \
           -mfloat-abi=softfp -marm -ffreestanding -fno-builtin \
           -fno-stack-protector -U_FORTIFY_SOURCE \
           -fno-asynchronous-unwind-tables -fvisibility=default
LIB     := -shared -nostdlib -fPIC -Wl,--hash-style=sysv -Wl,-z,noexecstack

DISPATCH := ../qemu/hw/arm/n900_gles_api.c.inc

all: initramfs.cpio $(DISPATCH)

init: init.c keyboard.c opt.c share.c sys.h
	$(CC) $(CFLAGS) -static -nostdlib -o $@ init.c keyboard.c opt.c share.c \
		-lgcc

true: %: %.c
	$(CC) $(CFLAGS) -static -nostdlib -o $@ $< -lgcc

# For tools/mknitdroid.py
nitdroid: nitdroid.c android_https.c sys.h
	$(CC) $(CFLAGS) -static -nostdlib -o $@ nitdroid.c android_https.c -lgcc

wpa_supplicant: wpa_supplicant.c sys.h
	$(CC) $(CFLAGS) -static -nostdlib -o $@ $< -lgcc

# For its kernel, which knows only a few relocations
android_net.ko: android_net.c
	$(CC) $(filter-out -mfpu=% -mfloat-abi=%,$(CFLAGS)) -mgeneral-regs-only \
		-mfloat-abi=soft -mword-relocations -fno-pic \
		-fno-strict-aliasing -c -o $@ $<

libpvr2d.so: pvr2d.c libc.h
	$(CC) $(CFLAGS) $(LIB) -Wl,-soname,$@ -o $@ $< -lgcc

# One description of the GL functions generates both ends
gpu_ops.h: gles_api.py
	$(PYTHON) $< header > $@

gles_stubs.c: gles_api.py
	$(PYTHON) $< guest > $@

$(DISPATCH): gles_api.py
	$(PYTHON) $< host > $@

# Empty libraries with the names of Maemo's, to record dependencies on them
stubs/%:
	@mkdir -p stubs
	echo | $(CC) -shared -nostdlib -Wl,-soname,$* -o $@ -xc -

libIMGegl.so: gpu.c gpu.h gpu_ops.h libc.h sys.h
	$(CC) $(CFLAGS) $(LIB) -Wl,-soname,$@ -o $@ $< -lgcc

EGL_DEPS := stubs/libX11.so.6 stubs/libXfixes.so.3 stubs/libdl.so.2
libEGL.so: egl.c egl_x11.c libIMGegl.so $(EGL_DEPS) egl.h gpu.h gpu_ops.h libc.h
	$(CC) $(CFLAGS) $(LIB) -Wl,-soname,$@ -o $@ egl.c egl_x11.c \
		-Wl,--no-as-needed libIMGegl.so $(EGL_DEPS) -lgcc

GLES_DEPS := gles.c gles_stubs.c libIMGegl.so gles.h gpu.h gpu_ops.h libc.h
libGLES_CM.so: gles1.c $(GLES_DEPS)
	$(CC) $(CFLAGS) -DGLES=1 $(LIB) -Wl,-soname,$@ -o $@ gles1.c gles.c \
		gles_stubs.c libIMGegl.so -lgcc

libGLESv2.so: gles2.c $(GLES_DEPS)
	$(CC) $(CFLAGS) -DGLES=2 $(LIB) -Wl,-soname,$@ -o $@ gles2.c gles.c \
		gles_stubs.c libIMGegl.so -lgcc

# Everything in one for Android, with tools/mknitdroid.py
ANDROID_SOURCES := gpu.c egl.c egl_android.c gles.c gles1.c gles2.c \
                   gles_stubs.c
ANDROID_DEPS := stubs/libc.so stubs/libdl.so stubs/liblog.so \
                stubs/libhardware.so
libGLES_n900.so: $(ANDROID_SOURCES) $(ANDROID_DEPS) egl.h gles.h gpu.h \
                 gpu_ops.h libc.h sys.h
	$(CC) $(CFLAGS) -DANDROID $(LIB) -Wl,-Bsymbolic -Wl,-soname,$@ -o $@ \
		$(ANDROID_SOURCES) -Wl,--no-as-needed $(ANDROID_DEPS) -lgcc

NOMODEM_DEPS := stubs/libdbus-1.so.3 stubs/libc.so.6
nomodem: nomodem.c $(NOMODEM_DEPS) libc.h
	$(CC) $(CFLAGS) $(LIB) -Wl,-e,_start -o $@ $< -Wl,--no-as-needed \
		$(NOMODEM_DEPS) -lgcc

libicd_network_ethernet.so: icd_ethernet.c libc.h
	$(CC) $(CFLAGS) $(LIB) -Wl,-soname,$@ -o $@ $< -lgcc

# Loaded into every program, so it must not need anything but libc
DEVICES := devices.c camera.c dsp.c
libn900-devices.so: $(DEVICES) devices.h libc.h
	$(CC) $(CFLAGS) $(LIB) -Wl,-soname,$@ -o $@ $(DEVICES) -lgcc

# The authority is made once and is different on every computer
../https/ca.pem:
	../https/https_proxy.py --make-ca

LIBS := libpvr2d.so libIMGegl.so libEGL.so libGLESv2.so \
        libGLES_CM.so libicd_network_ethernet.so libn900-devices.so

# Always made anew: sources.list is optional and may come or go
initramfs.cpio: init true nomodem keyboard-layout https-ca-job ../https/ca.pem gconf-tree.xml \
                 gconf-tree-wifi.xml gconf-path \
                 dnsmasq.conf $(LIBS) mkinitramfs.py FORCE
	$(PYTHON) mkinitramfs.py $@

clean:
	rm -rf init true nomodem nitdroid wpa_supplicant *.ko \
		*.so initramfs.cpio gpu_ops.h gles_stubs.c stubs

.PHONY: all clean FORCE
