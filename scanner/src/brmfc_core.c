/*
 * brmfc_core.c - Brother MFC-L2700DN scanner protocol (USB).
 *
 * See docs/PROTOCOL.md for the reverse-engineered protocol this implements.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "brmfc.h"
#include "brmfc_internal.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

const int br_resolutions[BR_NUM_RESOLUTIONS] = {100, 150, 200, 300, 400, 600, 1200, 2400};

int br_debug_level;

#define RX_CHUNK 65536        /* bulk-IN request size (multiple of 512) */
#define POLL_MS 500           /* single bulk-IN wait; cancel is checked in between */
#define REPLY_TIMEOUT_MS 5000 /* ESC Q / I / D replies */
#define DATA_TIMEOUT_MS 120000 /* silence allowed while scanning (warm-up, slow ADF) */
#define ADF_FEED_TIMEOUT_MS 60000
#define JOB_END_TIMEOUT_MS 5000

/* Device status bytes (single byte in the stream, or ESC D reply). */
enum {
    ST_JOB_END = 0x80,
    ST_NEXT_PAGE = 0x81,
    ST_PAGE_END = 0x82, /* followed by 9 more bytes */
    ST_CANCEL_ACK = 0x83,
    ST_DUPLEX_FRONT = 0x84,
    ST_DUPLEX_BACK = 0x85,
    ST_STOP_PRESSED = 0x86,
    ST_NO_DOCS = 0xc2,
    ST_JAM = 0xc3,
    ST_COVER_OPEN = 0xc4,
    ST_SERVICE = 0xc5,
    ST_STUCK = 0xc6,
    ST_PROTO_ERROR = 0xd0,
    ST_CANCEL_ACK2 = 0xe3,
    ST_JAM2 = 0xea
};

/* ======================================================================= */
/* logging / misc                                                          */
/* ======================================================================= */

void br_debug_init(void)
{
    const char *e = getenv("SANE_DEBUG_BRMFC");
    if (!e)
        e = getenv("BRMFC_DEBUG");
    if (e)
        br_debug_level = atoi(e);
}

