/*
 * The video decoder, without the DSP that it runs on
 *
 * Maemo's GStreamer sends compressed pictures to TI's decoders on the DSP and
 * gets UYVY pictures back, in two ways: for MPEG-4 and H.263 with the plug-in
 * gst-dsp, for H.264 and WMV with TI's OpenMAX components (libLCML). Neither
 * the DSP nor TI's decoders run here: this answers for the DSP's driver, and
 * passes the buffers to a decoder in QEMU (hw/arm/n900_dsp.c).
 *
 * The driver has no header file in the firmware; its calls and the messages to
 * the decoders are as in the source code of gst-dsp 0.7.0 and of TI's OpenMAX
 * for Android (LCML_DspCodec.c, usn.h). A program shares memory with the DSP by
 * mapping it, which gives it an address for the DSP. As there is no DSP, that
 * is the program's own address.
 */

#include "devices.h"

enum {
    ENUM_NODE = 1, REGISTER = 3, UNREGISTER = 4, WAIT_FOR_EVENTS = 5,
    ATTACH = 7, DETACH = 9, GET_STATE = 12, PROCESSOR_NOTIFY = 15, RESERVE = 17,
    UNRESERVE = 18, MAP = 19, UNMAP = 20, FLUSH = 21, INVALIDATE = 23,
    NODE_ALLOCATE = 24, NODE_CREATE = 28, NODE_DELETE = 29, NODE_ATTR = 31,
    GET_MESSAGE = 32, PUT_MESSAGE = 34, NODE_NOTIFY = 35, NODE_RUN = 36,
    NODE_TERMINATE = 37, NODE_PROPERTIES = 38, MEMORY_HANDLE = 52,
    MEMORY_INFO = 53,
};

/* Messages to and from a decoder; the last two digits are the stream */
enum { PLAY = 0x100, STOP = 0x200, PAUSE = 0x300, CONTROL = 0x400,
       STREAM_CONTROL = 0x500, BUFFER = 0x600 };
enum { STREAM_FLUSH = 5 };
enum { INPUT = 0, OUTPUT = 1 };

typedef struct { u32 command, arg1, arg2; } Message;

/* What a BUFFER message points to */
typedef struct {
    u32 data, size, param_data, param_size, len;
    u32 unused[12];
} StreamBuffer;

/* Arguments of a decoder; each kind adds some more */
typedef struct {
    u32 size;
    uint16_t streams[8];
    u32 width, height, color_format, frame_rate, bit_rate, endianness, profile,
        level, mode, preroll;
    uint16_t stream_format;     /* of wmv9dec */
} DecoderArgs;

/*
 * In the param_data of the output. Each input has a number in the first word of
 * its own param_data, and the picture that comes from it gets the same one.
 */
typedef struct { u32 number, consumed, error, frame_type; } OutputParams;
/* For "error": fatal, input not supported (from TI's XDM interface) */
enum { ERROR_REFUSED = 1 << 15 | 1 << 13 };
typedef struct { u32 number, num_units, unit_sizes[]; } H264InputParams;

enum { MPEG4 = 1, H263, H264, WMV3, VC1 };
enum { MAX_NODES = 4, MAX_QUEUE = 8, MAX_MESSAGES = 32 };

typedef struct {
    int codec;                  /* 0: not in use */
    u32 width, height;
    u32 decoder;                /* in QEMU */
    u32 queue[2][MAX_QUEUE];    /* addresses of StreamBuffers */
    int queued[2];
    Message messages[MAX_MESSAGES];
    int num_messages;
    void *event;                /* the notification for messages */
    u32 picture_us;             /* what the DSP takes for a picture */
    uint64_t busy_until;        /* in us */
} Node;

static Node nodes[MAX_NODES];
static int nodes_lock;
static int activity;            /* changes with every new message */

/*
 * Calls to QEMU: writing the address of this to a register of coprocessor 7
 * runs the call, as for the GPU (gpu.h).
 */

