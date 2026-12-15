/*
 * Ethernet for Maemo's Internet connectivity daemon, icd2.
 *
 * Applications ask icd2 for a connection, which only knows WLAN and packet
 * data. This plugin offers eth0 as one more network, always in range. Nokia's
 * libicd_network_ipv4.so then runs DHCP on it. See gconf-tree.xml for the
 * matching configuration.
 */
#include "libc.h"

#define API_VERSION     "0.87+fremantle10+0m5"

#define NETWORK_TYPE    "ETHERNET"
#define NETWORK_ID      "Ethernet"  /* key below /system/osso/connectivity/IAP */
#define INTERFACE       "eth0"

enum { STATUS_SUCCESS = 0, STATUS_ERROR = 3 };
enum { SEARCH_CONTINUE = 0, SEARCH_COMPLETE = 1 };
enum { LEVEL_NONE = 0, LEVEL_10 = 10 };

#define ATTR_IAPNAME        0x01000000u
#define ATTR_AUTOCONNECT    0x04000000u

typedef void (*LinkUpDone)(int status, const char *error,
                           const char *interface, void *token, ...);
typedef void (*SearchResult)(int status, char *name, char *type,
                             unsigned int attrs, char *id, int level,
                             char *station, int db, void *token);

/* struct icd_nw_api */
typedef struct NetworkApi {
    const char *version;
    void *private;
    void *ip_layer[4];
    void *link_post_layer[3];
    void *link_down;
    void (*link_up)(const char *type, unsigned int attrs, const char *id,
                    LinkUpDone done, void *token, void **private);
    void *link_stats;
    unsigned int search_lifetime;
    unsigned int search_interval;
    void (*start_search)(const char *type, unsigned int scope,
                         SearchResult result, void *token, void **private);
    void *rest[6];
} NetworkApi;

int socket(int domain, int type, int protocol);

#define AF_UNIX         1
#define SOCK_DGRAM      2
#define SIOCGIFFLAGS    0x8913
#define SIOCSIFFLAGS    0x8914
#define IFF_UP          1

/* Returns whether the interface exists */
static int interface_up(int bring_up)
{
    struct {
        char name[16];
        union {
            short flags;
            char pad[16];
        };
    } req = { .name = INTERFACE };
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    int ok;

    if (fd < 0) {
        return 0;
    }
    ok = ioctl(fd, SIOCGIFFLAGS, &req) == 0;
    if (ok && bring_up) {
        req.flags |= IFF_UP;
        ok = ioctl(fd, SIOCSIFFLAGS, &req) == 0;
    }
    close(fd);
    return ok;
}

static void link_up(const char *type, unsigned int attrs, const char *id,
                    LinkUpDone done, void *token, void **private)
{
    if (interface_up(1)) {
        done(STATUS_SUCCESS, NULL, INTERFACE, token, NULL);
    } else {
        done(STATUS_ERROR, NULL, NULL, token, NULL);
    }
}

static void start_search(const char *type, unsigned int scope,
                         SearchResult result, void *token, void **private)
{
    static char name[] = "Ethernet", net_type[] = NETWORK_TYPE;
    static char id[] = NETWORK_ID, station[] = "";

    if (interface_up(0)) {
        result(SEARCH_CONTINUE, name, net_type,
               ATTR_IAPNAME | ATTR_AUTOCONNECT, id, LEVEL_10, station, 0,
               token);
    }
    result(SEARCH_COMPLETE, NULL, NULL, 0, NULL, LEVEL_NONE, NULL, 0, token);
}

int icd_nw_init(NetworkApi *api, void *watch, void *watch_token, void *close_fn)
{
    api->version = API_VERSION;
    api->link_up = link_up;
    api->search_lifetime = 31;
    api->search_interval = 30;
    api->start_search = start_search;
    return 1;
}
