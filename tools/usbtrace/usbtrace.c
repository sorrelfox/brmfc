/*
 * usbtrace.c - LD_PRELOAD USB traffic logger for closed-source SANE backends
 *              that load libusb at run time via dlopen()/dlsym().
 *
 * Brother's libsane-brother4.so never links libusb directly; it dlopen()s
 * libusb-1.0 (or libusb-0.1) and fetches every entry point with dlsym().
 * Interposing the libusb symbols themselves therefore does nothing, so this
 * library interposes dlsym() and hands back logging wrappers for the transfer
 * functions instead.
 *
 * Output: binary record file named by $USBTRACE (default ./usbtrace.bin).
 * Decode it with tools/usbtrace/decode_trace.py.
 *
 * Record layout (little endian):
 *   double   t          seconds since first record
 *   int32    kind       0=control 1=bulk 2=interrupt 3=text event
 *   int32    ep         endpoint (bulk/intr) or bmRequestType (control)
 *   int32    req_len    requested length
 *   int32    actual     bytes actually transferred (payload length that follows)
 *   int32    ret        return value of the wrapped call
 *   uint8    setup[8]   control setup packet (zeros otherwise)
 *   uint8    payload[actual]
 *
 * Build: gcc -O2 -shared -fPIC -o usbtrace.so usbtrace.c -ldl -lpthread
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

typedef void *(*dlsym_fn)(void *, const char *);

static dlsym_fn real_dlsym;
static FILE *trace;
static double t0;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
/* >0 while inside a libusb-0.1 wrapper: libusb-compat forwards to libusb-1.0,
 * which is hooked too, so the nested call must not be logged a second time. */
static __thread int compat_depth;

#pragma pack(push, 1)
struct rec {
    double t;
    int32_t kind, ep, req_len, actual, ret;
    uint8_t setup[8];
};
#pragma pack(pop)

static double now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static void ensure_real_dlsym(void)
{
    if (real_dlsym)
        return;
    real_dlsym = (dlsym_fn)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
    if (!real_dlsym)
        real_dlsym = (dlsym_fn)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
}

static void emit(int kind, int ep, int req_len, int actual, int ret,
                 const uint8_t *setup, const void *data)
{
    pthread_mutex_lock(&lock);
    if (!trace) {
        const char *p = getenv("USBTRACE");
        trace = fopen(p ? p : "usbtrace.bin", "wb");
        t0 = now();
    }
    if (trace) {
        struct rec r;
        memset(&r, 0, sizeof r);
        r.t = now() - t0;
        r.kind = kind;
        r.ep = ep;
        r.req_len = req_len;
        r.actual = actual < 0 ? 0 : actual;
        r.ret = ret;
        if (setup)
            memcpy(r.setup, setup, 8);
        fwrite(&r, sizeof r, 1, trace);
        if (r.actual && data)
            fwrite(data, 1, r.actual, trace);
        fflush(trace);
    }
    pthread_mutex_unlock(&lock);
}

static void event(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n >= (int)sizeof buf)
        n = sizeof buf - 1;
    emit(3, 0, 0, n, 0, NULL, buf);
}

/* ---------------- libusb-1.0 wrappers ---------------- */

typedef int (*bulk1_fn)(void *, unsigned char, unsigned char *, int, int *, unsigned int);
typedef int (*ctrl1_fn)(void *, uint8_t, uint8_t, uint16_t, uint16_t, unsigned char *, uint16_t, unsigned int);
typedef int (*int1_fn)(void *, int);

static bulk1_fn r_bulk1;
static ctrl1_fn r_ctrl1;
static int1_fn r_claim1, r_release1, r_setcfg1, r_clearhalt_dummy;

static int w_bulk1(void *h, unsigned char ep, unsigned char *d, int len, int *xfer, unsigned int to)
{
    int local = 0;
    if (!xfer)
        xfer = &local;
    int ret = r_bulk1(h, ep, d, len, xfer, to);
    if (!compat_depth)
        emit(1, ep, len, *xfer, ret, NULL, d);
    return ret;
}

