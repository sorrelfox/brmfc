/*
 * brmfc-scan - command-line scanning with the brmfc driver, no SANE install
 * needed. It calls the backend's SANE entry points directly, so it exercises
 * exactly the code that scanimage / Simple Scan / XSane use.
 *
 *   brmfc-scan -L
 *   brmfc-scan --info [--resolution N] [--mode M]
 *   brmfc-scan [options] -o page.pnm
 *   brmfc-scan --source ADF [options] --batch 'page-%03d.pnm'
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include <sane/sane.h>

#include "brmfc.h"
#include "brmfc_internal.h"

SANE_Status sane_brmfc_init(SANE_Int *, SANE_Auth_Callback);
void sane_brmfc_exit(void);
SANE_Status sane_brmfc_get_devices(const SANE_Device ***, SANE_Bool);
SANE_Status sane_brmfc_open(SANE_String_Const, SANE_Handle *);
void sane_brmfc_close(SANE_Handle);
const SANE_Option_Descriptor *sane_brmfc_get_option_descriptor(SANE_Handle, SANE_Int);
SANE_Status sane_brmfc_control_option(SANE_Handle, SANE_Int, SANE_Action, void *, SANE_Int *);
SANE_Status sane_brmfc_get_parameters(SANE_Handle, SANE_Parameters *);
SANE_Status sane_brmfc_start(SANE_Handle);
SANE_Status sane_brmfc_read(SANE_Handle, SANE_Byte *, SANE_Int, SANE_Int *);
void sane_brmfc_cancel(SANE_Handle);
SANE_String_Const sane_brmfc_strstatus(SANE_Status);
br_dev *brmfc_handle_device(SANE_Handle);

static SANE_Handle dev;
static volatile sig_atomic_t scanning, signalled;

/* First signal during a scan cancels it cleanly; otherwise (or on a second
 * signal) exit immediately. */
