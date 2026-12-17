/*
 * Stand-in for NITDroid's /system/bin/wpa_supplicant.
 *
 * Android 2.3 knows only Wi-Fi and mobile networks. This reports a wireless
 * network without a password that "wlan0", which is an Ethernet chip (see
 * android_net.c), is always in reach of. Android itself does the rest, as for
 * any other: it connects, asks for an address and shows the network.
 *
 * Commands and events go through the datagram socket that Android's init
 * makes; its number is in the environment.
 */

#include "sys.h"

#define SSID    "QEMU"
#define BSSID   "02:00:00:00:00:01"

typedef struct Address {
    unsigned short family;
    char path[108];
} Address;

static int sock;
/* Who sent the present command, and who gets the events */
static Address addresses[2];
static Address *client = &addresses[0], *listener = &addresses[1];
static int client_length, listener_length;

static int length(const char *s)
{
    int n = 0;

    while (s[n]) {
        n++;
    }
    return n;
}

/* Whether @s begins with @prefix */
static int begins(const char *s, const char *prefix)
{
    while (*prefix && *s == *prefix) {
        s++;
        prefix++;
    }
    return !*prefix;
}

static int same(const char *a, const char *b)
{
    return begins(a, b) && length(a) == length(b);
}

static void send(const char *text, const Address *to, int to_length)
{
    syscall6(SYS_sendto, sock, (long)text, length(text), 0, (long)to,
             to_length);
}

static void reply(const char *text)
{
    send(text, client, client_length);
}

static void event(const char *text)
{
    if (listener_length) {
        send(text, listener, listener_length);
    }
}

/* The numbers are those of wpa_supplicant's states */
static void connect(void)
{
    event("<2>CTRL-EVENT-STATE-CHANGE id=0 state=3 BSSID=" BSSID);
    event("<2>CTRL-EVENT-STATE-CHANGE id=0 state=4 BSSID=" BSSID);
    event("<2>CTRL-EVENT-STATE-CHANGE id=0 state=7 BSSID=" BSSID);
    event("<2>CTRL-EVENT-CONNECTED - Connection to " BSSID
          " completed (auth) [id=0 id_str=]");
}

static void disconnect(void)
{
    event("<2>CTRL-EVENT-DISCONNECTED - Disconnect event - remove keys");
    event("<2>CTRL-EVENT-STATE-CHANGE id=-1 state=0 BSSID=00:00:00:00:00:00");
}

/* Settings of the network; others are not set */
static void get_network(const char *name)
{
    if (same(name, "ssid")) {
        reply("\"" SSID "\"");
    } else if (same(name, "key_mgmt")) {
        reply("NONE");
    } else if (same(name, "priority")) {
        reply("1");
    } else {
        reply("FAIL\n");
    }
}

static void command(const char *c)
{
    static int connected = 1;

    if (same(c, "PING")) {
        reply("PONG\n");
    } else if (same(c, "ATTACH")) {
        Address *free = listener;

        reply("OK\n");
        listener = client;
        listener_length = client_length;
        client = free;
        if (connected) {
            connect();
        }
    } else if (same(c, "DETACH")) {
        listener_length = 0;
        reply("OK\n");
    } else if (same(c, "STATUS")) {
        reply(connected ? "bssid=" BSSID "\nssid=" SSID "\nid=0\n"
              "pairwise_cipher=NONE\ngroup_cipher=NONE\nkey_mgmt=NONE\n"
              "wpa_state=COMPLETED\n" : "wpa_state=DISCONNECTED\n");
    } else if (same(c, "LIST_NETWORKS")) {
        reply(connected ? "network id / ssid / bssid / flags\n"
              "0\t" SSID "\tany\t[CURRENT]\n" :
              "network id / ssid / bssid / flags\n0\t" SSID "\tany\t\n");
    } else if (begins(c, "GET_NETWORK 0 ")) {
        get_network(c + 14);
    } else if (same(c, "SCAN")) {
        reply("OK\n");
        event("<2>CTRL-EVENT-SCAN-RESULTS  Ready");
    } else if (same(c, "SCAN_RESULTS")) {
        reply("bssid / frequency / signal level / flags / ssid\n"
              BSSID "\t2412\t-40\t\t" SSID "\n");
    } else if (same(c, "RECONNECT") || same(c, "REASSOCIATE") ||
               begins(c, "SELECT_NETWORK")) {
        reply("OK\n");
        connected = 1;
        connect();
    } else if (same(c, "DISCONNECT")) {
        reply("OK\n");
        if (connected) {
            connected = 0;
            disconnect();
        }
    } else if (same(c, "ADD_NETWORK")) {
        reply("FAIL\n");        /* there are no others */
    } else if (begins(c, "DRIVER RSSI")) {
        reply(SSID " rssi -40");
    } else if (same(c, "DRIVER LINKSPEED")) {
        reply("LinkSpeed 54");
    } else if (same(c, "DRIVER MACADDR")) {
        char text[] = "Macaddr = 00:00:00:00:00:00";
        struct {
            char name[16];
            unsigned short family;
            unsigned char address[14];
        } request = { "wlan0" };

        SYS(ioctl, SYS(socket, 2, 2, 0, 0, 0), 0x8927 /* SIOCGIFHWADDR */,
            &request, 0, 0);
        for (int i = 0; i < 6; i++) {
            text[10 + 3 * i] = "0123456789abcdef"[request.address[i] >> 4];
            text[11 + 3 * i] = "0123456789abcdef"[request.address[i] & 15];
        }
        reply(text);
    } else if (same(c, "DRIVER SCAN-CHANNELS")) {
        reply("Scan-Channels = 11");
    } else if (same(c, "TERMINATE")) {
        reply("OK\n");
        SYS(exit, 0, 0, 0, 0, 0);
    } else {
        reply("OK\n");
    }
}

__attribute__((used)) void start(long *sp)
{
    static const char name[] = "ANDROID_SOCKET_wpa_wlan0=";

    for (char **e = (char **)sp + 1 + sp[0] + 1; *e; e++) {
        if (begins(*e, name)) {
            for (char *c = *e + sizeof(name) - 1; *c; c++) {
                sock = sock * 10 + *c - '0';
            }
        }
    }
    for (;;) {
        static char buf[1024];
        long n;

        client_length = sizeof(*client);
        n = syscall6(SYS_recvfrom, sock, (long)buf, sizeof(buf) - 1, 0,
                     (long)client, (long)&client_length);
        if (n < 0) {
            SYS(exit, 1, 0, 0, 0, 0);
        }
        buf[n] = 0;
        command(buf);
    }
}

asm(".globl _start\n_start: mov r0, sp\n bl start\n");
