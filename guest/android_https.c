/*
 * Today's HTTPS sites for NITDroid, whose SSL stops at TLS 1.0.
 *
 * Android 2.3 ignores proxies on Wi-Fi, so connections to port 443 are sent
 * here with iptables and go on to the proxy that QEMU provides
 * (https/https_proxy.py). That needs to know the name of the site. DNS
 * requests pass through here, too, for the names that belong to addresses. As
 * many sites share an address, only the first name gets the real one. Others
 * get one of their own, from a range that is not used on the Internet, and all
 * connections to these come here.
 *
 * A process of its own, started by nitdroid.c before Android's init.
 */

#include "sys.h"

#define PORT            1443            /* HTTPS connections, on TCP */
#define DNS_PORT        1053            /* DNS requests, on UDP */
#define UPSTREAM_PORT   1054            /* ours to the real DNS server */
#define TEXT_(x)        #x
#define TEXT(x)         TEXT_(x)

#define IP(a, b, c, d)  ((a) | (b) << 8 | (c) << 16 | (unsigned int)(d) << 24)
#define LOCALHOST       IP(127, 0, 0, 1)
#define DNS_SERVER      IP(10, 0, 2, 3)
#define PROXY           IP(10, 0, 2, 100)
#define STAND_IN(n)     IP(198, 18, (n) >> 8, (n) & 255)
#define STAND_INS       "198.18.0.0/16"

#define SOCK_STREAM     1
#define SOCK_DGRAM      2
#define POLLIN          1
#define SIGCHLD         17

typedef struct Address {
    unsigned short family, port;        /* port in network order */
    unsigned int ip;
    char pad[8];
} Address;

typedef struct Poll {
    int fd;
    short events, revents;
} Poll;

typedef struct Site {
    unsigned int ip;            /* real address */
    unsigned int shown;         /* to Android: real address or stand-in */
    char name[128];
} Site;

#define MAX_SITES       1024
static Site sites[MAX_SITES];           /* the oldest are replaced */
static unsigned int next_site;

static const Site *find_site(unsigned int shown)
{
    for (int i = 0; i < MAX_SITES; i++) {
        if (sites[i].shown == shown) {
            return &sites[i];
        }
    }
    return 0;
}

static unsigned short swap(unsigned short x)
{
    return x << 8 | x >> 8;
}

static int listen_on(int type, int port)
{
    Address a = { 2, swap(port), LOCALHOST };
    int one = 1;
    int fd = SYS(socket, 2, type, 0, 0, 0);

    SYS(setsockopt, fd, 1 /* SOL_SOCKET */, 2 /* SO_REUSEADDR */, &one, 4);
    /* Until Android's init has started the loopback interface */
    while (SYS(bind, fd, &a, sizeof(a), 0, 0) < 0) {
        sleep_ms(100);
    }
    if (type == SOCK_STREAM) {
        SYS(listen, fd, 32, 0, 0, 0);
    }
    return fd;
}

static int connect_to(unsigned int ip, int port)
{
    Address a = { 2, swap(port), ip };
    int fd = SYS(socket, 2, SOCK_STREAM, 0, 0, 0);

    if (SYS(connect, fd, &a, sizeof(a), 0, 0) < 0) {
        SYS(close, fd, 0, 0, 0, 0);
        return -1;
    }
    return fd;
}

static int write_all(int fd, const char *p, long n)
{
    while (n > 0) {
        long done = SYS(write, fd, p, n, 0, 0);

        if (done <= 0) {
            return 0;
        }
        p += done;
        n -= done;
    }
    return 1;
}

/* HTTPS */

static char *append(char *p, const char *s)
{
    while (*s) {
        *p++ = *s++;
    }
    return p;
}

static char *append_number(char *p, unsigned int x)
{
    if (x > 9) {
        p = append_number(p, x / 10);
    }
    *p++ = '0' + x % 10;
    return p;
}

static char *append_ip(char *p, unsigned int ip)
{
    for (int i = 0; i < 4; i++) {
        if (i) {
            *p++ = '.';
        }
        p = append_number(p, ip >> 8 * i & 255);
    }
    return p;
}

