/*
 * A camera for Maemo's programs, without its hardware
 *
 * The N900's cameras belong to an image processor that QEMU does not have, so
 * /dev/video0 exists but cannot be used. This answers for that device instead
 * of the driver. The pictures come from QEMU (hw/arm/n900_camera.c), which gets
 * them from the web page or makes up a test picture.
 *
 * What programs want to know is modelled on the N900's driver: a range of
 * picture sizes, digital zoom by cropping, and buffers that are either their
 * own or ours. Nokia's library also sends requests for focus, exposure and so
 * on to a daemon; they all succeed without doing anything.
 */

#include "devices.h"

/* Video4Linux, as in Linux 2.6.28 */

enum {
    QUERYCAP = 0, ENUM_FMT = 2, G_FMT = 4, S_FMT = 5, REQBUFS = 8,
    QUERYBUF = 9, QBUF = 15, DQBUF = 17, STREAMON = 18, STREAMOFF = 19,
    G_PARM = 21, S_PARM = 22, ENUMINPUT = 26, G_INPUT = 38, S_INPUT = 39,
    CROPCAP = 58, G_CROP = 59, S_CROP = 60, TRY_FMT = 64,
    ENUM_FRAMESIZES = 74, ENUM_FRAMEINTERVALS = 75,
    DAEMON_REQUEST = 212,       /* private to the N900's driver */
};

#define FOURCC(a, b, c, d)  ((a) | (b) << 8 | (c) << 16 | (u32)(d) << 24)
#define UYVY                FOURCC('U', 'Y', 'V', 'Y')
#define YUYV                FOURCC('Y', 'U', 'Y', 'V')

enum { CAPTURE = 1, FIELD_NONE = 1, COLORS_SRGB = 8, STEPWISE = 3 };
enum { MEMORY_MMAP = 1, MEMORY_USERPTR = 2 };
enum { FLAG_MAPPED = 1, FLAG_QUEUED = 2, FLAG_DONE = 4 };

typedef struct { u32 left, top, width, height; } Rect;
typedef struct { u32 num, den; } Fraction;

typedef struct {
    char driver[16], card[32], bus[32];
    u32 version, capabilities, reserved[4];
} Capability;

typedef struct {
    u32 index, type, flags;
    char description[32];
    u32 format, reserved[4];
} FormatName;

typedef struct {
    u32 type, width, height, format, field, stride, size, colors, private;
} Format;

typedef struct { u32 count, type, memory, reserved[2]; } RequestBuffers;

typedef struct {
    u32 index, type, used, flags, field, time[2], timecode[4], sequence,
        memory, where, length, input, reserved;
} Buffer;

typedef struct {
    u32 type, capability, mode;
    Fraction interval;
    u32 extended, read_buffers, reserved[4];
} Parameters;

typedef struct {
    u32 index;
    char name[32];
    u32 type, audio, tuner;
    uint64_t standard;
    u32 status, reserved[4];
} Input;

typedef struct { u32 type; Rect bounds, standard; Fraction aspect; } CropLimits;
typedef struct { u32 type; Rect area; } Crop;

typedef struct {
    u32 index, format, type;
    u32 min_width, max_width, step_width, min_height, max_height, step_height;
    u32 reserved[2];
} FrameSize;

typedef struct {
    u32 index, format, width, height, type;
    Fraction min, max, step;
    u32 reserved[2];
} FrameInterval;

/* The main camera has 5 megapixels, the one in front is for video calls */
static const Rect sensors[2] = { { 0, 0, 2592, 1968 }, { 0, 0, 640, 480 } };

enum { MIN_WIDTH = 160, MIN_HEIGHT = 120, MAX_BUFFERS = 16 };

static struct {
    int lock;
    int nonblocking;
    int streaming;
    u32 input;
    Format format;
    Fraction interval;
    Rect crop;
    u32 memory, count, sequence;
    u32 where[MAX_BUFFERS];     /* address of the buffer */
    u32 flags[MAX_BUFFERS];
    unsigned char queue[MAX_BUFFERS];
    u32 queued;                 /* number of entries */
} cam;

static Rect limits(void)
{
    return sensors[cam.input];
}

/*
 * Pictures from QEMU: writing the address of this to a register of
 * coprocessor 7 runs the call, as for the GPU (gpu.h).
 */

typedef struct {
    u32 status;                 /* 0: done, otherwise a page to load */
    u32 address, width, height, stride, format;
    u32 zoom;                   /* visible part of the width, 65536 for all */
    u32 input;
} FrameCall;

static void get_frame(u32 address)
{
    FrameCall call = {
        .address = address, .width = cam.format.width,
        .height = cam.format.height, .stride = cam.format.stride,
        .format = cam.format.format, .zoom = (cam.crop.width << 16) / limits().width,
        .input = cam.input,
    };

    own_pages(address, cam.format.size);
    for (;;) {
        asm volatile("mcr p7, 0, %0, c0, c0, 1" : : "r"(&call) : "memory");
        if (!call.status) {
            return;
        }
        /* Linux took this page away meanwhile */
        *(volatile char *)(unsigned long)call.status = 0;
    }
}