enum { DECODER_PROBE, DECODER_OPEN, DECODER_DECODE, DECODER_CLOSE };
enum { NO_PICTURE, PICTURE, HEADERS, REFUSED };

typedef struct {
    u32 status;                 /* 0: done, otherwise a page to load */
    u32 op;
    u32 decoder;                /* result of DECODER_OPEN */
    u32 codec, width, height;
    u32 data, size;             /* compressed */
    u32 picture;                /* UYVY, without gaps between the lines */
    u32 picture_size;           /* of the buffer, then of its content */
    u32 number;                 /* of the input, then of the picture */
    u32 unit_sizes, num_units;  /* for H.264 without start codes */
    u32 ret;
} DecoderCall;

static u32 call_decoder(DecoderCall *call)
{
    call->ret = 0;
    for (;;) {
        call->status = 0;
        asm volatile("mcr p7, 0, %0, c0, c0, 2" : : "r"(call) : "memory");
        if (!call->status) {
            return call->ret;
        }
        /* Linux took this page away meanwhile */
        (void)*(volatile char *)(unsigned long)call->status;
    }
}

static void send_message(Node *node, u32 command, u32 arg1, u32 arg2)
{
    if (node->num_messages < MAX_MESSAGES) {
        node->messages[node->num_messages++] = (Message){ command, arg1, arg2 };
    }
    __sync_fetch_and_add(&activity, 1);
    raw_call(SYS_futex, (long)&activity, 1 /* FUTEX_WAKE */, 0x7fffffff, 0, 0,
             0);
}

static u32 take(Node *node, int stream)
{
    u32 address = node->queue[stream][0];

    node->queued[stream]--;
    memmove(node->queue[stream], node->queue[stream] + 1,
            node->queued[stream] * sizeof(u32));
    return address;
}

static uint64_t now_us(void)
{
    long t[2];

    gettimeofday(t, NULL);
    return t[0] * 1000000ull + t[1];
}

/*
 * Not faster than the DSP, which manages 30 pictures of 848x480 per second.
 * It works ahead by the pictures in the queue, so start to wait after two.
 */
static u32 time_ahead(Node *node)
{
    uint64_t now = now_us(), limit = now + 2 * node->picture_us;

    if (node->busy_until < now || node->busy_until > now + 1000000) {
        node->busy_until = now;
    }
    node->busy_until += node->picture_us;
    return node->busy_until > limit ? node->busy_until - limit : 0;
}

/*
 * H.264 comes with start codes from gst-dsp, but without from TI's component.
 * Then the parameters have the sizes of the units; the former leaves them
 * undefined. So take them if they add up.
 */
static void find_units(const StreamBuffer *in, DecoderCall *call)
{
    H264InputParams *params = (void *)(unsigned long)in->param_data;
    u32 sum = 0;

    if (!params || in->param_size < sizeof(*params) || !params->num_units ||
        params->num_units > (in->param_size - sizeof(*params)) / 4) {
        return;
    }
    for (u32 i = 0; i < params->num_units; i++) {
        if (params->unit_sizes[i] > in->len) {
            return;
        }
        sum += params->unit_sizes[i];
    }
    if (sum == in->len) {
        call->unit_sizes = (unsigned long)params->unit_sizes;
        call->num_units = params->num_units;
    }
}

/*
 * Decode as long as there are both data and places for pictures. Returns how
 * many microseconds to wait afterwards.
 */