/* Ask the proxy for the site; returns zero if it is not available */
static int open_tunnel(int fd, unsigned int ip, const Site *site)
{
    char text[256], *p = append(text, "CONNECT ");
    int line_ends = 0;

    p = site ? append(p, site->name) : append_ip(p, ip);
    p = append(p, ":443 HTTP/1.1\r\n\r\n");
    if (!write_all(fd, text, p - text)) {
        return 0;
    }
    /* "HTTP/1.1 200 ...", up to an empty line */
    for (int i = 0; line_ends < 2; i++) {
        char c;

        if (SYS(read, fd, &c, 1, 0, 0) != 1 || (i == 9 && c != '2')) {
            return 0;
        }
        if (c == '\n') {
            line_ends++;
        } else if (c != '\r') {
            line_ends = 0;
        }
    }
    return 1;
}

static void serve(int client)
{
    static char buf[16384];
    const Site *site;
    Address to;
    int size = sizeof(to), server;

    if (SYS(getsockopt, client, 0, 80 /* SO_ORIGINAL_DST */, &to, &size)) {
        return;
    }
    site = find_site(to.ip);
    if (swap(to.port) == 443) {
        server = connect_to(PROXY, 8080);
        if (server < 0 || !open_tunnel(server, to.ip, site)) {
            return;
        }
    } else {
        server = site ? connect_to(site->ip, swap(to.port)) : -1;
        if (server < 0) {
            return;
        }
    }
    for (;;) {
        Poll p[2] = { { client, POLLIN }, { server, POLLIN } };

        if (SYS(poll, p, 2, 600 * 1000, 0, 0) <= 0) {
            return;
        }
        for (int i = 0; i < 2; i++) {
            if (p[i].revents) {
                long n = SYS(read, p[i].fd, buf, sizeof(buf), 0, 0);

                if (n <= 0 || !write_all(p[!i].fd, buf, n)) {
                    return;
                }
            }
        }
    }
}

/* DNS */

static struct Request {
    Address client;
    unsigned short id;
} requests[256];
static unsigned char next_request;

static unsigned char packet[1500];

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* Returns the address to show for a site */
static unsigned int add_site(unsigned int ip, const char *name)
{
    Site *s;
    int taken = 0;

    for (int i = 0; i < MAX_SITES; i++) {
        if (sites[i].ip == ip) {
            if (same(sites[i].name, name)) {
                return sites[i].shown;
            }
            taken |= sites[i].shown == ip;
        }
    }
    s = &sites[next_site];
    s->ip = ip;
    s->shown = taken ? STAND_IN(next_site) : ip;
    *append(s->name, name) = 0;
    next_site = (next_site + 1) % MAX_SITES;
    return s->shown;
}

/* Remember the addresses in an answer, and replace them if necessary */
static void read_answer(int size)
{
    char name[sizeof(sites[0].name)];
    int answers = packet[6] << 8 | packet[7];
    int n = 0, i = 12;

    /* One question, with a name in parts that begin with their length */
    while (i < size && packet[i]) {
        int part = packet[i++];

        if (part > 63 || i + part > size ||
            n + part + 2 > (int)sizeof(name)) {
            return;
        }
        if (n) {
            name[n++] = '.';
        }
        while (part--) {
            name[n++] = packet[i++];
        }
    }
    name[n] = 0;
    i += 5;

    while (answers-- && i < size) {
        int type, data;

        /* The name again, as parts or a reference */
        while (i < size && packet[i] && packet[i] < 0xc0) {
            i += 1 + packet[i];
        }
        i += i < size && packet[i] ? 2 : 1;
        if (i + 10 > size) {
            return;
        }
        type = packet[i] << 8 | packet[i + 1];
        data = packet[i + 8] << 8 | packet[i + 9];
        i += 10;
        if (type == 1 && data == 4 && i + 4 <= size) {
            unsigned int shown = add_site(IP(packet[i], packet[i + 1],
                                             packet[i + 2], packet[i + 3]),
                                          name);

            for (int byte = 0; byte < 4; byte++) {
                packet[i + byte] = shown >> 8 * byte;
            }
        }
        i += data;
    }
}