/* A timer takes the place of the device: programs can wait for it */

static void set_timer(int fd, int on)
{
    long t[4] = { 0 };          /* interval and first time: s, ns */

    if (on) {
        u32 den = cam.interval.den ? cam.interval.den : 25;
        uint64_t ns = 1000000000ull * (cam.interval.num ? cam.interval.num : 1)
                      / den;

        ns = ns < 33000000 ? 33000000 : ns > 900000000 ? 900000000 : ns;
        t[1] = t[3] = ns;
    } else {
        t[3] = 1;               /* wakes whoever waits for a picture */
    }
    raw_call(SYS_timerfd_settime, fd, 0, (long)t, 0, 0, 0);
}

int camera_open(int number, int flags)
{
    int fd = raw_call(SYS_timerfd_create, 1 /* CLOCK_MONOTONIC */,
                      flags & (O_NONBLOCK | O_CLOEXEC), 0, 0, 0, 0);

    lock(&cam.lock);
    if (fd >= 0 && !cam.streaming) {
        cam.nonblocking = !!(flags & O_NONBLOCK);
        cam.input = number;
        cam.crop = limits();
        cam.interval = (Fraction){ 1, 25 };
        cam.format = (Format){ CAPTURE, 640, 480, UYVY, FIELD_NONE, 1280,
                               640 * 480 * 2, COLORS_SRGB, 0 };
        cam.count = cam.queued = 0;
    }
    unlock(&cam.lock);
    return fd;
}

static u32 fit(u32 value, u32 min, u32 max, u32 step)
{
    value = value < min ? min : value > max ? max : value;
    return value - value % step;
}

static int try_format(Format *f)
{
    if (f->type != CAPTURE) {
        return -EINVAL;
    }
    if (f->format != YUYV) {
        f->format = UYVY;
    }
    f->width = fit(f->width, MIN_WIDTH, limits().width, 16);
    f->height = fit(f->height, MIN_HEIGHT, limits().height, 2);
    f->field = FIELD_NONE;
    f->stride = f->width * 2;
    f->size = f->stride * f->height;
    f->colors = COLORS_SRGB;
    return 0;
}

static int request_buffers(RequestBuffers *r)
{
    if (cam.streaming || r->type != CAPTURE ||
        (r->memory != MEMORY_MMAP && r->memory != MEMORY_USERPTR)) {
        return -EINVAL;
    }
    if (r->count > MAX_BUFFERS) {
        r->count = MAX_BUFFERS;
    }
    cam.count = r->count;
    cam.memory = r->memory;
    cam.queued = 0;
    memset(cam.where, 0, sizeof(cam.where));
    memset(cam.flags, 0, sizeof(cam.flags));
    return 0;
}

static void describe_buffer(Buffer *b, u32 i)
{
    b->index = i;
    b->length = cam.format.size;
    b->memory = cam.memory;
    b->field = FIELD_NONE;
    b->flags = cam.flags[i];
    /* Ours are told apart by their position in the device, see camera_map() */
    b->where = cam.memory == MEMORY_MMAP ? i << 24 : cam.where[i];
}

static int queue_buffer(Buffer *b)
{
    u32 i = b->index;

    if (b->type != CAPTURE || i >= cam.count || b->memory != cam.memory ||
        (cam.flags[i] & FLAG_QUEUED)) {
        return -EINVAL;
    }
    if (cam.memory == MEMORY_USERPTR) {
        if (b->length < cam.format.size) {
            return -EINVAL;
        }
        cam.where[i] = b->where;
    } else if (!cam.where[i]) {
        return -EINVAL;         /* never mapped */
    }
    cam.flags[i] = (cam.flags[i] | FLAG_QUEUED) & ~FLAG_DONE;
    cam.queue[cam.queued++] = i;
    b->flags = cam.flags[i];
    return 0;
}

/* Called without the lock, as it waits */
static int dequeue_buffer(int fd, Buffer *b)
{
    uint64_t ticks;
    long r;
    u32 i;

    for (;;) {
        r = raw_call(SYS_read, fd, (long)&ticks, sizeof(ticks), 0, 0, 0);
        if (r < 0) {
            return r;
        }
        lock(&cam.lock);
        if (!cam.streaming) {
            unlock(&cam.lock);
            return -EINVAL;
        }
        if (cam.queued) {
            break;
        }
        unlock(&cam.lock);
        if (cam.nonblocking) {
            return -EAGAIN;
        }
    }
    i = cam.queue[0];
    cam.queued--;
    memmove(cam.queue, cam.queue + 1, cam.queued);
    cam.flags[i] = (cam.flags[i] | FLAG_DONE) & ~FLAG_QUEUED;
    describe_buffer(b, i);
    b->used = cam.format.size;
    b->sequence = cam.sequence++;
    unlock(&cam.lock);

    get_frame(cam.where[i]);
    gettimeofday(b->time, NULL);
    return 0;
}

