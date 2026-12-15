/*
 * Functions that GCC's static C++ library takes from glibc, but that Maemo 5's
 * glibc 2.5 does not have. Linked into a program, these take precedence over
 * the versions of the toolchain's newer glibc, which the phone would refuse.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* In librt until glibc 2.17 */
int clock_gettime(clockid_t clock, struct timespec *ts)
{
    return syscall(SYS_clock_gettime, clock, ts);
}

/* glibc 2.17 */
char *secure_getenv(const char *name)
{
    return getuid() == geteuid() && getgid() == getegid() ? getenv(name) : NULL;
}

/* glibc 2.6; Linux has it since 2.6.22 */
int utimensat(int dir, const char *path, const struct timespec times[2],
              int flags)
{
    return syscall(SYS_utimensat, dir, path, times, flags);
}