static u32 run_decoder(Node *node)
{
    u32 ahead = 0;
    while (node->queued[INPUT] && node->queued[OUTPUT]) {
        u32 in_address = node->queue[INPUT][0];
        u32 out_address = node->queue[OUTPUT][0];
        StreamBuffer *in = (StreamBuffer *)(unsigned long)in_address;
        StreamBuffer *out = (StreamBuffer *)(unsigned long)out_address;
        DecoderCall call = {
            .op = DECODER_DECODE, .decoder = node->decoder, .data = in->data,
            .size = in->len, .picture = out->data,
            .picture_size = out->size,
        };
        u32 number = in->param_data ? *(u32 *)(unsigned long)in->param_data : 0;
        u32 r = NO_PICTURE, consumed;

        call.number = number;
        if (node->codec == H264) {
            find_units(in, &call);
        }
        own_pages(out->data, out->size);
        r = call_decoder(&call);
        consumed = in->len;     /* it may be gone after the message */
        take(node, INPUT);
        send_message(node, BUFFER | INPUT, in_address, 0);

        /*
         * The plug-in gives the time of each input to one output. An output
         * without content drops that time. It expects none for the headers,
         * except from the MPEG-4 decoder, where it ignores one with content.
         */
        if (r == HEADERS && node->codec != MPEG4) {
            continue;
        }
        take(node, OUTPUT);
        out->len = r == PICTURE || r == HEADERS ? call.picture_size : 0;
        if (out->param_data && out->param_size >= sizeof(OutputParams)) {
            *(OutputParams *)(unsigned long)out->param_data =
                (OutputParams){ r == PICTURE ? call.number : number, consumed,
                                r == REFUSED ? ERROR_REFUSED : 0, 0 };
        }
        ahead = time_ahead(node);
        send_message(node, BUFFER | OUTPUT, out_address, 0);
    }
    return ahead;
}

static int put_message(Node *node, const Message *m, u32 *ahead)
{
    int stream = m->command & 0xff;

    switch (m->command & ~0xff) {
    case BUFFER:
        if (stream > OUTPUT || node->queued[stream] == MAX_QUEUE) {
            return -EINVAL;
        }
        node->queue[stream][node->queued[stream]++] = m->arg1;
        *ahead = run_decoder(node);
        break;
    case STREAM_CONTROL:
        if (m->arg1 == STREAM_FLUSH && stream <= OUTPUT) {
            node->queued[stream] = 0;
        }
        send_message(node, m->command, 0, 0);
        break;
    case STOP:
        node->queued[INPUT] = node->queued[OUTPUT] = 0;
        /* fall through */
    case PAUSE:
    case CONTROL:
        send_message(node, m->command, 0, m->arg2);
        break;
    }
    return 0;
}

/* Wait for another message than at the time of @seen. Returns false if @ms
 * milliseconds, counted down here, are over. */
static int wait_for_activity(int seen, long *ms)
{
    long time[2] = { 0, 20 * 1000000 };

    if (*ms <= 0) {
        return 0;
    }
    /* In short pieces, which is precise enough and saves looking at a clock */
    if (raw_call(SYS_futex, (long)&activity, 0 /* FUTEX_WAIT */, seen,
                 (long)time, 0, 0) == -ETIMEDOUT) {
        *ms -= 20;
    }
    return 1;
}

static int get_message(Node *node, Message *m, long ms)
{
    for (;;) {
        int seen = activity;

        lock(&nodes_lock);
        if (node->num_messages) {
            *m = node->messages[0];
            node->num_messages--;
            memmove(node->messages, node->messages + 1,
                    node->num_messages * sizeof(*m));
            unlock(&nodes_lock);
            return 0;
        }
        unlock(&nodes_lock);
        if (!wait_for_activity(seen, &ms)) {
            return -ETIMEDOUT;
        }
    }
}

/* Of all events, only messages ever happen */
static int wait_for_events(void **events, u32 count, u32 *index, long ms)
{
    for (;;) {
        int seen = activity;

        for (u32 i = 0; i < count; i++) {
            for (Node *node = nodes; node < nodes + MAX_NODES; node++) {
                if (node->codec && node->event == events[i] &&
                    node->num_messages) {
                    *index = i;
                    return 0;
                }
            }
        }
        if (!wait_for_activity(seen, &ms)) {
            return -ETIMEDOUT;
        }
    }
}

