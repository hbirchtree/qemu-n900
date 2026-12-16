/*
 * Devices for Maemo's programs, without their hardware or drivers
 *
 * This library is loaded into every program (see preload_list in init.c). It
 * takes the place of libc's functions for files, and answers for a few devices
 * itself: the cameras (camera.c) and the video decoder (dsp.c).
 */

#include "devices.h"

enum { NONE, CAMERA, DSP, MAX_FDS = 16 };

static struct {
    int fd;
    int device;
} files[MAX_FDS];
static int files_lock;

/* The convention of libc */
static long result(long r)
{
    if (r < 0 && r > -4096) {
        *__errno_location() = -r;
        return -1;
    }
    return r;
}

static int device_of(int fd)
{
    for (int i = 0; i < MAX_FDS; i++) {
        if (files[i].device && files[i].fd == fd) {
            return files[i].device;
        }
    }
    return NONE;
}

static int add_file(int fd, int device)
{
    lock(&files_lock);
    for (int i = 0; fd >= 0 && i < MAX_FDS; i++) {
        if (!files[i].device) {
            files[i].fd = fd;
            files[i].device = device;
            break;
        }
    }
    unlock(&files_lock);
    return fd;
}

/* Number of the camera that @path stands for, or -1 */
static int camera_number(const char *path)
{
    if (!path || strncmp(path, "/dev/video", 10)) {
        return -1;
    }
    return (path[10] == '0' || path[10] == '1') && !path[11] ? path[10] - '0'
                                                            : -1;
}

/* Returns 0 if @path is not a device of ours, or the result of open() */
static int open_device(const char *path, int flags, int *fd)
{
    int n;

    if (!path || strncmp(path, "/dev/", 5)) {
        return 0;
    }
    n = camera_number(path);
    if (n >= 0) {
        *fd = result(add_file(camera_open(n, flags), CAMERA));
        return 1;
    }
    if (!strcmp(path, "/dev/DspBridge")) {
        *fd = result(add_file(dsp_open(flags), DSP));
        return 1;
    }
    return 0;
}

int open(const char *path, int flags, ...)
{
    va_list args;
    int mode, fd;

    if (open_device(path, flags, &fd)) {
        return fd;
    }
    va_start(args, flags);
    mode = va_arg(args, int);
    va_end(args);
    return __open(path, flags, mode);
}

int open64(const char *path, int flags, ...)
{
    va_list args;
    int mode, fd;

    if (open_device(path, flags, &fd)) {
        return fd;
    }
    va_start(args, flags);
    mode = va_arg(args, int);
    va_end(args);
    return __open64(path, flags, mode);
}

/*
 * The driver makes no device for the front camera without its sensor. Look at
 * the other one instead, for programs that check before they open it.
 */

int __xstat(int version, const char *path, void *buf)
{
    if (camera_number(path) == 1) {
        path = "/dev/video0";
    }
    return __fxstatat(version, AT_FDCWD, path, buf, 0);
}

int __xstat64(int version, const char *path, void *buf)
{
    if (camera_number(path) == 1) {
        path = "/dev/video0";
    }
    return __fxstatat64(version, AT_FDCWD, path, buf, 0);
}

int close(int fd)
{
    int device = device_of(fd);

    if (device) {
        int left = 0;

        lock(&files_lock);
        for (int i = 0; i < MAX_FDS; i++) {
            if (files[i].device && files[i].fd == fd) {
                files[i].device = NONE;
            }
            left |= files[i].device == device;
        }
        unlock(&files_lock);
        if (!left && device == CAMERA) {
            camera_close();
        } else if (!left) {
            dsp_close();
        }
    }
    return __close(fd);
}

int dup(int fd)
{
    int new = raw_call(SYS_dup, fd, 0, 0, 0, 0, 0);

    if (new >= 0 && device_of(fd)) {
        add_file(new, device_of(fd));
    }
    return result(new);
}

int ioctl(int fd, unsigned long request, ...)
{
    va_list args;
    void *arg;

    va_start(args, request);
    arg = va_arg(args, void *);
    va_end(args);
    switch (device_of(fd)) {
    case CAMERA:
        return result(camera_ioctl(fd, request, arg));
    case DSP:
        return result(dsp_ioctl(request, arg));
    }
    return result(raw_call(SYS_ioctl, fd, request, (long)arg, 0, 0, 0));
}

static void *map(void *addr, size_t len, int prot, int flags, int fd,
                 uint64_t offset)
{
    if (!(flags & MAP_ANONYMOUS) && device_of(fd) == CAMERA) {
        return (void *)result(camera_map(len, offset));
    }
    if (offset & 4095) {
        return (void *)result(-EINVAL);
    }
    return (void *)result(raw_call(SYS_mmap2, (long)addr, len, prot, flags, fd,
                                   offset >> 12));
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, long offset)
{
    return map(addr, len, prot, flags, fd, (unsigned long)offset);
}

void *mmap64(void *addr, size_t len, int prot, int flags, int fd,
             long long offset)
{
    return map(addr, len, prot, flags, fd, offset);
}
