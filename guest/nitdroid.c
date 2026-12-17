/*
 * First process for NITDroid, Android for the N900 (tools/mknitdroid.py).
 *
 * Does the work of the boot menu that starts it on a real phone: loads the
 * kernel modules listed in /modules, mounts Android's partition of the eMMC
 * and, within it, Maemo's file system, whose battery and power services
 * NITDroid uses. Our OpenGL ES (egl_android.c) takes the place of the driver
 * for the real GPU.
 *
 * Kernel command line:
 *   N900_SHELL=1   root shell on the first UART (QEMU's second -serial)
 */

#include "sys.h"

#define MS_NOATIME 1024

static char buffer[1024 * 1024];

static void print(const char *s)
{
    long len = 0;

    while (s[len]) {
        len++;
    }
    SYS(write, 1, s, len, 0, 0);
}

static void report(const char *what, long err)
{
    char number[] = ": error 000\n";

    if (err < 0) {
        number[8] += -err / 100 % 10;
        number[9] += -err / 10 % 10;
        number[10] += -err % 10;
    }
    print("nitdroid: ");
    print(what);
    print(err < 0 ? number : "\n");
}

static int is(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static long read_file(const char *path, char *buf, long size)
{
    long fd = SYS(open, path, 0, 0, 0, 0);
    long len = 0, n;

    if (fd < 0) {
        return fd;
    }
    while ((n = SYS(read, fd, buf + len, size - len, 0, 0)) > 0) {
        len += n;
    }
    SYS(close, fd, 0, 0, 0, 0);
    return len;
}

/* Lines of "file parameters" */
static void load_modules(void)
{
    static char list[4096];
    long len = read_file("/modules", list, sizeof(list) - 1);

    for (char *p = list; p < list + len;) {
        char *path = p, *parameters;
        long size;

        while (*p != ' ') {
            p++;
        }
        *p++ = 0;
        parameters = p;
        while (*p != '\n') {
            p++;
        }
        *p++ = 0;
        size = read_file(path, buffer, sizeof(buffer));
        report(path, SYS(init_module, buffer, size, parameters, 0, 0));
    }
}

/* The devices take a moment to appear */
static void mount(const char *source, const char *dir, const char *type,
                  const char *options)
{
    long err;

    for (int i = 0; i < 50; i++) {
        err = SYS(mount, source, dir, type, MS_NOATIME, options);
        if (!err) {
            break;
        }
        sleep_ms(100);
    }
    report(source, err);
}

static void copy(const char *source, const char *dest)
{
    long len = read_file(source, buffer, sizeof(buffer));
    long fd = SYS(open, dest, O_WRONLY | O_CREAT, 0644, 0, 0);

    SYS(write, fd, buffer, len, 0, 0);
    SYS(close, fd, 0, 0, 0, 0);
}

/*
 * Cover Android's directory of OpenGL ES drivers. This goes through a tmpfs
 * because files of the initramfs itself cannot be mounted elsewhere.
 */
static void cover_drivers(void)
{
    static const char dir[] = "/root/system/lib/egl";

    SYS(mount, "tmpfs", "/stage", "tmpfs", 0, "mode=755");
    copy("/egl/egl.cfg", "/stage/egl.cfg");
    copy("/egl/libGLES_n900.so", "/stage/libGLES_n900.so");
    /* Keep the software renderer, for when ours does not work */
    copy("/egl/egl.cfg", "/stage/libGLES_android.so");
    SYS(mount, "/root/system/lib/egl/libGLES_android.so",
        "/stage/libGLES_android.so", 0, MS_BIND, 0);
    report(dir, SYS(mount, "/stage", dir, 0, MS_MOVE, 0));
}

/*
 * Keep the kernel from suspending when the screen is off. The driver for the
 * DSP, which is not emulated, takes forever then, and the kernel panics.
 */
static void stay_awake(void)
{
    static const char name[] = "emulator";
    long fd, err;

    SYS(mount, "sysfs", "/sys", "sysfs", 0, 0);
    fd = SYS(open, "/sys/power/wake_lock", O_WRONLY, 0, 0, 0);
    err = SYS(write, fd, name, sizeof(name) - 1, 0, 0);
    SYS(close, fd, 0, 0, 0, 0);
    report("wake lock", err);
}

static void debug_shell(char **envp)
{
    static char *const argv[] = { "/system/bin/sh", "-i", 0 };
    long fd;

    if (SYS(fork, 0, 0, 0, 0, 0)) {
        return;
    }
    /* Android's init fills /dev */
    while ((fd = SYS(open, "/dev/ttyS0", O_RDWR, 0, 0, 0)) < 0) {
        sleep_ms(500);
    }
    for (int i = 0; i < 3; i++) {
        SYS(dup2, fd, i, 0, 0, 0);
    }
    SYS(execve, argv[0], argv, envp, 0, 0);
    SYS(exit, 1, 0, 0, 0, 0);
}

__attribute__((used)) void start(long *sp)
{
    static char *const argv[] = { "/init", 0 };
    char **envp = (char **)sp + 1 + sp[0] + 1;

    load_modules();
    stay_awake();
    mount("/dev/mmcblk0p2", "/root", "ext3", "");
    mount("ubi0:rootfs", "/root/mnt/initfs", "ubifs",
          "bulk_read,no_chk_data_crc");
    cover_drivers();
    SYS(chdir, "/root", 0, 0, 0, 0);
    SYS(mount, ".", "/", 0, MS_MOVE, 0);
    SYS(chroot, ".", 0, 0, 0, 0);
    SYS(chdir, "/", 0, 0, 0, 0);
    for (char **e = envp; *e; e++) {
        if (is(*e, "N900_SHELL=1")) {
            debug_shell(envp);
        }
    }
    SYS(execve, argv[0], argv, envp, 0, 0);
    print("nitdroid: cannot run Android's /init\n");
    for (;;) {
        sleep_ms(1000000);
    }
}

asm(".globl _start\n_start: mov r0, sp\n bl start\n");
