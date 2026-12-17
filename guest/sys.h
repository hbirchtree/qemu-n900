/* System calls without a C library */

#ifndef N900_GUEST_SYS_H
#define N900_GUEST_SYS_H

#define MS_RDONLY   1
#define MS_BIND     4096
#define MS_MOVE     8192
#define O_WRONLY    1
#define O_RDWR      2
#define O_CREAT     0100
#define S_IFCHR     0020000

enum {
    SYS_exit = 1, SYS_fork = 2, SYS_read = 3, SYS_write = 4, SYS_open = 5,
    SYS_close = 6, SYS_unlink = 10, SYS_execve = 11, SYS_chdir = 12,
    SYS_chmod = 15, SYS_getpid = 20, SYS_mount = 21, SYS_access = 33,
    SYS_kill = 37, SYS_rename = 38,
    SYS_mkdir = 39, SYS_statfs = 99, SYS_wait4 = 114, SYS_init_module = 128,
    SYS_socket = 281, SYS_bind = 282, SYS_connect = 283, SYS_listen = 284,
    SYS_accept = 285, SYS_sendto = 290, SYS_recvfrom = 292,
    SYS_setsockopt = 294, SYS_getsockopt = 295, SYS_poll = 168,
    SYS_rt_sigaction = 174, SYS_dup2 = 63, SYS_setsid = 66, SYS_chroot = 61,
    SYS_ioctl = 54, SYS_nanosleep = 162, SYS_rt_sigprocmask = 175,
    SYS_getdents64 = 217,
    SYS_inotify_init = 316, SYS_inotify_add_watch = 317, SYS_openat = 322,
};

static long syscall5(long n, long a, long b, long c, long d, long e)
{
    register long r7 asm("r7") = n;
    register long r0 asm("r0") = a;
    register long r1 asm("r1") = b;
    register long r2 asm("r2") = c;
    register long r3 asm("r3") = d;
    register long r4 asm("r4") = e;

    asm volatile("svc #0" : "+r"(r0)
                 : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4)
                 : "memory", "cc");
    return r0;
}

static inline long syscall6(long n, long a, long b, long c, long d, long e,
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

#define SYS(n, a, b, c, d, e) \
    syscall5(SYS_##n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e))

static inline void sleep_ms(long ms)
{
    long ts[2] = { ms / 1000, ms % 1000 * 1000000 };

    SYS(nanosleep, ts, 0, 0, 0, 0);
}

/* android_https.c */
void android_https(void);

/* keyboard.c */
void keyboard(void);

/* opt.c */
void opt(int ssh, char **envp);

/* share.c */
void share(int read_only, char **envp);

#endif
