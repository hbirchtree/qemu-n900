/*
 * First process of the N900 guest overlay.
 *
 * Mounts the unmodified Maemo root filesystem, bind-mounts replacement files
 * over it as listed in /overlay.list, and hands over to Maemo's own init.
 * The flash contents are never changed.
 *
 * Freestanding: current toolchains' libc does not run on Linux 2.6.28.
 *
 * Kernel command line:
 *   N900_SHELL=1   root shell on the first UART (QEMU's second -serial)
 *   N900_SSH=1     start the SSH server from guest/opt
 *   N900_SHARE=rw  mount the directory that the host shares; ro: only to read
 *   N900_REAL_GPU=1, N900_REAL_WIFI=1
 *                  leave Maemo's own drivers for these alone
 */

#include "sys.h"

static void print(const char *s)
{
    long len = 0;

    while (s[len]) {
        len++;
    }
    SYS(write, 1, s, len, 0, 0);
}

static void print_number(long n)
{
    char buf[12];
    int i = sizeof(buf) - 1;

    buf[i] = 0;
    do {
        buf[--i] = '0' + n % 10;
        n /= 10;
    } while (n && i);
    print(buf + i);
}

static void copy_string(char *dst, const char *src)
{
    while ((*dst++ = *src++)) {
    }
}

static int starts_with(const char *s, const char *prefix)
{
    while (*prefix) {
        if (*s++ != *prefix++) {
            return 0;
        }
    }
    return 1;
}

/* @src is relative to the directory open as @dir, unless it is absolute */
static long copy_file(long dir, const char *src, const char *dst)
{
    static char buf[16384];
    long in = SYS(openat, dir, src, 0, 0, 0);
    long out = SYS(open, dst, O_WRONLY | O_CREAT, 0755, 0, 0);
    long len;

    if (out < 0) {
        return out;
    }
    while ((len = SYS(read, in, buf, sizeof(buf), 0, 0)) > 0) {
        SYS(write, out, buf, len, 0, 0);
    }
    SYS(close, in, 0, 0, 0, 0);
    SYS(close, out, 0, 0, 0, 0);
    return 0;
}

/*
 * Linux refuses bind mounts from the initramfs itself, so copy each file to
 * a tmpfs. Returns its path there.
 */
static const char *stage(const char *src)
{
    static char path[] = "/stage/00";
    static int n;

    path[7] = '0' + n / 10;
    path[8] = '0' + n++ % 10;
    copy_file(-1, src, path);
    return path;
}

/*
 * Make it possible to add files to a directory of the firmware: hide it
 * behind a file system in memory with copies of its files. Meant for small
 * directories without subdirectories. @path ends with the name of a new file.
 */
static void open_directory(char *path)
{
    static char entries[4096];
    static char last[256];
    int end = 0, same = 1;
    long dir, len;

    for (int i = 0; path[i]; i++) {
        if (path[i] == '/') {
            end = i;
        }
    }
    for (int i = 0; i <= end; i++) {
        same &= last[i] == path[i];
        last[i] = path[i];
    }
    if (same) {
        return;
    }
    last[end] = 0;
    dir = SYS(open, last, 0, 0, 0, 0); /* stays valid below the new mount */
    SYS(mount, "ramfs", last, "ramfs", 0, "mode=755");
    last[end] = '/';
    while ((len = SYS(getdents64, dir, entries, sizeof(entries), 0, 0)) > 0) {
        for (long pos = 0; pos < len;) {
            /* Inode number, offset, record length, type, name */
            char *e = entries + pos, *name = e + 19;
            int i = end + 1;

            pos += *(unsigned short *)(e + 16);
            if (name[0] == '.') {
                continue;
            }
            while (*name && i < 255) {
                last[i++] = *name++;
            }
            last[i] = 0;
            copy_file(dir, e + 19, last);
        }
    }
    SYS(close, dir, 0, 0, 0, 0);
}

/*
 * Cover a file that a package may install later, as soon as it appears.
 * Called with the Maemo root file system as working directory, while the root
 * directory still is the initramfs. @path is relative to the former.
 */
static void wait_for_file(const char *staged, const char *path)
{
    static char events[4096];
    static char dir[256];
    int end = 0;
    long fd;

    if (SYS(fork, 0, 0, 0, 0, 0)) {
        return;
    }
    for (int i = 0; path[i] && i < 255; i++) {
        dir[i] = path[i];
        if (path[i] == '/') {
            end = i;
        }
    }
    dir[end] = 0;
    fd = SYS(inotify_init, 0, 0, 0, 0, 0);
    SYS(inotify_add_watch, fd, dir, 0x80 /* IN_MOVED_TO */, 0, 0);
    while (SYS(mount, staged, path, 0, MS_BIND, 0)) {
        if (SYS(read, fd, events, sizeof(events), 0, 0) <= 0) {
            break;
        }
    }
    SYS(exit, 0, 0, 0, 0, 0);
}

/* A file to wait for */
static char late_source[16];
static char late_path[256];