static int allocate_node(const u32 *uuid, const DecoderArgs *args, void **ret)
{
    DecoderCall call = { .op = DECODER_OPEN };
    Node *node = nodes;
    int codec;

    switch (uuid[0]) {          /* enough to tell them apart */
    case 0x7e4b8541:
        codec = args->profile == 8 ? H263 : MPEG4;
        break;
    case 0xcb1e9f0f:
        codec = H264;
        break;
    case 0x609dab97:
        codec = args->stream_format == 1 ? VC1 : WMV3;
        break;
    default:
        return -EINVAL;         /* encoders, image processing */
    }
    while (node->codec) {
        if (++node == nodes + MAX_NODES) {
            return -ENOMEM;
        }
    }
    memset(node, 0, sizeof(*node));
    node->width = call.width = args->width;
    node->height = call.height = args->height;
    call.codec = codec;
    node->decoder = call_decoder(&call);
    if (!node->decoder) {
        return -EINVAL;
    }
    node->codec = codec;
    node->picture_us = node->width * node->height * 8 / 100;
    *ret = node;
    return 0;
}

static void free_node(Node *node)
{
    if (node->codec) {
        DecoderCall call = { .op = DECODER_CLOSE, .decoder = node->decoder };

        call_decoder(&call);
        node->codec = 0;
    }
}

int dsp_open(int flags)
{
    DecoderCall call = { .op = DECODER_PROBE };

    /* QEMU may have been built without a decoder */
    if (!call_decoder(&call)) {
        return -2; /* ENOENT */
    }
    return raw_call(5 /* open */, (long)"/dev/null", O_RDWR | flags, 0, 0, 0,
                    0);
}

void dsp_close(void)
{
    lock(&nodes_lock);
    for (int i = 0; i < MAX_NODES; i++) {
        free_node(&nodes[i]);
    }
    unlock(&nodes_lock);
}

int dsp_ioctl(u32 request, void *arg)
{
    void **a = arg;             /* all arguments are four bytes wide */
    Node *node = a[0];
    u32 ahead = 0;
    int r = 0;

    /* Calls for a node, which comes first */
    if (request == GET_MESSAGE || request == PUT_MESSAGE ||
        request == NODE_NOTIFY || request == NODE_DELETE) {
        if (node < nodes || node >= nodes + MAX_NODES || !node->codec) {
            return -EINVAL;
        }
    }
    switch (request) {
    case WAIT_FOR_EVENTS:
        return wait_for_events(a[0], (long)a[1], a[2], (long)a[3]);
    case GET_MESSAGE:
        return get_message(node, a[1], (long)a[2]);
    }

    lock(&nodes_lock);
    switch (request) {
    case ATTACH:
        *(void **)a[2] = nodes; /* any handle */
        break;
    case RESERVE:
        *(void **)a[2] = (void *)0x1000;
        break;
    case MAP:
        *(void **)a[4] = a[1];
        break;
    case NODE_ALLOCATE:
        r = allocate_node(a[1], a[2], a[4]);
        break;
    case NODE_DELETE:
        free_node(node);
        break;
    case PUT_MESSAGE:
        r = put_message(node, a[1], &ahead);
        break;
    case NODE_NOTIFY:
        node->event = a[3];
        break;
    case GET_STATE:
        ((u32 *)a[1])[1] = 2;   /* running */
        break;
    case NODE_TERMINATE:
        *(u32 *)a[1] = 0;
        break;
    case NODE_PROPERTIES:       /* no memory of the program's for the node */
        memset(a[2], 0, 200);
        break;
    case MEMORY_HANDLE:
        *(void **)a[1] = nodes;
        break;
    case MEMORY_INFO:           /* no shared memory either */
        memset(a[1], 0, 12);
        break;
    case REGISTER: case UNREGISTER: case DETACH: case PROCESSOR_NOTIFY:
    case UNRESERVE: case UNMAP: case FLUSH: case INVALIDATE: case NODE_CREATE:
    case NODE_ATTR: case NODE_RUN:
        break;
    default:
        r = -EINVAL;
    }
    unlock(&nodes_lock);
    if (ahead) {
        long time[2] = { ahead / 1000000, ahead % 1000000 * 1000 };

        raw_call(SYS_nanosleep, (long)time, 0, 0, 0, 0, 0);
    }
    return r;
}
