/*
 * stream_test - offline tests for the brmfc decoder (no scanner needed).
 *
 *   stream_test --selftest
 *       synthetic streams: PackBits, gray/lineart/colour blocks, padding,
 *       surplus lines, upscaling, page end / job end handling.
 *
 *   stream_test STREAM MODE DEV_XRES DEV_YRES RES WIDTH_PX HEIGHT_PX OUT.pnm
 *       decode a recorded raw scan stream (bytes after ESC X) to a PNM file.
 *       MODE is lineart|halftone|gray|color; WIDTH/HEIGHT in device pixels.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "brmfc.h"
#include "brmfc_internal.h"

static int failures;

#define CHECK(cond, ...)                                       \
    do {                                                       \
        if (!(cond)) {                                         \
            failures++;                                        \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                      \
            fputc('\n', stderr);                               \
        }                                                      \
    } while (0)

/* ---- stream builder ---------------------------------------------------- */

typedef struct {
    uint8_t *b;
    size_t n, cap;
} buf_t;

static void put(buf_t *s, const void *p, size_t n)
{
    if (s->n + n > s->cap) {
        s->cap = (s->n + n) * 2 + 256;
        s->b = realloc(s->b, s->cap);
    }
    memcpy(s->b + s->n, p, n);
    s->n += n;
}

static void block(buf_t *s, uint8_t type, const uint8_t *data, size_t len)
{
    uint8_t h[12] = {type, 0x07, 0x00, 0x01, 0x00, 0x84, 0, 0, 0, 0, (uint8_t)len, (uint8_t)(len >> 8)};
    put(s, h, 12);
    put(s, data, len);
}

static void page_end(buf_t *s)
{
    static const uint8_t pe[10] = {0x82, 0x07, 0x00, 0x01, 0x00, 0x84, 0, 0, 0, 0};
    put(s, pe, 10);
}

static void status(buf_t *s, uint8_t st)
{
    put(s, &st, 1);
}

/* PackBits encoder (literal runs + repeats), mirrors what the scanner sends. */
static size_t packbits(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t i = 0, o = 0;
    while (i < n) {
        size_t run = 1;
        while (i + run < n && run < 128 && in[i + run] == in[i])
            run++;
        if (run >= 2) {
            out[o++] = (uint8_t)(257 - run);
            out[o++] = in[i];
            i += run;
            continue;
        }
        size_t lit = 1;
        while (i + lit < n && lit < 128 && !(i + lit + 1 < n && in[i + lit] == in[i + lit + 1]))
            lit++;
        out[o++] = (uint8_t)(lit - 1);
        memcpy(out + o, in + i, lit);
        o += lit;
        i += lit;
    }
    return o;
}

static br_params params(br_mode m, int res, int w, int h, int dev_xres, int dev_yres)
{
    br_params p = {0};
    p.mode = m;
    p.source = BR_SRC_FLATBED;
    p.resolution = res;
    p.br_x = w * 25.4 / dev_xres;
    p.br_y = h * 25.4 / dev_yres;
    return p;
}

static uint8_t *read_all(br_dev *d, const br_frame *f, size_t *total, br_status *last)
{
    size_t cap = (size_t)f->bytes_per_line * (f->lines > 0 ? (size_t)f->lines : 4096) + 1;
    uint8_t *img = malloc(cap + 4096), chunk[777]; /* odd chunk size on purpose */
    size_t n, t = 0;
    br_status s;
    while ((s = br_read(d, chunk, sizeof chunk, &n)) == BR_OK) {
        if (t + n <= cap)
            memcpy(img + t, chunk, n);
        t += n;
    }
    *total = t;
    *last = s;
    return img;
}

/* ---- self tests -------------------------------------------------------- */

static void test_unpackbits(void)
{
    uint8_t out[16];
    static const uint8_t a[] = {0xfd, 'A'};
    CHECK(br_unpackbits(a, 2, out, sizeof out) == 4 && !memcmp(out, "AAAA", 4), "repeat run");
    static const uint8_t b[] = {0x04, 'A', 'B', 'C', 'D', 'E'};
    CHECK(br_unpackbits(b, 6, out, sizeof out) == 5 && !memcmp(out, "ABCDE", 5), "literal run");
    static const uint8_t c[] = {0x80, 0xff, 'X', 0x00, 'Y'};
    CHECK(br_unpackbits(c, 5, out, sizeof out) == 3 && !memcmp(out, "XXY", 3), "0x80 no-op");
    static const uint8_t d[] = {0xf0, 'Z'};
    CHECK(br_unpackbits(d, 2, out, 4) == 4, "output capped at buffer size");
}