static void on_signal(int sig)
{
    if (scanning && !signalled++ && dev) {
        sane_brmfc_cancel(dev);
        return;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static double now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static int find_option(const char *name)
{
    for (int i = 1;; i++) {
        const SANE_Option_Descriptor *o = sane_brmfc_get_option_descriptor(dev, i);
        if (!o)
            return -1;
        if (o->name && strcmp(o->name, name) == 0)
            return i;
    }
}

static int set_string(const char *name, const char *v)
{
    int i = find_option(name);
    char buf[64];
    snprintf(buf, sizeof buf, "%s", v);
    SANE_Status s = sane_brmfc_control_option(dev, i, SANE_ACTION_SET_VALUE, buf, NULL);
    if (s) {
        fprintf(stderr, "invalid %s '%s'\n", name, v);
        return -1;
    }
    return 0;
}

static int set_word(const char *name, SANE_Word w)
{
    int i = find_option(name);
    return sane_brmfc_control_option(dev, i, SANE_ACTION_SET_VALUE, &w, NULL) ? -1 : 0;
}

static void write_header(FILE *f, const SANE_Parameters *p, int lines)
{
    fprintf(f, "%s\n# brmfc\n%d %d\n%s", p->depth == 1 ? "P4" : p->format == SANE_FRAME_RGB ? "P6" : "P5",
            p->pixels_per_line, lines, p->depth == 1 ? "" : "255\n");
}

static SANE_Status scan_page(const char *path)
{
    SANE_Parameters p;
    double t0 = now();
    scanning = 1;
    SANE_Status s = sane_brmfc_start(dev);
    if (s) {
        scanning = 0;
        return s;
    }
    sane_brmfc_get_parameters(dev, &p);
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        sane_brmfc_cancel(dev);
        return SANE_STATUS_IO_ERROR;
    }
    /* lines == -1 (feeder, page length detected): keep the page in memory and
     * write the header once the height is known */
    int unknown = p.lines < 0;
    unsigned char *page = NULL;
    size_t page_len = 0, page_cap = 0;
    if (!unknown)
        write_header(f, &p, p.lines);
    static SANE_Byte buf[256 * 1024];
    long total = 0, expect = (long)p.bytes_per_line * p.lines;
    SANE_Int n;
    while ((s = sane_brmfc_read(dev, buf, sizeof buf, &n)) == SANE_STATUS_GOOD) {
        if (unknown) {
            if (page_len + (size_t)n > page_cap) {
                page_cap = (page_len + (size_t)n) * 2;
                unsigned char *np = realloc(page, page_cap);
                if (!np) {
                    s = SANE_STATUS_NO_MEM;
                    break;
                }
                page = np;
            }
            memcpy(page + page_len, buf, (size_t)n);
            page_len += (size_t)n;
        } else {
            fwrite(buf, 1, (size_t)n, f);
        }
        total += n;
    }
    int lines = p.lines;
    if (unknown && s == SANE_STATUS_EOF) {
        lines = (int)(total / p.bytes_per_line);
        expect = total;
        write_header(f, &p, lines);
        fwrite(page, 1, page_len, f);
    }
    free(page);
    fclose(f);
    scanning = 0;
    if (s != SANE_STATUS_EOF) {
        fprintf(stderr, "%s: %s\n", path, sane_brmfc_strstatus(s));
        return s;
    }
    fprintf(stderr, "%s: %dx%d %s, %ld bytes%s%s, %.1f s\n", path, p.pixels_per_line, lines,
            p.depth == 1 ? "lineart" : p.format == SANE_FRAME_RGB ? "RGB" : "gray", total,
            unknown ? " (length detected)" : "",
            total == expect && total % p.bytes_per_line == 0 ? "" : " (SIZE MISMATCH)", now() - t0);
    return total == expect ? SANE_STATUS_GOOD : SANE_STATUS_IO_ERROR;
}

static int info(int res, const char *mode)
{
    /* Raw protocol dump, bypassing the SANE layer. */
    br_dev *d = brmfc_handle_device(dev);
    br_mode m = strcmp(mode, "Lineart") == 0 ? BR_MODE_LINEART
                : strcmp(mode, "Halftone") == 0 ? BR_MODE_HALFTONE
                : strcmp(mode, "Gray") == 0 ? BR_MODE_GRAY : BR_MODE_COLOR;
    br_status s = br_session_begin(d);
    if (s) {
        fprintf(stderr, "session: %s\n", br_strstatus(s));
        return 1;
    }
    uint8_t q[512];
    size_t n;
    if (!br_query(d, q, sizeof q, &n)) {
        printf("ESC Q (%zu bytes):", n);
        for (size_t i = 0; i < n; i++)
            printf("%s%02x", i % 16 ? " " : "\n  ", q[i]);
        printf("\n");
        if (n >= 64) {
            printf("  flatbed area %.1f x %.1f mm, ADF area %.1f x %.1f mm\n",
                   (q[30] | q[31] << 8) / 10.0, (q[32] | q[33] << 8) / 10.0,
                   (q[34] | q[35] << 8) / 10.0, (q[36] | q[37] << 8) / 10.0);
            printf("  optical resolution: flatbed %dx%d dpi, ADF %dx%d dpi\n", q[57] | q[58] << 8,
                   q[59] | q[60] << 8, q[61] | q[62] << 8, q[63] | q[64] << 8);
        }
    }
    int xr, yr;
    br_inquiry inq;
    br_device_resolution(m, BR_SRC_FLATBED, res, &xr, &yr);
    if (!br_inquire(d, xr, yr, m, &inq))
        printf("ESC I R=%d,%d: device uses %dx%d dpi, max area %d x %d px (%d x %d mm), field3=%d\n",
               xr, yr, inq.xres, inq.yres, inq.max_w_px, inq.max_h_px, inq.max_w_mm, inq.max_h_mm,
               inq.unknown);
    uint8_t st;
    if (!br_adf_status(d, &st))
        printf("ESC D ADF: 0x%02x (%s)\n", st,
               st == 0x80 ? "paper in feeder" : st == 0xc2 ? "feeder empty" : "other");
    br_session_end(d);
    return 0;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: brmfc-scan [-L] [--info] [-d DEVICE] [--mode Color|Gray|Lineart|Halftone]\n"
            "                  [--resolution DPI] [--source Flatbed|ADF]\n"
            "                  [-l MM] [-t MM] [-x WIDTH_MM] [-y HEIGHT_MM]\n"
            "                  [--brightness -50..50] [--contrast -50..50]\n"
            "                  [--fixed-length]   (feeder: pad pages to the scan length)\n"
            "                  (-o FILE.pnm | --batch 'page-%%03d.pnm')\n");
}

