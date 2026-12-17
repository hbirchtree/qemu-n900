/*
 * Copies the files from guest/opt to /opt on the phone, which is on its large
 * storage, and starts the SSH server from there. Unlike the rest of the overlay
 * these files would be too large to keep in memory.
 *
 * Runs beside Maemo's init, with the initramfs as root directory and Maemo's
 * root file system as working directory. So absolute paths are in the former
 * and relative ones in the latter.
 */

#include "sys.h"

#define OPT_MOUNTED     " /opt "        /* as in /proc/mounts */
#define SSHD            "/opt/ssh/sshd"

static char buf[2][16384];

static int opt_mounted(void)
{
    long fd = SYS(open, "proc/mounts", 0, 0, 0, 0);
    long len = 0, n;

    while ((n = SYS(read, fd, buf[0] + len, sizeof(buf[0]) - 1 - len,
                    0, 0)) > 0) {
        len += n;
    }
    SYS(close, fd, 0, 0, 0, 0);
    buf[0][len] = 0;
    for (char *p = buf[0]; *p; p++) {
        int i = 0;

        while (OPT_MOUNTED[i] && p[i] == OPT_MOUNTED[i]) {
            i++;
        }
        if (!OPT_MOUNTED[i]) {
            return 1;
        }
    }
    return 0;
}

static int same_contents(const char *a, const char *b)
{
    long fd[2] = { SYS(open, a, 0, 0, 0, 0), SYS(open, b, 0, 0, 0, 0) };
    long len;
    int same = fd[0] >= 0 && fd[1] >= 0;

    while (same) {
        len = SYS(read, fd[0], buf[0], sizeof(buf[0]), 0, 0);
        same = len >= 0 &&
               SYS(read, fd[1], buf[1], sizeof(buf[1]), 0, 0) == len;
        for (long i = 0; same && i < len; i++) {
            same = buf[0][i] == buf[1][i];
        }
        if (!len) {
            break;
        }
    }
    SYS(close, fd[0], 0, 0, 0, 0);
    SYS(close, fd[1], 0, 0, 0, 0);
    return same;
}

/* The new file appears complete or not at all, also if the old one is in use */
static void install(const char *src, const char *dst, long mode)
{
    static const char temporary[] = "opt/.n900-overlay";
    long in, out, len, err = 0;

    if (!same_contents(src, dst)) {
        SYS(unlink, temporary, 0, 0, 0, 0);
        in = SYS(open, src, 0, 0, 0, 0);
        out = SYS(open, temporary, O_WRONLY | O_CREAT, 0600, 0, 0);
        while ((len = SYS(read, in, buf[0], sizeof(buf[0]), 0, 0)) > 0) {
            if (SYS(write, out, buf[0], len, 0, 0) != len) {
                err = 1;        /* no space left */
                break;
            }
        }
        SYS(close, in, 0, 0, 0, 0);
        SYS(close, out, 0, 0, 0, 0);
        if (err || SYS(rename, temporary, dst, 0, 0, 0)) {
            SYS(unlink, temporary, 0, 0, 0, 0);
            return;
        }
    }
    SYS(chmod, dst, mode, 0, 0, 0);
}

static void start_sshd(char **envp)
{
    /* Maemo's own server, if installed, has port 22. See run.sh. */
    static char *const argv[] = { SSHD, "-D", "-p", "2222", 0 };

    if (SYS(chroot, ".", 0, 0, 0, 0)) {
        return;
    }
    SYS(setsid, 0, 0, 0, 0, 0);
    SYS(execve, argv[0], argv, envp, 0, 0);
}

/* Lines of "path mode", with directories before what is in them */
void opt(int ssh, char **envp)
{
    static char list[4096];
    static char src[256] = "/opt/";
    long fd = SYS(open, "/opt.list", 0, 0, 0, 0);
    long len = fd < 0 ? 0 : SYS(read, fd, list, sizeof(list) - 1, 0, 0);

    SYS(close, fd, 0, 0, 0, 0);
    if (len <= 0 || SYS(fork, 0, 0, 0, 0, 0)) {
        return;
    }
    while (!opt_mounted()) {
        sleep_ms(1000);
    }
    for (char *p = list; p < list + len; p++) {
        long mode = 0;
        int i = 5, directory = *p == '/';

        for (p += directory; *p && *p != ' ' && i < 255; p++) {
            src[i++] = *p;
        }
        src[i] = 0;
        while (*++p >= '0' && *p <= '7') {
            mode = mode * 8 + *p - '0';
        }
        if (directory) {
            SYS(mkdir, src + 1, mode, 0, 0, 0);
        } else {
            install(src, src + 1, mode);
            SYS(unlink, src, 0, 0, 0, 0);       /* gives back the memory */
        }
    }
    if (ssh) {
        start_sshd(envp);
    }
    SYS(exit, 0, 0, 0, 0, 0);
}