static int receive(int fd, Address *from)
{
    int size = sizeof(*from);

    return syscall6(SYS_recvfrom, fd, (long)packet, sizeof(packet), 0,
                    (long)from, (long)&size);
}

static void send(int fd, int size, const Address *to)
{
    syscall6(SYS_sendto, fd, (long)packet, size, 0, (long)to, sizeof(*to));
}

static void dns_request(int fd, int upstream)
{
    static const Address server = { 2, 53 << 8, DNS_SERVER };
    struct Request *r = &requests[next_request];
    int size = receive(fd, &r->client);

    if (size >= 12) {
        r->id = packet[0] << 8 | packet[1];
        packet[0] = 0;
        packet[1] = next_request++;
        send(upstream, size, &server);
    }
}

static void dns_answer(int upstream, int fd)
{
    Address from;
    int size = receive(upstream, &from);

    if (size >= 12 && from.ip == DNS_SERVER && !packet[0]) {
        struct Request *r = &requests[packet[1]];

        read_answer(size);
        packet[0] = r->id >> 8;
        packet[1] = r->id;
        send(fd, size, &r->client);
    }
}

/* Setup */

static void redirect(const char *to, const char *protocol,
                     const char *to_ports, const char *from_port,
                     const char *listener)
{
    const char *const argv[] = {
        "/system/bin/iptables", "-t", "nat", "-A", "OUTPUT", "-d", to,
        "-p", protocol, "--dport", to_ports, "!", "--sport", from_port,
        "-j", "REDIRECT", "--to-ports", listener, 0
    };
    static const char *const envp[] = { "LD_LIBRARY_PATH=/system/lib", 0 };
    int status = 1;

    /* Until Android's init has prepared everything */
    for (int i = 0; i < 60 && status; i++) {
        long pid = SYS(fork, 0, 0, 0, 0, 0);

        if (!pid) {
            SYS(execve, argv[0], argv, envp, 0, 0);
            SYS(exit, 1, 0, 0, 0, 0);
        }
        SYS(wait4, pid, &status, 0, 0, 0);
        if (status) {
            sleep_ms(1000);
        }
    }
}

void android_https(void)
{
    static const long ignore[5] = { 1 /* SIG_IGN */ };
    int fd, dns, upstream;

    if (SYS(fork, 0, 0, 0, 0, 0)) {
        return;
    }
    fd = listen_on(SOCK_STREAM, PORT);
    dns = listen_on(SOCK_DGRAM, DNS_PORT);
    upstream = SYS(socket, 2, SOCK_DGRAM, 0, 0, 0);
    {
        Address any = { 2, swap(UPSTREAM_PORT) };

        SYS(bind, upstream, &any, sizeof(any), 0, 0);
    }
    redirect("0.0.0.0/0", "tcp", "443", "0", TEXT(PORT));
    redirect(STAND_INS, "tcp", "1:65535", "0", TEXT(PORT));
    redirect("0.0.0.0/0", "udp", "53", TEXT(UPSTREAM_PORT), TEXT(DNS_PORT));
    /* From here on, processes that have ended need no wait4 */
    SYS(rt_sigaction, SIGCHLD, ignore, 0, 8, 0);

    for (;;) {
        Poll p[3] = {
            { fd, POLLIN }, { dns, POLLIN }, { upstream, POLLIN }
        };

        SYS(poll, p, 3, -1, 0, 0);
        if (p[0].revents) {
            int client = SYS(accept, fd, 0, 0, 0, 0);

            if (!SYS(fork, 0, 0, 0, 0, 0)) {
                serve(client);
                SYS(exit, 0, 0, 0, 0, 0);
            }
            SYS(close, client, 0, 0, 0, 0);
        }
        if (p[1].revents) {
            dns_request(dns, upstream);
        }
        if (p[2].revents) {
            dns_answer(upstream, dns);
        }
    }
}
