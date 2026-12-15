/*
 * Mounts the directory that the host shares (see share/nfs_server.py), with
 * the NFS client of Maemo's own kernel. QEMU's user-mode network has the server
 * at 10.0.2.101. The kernel gets the handle of the directory from here, so that
 * no other programs or servers are needed.
 */

#include "sys.h"

#define SHARE           "/home/user/MyDocs/host"
#define MYDOCS          "/home/user/MyDocs "    /* as in /proc/mounts */
#define ROOT_HANDLE     "n900-share-root"       /* 16 bytes with the zero */

#define AF_INET         2
#define SOCK_STREAM     1
#define MS_NOSUID       2
#define MS_NODEV        4

#define NFS_SOFT        0x0001
#define NFS_TCP         0x0040
#define NFS_VER3        0x0080
#define NFS_NONLM       0x0200  /* file locks only within the phone */
#define NFS_NOACL       0x0800

struct address {
    unsigned short family;
    unsigned short port;                /* big endian, like the address */
    unsigned char ip[4];
    char zero[8];
};

#define SERVER { AF_INET, 0x0108, { 10, 0, 2, 101 } }   /* port 2049 */

/* struct nfs_mount_data, version 6 */
static struct {
    int version, fd;
    char old_root[32];
    int flags, rsize, wsize, timeo, retrans;
    int acregmin, acregmax, acdirmin, acdirmax;
    struct address addr;
    char hostname[256];
    int namlen;
    unsigned int bsize;
    struct {
        unsigned short size;
        char data[64];
    } root;
    int pseudoflavor;
    char context[257];
} options = {
    .version = 6,
    /* Give up after a while if the host is gone, instead of hanging */
    .flags = NFS_SOFT | NFS_TCP | NFS_VER3 | NFS_NONLM | NFS_NOACL,
    .rsize = 32768,
    .wsize = 32768,
    .timeo = 100,                       /* 10 seconds */
    .retrans = 2,
    /* Look for changes made on the host after a second or two */
    .acregmin = 1, .acregmax = 2, .acdirmin = 1, .acdirmax = 2,
    .addr = SERVER,
    .hostname = "host",
    .namlen = 255,
    .root = { 16, ROOT_HANDLE },
};

static int mounted(const char *entry)
{
    static char mounts[8192];
    long fd = SYS(open, "/proc/mounts", 0, 0, 0, 0);
    long len = 0, n;

    while ((n = SYS(read, fd, mounts + len, sizeof(mounts) - 1 - len,
                    0, 0)) > 0) {
        len += n;
    }
    SYS(close, fd, 0, 0, 0, 0);
    mounts[len] = 0;
    for (char *p = mounts; *p; p++) {
        int i = 0;

        while (entry[i] && p[i] == entry[i]) {
            i++;
        }
        if (!entry[i]) {
            return 1;
        }
    }
    return 0;
}

static int server_answers(void)
{
    static const struct address server = SERVER;
    long fd = SYS(socket, AF_INET, SOCK_STREAM, 0, 0, 0);
    long err = fd < 0 ? fd : SYS(connect, fd, &server, sizeof(server), 0, 0);

    SYS(close, fd, 0, 0, 0, 0);
    return !err;
}

static void load_module(char **envp)
{
    static char *const argv[] = { "/sbin/modprobe", "nfs", 0 };
    long child = SYS(fork, 0, 0, 0, 0, 0);

    if (!child) {
        SYS(execve, argv[0], argv, envp, 0, 0);
        SYS(exit, 1, 0, 0, 0, 0);
    }
    SYS(wait4, child, 0, 0, 0, 0);
}

void share(int read_only, char **envp)
{
    int flags = MS_NOSUID | MS_NODEV | (read_only ? MS_RDONLY : 0);

    if (SYS(fork, 0, 0, 0, 0, 0)) {
        return;
    }
    /* MyDocs is mounted late, and the network may wait for the user */
    while (!mounted(MYDOCS) || !server_answers()) {
        sleep_ms(2000);
    }
    load_module(envp);
    SYS(mkdir, SHARE, 0755, 0, 0, 0);
    while (SYS(mount, "host:/", SHARE, "nfs", flags, &options)) {
        sleep_ms(5000);
    }
    /*
     * The kernel closes connections after five minutes without use, and then
     * cannot open a new one for another minute, since it insists on the same
     * port. So use it now and then.
     */
    for (;;) {
        static char status[256];

        sleep_ms(120000);
        SYS(statfs, SHARE, status, 0, 0, 0);
    }
}
