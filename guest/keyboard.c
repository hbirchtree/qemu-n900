/*
 * Passes the keys of the full-size keyboard that QEMU has on the second serial
 * port (see hw/arm/n900_keyboard.c there) on to Linux, like those of a
 * Bluetooth keyboard. keyboard-layout gives them a meaning in X.
 */

#include "sys.h"

#define HELLO           0xa5
#define PRESSED         0x80
#define MAX_KEY         0x7f

#define EV_SYN          0
#define EV_KEY          1
#define EV_REP          20
#define BUS_BLUETOOTH   5

#define TCSETS          0x5402
#define UI_DEV_CREATE   0x5501
#define UI_SET_EVBIT    0x40045564
#define UI_SET_KEYBIT   0x40045565

static struct {
    unsigned int iflag, oflag, cflag, lflag;
    unsigned char line, cc[19];
} raw = {
    .cflag = 0x1002 | 0x30 | 0x80 | 0x800, /* B115200 CS8 CREAD CLOCAL */
    .cc[6] = 1, /* VMIN */
};

static struct {
    char name[80];
    unsigned short bustype, vendor, product, version;
    int ff_effects_max;
    int abs[4][64];
} device = {
    .name = "QEMU keyboard",
    .bustype = BUS_BLUETOOTH,
};

struct event {
    long seconds, microseconds;
    unsigned short type, code;
    int value;
};

static long open_when_ready(const char *path)
{
    long fd;

    while ((fd = SYS(open, path, O_RDWR, 0, 0, 0)) < 0) {
        sleep_ms(500);
    }
    return fd;
}

void keyboard(void)
{
    static const unsigned char hello = HELLO;
    unsigned char keys[64];
    long serial, input, len;

    if (SYS(fork, 0, 0, 0, 0, 0)) {
        return;
    }
    SYS(setsid, 0, 0, 0, 0, 0);
    /* Maemo mounts a fresh /dev early on; wait until that has happened */
    sleep_ms(4000);
    input = open_when_ready("/dev/input/uinput");
    serial = open_when_ready("/dev/ttyS1");
    SYS(ioctl, serial, TCSETS, &raw, 0, 0);
    SYS(ioctl, input, UI_SET_EVBIT, EV_KEY, 0, 0);
    SYS(ioctl, input, UI_SET_EVBIT, EV_REP, 0, 0);
    for (int i = 1; i <= MAX_KEY; i++) {
        SYS(ioctl, input, UI_SET_KEYBIT, i, 0, 0);
    }
    SYS(write, input, &device, sizeof(device), 0, 0);
    if (SYS(ioctl, input, UI_DEV_CREATE, 0, 0, 0)) {
        SYS(exit, 1, 0, 0, 0, 0);
    }
    SYS(write, serial, &hello, 1, 0, 0);
    while ((len = SYS(read, serial, keys, sizeof(keys), 0, 0)) > 0) {
        for (long i = 0; i < len; i++) {
            struct event events[2] = {
                { 0, 0, EV_KEY, keys[i] & MAX_KEY, !!(keys[i] & PRESSED) },
                { 0, 0, EV_SYN, 0, 0 },
            };

            /* This kernel takes only one event at a time */
            SYS(write, input, &events[0], sizeof(events[0]), 0, 0);
            SYS(write, input, &events[1], sizeof(events[1]), 0, 0);
        }
    }
    SYS(exit, 0, 0, 0, 0, 0);
}
