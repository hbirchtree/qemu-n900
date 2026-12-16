/*
 * Devices that a library answers for instead of Linux, see devices.c
 */

#ifndef N900_GUEST_DEVICES_H
#define N900_GUEST_DEVICES_H

#include "libc.h"

typedef uint32_t u32;

/* From the libc below us, for everything that is not such a device */
int __open(const char *path, int flags, ...);
int __open64(const char *path, int flags, ...);
int __close(int fd);
int __fxstatat(int version, int dir, const char *path, void *buf, int flags);
int __fxstatat64(int version, int dir, const char *path, void *buf, int flags);
int *__errno_location(void);
int sched_yield(void);
int gettimeofday(void *tv, void *tz);

enum { EAGAIN = 11, ENOMEM = 12, EINVAL = 22, ETIMEDOUT = 110 };
enum { SYS_read = 3, SYS_dup = 41, SYS_ioctl = 54, SYS_mmap2 = 192,
       SYS_nanosleep = 162, SYS_futex = 240, SYS_timerfd_create = 350, SYS_timerfd_settime = 353 };
#define O_NONBLOCK      04000
#define O_CLOEXEC       02000000
#define MAP_ANONYMOUS   0x20
#define AT_FDCWD        -100

static inline long raw_call(long n, long a, long b, long c, long d, long e,
                            long f)
{
    register long r7 asm("r7") = n;
    register long r0 asm("r0") = a;
    register long r1 asm("r1") = b;
    register long r2 asm("r2") = c;
    register long r3 asm("r3") = d;
    register long r4 asm("r4") = e;
    register long r5 asm("r5") = f;

    asm volatile("svc #0" : "+r"(r0)
                 : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5)
                 : "memory", "cc");
    return r0;
}

static inline void lock(int *l)
{
    while (__sync_lock_test_and_set(l, 1)) {
        sched_yield();
    }
}

static inline void unlock(int *l)
{
    __sync_lock_release(l);
}

/*
 * QEMU writes to the program's memory past Linux's back. So first make sure
 * that the pages are there and belong to this program alone.
 */
static inline void own_pages(u32 address, u32 size)
{
    for (u32 i = 0; i < size; i += 4096 - ((address + i) & 4095)) {
        volatile char *page = (char *)(unsigned long)address + i;

        *page = *page;
    }
}

/*
 * These return a negative error number on failure. They must stay hidden:
 * otherwise they would replace functions of the same name in programs and
 * plug-ins, such as the dsp_open() of gst-dsp.
 */
#pragma GCC visibility push(hidden)

/* camera.c */
int camera_open(int number, int flags);
void camera_close(void);
int camera_ioctl(int fd, u32 request, void *arg);
long camera_map(size_t len, uint64_t offset);

/* dsp.c */
int dsp_open(int flags);
void dsp_close(void);
int dsp_ioctl(u32 request, void *arg);

#pragma GCC visibility pop

#endif