static void test_gray(void)
{
    enum { W = 40, H = 6 };
    buf_t s = {0};
    uint8_t line[W], pk[2 * W + 8];
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++)
            line[x] = (uint8_t)(x < 10 ? 200 : x * 3 + y);
        if (y == 2) /* raw (0x40) line in between packed ones, like the scanner does */
            block(&s, 0x40, line, W);
        else
            block(&s, 0x42, pk, packbits(line, W, pk));
    }
    page_end(&s);
    status(&s, 0x80);

    br_params p = params(BR_MODE_GRAY, 300, W, H, 300, 300);
    br_dev *d;
    br_frame f;
    CHECK(br_replay_start(s.b, s.n, &p, 300, 300, &d, &f) == BR_OK, "replay start");
    CHECK(f.pixels_per_line == W && f.lines == H && f.bytes_per_line == W, "gray frame %dx%d",
          f.pixels_per_line, f.lines);
    size_t total;
    br_status last;
    uint8_t *img = read_all(d, &f, &total, &last);
    CHECK(total == (size_t)W * H, "gray total %zu", total);
    CHECK(last == BR_EOF, "gray ends with EOF (%s)", br_strstatus(last));
    int ok = 1;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (img[y * W + x] != (uint8_t)(x < 10 ? 200 : x * 3 + y))
                ok = 0;
    CHECK(ok, "gray pixels decoded correctly");
    free(img);
    br_replay_free(d);
    free(s.b);
}

static void test_padding_and_surplus(void)
{
    enum { W = 16 };
    uint8_t line[W];
    memset(line, 7, W);
    /* scanner sends 3 lines but 5 were requested: 2 white lines appended */
    buf_t s = {0};
    for (int y = 0; y < 3; y++)
        block(&s, 0x40, line, W);
    page_end(&s);
    status(&s, 0x80);
    br_params p = params(BR_MODE_GRAY, 300, W, 5, 300, 300);
    br_dev *d;
    br_frame f;
    br_replay_start(s.b, s.n, &p, 300, 300, &d, &f);
    size_t total;
    br_status last;
    uint8_t *img = read_all(d, &f, &total, &last);
    CHECK(total == W * 5 && last == BR_EOF, "short page padded (%zu)", total);
    CHECK(img[2 * W] == 7 && img[3 * W] == 0xff && img[5 * W - 1] == 0xff, "padding is white");
    free(img);
    br_replay_free(d);
    free(s.b);

    /* scanner sends 6 lines but 4 requested: surplus dropped, still EOF */
    buf_t s2 = {0};
    for (int y = 0; y < 6; y++)
        block(&s2, 0x40, line, W);
    page_end(&s2);
    status(&s2, 0x80);
    p = params(BR_MODE_GRAY, 300, W, 4, 300, 300);
    br_replay_start(s2.b, s2.n, &p, 300, 300, &d, &f);
    img = read_all(d, &f, &total, &last);
    CHECK(total == W * 4 && last == BR_EOF, "surplus lines dropped (%zu, %s)", total,
          br_strstatus(last));
    free(img);
    br_replay_free(d);
    free(s2.b);
}

static void test_feeder_length(void)
{
    /* feeder with length detection: the page is as long as the paper */
    enum { W = 16 };
    uint8_t line[W];
    memset(line, 9, W);
    buf_t s = {0};
    for (int y = 0; y < 3; y++)
        block(&s, 0x40, line, W);
    page_end(&s);
    status(&s, 0x80);
    br_params p = params(BR_MODE_GRAY, 300, W, 50, 300, 300);
    p.source = BR_SRC_ADF;
    p.adf_auto_length = 1;
    br_dev *d;
    br_frame f;
    br_replay_start(s.b, s.n, &p, 300, 300, &d, &f);
    CHECK(f.lines == -1, "feeder frame reports unknown length (%d)", f.lines);
    size_t total;
    br_status last;
    uint8_t *img = read_all(d, &f, &total, &last);
    CHECK(total == 3 * W && last == BR_EOF, "page ends with the paper (%zu bytes, %s)", total,
          br_strstatus(last));
    free(img);
    br_replay_free(d);

    /* the same without detection: padded to the requested length */
    p.adf_auto_length = 0;
    br_replay_start(s.b, s.n, &p, 300, 300, &d, &f);
    CHECK(f.lines == 50, "fixed length frame");
    img = read_all(d, &f, &total, &last);
    CHECK(total == 50 * W && last == BR_EOF, "fixed length padded (%zu bytes)", total);
    free(img);
    br_replay_free(d);
    free(s.b);
}