void br_log(int level, const char *fmt, ...)
{
    if (level > br_debug_level)
        return;
    va_list ap;
    fputs("[brmfc] ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static void log_hex(int level, const char *what, const uint8_t *p, size_t n)
{
    if (level > br_debug_level)
        return;
    char line[3 * 80 + 1];
    size_t m = n > 80 ? 80 : n, o = 0;
    for (size_t i = 0; i < m; i++)
        o += snprintf(line + o, sizeof line - o, "%02x ", p[i]);
    br_log(level, "%s (%zu bytes): %s%s", what, n, line, n > m ? "..." : "");
}

const char *br_strstatus(br_status s)
{
    switch (s) {
    case BR_OK: return "ok";
    case BR_EOF: return "end of page";
    case BR_ERR_IO: return "USB I/O error";
    case BR_ERR_NOMEM: return "out of memory";
    case BR_ERR_INVAL: return "invalid argument";
    case BR_ERR_BUSY: return "scanner busy";
    case BR_ERR_NO_DOCS: return "no document in feeder";
    case BR_ERR_JAMMED: return "paper jam";
    case BR_ERR_COVER_OPEN: return "cover open";
    case BR_ERR_DEVICE: return "scanner reported an error";
    case BR_ERR_CANCELLED: return "cancelled";
    case BR_ERR_TIMEOUT: return "timeout";
    case BR_ERR_PROTO: return "protocol error";
    case BR_ERR_ACCESS: return "access denied (USB permissions)";
    case BR_ERR_NOT_FOUND: return "scanner not found";
    }
    return "unknown";
}

static br_status map_device_status(uint8_t st)
{
    switch (st) {
    case ST_NO_DOCS: return BR_ERR_NO_DOCS;
    case ST_JAM:
    case ST_JAM2: return BR_ERR_JAMMED;
    case ST_COVER_OPEN: return BR_ERR_COVER_OPEN;
    case ST_CANCEL_ACK:
    case ST_CANCEL_ACK2:
    case ST_STOP_PRESSED: return BR_ERR_CANCELLED;
    default: return BR_ERR_DEVICE;
    }
}

static const char *device_status_name(uint8_t st)
{
    switch (st) {
    case ST_JOB_END: return "job end";
    case ST_NEXT_PAGE: return "next page";
    case ST_PAGE_END: return "page end";
    case ST_CANCEL_ACK:
    case ST_CANCEL_ACK2: return "cancel acknowledged";
    case ST_DUPLEX_FRONT: return "duplex front";
    case ST_DUPLEX_BACK: return "duplex back";
    case ST_STOP_PRESSED: return "stop key pressed";
    case ST_NO_DOCS: return "no document";
    case ST_JAM:
    case ST_JAM2: return "paper jam";
    case ST_COVER_OPEN: return "cover open";
    case ST_SERVICE: return "service error";
    case ST_STUCK: return "scanner stuck";
    case ST_PROTO_ERROR: return "command not understood";
    }
    return "unknown status";
}

/* ======================================================================= */
/* model table                                                             */
/* ======================================================================= */

#define MAX_MODELS 32
static br_model models[MAX_MODELS] = {
    {0x03bc, "MFC-L2700DN", 1, 1},
};
static int n_models = 1;

const br_model *br_lookup_model(uint16_t pid)
{
    for (int i = 0; i < n_models; i++)
        if (models[i].pid == pid)
            return &models[i];
    return NULL;
}

int br_add_model(uint16_t pid, const char *name)
{
    if (br_lookup_model(pid))
        return 0;
    if (n_models >= MAX_MODELS)
        return -1;
    models[n_models].pid = pid;
    models[n_models].name = strdup(name && *name ? name : "Brother MFC (untested)");
    models[n_models].has_adf = 1;
    models[n_models].tested = 0;
    n_models++;
    return 0;
}

/* ======================================================================= */
/* geometry                                                                */
/* ======================================================================= */

static const char *mode_string(br_mode m)
{
    switch (m) {
    case BR_MODE_LINEART: return "TEXT";
    case BR_MODE_HALFTONE: return "ERRDIF";
    case BR_MODE_GRAY: return "GRAY64";
    case BR_MODE_COLOR: return "CGRAY";
    }
    return "GRAY64";
}

void br_device_resolution(br_mode mode, br_source src, int res, int *xres, int *yres)
{
    int ymax = mode == BR_MODE_COLOR ? 2400 : 1200;
    if (src == BR_SRC_ADF)
        ymax = 600; /* ESC Q reports 600x600 for the feeder */
    *xres = res < 600 ? res : 600;
    *yres = res < ymax ? res : ymax;
}

static int px_floor(double mm, int dpi)
{
    return (int)(mm * dpi / 25.4 + 1e-6);
}

static int px_round(double mm, int dpi)
{
    return (int)lround(mm * dpi / 25.4);
}

/*
 * Translate user parameters into the device scan window (pixels at the
 * device resolution) and the frame the caller will receive.
 */
br_status br_plan(const br_params *p, int dev_xres, int dev_yres, int max_w, int max_h,
                  br_plan_t *pl, br_frame *f)
{
    if (dev_xres <= 0 || dev_yres <= 0 || p->resolution % dev_xres || p->resolution % dev_yres)
        return BR_ERR_INVAL;
    pl->dev_xres = dev_xres;
    pl->dev_yres = dev_yres;
    pl->xscale = p->resolution / dev_xres;
    pl->yscale = p->resolution / dev_yres;

    if (p->br_x - p->tl_x <= 0 || p->br_y - p->tl_y <= 0)
        return BR_ERR_INVAL;
    int x0 = px_round(p->tl_x, dev_xres);
    int y0 = px_round(p->tl_y, dev_yres);
    int w = px_round(p->br_x - p->tl_x, dev_xres);
    int h = px_round(p->br_y - p->tl_y, dev_yres);
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (max_w > 0) {
        if (x0 > max_w - 8)
            x0 = max_w - 8;
        if (x0 + w > max_w)
            w = max_w - x0;
    }
    if (max_h > 0) {
        if (y0 > max_h - 1)
            y0 = max_h - 1;
        if (y0 + h > max_h)
            h = max_h - y0;
    }
    if (p->mode == BR_MODE_LINEART || p->mode == BR_MODE_HALFTONE)
        w &= ~7; /* the scanner returns whole bytes only */
    if (w < 8)
        w = 8;
    if (h < 1)
        h = 1;
    pl->x0 = x0;
    pl->y0 = y0;
    pl->w = w;
    pl->h = h;

    f->pixels_per_line = w * pl->xscale;
    pl->out_lines = h * pl->yscale;
    pl->variable = p->source == BR_SRC_ADF && p->adf_auto_length;
    f->lines = pl->variable ? -1 : pl->out_lines;
    if (p->mode == BR_MODE_COLOR) {
        f->depth = 8;
        f->channels = 3;
        f->bytes_per_line = f->pixels_per_line * 3;
    } else if (p->mode == BR_MODE_GRAY) {
        f->depth = 8;
        f->channels = 1;
        f->bytes_per_line = f->pixels_per_line;
    } else {
        f->depth = 1;
        f->channels = 1;
        f->bytes_per_line = (f->pixels_per_line + 7) / 8;
    }
    pl->dev_bpl = f->depth == 1 ? w / 8 : w;
    return BR_OK;
}

static void default_limits(const br_params *p, int dev_xres, int dev_yres, int *max_w, int *max_h)
{
    *max_w = px_floor(BR_FB_WIDTH_MM, dev_xres);
    *max_h = px_floor(p->source == BR_SRC_ADF ? BR_ADF_HEIGHT_MM : BR_FB_HEIGHT_MM, dev_yres);
}

br_status br_compute_frame(const br_params *p, br_frame *f)
{
    int xr, yr, mw, mh;
    br_plan_t pl;
    br_device_resolution(p->mode, p->source, p->resolution, &xr, &yr);
    default_limits(p, xr, yr, &mw, &mh);
    return br_plan(p, xr, yr, mw, mh, &pl, f);
}

/* ======================================================================= */
/* decoding                                                                */
/* ======================================================================= */

/* PackBits ("RLENGTH"): n < 0x80 -> n+1 literals; n > 0x80 -> repeat 257-n times. */
size_t br_unpackbits(const uint8_t *src, size_t n, uint8_t *dst, size_t cap)
{
    size_t i = 0, o = 0;
    while (i < n) {
        uint8_t c = src[i++];
        if (c < 0x80) {
            size_t cnt = (size_t)c + 1;
            if (i + cnt > n)
                cnt = n - i;
            if (o + cnt > cap)
                cnt = cap - o;
            memcpy(dst + o, src + i, cnt);
            i += c + 1;
            o += cnt;
        } else if (c > 0x80) {
            size_t cnt = 257 - c;
            if (i >= n)
                break;
            if (o + cnt > cap)
                cnt = cap - o;
            memset(dst + o, src[i++], cnt);
            o += cnt;
        }
        /* 0x80 is a no-op */
        if (o >= cap)
            break;
    }
    return o;
}

static inline uint8_t clamp8(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

/* JFIF YCbCr -> RGB, 16.16 fixed point. The scanner sends Cr, Y, Cb planes. */
void br_ycc_to_rgb(const uint8_t *cr, const uint8_t *y, const uint8_t *cb, uint8_t *rgb, int n)
{
    for (int i = 0; i < n; i++) {
        int Y = y[i] << 16, Cb = cb[i] - 128, Cr = cr[i] - 128;
        rgb[3 * i + 0] = clamp8((Y + 91881 * Cr + 32768) >> 16);
        rgb[3 * i + 1] = clamp8((Y - 22554 * Cb - 46802 * Cr + 32768) >> 16);
        rgb[3 * i + 2] = clamp8((Y + 116130 * Cb + 32768) >> 16);
    }
}

/* Horizontal upscaling by an integer factor (linear for 8-bit, replicate for 1-bit). */
static void scale_line(const uint8_t *src, int w, int ch, int depth, int xs, uint8_t *dst)
{
    if (xs == 1) {
        memcpy(dst, src, depth == 1 ? (size_t)w / 8 : (size_t)w * ch);
        return;
    }
    if (depth == 1) {
        int ow = w * xs;
        memset(dst, 0, (size_t)(ow + 7) / 8);
        for (int i = 0; i < ow; i++) {
            int s = i / xs;
            if (src[s >> 3] & (0x80 >> (s & 7)))
                dst[i >> 3] |= 0x80 >> (i & 7);
        }
        return;
    }
    for (int s = 0; s < w; s++) {
        int n = s + 1 < w ? s + 1 : s;
        for (int k = 0; k < xs; k++)
            for (int c = 0; c < ch; c++) {
                int a = src[s * ch + c], b = src[n * ch + c];
                dst[(s * xs + k) * ch + c] = (uint8_t)((a * (xs - k) + b * k + xs / 2) / xs);
            }
    }
}

/* ======================================================================= */
/* USB transport                                                           */
/* ======================================================================= */

static void find_endpoints(libusb_device *udev, int *iface, int *ep_out, int *ep_in)
{
    struct libusb_config_descriptor *cfg;
    *iface = 1;
    *ep_out = 0x04;
    *ep_in = 0x85;
    if (libusb_get_active_config_descriptor(udev, &cfg) != 0)
        return;
    /* The scanner is the first vendor-specific interface with bulk IN+OUT. */
    for (int i = 0; i < cfg->bNumInterfaces; i++) {
        const struct libusb_interface_descriptor *alt = &cfg->interface[i].altsetting[0];
        if (alt->bInterfaceClass != 0xff)
            continue;
        int in = 0, out = 0;
        for (int e = 0; e < alt->bNumEndpoints; e++) {
            const struct libusb_endpoint_descriptor *ep = &alt->endpoint[e];
            if ((ep->bmAttributes & 3) != LIBUSB_TRANSFER_TYPE_BULK)
                continue;
            if (ep->bEndpointAddress & 0x80) {
                if (!in)
                    in = ep->bEndpointAddress;
            } else if (!out) {
                out = ep->bEndpointAddress;
            }
        }
        if (in && out) {
            *iface = alt->bInterfaceNumber;
            *ep_out = out;
            *ep_in = in;
            break;
        }
    }
    libusb_free_config_descriptor(cfg);
}

br_status br_open(libusb_device *udev, const br_model *model, br_dev **out)
{
    br_dev *d = calloc(1, sizeof *d);
    if (!d)
        return BR_ERR_NOMEM;
    d->model = model;
    find_endpoints(udev, &d->iface, &d->ep_out, &d->ep_in);
    int rc = libusb_open(udev, &d->h);
    if (rc) {
        free(d);
        br_log(1, "libusb_open: %s", libusb_error_name(rc));
        return rc == LIBUSB_ERROR_ACCESS ? BR_ERR_ACCESS : BR_ERR_IO;
    }
    libusb_set_auto_detach_kernel_driver(d->h, 1);
    br_log(2, "opened %s: interface %d, bulk out 0x%02x, bulk in 0x%02x", model->name, d->iface,
           d->ep_out, d->ep_in);
    *out = d;
    return BR_OK;
}

static void free_buffers(br_dev *d)
{
    free(d->rx);
    for (int i = 0; i < 3; i++)
        free(d->plane[i]);
    free(d->dline);
    free(d->unpack);
    free(d->rgb);
    free(d->out);
    d->rx = d->dline = d->unpack = d->rgb = d->out = NULL;
    d->plane[0] = d->plane[1] = d->plane[2] = NULL;
    d->rx_cap = d->rx_start = d->rx_end = 0;
}

void br_close(br_dev *d)
{
    if (!d)
        return;
    br_cancel(d);
    if (d->h)
        libusb_close(d->h);
    free_buffers(d);
    free(d);
}

const br_model *br_dev_model(const br_dev *d)
{
    return d->model;
}

static br_status raw_read(br_dev *d, uint8_t *buf, int cap, int timeout_ms, int *got)
{
    *got = 0;
    if (d->replay) {
        size_t left = d->replay_len - d->replay_pos;
        if (!left)
            return BR_ERR_IO; /* recorded stream exhausted */
        if (left > (size_t)cap)
            left = cap;
        memcpy(buf, d->replay + d->replay_pos, left);
        d->replay_pos += left;
        *got = (int)left;
        return BR_OK;
    }
    if (!d->h)
        return BR_ERR_IO;
    int rc = libusb_bulk_transfer(d->h, d->ep_in, buf, cap, got, timeout_ms);
    if (rc == LIBUSB_ERROR_TIMEOUT)
        return *got ? BR_OK : BR_ERR_TIMEOUT;
    if (rc) {
        br_log(1, "bulk read: %s", libusb_error_name(rc));
        return rc == LIBUSB_ERROR_NO_DEVICE ? BR_ERR_IO : BR_ERR_IO;
    }
    return BR_OK;
}

static br_status raw_write(br_dev *d, const uint8_t *buf, int len)
{
    if (d->replay)
        return BR_OK;
    int done = 0;
    int rc = libusb_bulk_transfer(d->h, d->ep_out, (unsigned char *)buf, len, &done, 5000);
    if (rc || done != len) {
        br_log(1, "bulk write: %s (%d/%d)", libusb_error_name(rc), done, len);
        return BR_ERR_IO;
    }
    log_hex(3, "sent", buf, len);
    return BR_OK;
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/*
 * Make sure at least `need` unread bytes are buffered, waiting at most
 * `idle_ms` without receiving anything. Note: when it has nothing to send,
 * the scanner usually answers a bulk-IN request with a zero-length packet
 * instead of letting it time out, so "no data" can arrive quickly.
 */
static br_status rx_fill(br_dev *d, size_t need, int idle_ms)
{
    long long deadline = now_ms() + idle_ms;
    while (d->rx_end - d->rx_start < need) {
        if (d->cancel_requested)
            return BR_ERR_CANCELLED;
        if (d->rx_start && d->rx_cap - d->rx_end < RX_CHUNK) {
            memmove(d->rx, d->rx + d->rx_start, d->rx_end - d->rx_start);
            d->rx_end -= d->rx_start;
            d->rx_start = 0;
        }
        if (d->rx_cap - d->rx_end < RX_CHUNK) {
            size_t cap = d->rx_cap ? d->rx_cap * 2 : 4 * RX_CHUNK;
            while (cap - d->rx_end < RX_CHUNK)
                cap *= 2;
            uint8_t *n = realloc(d->rx, cap);
            if (!n)
                return BR_ERR_NOMEM;
            d->rx = n;
            d->rx_cap = cap;
        }
        int got;
        br_status s = raw_read(d, d->rx + d->rx_end, RX_CHUNK, POLL_MS, &got);
        if (s == BR_ERR_TIMEOUT || (s == BR_OK && got == 0)) {
            if (now_ms() >= deadline)
                return BR_ERR_TIMEOUT;
            if (s == BR_OK)
                usleep(10000); /* zero-length packet: don't spin */
            continue;
        }
        if (s)
            return s;
        br_log(4, "bulk in: %d bytes", got);
        d->rx_end += got;
        deadline = now_ms() + idle_ms;
    }
    return BR_OK;
}

static void rx_reset(br_dev *d)
{
    d->rx_start = d->rx_end = 0;
}

/* ======================================================================= */
/* session and commands                                                    */
/* ======================================================================= */

static br_status vendor_request(br_dev *d, uint8_t req, uint8_t reply[5])
{
    int rc = libusb_control_transfer(d->h, 0xc0, req, 0x0002, 0, reply, 5, 5000);
    if (rc < 0) {
        br_log(1, "control request %d: %s", req, libusb_error_name(rc));
        return BR_ERR_IO;
    }
    log_hex(3, req == 1 ? "open session" : "close session", reply, rc);
    if (rc != 5 || reply[0] != 5 || reply[1] != 0x10 || reply[2] != req)
        return BR_ERR_PROTO;
    return BR_OK;
}

static br_status claim(br_dev *d)
{
    if (d->claimed || d->replay)
        return BR_OK;
    int rc = libusb_claim_interface(d->h, d->iface);
    if (rc) {
        br_log(1, "claim interface %d: %s", d->iface, libusb_error_name(rc));
        return rc == LIBUSB_ERROR_BUSY ? BR_ERR_BUSY
               : rc == LIBUSB_ERROR_ACCESS ? BR_ERR_ACCESS : BR_ERR_IO;
    }
    d->claimed = 1;
    libusb_clear_halt(d->h, d->ep_out);
    return BR_OK;
}

static void release(br_dev *d)
{
    if (d->claimed && d->h)
        libusb_release_interface(d->h, d->iface);
    d->claimed = 0;
}

br_status br_session_begin(br_dev *d)
{
    if (d->session)
        return BR_OK;
    br_status s = claim(d);
    if (s)
        return s;
    uint8_t r[5];
    for (int attempt = 0; attempt < 3; attempt++) {
        s = vendor_request(d, 1, r);
        if (s)
            break;
        /* r[3..4] = 0x0002 (scanner); bit 15 set means "busy" (printing, copying...) */
        if (!(r[4] & 0x80)) {
            d->session = 1;
            break;
        }
        br_log(1, "scanner busy, retrying");
        vendor_request(d, 2, r);
        s = BR_ERR_BUSY;
        sleep(1);
    }
    if (!d->session) {
        release(d);
        return s ? s : BR_ERR_BUSY;
    }
    /* Throw away anything left over from an interrupted job: read until the
     * scanner has been quiet for 200 ms (it answers with zero-length packets). */
    rx_reset(d);
    uint8_t junk[RX_CHUNK];
    int got, total = 0;
    long long quiet_until = now_ms() + 200, give_up = now_ms() + 3000;
    while (now_ms() < quiet_until && now_ms() < give_up) {
        br_status r = raw_read(d, junk, sizeof junk, 50, &got);
        if (r != BR_OK && r != BR_ERR_TIMEOUT)
            break;
        if (got > 0) {
            total += got;
            quiet_until = now_ms() + 200;
        } else if (r == BR_OK) {
            usleep(10000);
        }
    }
    if (total)
        br_log(1, "discarded %d stale bytes", total);
    d->after_query = 0;
    return BR_OK;
}

void br_session_end(br_dev *d)
{
    uint8_t r[5];
    if (d->session && d->h)
        vendor_request(d, 2, r);
    d->session = 0;
    release(d);
}

/* Send ESC <body> 0x80. `body` is e.g. "I\nR=300,300\nM=GRAY64\n". */
static br_status send_command(br_dev *d, const char *body)
{
    uint8_t buf[512];
    size_t n = strlen(body);
    if (n + 2 > sizeof buf)
        return BR_ERR_INVAL;
    buf[0] = 0x1b;
    memcpy(buf + 1, body, n);
    buf[n + 1] = 0x80;
    return raw_write(d, buf, (int)n + 2);
}

static br_status read_reply(br_dev *d, uint8_t *buf, size_t cap, size_t *len)
{
    rx_reset(d);
    br_status s = rx_fill(d, 1, REPLY_TIMEOUT_MS);
    if (s)
        return s;
    size_t n = d->rx_end - d->rx_start;
    if (n > cap)
        n = cap;
    memcpy(buf, d->rx + d->rx_start, n);
    rx_reset(d);
    *len = n;
    return BR_OK;
}

/*
 * ESC Q. The scanner answers nothing else in the same session afterwards,
 * so the session is restarted before the next command (Brother's driver
 * also runs ESC Q in a session of its own).
 */
br_status br_query(br_dev *d, uint8_t *buf, size_t cap, size_t *len)
{
    br_status s = send_command(d, "Q\n");
    if (!s)
        s = read_reply(d, buf, cap, len);
    if (!s)
        log_hex(2, "ESC Q reply", buf, *len);
    d->after_query = 1;
    return s;
}

static br_status ensure_fresh_session(br_dev *d)
{
    if (!d->after_query)
        return BR_OK;
    br_session_end(d);
    return br_session_begin(d);
}

br_status br_inquire(br_dev *d, int xres, int yres, br_mode mode, br_inquiry *inq)
{
    char cmd[64];
    uint8_t r[256];
    size_t n;
    snprintf(cmd, sizeof cmd, "I\nR=%d,%d\nM=%s\n", xres, yres, mode_string(mode));
    br_status s = ensure_fresh_session(d);
    if (!s)
        s = send_command(d, cmd);
    if (!s)
        s = read_reply(d, r, sizeof r - 1, &n);
    if (s)
        return s;
    log_hex(2, "ESC I reply", r, n);
    /* 0x00, LE16 length, then "xres,yres,?,w_mm,w_px,h_mm,h_px," */
    r[n] = 0;
    size_t i = 0;
    while (i < n && (r[i] < '0' || r[i] > '9'))
        i++;
    memset(inq, 0, sizeof *inq);
    if (sscanf((char *)r + i, "%d,%d,%d,%d,%d,%d,%d", &inq->xres, &inq->yres, &inq->unknown,
               &inq->max_w_mm, &inq->max_w_px, &inq->max_h_mm, &inq->max_h_px) != 7)
        return BR_ERR_PROTO;
    br_log(2, "inquiry: %dx%d dpi, max %d px (%d mm) x %d px (%d mm)", inq->xres, inq->yres,
           inq->max_w_px, inq->max_w_mm, inq->max_h_px, inq->max_h_mm);
    return BR_OK;
}

br_status br_adf_status(br_dev *d, uint8_t *status)
{
    uint8_t r[16];
    size_t n;
    br_status s = ensure_fresh_session(d);
    if (!s)
        s = send_command(d, "D\nADF\n");
    if (!s)
        s = read_reply(d, r, sizeof r, &n);
    if (s)
        return s;
    *status = r[0];
    br_log(2, "ADF status 0x%02x (%s)", r[0], r[0] == ST_JOB_END ? "paper loaded" : device_status_name(r[0]));
    return BR_OK;
}

/* ======================================================================= */
/* scan stream                                                             */
/* ======================================================================= */

enum { EV_BLOCK, EV_PAGE_END, EV_STATUS };

typedef struct {
    int kind;
    uint8_t type;
    const uint8_t *data; /* valid until the next rx_fill() */
    size_t len;
} br_event;

static br_status next_event(br_dev *d, br_event *ev, int idle_ms)
{
    br_status s = rx_fill(d, 1, idle_ms);
    if (s)
        return s;
    uint8_t t = d->rx[d->rx_start];
    ev->type = t;
    if (t == ST_PAGE_END) {
        if ((s = rx_fill(d, 10, idle_ms)))
            return s;
        log_hex(2, "page end", d->rx + d->rx_start, 10);
        d->rx_start += 10;
        ev->kind = EV_PAGE_END;
        return BR_OK;
    }
    if (t & 0x80) {
        d->rx_start += 1;
        ev->kind = EV_STATUS;
        br_log(2, "status 0x%02x: %s", t, device_status_name(t));
        return BR_OK;
    }
    /* data block: type, 9 bytes (constant 07 00, page LE16, 84 ...), LE16 length */
    if ((s = rx_fill(d, 12, idle_ms)))
        return s;
    size_t len = d->rx[d->rx_start + 10] | (size_t)d->rx[d->rx_start + 11] << 8;
    if ((s = rx_fill(d, 12 + len, idle_ms)))
        return s;
    ev->kind = EV_BLOCK;
    ev->data = d->rx + d->rx_start + 12;
    ev->len = len;
    d->rx_start += 12 + len;
    return BR_OK;
}

static br_status peek_byte(br_dev *d, uint8_t *b, int idle_ms)
{
    br_status s = rx_fill(d, 1, idle_ms);
    if (!s)
        *b = d->rx[d->rx_start];
    return s;
}

static uint8_t white_byte(const br_dev *d)
{
    return d->f.depth == 1 ? 0x00 : 0xff; /* 1-bit: 1 = black */
}

static br_status alloc_job_buffers(br_dev *d)
{
    size_t w = (size_t)d->pl.w;
    free_buffers(d);
    for (int i = 0; i < 3; i++)
        d->plane[i] = malloc(w);
    d->dline = malloc(w + 8);
    d->unpack_cap = w * 2 + 64;
    d->unpack = malloc(d->unpack_cap);
    d->rgb = malloc(w * 3);
    d->out = malloc((size_t)d->f.bytes_per_line);
    if (!d->plane[0] || !d->plane[1] || !d->plane[2] || !d->dline || !d->unpack || !d->rgb ||
        !d->out)
        return BR_ERR_NOMEM;
    return BR_OK;
}

static void begin_page(br_dev *d)
{
    d->page_active = 1;
    d->page_ended = 0;
    d->lines_out = 0;
    d->dev_lines = 0;
    d->paper_end = 0;
    d->plane_mask = 0;
    d->out_pos = (size_t)d->f.bytes_per_line; /* nothing pending */
    d->out_repeat = 0;
    d->warned_jpeg = 0;
}

/* Decode one data block; returns 1 when an output line is ready in d->out. */
static int decode_block(br_dev *d, uint8_t type, const uint8_t *data, size_t len)
{
    const uint8_t *src = data;
    size_t n = len;
    if (type == 0x64) {
        if (!d->warned_jpeg++)
            br_log(1, "unexpected JPEG block, ignored");
        return 0;
    }
    if ((type & 0xe0) != 0x40) {
        br_log(1, "unknown block type 0x%02x (%zu bytes) ignored", type, len);
        return 0;
    }
    if ((type & 0x03) == 0x02) {
        n = br_unpackbits(data, len, d->unpack, d->unpack_cap);
        src = d->unpack;
    } else if (type & 0x03) {
        br_log(1, "unknown compression in block 0x%02x", type);
        return 0;
    }

    int plane = (type & 0x1c) >> 2; /* 0 gray/mono, 1 Cr, 2 Y, 3 Cb */
    size_t want = (size_t)d->pl.dev_bpl;
    if (plane == 0) {
        if (d->f.channels != 1)
            return 0;
        size_t c = n < want ? n : want;
        memcpy(d->dline, src, c);
        memset(d->dline + c, white_byte(d), want - c);
        scale_line(d->dline, d->pl.w, 1, d->f.depth, d->pl.xscale, d->out);
        d->dev_lines++;
        return 1;
    }
    if (plane > 3 || d->f.channels != 3)
        return 0;
    int idx = plane - 1;
    if (d->plane_mask & (1u << idx)) {
        br_log(1, "colour plane %d repeated before line was complete", idx);
        d->plane_mask = 0;
    }
    size_t c = n < want ? n : want;
    memcpy(d->plane[idx], src, c);
    memset(d->plane[idx] + c, idx == 1 ? 0xff : 0x80, want - c);
    d->plane_mask |= 1u << idx;
    if (d->plane_mask != 7)
        return 0;
    d->plane_mask = 0;
    br_ycc_to_rgb(d->plane[0], d->plane[1], d->plane[2], d->rgb, d->pl.w);
    scale_line(d->rgb, d->pl.w, 3, 8, d->pl.xscale, d->out);
    d->dev_lines++;
    return 1;
}

/* Produce the next device line into d->out. BR_EOF once the page has ended. */
static br_status next_device_line(br_dev *d)
{
    for (;;) {
        if (d->page_ended)
            return BR_EOF;
        br_event ev;
        br_status s = next_event(d, &ev, DATA_TIMEOUT_MS);
        if (s)
            return s;
        switch (ev.kind) {
        case EV_PAGE_END:
            d->page_ended = 1;
            return BR_EOF;
        case EV_STATUS:
            if (ev.type == ST_JOB_END) { /* job ended without page end marker */
                d->page_ended = 1;
                d->job_active = 0;
                return BR_EOF;
            }
            if (ev.type == ST_NEXT_PAGE || ev.type == ST_DUPLEX_FRONT || ev.type == ST_DUPLEX_BACK)
                continue;
            return map_device_status(ev.type);
        case EV_BLOCK:
            if (decode_block(d, ev.type, ev.data, ev.len))
                return BR_OK;
            continue;
        }
    }
}

/* After the last wanted line: consume the rest of the page, then wrap up. */
static br_status finish_page(br_dev *d)
{
    br_status s = BR_OK;
    int extra = 0;
    while (!d->page_ended && !s) {
        s = next_device_line(d);
        if (s == BR_OK)
            extra++;
    }
    if (s == BR_EOF)
        s = BR_OK;
    if (extra)
        br_log(2, "dropped %d surplus lines", extra);
    br_log(2, "page done: %d device lines, %d output lines", d->dev_lines, d->lines_out);
    d->page_active = 0;
    if (s)
        return s;

    if (d->p.source == BR_SRC_FLATBED && d->job_active) {
        /* Flatbed: the job-end byte follows right away; release the scanner. */
        uint8_t b;
        if (peek_byte(d, &b, JOB_END_TIMEOUT_MS) == BR_OK && b == ST_JOB_END)
            d->rx_start++;
        else
            br_log(1, "no job-end byte after flatbed page");
        d->job_active = 0;
    }
    if (!d->job_active)
        br_session_end(d);
    return BR_OK;
}

br_status br_read(br_dev *d, uint8_t *buf, size_t max, size_t *len)
{
    *len = 0;
    if (!d->page_active)
        return d->cancel_requested ? BR_ERR_CANCELLED : BR_EOF;
    d->in_io = 1;
    br_status s = BR_OK;
    size_t bpl = (size_t)d->f.bytes_per_line;
    while (*len < max) {
        if (d->cancel_requested) {
            s = BR_ERR_CANCELLED;
            break;
        }
        if (d->out_pos < bpl) {
            size_t c = bpl - d->out_pos;
            if (c > max - *len)
                c = max - *len;
            memcpy(buf + *len, d->out + d->out_pos, c);
            d->out_pos += c;
            *len += c;
            continue;
        }
        if (d->lines_out >= d->pl.out_lines || d->paper_end) {
            if (*len)
                break; /* deliver what we have; EOF on the next call */
            s = finish_page(d);
            if (!s)
                s = BR_EOF;
            break;
        }
        if (d->out_repeat > 0) { /* vertical upscaling: repeat the line */
            d->out_repeat--;
        } else {
            s = next_device_line(d);
            if (s == BR_EOF && d->pl.variable) {
                /* feeder: the scanner ended the page at the paper's end */
                d->paper_end = 1;
                s = BR_OK;
                continue;
            }
            if (s == BR_EOF) {
                /* scanner sent fewer lines than requested: pad with white */
                memset(d->out, white_byte(d), bpl);
                s = BR_OK;
            } else if (s) {
                break;
            } else {
                d->out_repeat = d->pl.yscale - 1;
            }
        }
        d->out_pos = 0;
        d->lines_out++;
    }
    d->in_io = 0;
    if (s && s != BR_EOF) {
        br_log(1, "read failed: %s", br_strstatus(s));
        d->page_active = 0;
        int was_cancel = d->cancel_requested;
        br_cancel(d);
        if (was_cancel)
            s = BR_ERR_CANCELLED;
    }
    return s;
}

/* ======================================================================= */
/* job control                                                             */
/* ======================================================================= */

static br_status start_job(br_dev *d, const br_params *p, br_frame *frame)
{
    br_status s = br_session_begin(d);
    if (s)
        return s;

    int xr, yr;
    br_inquiry inq;
    br_device_resolution(p->mode, p->source, p->resolution, &xr, &yr);
    if ((s = br_inquire(d, xr, yr, p->mode, &inq)))
        goto fail;
    if (p->resolution % inq.xres || p->resolution % inq.yres) {
        br_log(1, "scanner offered %dx%d dpi for %d dpi", inq.xres, inq.yres, p->resolution);
        s = BR_ERR_INVAL;
        goto fail;
    }
    int max_h = p->source == BR_SRC_ADF ? px_floor(BR_ADF_HEIGHT_MM, inq.yres) : inq.max_h_px;
    d->p = *p;
    if ((s = br_plan(p, inq.xres, inq.yres, inq.max_w_px, max_h, &d->pl, &d->f)))
        goto fail;

    /* ESC D must follow ESC I; it reports whether paper is in the feeder. */
    uint8_t adf;
    if ((s = br_adf_status(d, &adf)))
        goto fail;
    if (p->source == BR_SRC_ADF && adf != ST_JOB_END) {
        s = map_device_status(adf);
        goto fail;
    }

    char cmd[256];
    int bright = p->brightness + 50, contr = p->contrast + 50;
    if (p->mode == BR_MODE_GRAY || p->mode == BR_MODE_COLOR)
        bright = contr = 50; /* only used by the scanner for lineart/halftone */
    snprintf(cmd, sizeof cmd,
             "X\nR=%d,%d\nM=%s\nC=RLENGTH\nB=%d\nN=%d\nA=%d,%d,%d,%d\n%sS=NORMAL_SCAN\nP=0\nG=0\nL=0\n",
             inq.xres, inq.yres, mode_string(p->mode), bright, contr, d->pl.x0, d->pl.y0,
             d->pl.x0 + d->pl.w, d->pl.y0 + d->pl.h, p->source == BR_SRC_ADF ? "D=SIN\n" : "");
    br_log(2, "scan window %dx%d+%d+%d at %dx%d dpi -> %dx%d output", d->pl.w, d->pl.h, d->pl.x0,
           d->pl.y0, inq.xres, inq.yres, d->f.pixels_per_line, d->f.lines);
    if ((s = alloc_job_buffers(d)))
        goto fail;
    rx_reset(d);
    if ((s = send_command(d, cmd)))
        goto fail;
    d->job_active = 1;
    begin_page(d);
    *frame = d->f;
    return BR_OK;

fail:
    br_session_end(d);
    return s;
}

/* Wait for the next ADF sheet of a running job. */
static br_status next_adf_page(br_dev *d, br_frame *frame)
{
    for (;;) {
        uint8_t b;
        br_status s = peek_byte(d, &b, ADF_FEED_TIMEOUT_MS);
        if (s)
            return s;
        if (b < 0x80) { /* image data: the next sheet is coming */
            begin_page(d);
            *frame = d->f;
            return BR_OK;
        }
        br_event ev;
        if ((s = next_event(d, &ev, ADF_FEED_TIMEOUT_MS)))
            return s;
        if (ev.kind == EV_PAGE_END || b == ST_NEXT_PAGE || b == ST_DUPLEX_FRONT ||
            b == ST_DUPLEX_BACK)
            continue;
        if (b == ST_JOB_END) {
            d->job_active = 0;
            return BR_ERR_NO_DOCS;
        }
        return map_device_status(b);
    }
}

static int same_params(const br_params *a, const br_params *b)
{
    /* field by field: the struct has padding, so memcmp is not reliable */
    return a->mode == b->mode && a->source == b->source && a->resolution == b->resolution &&
           a->tl_x == b->tl_x && a->tl_y == b->tl_y && a->br_x == b->br_x && a->br_y == b->br_y &&
           a->brightness == b->brightness && a->contrast == b->contrast &&
           a->adf_auto_length == b->adf_auto_length;
}

br_status br_start(br_dev *d, const br_params *p, br_frame *frame)
{
    br_status s;
    d->cancel_requested = 0;
    if (d->page_active) /* previous page not read to the end */
        br_cancel(d);
    d->in_io = 1; /* a signal-handler cancel must only set the flag from here on */
    if (d->job_active && p->source == BR_SRC_ADF && d->p.source == BR_SRC_ADF &&
        same_params(p, &d->p)) {
        s = next_adf_page(d, frame);
        if (s) {
            if (d->job_active)
                br_cancel(d);
            else
                br_session_end(d);
        }
    } else {
        if (d->job_active)
            br_cancel(d);
        s = start_job(d, p, frame);
    }
    d->in_io = 0;
    if (!s && d->cancel_requested) { /* cancelled while starting */
        br_cancel(d);
        s = BR_ERR_CANCELLED;
    }
    return s;
}

void br_cancel(br_dev *d)
{
    if (d->job_active && d->session && !d->replay) {
        uint8_t b;
        d->cancel_requested = 0; /* allow the I/O below */
        /* Between pages the job may already be over (0x80 pending). */
        if (d->page_ended && peek_byte(d, &b, 300) == BR_OK && b == ST_JOB_END) {
            d->job_active = 0;
        } else {
            static const uint8_t esc_r[2] = {0x1b, 'R'};
            br_log(2, "sending cancel (ESC R)");
            raw_write(d, esc_r, 2);
            /* Discard image data until the scanner acknowledges (max 20 s). */
            long long give_up = now_ms() + 20000;
            while (now_ms() < give_up) {
                br_event ev;
                if (next_event(d, &ev, 10000) != BR_OK)
                    break;
                if (ev.kind == EV_STATUS &&
                    (ev.type == ST_CANCEL_ACK || ev.type == ST_CANCEL_ACK2 || ev.type == ST_JOB_END))
                    break;
            }
        }
    }
    d->job_active = 0;
    d->page_active = 0;
    d->page_ended = 0;
    rx_reset(d);
    if (!d->replay)
        br_session_end(d);
}

void br_request_cancel(br_dev *d)
{
    d->cancel_requested = 1;
}

int br_in_io(const br_dev *d)
{
    return d->in_io;
}

/* ======================================================================= */
/* offline replay (tests)                                                  */
/* ======================================================================= */

br_status br_replay_start(const uint8_t *stream, size_t len, const br_params *p, int dev_xres,
                          int dev_yres, br_dev **out, br_frame *frame)
{
    br_dev *d = calloc(1, sizeof *d);
    if (!d)
        return BR_ERR_NOMEM;
    d->replay = stream;
    d->replay_len = len;
    d->p = *p;
    br_status s = br_plan(p, dev_xres, dev_yres, 0, 0, &d->pl, &d->f);
    if (!s)
        s = alloc_job_buffers(d);
    if (s) {
        free_buffers(d);
        free(d);
        return s;
    }
    d->job_active = 1;
    begin_page(d);
    *frame = d->f;
    *out = d;
    return BR_OK;
}

void br_replay_free(br_dev *d)
{
    free_buffers(d);
    free(d);
}