static void apply_overlay(int real_gpu, int real_wifi)
{
    static char list[4096];
    static char path[256] = "/root";
    long fd = SYS(open, "/overlay.list", 0, 0, 0, 0);
    long len = fd < 0 ? 0 : SYS(read, fd, list, sizeof(list) - 1, 0, 0);

    SYS(mount, "tmpfs", "/stage", "tmpfs", 0, "mode=755");

    /*
     * Lines of "source destination". A plus sign before the destination marks
     * files that the firmware does not have, a question mark one that a
     * package brings. Before the source, G and W are for lines that only apply
     * with Maemo's own GPU and Wi-Fi drivers, g and w for those without.
     */
    for (char *p = list; p < list + len;) {
        char *src = p, *dst;
        int i = 5, wanted = 1;
        long err;

        if (*src != '/') {
            wanted = *src == (real_gpu ? 'G' : 'g') ||
                     *src == (real_wifi ? 'W' : 'w');
            src++;
        }

        while (*p && *p != ' ') {
            p++;
        }
        *p++ = 0;
        dst = p;
        while (*p && *p != '\n') {
            p++;
        }
        *p++ = 0;
        if (!wanted) {
            continue;
        }
        for (const char *d = dst + (*dst != '/'); *d && i < 255; d++) {
            path[i++] = *d;
        }
        path[i] = 0;
        if (*dst == '+') {
            open_directory(path);
            err = copy_file(-1, src, path);
        } else if (*dst == '?') {
            copy_string(late_source, stage(src));
            copy_string(late_path, path + 6); /* without "/root/" */
            err = 0;
        } else {
            err = SYS(mount, stage(src), path, 0, MS_BIND, 0);
        }
        print("overlay: ");
        print(dst);
        if (err) {
            print(": error ");
            print_number(-err);
        }
        print("\n");
    }
}

/*
 * Libraries to load into every program are listed in /etc/ld.so.preload. The
 * firmware has no such file, and making one would change the phone's storage.
 * So let the dynamic linker look in /srv, which is ours: change the path in a
 * copy of it.
 */
static void preload_list(void)
{
    static const char path[] = "/etc/ld.so.preload";
    static char copy[256 * 1024];
    const char *staged = stage("/overlay.list"); /* any file, replaced here */
    long fd = SYS(open, "/root/lib/ld-2.5.so", 0, 0, 0, 0);
    long len = fd < 0 ? 0 : SYS(read, fd, copy, sizeof(copy), 0, 0);
    int found = 0;

    for (long i = 0; i + (long)sizeof(path) <= len; i++) {
        unsigned int n = 0;

        while (n < sizeof(path) && copy[i + n] == path[n]) {
            n++;
        }
        if (n == sizeof(path)) {
            copy_string(copy + i, "/srv/ld.so.preload");
            found++;
        }
    }
    SYS(close, fd, 0, 0, 0, 0);
    if (found != 1 || len == sizeof(copy)) {
        print("overlay: unknown dynamic linker, no camera or video\n");
        return;
    }
    fd = SYS(open, staged, O_WRONLY | O_CREAT, 0755, 0, 0);
    SYS(write, fd, copy, len, 0, 0);
    SYS(close, fd, 0, 0, 0, 0);
    SYS(mount, staged, "/root/lib/ld-2.5.so", 0, MS_BIND, 0);
}

static void debug_shell(char **envp)
{
    static char *const argv[] = { "/bin/sh", "-i", 0 };
    static const char tty[] = "/dev/ttyS0";
    long fd;

    if (SYS(fork, 0, 0, 0, 0, 0)) {
        return;
    }
    /* Maemo mounts a fresh /dev early on; wait until that has happened */
    sleep_ms(4000);
    for (;;) {
        while ((fd = SYS(open, tty, O_RDWR, 0, 0, 0)) < 0) {
            sleep_ms(500);
        }
        if (!SYS(fork, 0, 0, 0, 0, 0)) {
            SYS(setsid, 0, 0, 0, 0, 0);
            SYS(ioctl, fd, 0x540e /* TIOCSCTTY */, 0, 0, 0);
            SYS(dup2, fd, 0, 0, 0, 0);
            SYS(dup2, fd, 1, 0, 0, 0);
            SYS(dup2, fd, 2, 0, 0, 0);
            SYS(execve, argv[0], argv, envp, 0, 0);
            SYS(exit, 1, 0, 0, 0, 0);
        }
        SYS(close, fd, 0, 0, 0, 0);
        for (;;) {
            sleep_ms(1000000);
        }
    }
}

__attribute__((used)) void start(long *sp)
{
    static char *const argv[] = { "/sbin/preinit", 0 };
    char **envp = (char **)sp + 1 + sp[0] + 1;
    int shell = 0, ssh = 0, shared = 0, read_only = 0, gpu = 0, wifi = 0;

    for (char **e = envp; *e; e++) {
        shell |= starts_with(*e, "N900_SHELL=1");
        ssh |= starts_with(*e, "N900_SSH=1");
        shared |= starts_with(*e, "N900_SHARE=");
        read_only |= starts_with(*e, "N900_SHARE=ro");
        gpu |= starts_with(*e, "N900_REAL_GPU=1");
        wifi |= starts_with(*e, "N900_REAL_WIFI=1");
    }

    /* Retry in case UBI is still attaching */
    for (int i = 0; i < 20; i++) {
        if (!SYS(mount, "ubi0:rootfs", "/root", "ubifs", 0,
                 "bulk_read,no_chk_data_crc")) {
            break;
        }
        sleep_ms(100);
    }
    apply_overlay(gpu, wifi);
    preload_list();
    SYS(chdir, "/root", 0, 0, 0, 0);
    if (late_source[0]) {
        wait_for_file(late_source, late_path);
    }
    opt(ssh, envp);
    if (SYS(mount, ".", "/", 0, MS_MOVE, 0) || SYS(chroot, ".", 0, 0, 0, 0)) {
        print("overlay: cannot switch to the Maemo root filesystem\n");
    }
    SYS(chdir, "/", 0, 0, 0, 0);
    if (shell) {
        debug_shell(envp);
    }
    keyboard();
    if (shared) {
        share(read_only, envp);
    }
    SYS(execve, argv[0], argv, envp, 0, 0);
    print("overlay: cannot run /sbin/preinit\n");
    for (;;) {
        sleep_ms(1000000);
    }
}

asm(".globl _start\n_start: mov r0, sp\n bl start\n");