static int control(int fd, unsigned int request, void *arg)
{
    Rect all = limits();

    switch (request) {
    case QUERYCAP: {
        Capability *c = arg;

        memset(c, 0, sizeof(*c));
        strcpy(c->driver, "omap3");
        strcpy(c->card, "omap3/et8ek8/ad5820/adp1653");
        c->version = 2 << 16 | 1 << 8;
        c->capabilities = 0x04000001; /* capture, streaming */
        return 0;
    }
    case ENUM_FMT: {
        FormatName *f = arg;

        if (f->index > 1 || f->type != CAPTURE) {
            return -EINVAL;
        }
        f->flags = 0;
        f->format = f->index ? YUYV : UYVY;
        strcpy(f->description, f->index ? "YUYV" : "UYVY");
        return 0;
    }
    case G_FMT:
        *(Format *)arg = cam.format;
        return 0;
    case S_FMT:
        if (cam.streaming || try_format(arg)) {
            return -EINVAL;
        }
        cam.format = *(Format *)arg;
        return 0;
    case TRY_FMT:
        return try_format(arg);
    case ENUM_FRAMESIZES: {
        FrameSize *f = arg;

        if (f->index) {
            return -EINVAL;
        }
        *f = (FrameSize){ 0, f->format, STEPWISE, MIN_WIDTH, all.width, 16,
                          MIN_HEIGHT, all.height, 2 };
        return 0;
    }
    case ENUM_FRAMEINTERVALS: {
        FrameInterval *f = arg;

        if (f->index) {
            return -EINVAL;
        }
        f->type = STEPWISE;
        f->min = (Fraction){ 1, 30 };
        f->max = f->step = (Fraction){ 1, 1 };
        return 0;
    }
    case G_PARM:
    case S_PARM: {
        Parameters *p = arg;

        if (request == S_PARM && p->interval.num && p->interval.den) {
            cam.interval = p->interval;
        }
        p->capability = 0x1000; /* the frame rate can be set */
        p->interval = cam.interval;
        return 0;
    }
    case ENUMINPUT: {
        Input *in = arg;
        u32 i = in->index;

        if (i) {
            return -EINVAL;
        }
        memset(in, 0, offsetof(Input, standard));
        strcpy(in->name, "camera");
        in->type = 2;           /* camera */
        return 0;
    }
    case G_INPUT:
        *(u32 *)arg = 0;
        return 0;
    case S_INPUT:
        return *(u32 *)arg ? -EINVAL : 0;
    case CROPCAP: {
        CropLimits *c = arg;

        c->bounds = c->standard = all;
        c->aspect = (Fraction){ 1, 1 };
        return 0;
    }
    case G_CROP:
        ((Crop *)arg)->area = cam.crop;
        return 0;
    case S_CROP: {
        Rect *r = &((Crop *)arg)->area;

        if (!r->width || r->width > all.width) {
            return -EINVAL;
        }
        cam.crop = *r;
        return 0;
    }
    case REQBUFS:
        return request_buffers(arg);
    case QUERYBUF:
        if (((Buffer *)arg)->index >= cam.count) {
            return -EINVAL;
        }
        describe_buffer(arg, ((Buffer *)arg)->index);
        return 0;
    case QBUF:
        return queue_buffer(arg);
    case STREAMON:
        cam.streaming = 1;
        set_timer(fd, 1);
        return 0;
    case STREAMOFF:
        cam.streaming = 0;
        cam.queued = 0;
        for (int i = 0; i < MAX_BUFFERS; i++) {
            cam.flags[i] &= ~(FLAG_QUEUED | FLAG_DONE);
        }
        set_timer(fd, 0);
        return 0;
    case DAEMON_REQUEST:
        return 0;
    }
    return -EINVAL;
}

/* mmap, for buffers of ours */
long camera_map(size_t len, uint64_t offset)
{
    u32 i = offset >> 24;
    long p;

    if (cam.memory != MEMORY_MMAP || i >= cam.count || (u32)offset << 8) {
        return -EINVAL;
    }
    p = raw_call(SYS_mmap2, 0, len, PROT_READ | PROT_WRITE,
                 MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p >= 0 || p < -4095) {
        cam.where[i] = p;
        cam.flags[i] |= FLAG_MAPPED;
    }
    return p;
}

int camera_ioctl(int fd, u32 request, void *arg)
{
    int r;

    if ((request >> 8 & 0xff) != 'V') {
        return -EINVAL;
    }
    if ((request & 0xff) == DQBUF) {
        return dequeue_buffer(fd, arg);
    }
    lock(&cam.lock);
    r = control(fd, request & 0xff, arg);
    unlock(&cam.lock);
    return r;
}

void camera_close(void)
{
    cam.streaming = 0;
}