static int w_ctrl1(void *h, uint8_t rt, uint8_t rq, uint16_t val, uint16_t idx,
                   unsigned char *d, uint16_t len, unsigned int to)
{
    uint8_t setup[8] = {rt, rq, val & 0xff, val >> 8, idx & 0xff, idx >> 8, len & 0xff, len >> 8};
    int ret = r_ctrl1(h, rt, rq, val, idx, d, len, to);
    int n = ret > 0 ? ret : 0;
    if (!(rt & 0x80))
        n = len; /* OUT: log what we sent */
    if (!compat_depth)
        emit(0, rt, len, n, ret, setup, d);
    return ret;
}

static int w_claim1(void *h, int iface)
{
    int ret = r_claim1(h, iface);
    event("libusb_claim_interface(%d) = %d", iface, ret);
    return ret;
}

static int w_release1(void *h, int iface)
{
    int ret = r_release1(h, iface);
    event("libusb_release_interface(%d) = %d", iface, ret);
    return ret;
}

static int w_setcfg1(void *h, int cfg)
{
    int ret = r_setcfg1(h, cfg);
    event("libusb_set_configuration(%d) = %d", cfg, ret);
    return ret;
}

typedef int (*clearhalt1_fn)(void *, unsigned char);
static clearhalt1_fn r_clearhalt1;
static int w_clearhalt1(void *h, unsigned char ep)
{
    int ret = r_clearhalt1(h, ep);
    event("libusb_clear_halt(0x%02x) = %d", ep, ret);
    return ret;
}

/* ---------------- libusb-0.1 wrappers ---------------- */

typedef int (*bulk0_fn)(void *, int, char *, int, int);
typedef int (*ctrl0_fn)(void *, int, int, int, int, char *, int, int);
static bulk0_fn r_bw0, r_br0;
static ctrl0_fn r_ctrl0;

static int w_bw0(void *h, int ep, char *d, int len, int to)
{
    compat_depth++;
    int ret = r_bw0(h, ep, d, len, to);
    compat_depth--;
    emit(1, ep, len, ret > 0 ? ret : 0, ret, NULL, d);
    return ret;
}

static int w_br0(void *h, int ep, char *d, int len, int to)
{
    compat_depth++;
    int ret = r_br0(h, ep, d, len, to);
    compat_depth--;
    emit(1, ep | 0x80, len, ret > 0 ? ret : 0, ret, NULL, d);
    return ret;
}

static int w_ctrl0(void *h, int rt, int rq, int val, int idx, char *d, int len, int to)
{
    uint8_t setup[8] = {rt, rq, val & 0xff, (val >> 8) & 0xff, idx & 0xff, (idx >> 8) & 0xff,
                        len & 0xff, (len >> 8) & 0xff};
    compat_depth++;
    int ret = r_ctrl0(h, rt, rq, val, idx, d, len, to);
    compat_depth--;
    int n = ret > 0 ? ret : 0;
    if (!(rt & 0x80))
        n = len;
    emit(0, rt, len, n, ret, setup, d);
    return ret;
}

/* ---------------- dlsym interposer ---------------- */

#define HOOK(name, realvar, wrapper)              \
    if (strcmp(sym, name) == 0) {                 \
        realvar = (__typeof__(realvar))p;         \
        event("hooked %s", name);                 \
        return (void *)wrapper;                   \
    }

void *dlsym(void *handle, const char *sym)
{
    ensure_real_dlsym();
    void *p = real_dlsym(handle, sym);
    if (!p)
        return p;
    HOOK("libusb_bulk_transfer", r_bulk1, w_bulk1);
    HOOK("libusb_control_transfer", r_ctrl1, w_ctrl1);
    HOOK("libusb_claim_interface", r_claim1, w_claim1);
    HOOK("libusb_release_interface", r_release1, w_release1);
    HOOK("libusb_set_configuration", r_setcfg1, w_setcfg1);
    HOOK("libusb_clear_halt", r_clearhalt1, w_clearhalt1);
    HOOK("usb_bulk_write", r_bw0, w_bw0);
    HOOK("usb_bulk_read", r_br0, w_br0);
    HOOK("usb_control_msg", r_ctrl0, w_ctrl0);
    (void)r_clearhalt_dummy;
    return p;
}