static void test_lineart(void)
{
    enum { W = 24, H = 2 }; /* 3 bytes per line */
    buf_t s = {0};
    static const uint8_t l0[3] = {0xf0, 0x0f, 0xaa};
    uint8_t pk[16];
    block(&s, 0x42, pk, packbits(l0, 3, pk));
    block(&s, 0x40, l0, 3);
    page_end(&s);
    status(&s, 0x80);
    br_params p = params(BR_MODE_LINEART, 300, W, H, 300, 300);
    br_dev *d;
    br_frame f;
    br_replay_start(s.b, s.n, &p, 300, 300, &d, &f);
    CHECK(f.depth == 1 && f.bytes_per_line == 3, "lineart frame");
    size_t total;
    br_status last;
    uint8_t *img = read_all(d, &f, &total, &last);
    CHECK(total == 6 && !memcmp(img, l0, 3) && !memcmp(img + 3, l0, 3), "lineart bits unchanged");
    free(img);
    br_replay_free(d);
    free(s.b);
}

static void test_color(void)
{
    enum { W = 8, H = 3 };
    buf_t s = {0};
    /* Cr, Y, Cb planes; pick values whose RGB is known */
    for (int y = 0; y < H; y++) {
        uint8_t cr[W], yy[W], cb[W];
        for (int x = 0; x < W; x++) {
            yy[x] = 76;   /* pure red: Y=76, Cb=85, Cr=255 */
            cb[x] = 85;
            cr[x] = 255;
            if (x >= 4) { /* neutral gray 128 */
                yy[x] = 128;
                cb[x] = cr[x] = 128;
            }
        }
        block(&s, 0x44, cr, W);
        block(&s, 0x48, yy, W);
        block(&s, 0x4c, cb, W);
    }
    page_end(&s);
    status(&s, 0x80);
    br_params p = params(BR_MODE_COLOR, 300, W, H, 300, 300);
    br_dev *d;
    br_frame f;
    br_replay_start(s.b, s.n, &p, 300, 300, &d, &f);
    CHECK(f.channels == 3 && f.bytes_per_line == 3 * W, "colour frame");
    size_t total;
    br_status last;
    uint8_t *img = read_all(d, &f, &total, &last);
    CHECK(total == (size_t)3 * W * H, "colour total %zu", total);
    CHECK(img[0] >= 250 && img[1] <= 5 && img[2] <= 5, "red pixel -> %d,%d,%d", img[0], img[1],
          img[2]);
    CHECK(img[12] == 128 && img[13] == 128 && img[14] == 128, "gray pixel -> %d,%d,%d", img[12],
          img[13], img[14]);
    free(img);
    br_replay_free(d);
    free(s.b);
}

static void test_upscale(void)
{
    /* 1200 dpi gray from a 600x1200 scan: X doubled, Y native */
    enum { W = 8, H = 2 };
    buf_t s = {0};
    uint8_t line[W] = {0, 100, 200, 50, 50, 50, 50, 250};
    for (int y = 0; y < H; y++)
        block(&s, 0x40, line, W);
    page_end(&s);
    status(&s, 0x80);
    br_params p = params(BR_MODE_GRAY, 1200, 2 * W, H, 1200, 1200);
    br_dev *d;
    br_frame f;
    CHECK(br_replay_start(s.b, s.n, &p, 600, 1200, &d, &f) == BR_OK, "upscale start");
    CHECK(f.pixels_per_line == 2 * W && f.lines == H, "upscaled frame %dx%d", f.pixels_per_line,
          f.lines);
    size_t total;
    br_status last;
    uint8_t *img = read_all(d, &f, &total, &last);
    CHECK(total == 2 * W * H, "upscale total");
    CHECK(img[0] == 0 && img[1] == 50 && img[2] == 100 && img[3] == 150, "linear interpolation %d %d %d %d",
          img[0], img[1], img[2], img[3]);
    free(img);
    br_replay_free(d);
    free(s.b);

    /* 2400 dpi gray from 600x1200: X x4, Y x2 (line repeat) */
    buf_t s2 = {0};
    for (int y = 0; y < H; y++) {
        line[0] = (uint8_t)(10 * (y + 1));
        block(&s2, 0x40, line, W);
    }
    page_end(&s2);
    status(&s2, 0x80);
    p = params(BR_MODE_GRAY, 2400, 4 * W, 2 * H, 2400, 2400);
    br_replay_start(s2.b, s2.n, &p, 600, 1200, &d, &f);
    CHECK(f.pixels_per_line == 4 * W && f.lines == 2 * H, "2400 frame %dx%d", f.pixels_per_line,
          f.lines);
    img = read_all(d, &f, &total, &last);
    CHECK(total == (size_t)8 * W * H, "2400 total %zu", total);
    CHECK(img[0] == 10 && img[4 * W] == 10 && img[8 * W] == 20 && img[12 * W] == 20,
          "vertical repeat");
    free(img);
    br_replay_free(d);
    free(s2.b);
}