int main(int argc, char **argv)
{
    static const struct option lo[] = {
        {"list", no_argument, 0, 'L'},     {"info", no_argument, 0, 'I'},
        {"device", required_argument, 0, 'd'}, {"mode", required_argument, 0, 'm'},
        {"resolution", required_argument, 0, 'r'}, {"source", required_argument, 0, 's'},
        {"output", required_argument, 0, 'o'}, {"batch", required_argument, 0, 'b'},
        {"brightness", required_argument, 0, 'B'}, {"contrast", required_argument, 0, 'C'},
        {"fixed-length", no_argument, 0, 'F'},
        {"help", no_argument, 0, 'h'},     {0, 0, 0, 0}};
    const char *devname = "", *mode = "Color", *source = "Flatbed", *out = NULL, *batch = NULL;
    int res = 300, list = 0, do_info = 0, bright = 0, contr = 0, fixed_length = 0;
    double l = 0, t = 0, x = -1, y = -1;
    int c;
    while ((c = getopt_long(argc, argv, "LId:m:r:s:o:b:l:t:x:y:h", lo, NULL)) != -1) {
        switch (c) {
        case 'L': list = 1; break;
        case 'I': do_info = 1; break;
        case 'd': devname = optarg; break;
        case 'm': mode = optarg; break;
        case 'r': res = atoi(optarg); break;
        case 's': source = strcasecmp(optarg, "adf") == 0 ? "Automatic Document Feeder" : optarg; break;
        case 'o': out = optarg; break;
        case 'b': batch = optarg; break;
        case 'l': l = atof(optarg); break;
        case 't': t = atof(optarg); break;
        case 'x': x = atof(optarg); break;
        case 'y': y = atof(optarg); break;
        case 'B': bright = atoi(optarg); break;
        case 'C': contr = atoi(optarg); break;
        case 'F': fixed_length = 1; break;
        default: usage(); return 2;
        }
    }
    if (!list && !do_info && !out && !batch) {
        usage();
        return 2;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    SANE_Int version;
    if (sane_brmfc_init(&version, NULL)) {
        fprintf(stderr, "init failed\n");
        return 1;
    }
    if (list) {
        const SANE_Device **dl;
        sane_brmfc_get_devices(&dl, SANE_FALSE);
        for (int i = 0; dl[i]; i++)
            printf("device `brmfc:%s' is a %s %s %s\n", dl[i]->name, dl[i]->vendor, dl[i]->model,
                   dl[i]->type);
        if (!dl[0])
            printf("no supported scanner found\n");
        sane_brmfc_exit();
        return 0;
    }
    if (!strncmp(devname, "brmfc:", 6))
        devname += 6;
    SANE_Status s = sane_brmfc_open(devname, &dev);
    if (s) {
        fprintf(stderr, "open: %s\n", sane_brmfc_strstatus(s));
        sane_brmfc_exit();
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    int rc = 0;
    if (do_info) {
        rc = info(res, mode);
        goto done;
    }
    if (set_string("mode", mode) || set_string("source", source) ||
        set_word("resolution", res) || set_word("tl-x", SANE_FIX(l)) || set_word("tl-y", SANE_FIX(t))) {
        rc = 2;
        goto done;
    }
    int bx = find_option("br-x"), by = find_option("br-y");
    SANE_Word maxx = sane_brmfc_get_option_descriptor(dev, bx)->constraint.range->max;
    SANE_Word maxy = sane_brmfc_get_option_descriptor(dev, by)->constraint.range->max;
    set_word("br-x", x < 0 ? maxx : SANE_FIX(l + x));
    set_word("br-y", y < 0 ? maxy : SANE_FIX(t + y));
    if (fixed_length)
        set_word("adf-auto-length", SANE_FALSE);
    if (strcmp(mode, "Lineart") == 0 || strcmp(mode, "Halftone") == 0) {
        set_word("brightness", bright);
        set_word("contrast", contr);
    }

    if (out) {
        s = scan_page(out);
        sane_brmfc_cancel(dev);
        rc = s ? 1 : 0;
    } else {
        int page = 1;
        for (;; page++) {
            char path[1024];
            snprintf(path, sizeof path, batch, page);
            s = scan_page(path);
            if (s == SANE_STATUS_NO_DOCS) {
                if (page == 1)
                    fprintf(stderr, "document feeder is empty\n");
                remove(path);
                break;
            }
            if (s) {
                rc = 1;
                break;
            }
        }
        sane_brmfc_cancel(dev);
        fprintf(stderr, "%d page(s) scanned\n", page - 1);
    }
done:
    sane_brmfc_close(dev);
    sane_brmfc_exit();
    return rc;
}