static void test_errors(void)
{
    enum { W = 16 };
    uint8_t line[W] = {0};
    buf_t s = {0};
    block(&s, 0x40, line, W);
    status(&s, 0xc3); /* paper jam mid-page */
    br_params p = params(BR_MODE_GRAY, 300, W, 4, 300, 300);
    br_dev *d;
    br_frame f;
    br_replay_start(s.b, s.n, &p, 300, 300, &d, &f);
    size_t total;
    br_status last;
    uint8_t *img = read_all(d, &f, &total, &last);
    CHECK(last == BR_ERR_JAMMED, "jam reported (%s)", br_strstatus(last));
    free(img);
    br_replay_free(d);
    free(s.b);
}

static void test_geometry(void)
{
    br_frame f;
    br_params p = {BR_MODE_GRAY, BR_SRC_FLATBED, 300, 0, 0, BR_FB_WIDTH_MM, BR_FB_HEIGHT_MM, 0, 0, 0};
    CHECK(br_compute_frame(&p, &f) == BR_OK && f.pixels_per_line == 2480 && f.lines == 3437,
          "full flatbed 300 dpi = %dx%d", f.pixels_per_line, f.lines);
    p.resolution = 100;
    br_compute_frame(&p, &f);
    CHECK(f.pixels_per_line == 826 && f.lines == 1145, "full flatbed 100 dpi = %dx%d",
          f.pixels_per_line, f.lines);
    p.mode = BR_MODE_LINEART;
    p.resolution = 300;
    p.br_x = 250 * 25.4 / 300;
    br_compute_frame(&p, &f);
    CHECK(f.pixels_per_line == 248 && f.bytes_per_line == 31, "lineart width rounded to bytes");
    p.mode = BR_MODE_COLOR;
    p.resolution = 2400;
    p.br_x = 10;
    p.br_y = 10;
    br_compute_frame(&p, &f);
    CHECK(f.pixels_per_line == 4 * 236 && f.lines == 945, "colour 2400 dpi 10mm = %dx%d",
          f.pixels_per_line, f.lines);
    int xr, yr;
    br_device_resolution(BR_MODE_GRAY, BR_SRC_FLATBED, 2400, &xr, &yr);
    CHECK(xr == 600 && yr == 1200, "gray 2400 -> device 600x1200");
    br_device_resolution(BR_MODE_COLOR, BR_SRC_FLATBED, 2400, &xr, &yr);
    CHECK(xr == 600 && yr == 2400, "colour 2400 -> device 600x2400");
}

/* ---- recorded stream decoding ------------------------------------------ */

static int decode_file(char **a)
{
    FILE *fp = fopen(a[0], "rb");
    if (!fp) {
        perror(a[0]);
        return 1;
    }
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *data = malloc((size_t)n);
    if (fread(data, 1, (size_t)n, fp) != (size_t)n) {
        fclose(fp);
        return 1;
    }
    fclose(fp);
    br_mode m = !strcmp(a[1], "lineart") ? BR_MODE_LINEART
                : !strcmp(a[1], "halftone") ? BR_MODE_HALFTONE
                : !strcmp(a[1], "color") ? BR_MODE_COLOR : BR_MODE_GRAY;
    int dx = atoi(a[2]), dy = atoi(a[3]), res = atoi(a[4]), w = atoi(a[5]), h = atoi(a[6]);
    br_params p = params(m, res, w, h, dx, dy);
    br_dev *d;
    br_frame f;
    br_status s = br_replay_start(data, (size_t)n, &p, dx, dy, &d, &f);
    if (s) {
        fprintf(stderr, "replay: %s\n", br_strstatus(s));
        return 1;
    }
    size_t total;
    br_status last;
    uint8_t *img = read_all(d, &f, &total, &last);
    FILE *o = fopen(a[7], "wb");
    fprintf(o, "%s\n%d %d\n%s", f.depth == 1 ? "P4" : f.channels == 3 ? "P6" : "P5",
            f.pixels_per_line, f.lines, f.depth == 1 ? "" : "255\n");
    fwrite(img, 1, total, o);
    fclose(o);
    fprintf(stderr, "%s: %dx%d, %zu bytes, %d device lines, end: %s\n", a[7], f.pixels_per_line,
            f.lines, total, d->dev_lines, br_strstatus(last));
    free(img);
    br_replay_free(d);
    free(data);
    return last == BR_EOF ? 0 : 1;
}

int main(int argc, char **argv)
{
    br_debug_init();
    if (argc == 9)
        return decode_file(argv + 1);
    if (argc != 2 || strcmp(argv[1], "--selftest")) {
        fprintf(stderr, "usage: %s --selftest | STREAM MODE DEV_XRES DEV_YRES RES W H OUT.pnm\n",
                argv[0]);
        return 2;
    }
    test_unpackbits();
    test_gray();
    test_padding_and_surplus();
    test_feeder_length();
    test_lineart();
    test_color();
    test_upscale();
    test_errors();
    test_geometry();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all decoder tests passed\n");
    return 0;
}
