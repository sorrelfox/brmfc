/*
 * hbp.c - Brother HBP raster encoder (PJL + PCL with compression mode 1030).
 *
 * Every constant here was measured from Brother's own encoder (rawtobr3) and
 * verified by decoding its output back to the source bitmap bit for bit;
 * see docs/PRINTER-PROTOCOL.md.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hbp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK_MAX 16350   /* max bytes after "<n>w" incl. the 2-byte line count */
#define BAND_LINES 128    /* the page is sent in bands of 128 lines */
#define MAX_EDITS 254     /* 255 (0xFF) means "blank line" */
/* Longest skip ("offset") in one edit. The printer silently drops a page that
 * contains a skip of 1024 bytes or more; Brother's encoder never writes more
 * than ~970. Only 1200 dpi lines (1241 bytes) are long enough to need it. */
#define MAX_OFFSET 1000
/* Shortest repeat run. Brother's encoder never writes 2-byte repeats. */
#define MIN_REPEAT 3

/* ======================================================================== */
/* geometry                                                                 */
/* ======================================================================== */

int hbp_geometry_for(int resolution, int w, int h, hbp_geometry *g)
{
    int top, left_px, margin;
    switch (resolution) {
    case 300: top = 50; left_px = 48; margin = 92; break;
    case 600: top = 100; left_px = 96; margin = 185; break;
    case 1200: top = 200; left_px = 200; margin = 394; break;
    default: return -1;
    }
    if (w <= 0 || h <= 0)
        return -1;
    memset(g, 0, sizeof *g);
    g->src_w = w;
    g->src_h = h;
    g->line_bytes = (w + 7) / 8;
    g->left_bytes = left_px / 8;
    int keep_px = w > margin ? (w - margin) / 8 * 8 : 0;
    g->keep_bytes = keep_px / 8;
    if (g->left_bytes + g->keep_bytes > g->line_bytes)
        g->keep_bytes = g->line_bytes > g->left_bytes ? g->line_bytes - g->left_bytes : 0;
    if (h > 2 * top) {
        g->top = top;
        g->lines = h - 2 * top;
    } else { /* tiny page: send it whole */
        g->top = 0;
        g->lines = h;
    }
    return 0;
}

/* PCL paper codes as emitted by Brother's driver for this printer, and the
 * full-page bitmap size its filter renders at 600 dpi (halved at 300 dpi,
 * doubled at 1200 dpi). */
static const struct {
    double w, h;
    int code;
    int w600, h600;
} papers[] = {
    {595.3, 841.9, 26, 4961, 7016},  /* A4 */
    {612, 792, 2, 5100, 6600},       /* Letter */
    {612, 1008, 3, 5100, 8400},      /* Legal */
    {522, 756, 1, 4350, 6300},       /* Executive */
    {419.5, 595.3, 25, 3505, 4960},  /* A5 */
    {297.6, 419.5, 24, 2480, 3496},  /* A6 */
    {498.9, 708.7, 100, 4157, 5900}, /* ISO B5 */
    {515.9, 728.5, 45, 4299, 6071},  /* JIS B5 */
    {612, 936, 3, 5100, 7800},       /* Folio (Brother sends the Legal code) */
    {297, 684, 81, 2475, 5700},      /* Com-10 envelope */
    {311.8, 623.6, 90, 2599, 5197},  /* DL envelope */
    {459.2, 649.1, 91, 3835, 5410},  /* C5 envelope */
    {279, 540, 80, 2325, 4500},      /* Monarch envelope */
    {288, 432, 81, 2409, 3591},      /* 4x6 in (Brother sends the Com-10 code) */
    {283.5, 419.5, 71, 2362, 3496},  /* Postcard (Hagaki) */
    {354.3, 498.9, 1024, 2953, 4157},/* ISO B6 */
    {362.8, 515.9, 44, 3024, 4299},  /* JIS B6 */
};

static int find_paper(double w, double h)
{
    for (size_t i = 0; i < sizeof papers / sizeof papers[0]; i++)
        if (fabs(papers[i].w - w) <= 3 && fabs(papers[i].h - h) <= 3)
            return (int)i;
    return -1;
}

int hbp_paper_code(double w, double h)
{
    int i = find_paper(w, h);
    return i < 0 ? 0 : papers[i].code;
}

void hbp_page_pixels(double w_pt, double h_pt, int res, int *w, int *h)
{
    int i = find_paper(w_pt, h_pt);
    if (i >= 0) {
        *w = res == 600 ? papers[i].w600 : res == 300 ? papers[i].w600 / 2 : papers[i].w600 * 2;
        *h = res == 600 ? papers[i].h600 : res == 300 ? papers[i].h600 / 2 : papers[i].h600 * 2;
    } else {
        *w = (int)lround(w_pt * res / 72.0);
        *h = (int)lround(h_pt * res / 72.0);
    }
}

static int paper_code_or_fallback(double w, double h)
{
    int c = hbp_paper_code(w, h);
    if (c)
        return c;
    /* Unknown size: the smallest known sheet that holds the page. */
    double best_area = 1e18;
    c = 3; /* Legal */
    for (size_t i = 0; i < sizeof papers / sizeof papers[0]; i++) {
        double a = papers[i].w * papers[i].h;
        if (papers[i].w + 3 >= w && papers[i].h + 3 >= h && a < best_area) {
            best_area = a;
            c = papers[i].code;
        }
    }
    return c;
}

/* ======================================================================== */
/* line encoding (compression mode 1030)                                    */
/* ======================================================================== */

/* Extension bytes for a field that hit its maximum: 255, 255, ..., rest. */
static size_t put_overflow(uint8_t *o, size_t v)
{
    size_t n = 0;
    while (v >= 255) {
        o[n++] = 255;
        v -= 255;
    }
    o[n++] = (uint8_t)v;
    return n;
}

/* Literal run: 0 OOOO CCC (offset 0-15, count-1 0-7, 15/7 = extended). */
static size_t put_literal(uint8_t *o, size_t offset, const uint8_t *data, size_t count)
{
    size_t n = 0;
    size_t of = offset < 15 ? offset : 15, cf = count - 1 < 7 ? count - 1 : 7;
    o[n++] = (uint8_t)((of << 3) | cf);
    if (of == 15)
        n += put_overflow(o + n, offset - 15);
    if (cf == 7)
        n += put_overflow(o + n, count - 1 - 7);
    memcpy(o + n, data, count);
    return n + count;
}

/* Repeat run: 1 OO CCCCC (offset 0-3, count-2 0-31, 3/31 = extended). */
static size_t put_repeat(uint8_t *o, size_t offset, uint8_t value, size_t count)
{
    size_t n = 0;
    size_t of = offset < 3 ? offset : 3, cf = count - 2 < 31 ? count - 2 : 31;
    o[n++] = (uint8_t)(0x80 | (of << 5) | cf);
    if (of == 3)
        n += put_overflow(o + n, offset - 3);
    if (cf == 31)
        n += put_overflow(o + n, count - 2 - 31);
    o[n++] = value;
    return n;
}

/* Encode one run of changed bytes [i, j) the way Brother's encoder does:
 * stretches of 3 or more equal bytes become repeats, everything else is
 * merged into literals. `first_offset` applies to the first edit only. */
static size_t put_changed_run(uint8_t *o, size_t first_offset, const uint8_t *line, size_t i,
                              size_t j, int *edits, int max_edits)
{
    size_t n = 0, off = first_offset, lit = i;
    size_t k = i;
    while (k < j) {
        size_t r = 1;
        while (k + r < j && line[k + r] == line[k])
            r++;
        if (r >= MIN_REPEAT && *edits + 2 <= max_edits) {
            if (lit < k) { /* pending literal before the repeat */
                n += put_literal(o + n, off, line + lit, k - lit);
                off = 0;
                (*edits)++;
            }
            n += put_repeat(o + n, off, line[k], r);
            off = 0;
            (*edits)++;
            lit = k + r;
        }
        k += r;
    }
    if (lit < j) {
        n += put_literal(o + n, off, line + lit, j - lit);
        (*edits)++;
    }
    return n;
}

size_t hbp_encode_line(const uint8_t *line, const uint8_t *ref, size_t n, uint8_t *out)
{
    size_t i = 0;
    while (i < n && line[i] == 0)
        i++;
    if (i == n) {
        out[0] = 0xff; /* blank line */
        return 1;
    }

    /*
     * Like Brother's encoder: only bytes that differ from the reference are
     * written, one group of edits per run of changed bytes.
     */
    size_t o = 1, pos = 0; /* pos: first byte after the previous edit */
    int edits = 0;
    i = 0;
    for (;;) {
        while (i < n && line[i] == ref[i])
            i++;
        if (i >= n)
            break;
        /* break long skips with a filler edit that rewrites unchanged bytes */
        while (i - pos > MAX_OFFSET && edits < MAX_EDITS - 1) {
            size_t f = pos + MAX_OFFSET, run = 1;
            while (f + run < i && line[f + run] == line[f])
                run++;
            if (run >= MIN_REPEAT)
                o += put_repeat(out + o, MAX_OFFSET, line[f], run);
            else
                o += put_literal(out + o, MAX_OFFSET, line + f, run);
            pos = f + run;
            edits++;
        }
        size_t j = i + 1;
        while (j < n && line[j] != ref[j])
            j++;
        if (edits >= MAX_EDITS - 2) {
            /* edit budget nearly used up: one literal up to the last change */
            size_t last = n, start = i - pos > MAX_OFFSET ? pos + MAX_OFFSET : i;
            while (last > i && line[last - 1] == ref[last - 1])
                last--;
            o += put_literal(out + o, start - pos, line + start, last - start);
            edits++;
            break;
        }
        o += put_changed_run(out + o, i - pos, line, i, j, &edits, MAX_EDITS - 2);
        pos = i = j;
    }
    out[0] = (uint8_t)edits; /* 0 = identical to the previous line */
    return o;
}

/* ======================================================================== */
/* writer                                                                   */
/* ======================================================================== */

struct hbp_writer {
    FILE *out;
    int job_started, page_open;
    hbp_settings job;
    int cur_res, cur_code, cur_w;
    hbp_geometry g;
    int row;     /* incoming row index on this page */
    int emitted; /* lines sent on this page */
    uint8_t *line, *ref, *enc, *zero;
    size_t enc_cap;
    uint8_t block[BLOCK_MAX];
    size_t block_len;
    int block_lines;
};

hbp_writer *hbp_writer_new(FILE *out)
{
    hbp_writer *w = calloc(1, sizeof *w);
    if (w)
        w->out = out;
    return w;
}

void hbp_writer_free(hbp_writer *w)
{
    if (!w)
        return;
    free(w->line);
    free(w->ref);
    free(w->enc);
    free(w->zero);
    free(w);
}

static const char *media_name(hbp_media m)
{
    static const char *const names[HBP_MEDIA_COUNT] = {
        "REGULAR", "THIN", "THICK", "THICK2", "THICK2",
        "TRANSPARENCY", "ENVELOPES", "ENVTHICK", "REGULAR", "RECYCLED"};
    return (unsigned)m < HBP_MEDIA_COUNT ? names[m] : "REGULAR";
}

static void pcl_page_setup(hbp_writer *w, int res, int code)
{
    fprintf(w->out, "\033&l4096a%da6d1E\033&u%dD\033*t%dR", code, res, res);
}

static void write_job_header(hbp_writer *w, const hbp_settings *s, int code)
{
    FILE *f = w->out;
    fputs("\033%-12345X@PJL\n", f);
    fprintf(f, "@PJL JOB NAME=\"%s\"\n", s->job_name);
    if (s->status_query) /* answered on the USB back channel, see pjlstatus.c */
        fputs("@PJL INFO STATUS\r\n@PJL INFO PAGECOUNT\r\n", f);
    if (s->resolution == 1200) {
        /* Brother's "HQ1200" (rc value HQ1200B). The half-speed variant
         * (PAPERFEEDSPEED=HALF) is not offered for this model. */
        fputs("@PJL SET RESOLUTION = 1200\n", f);
        fputs("@PJL SET PAPERFEEDSPEED=FULL\n", f);
    } else {
        fputs("@PJL SET RAS1200MODE = OFF\n", f);
        fprintf(f, "@PJL SET RESOLUTION = %d\n", s->resolution);
    }
    fprintf(f, "@PJL SET ECONOMODE = %s\n", s->toner_save ? "ON" : "OFF");
    switch (s->tray) {
    case HBP_TRAY_TRAY1: fputs("@PJL SET SOURCETRAY = TRAY1\n", f); break;
    case HBP_TRAY_AUTO: fputs("@PJL SET SOURCETRAY = AUTO\n", f); break;
    case HBP_TRAY_MP: fputs("@PJL SET SOURCETRAY = MPTRAY\n", f); break;
    case HBP_TRAY_MANUAL: break; /* selected with PCL ESC &l2H below */
    }
    fprintf(f, "@PJL SET MEDIATYPE = %s\n", media_name(s->media));
    fputs("@PJL SET ORIENTATION = PORTRAIT\n", f);
    fputs("@PJL SET PAGEPROTECT = AUTO\n", f);
    fputs("@PJL ENTER LANGUAGE = PCL\n", f);
    fputs("\033E", f);
    pcl_page_setup(w, s->resolution, code);
    if (s->tray == HBP_TRAY_MANUAL)
        fputs("\033&l2H", f);
    if (s->duplex == HBP_DUPLEX_LONG)
        fputs("\033&l1S", f);
    else if (s->duplex == HBP_DUPLEX_SHORT)
        fputs("\033&l2S", f);
}

static void flush_block(hbp_writer *w)
{
    if (!w->block_lines)
        return;
    fprintf(w->out, "%zuw", w->block_len + 2);
    fputc((w->block_lines >> 8) & 0xff, w->out);
    fputc(w->block_lines & 0xff, w->out);
    fwrite(w->block, 1, w->block_len, w->out);
    w->block_len = 0;
    w->block_lines = 0;
}


int hbp_begin_page(hbp_writer *w, const hbp_settings *s, int width, int height)
{
    if (w->page_open)
        hbp_end_page(w);
    if (hbp_geometry_for(s->resolution, width, height, &w->g))
        return -1;
    int code = paper_code_or_fallback(s->page_w_pt, s->page_h_pt);
    if (!w->job_started) {
        w->job = *s;
        write_job_header(w, s, code);
        fflush(w->out); /* let the printer see the status queries right away */
        w->job_started = 1;
    } else if (s->resolution != w->cur_res || code != w->cur_code || width != w->cur_w) {
        pcl_page_setup(w, s->resolution, code);
    }
    w->cur_res = s->resolution;
    w->cur_code = code;
    w->cur_w = width;

    size_t lb = (size_t)w->g.line_bytes;
    free(w->line);
    free(w->ref);
    free(w->enc);
    free(w->zero);
    w->line = calloc(1, lb);
    w->ref = calloc(1, lb);
    w->zero = calloc(1, lb);
    w->enc_cap = 2 * lb + 1024;
    w->enc = malloc(w->enc_cap);
    if (!w->line || !w->ref || !w->zero || !w->enc)
        return -1;
    w->row = 0;
    w->emitted = 0;
    w->block_len = 0;
    w->block_lines = 0;
    fputs("\033*b1030m", w->out);
    w->page_open = 1;
    return 0;
}

/*
 * The first line of a block must decode correctly whichever way the printer
 * reads it: against the previous line (as it does for simplex pages and the
 * front of a duplex sheet) or against a blank line (it restarts the reference
 * at every block for the back side of a duplex sheet). So at a block start a
 * byte may only be skipped if it is 0 in both the new and the previous line;
 * every other byte is written explicitly. Brother's encoder streams have the
 * same property.
 */
static const uint8_t *block_start_ref(hbp_writer *w)
{
    size_t lb = (size_t)w->g.line_bytes;
    for (size_t i = 0; i < lb; i++)
        w->zero[i] = (w->line[i] == 0 && w->ref[i] == 0) ? 0 : (uint8_t)~w->line[i];
    return w->zero;
}

/*
 * Only the printable part of a line is encoded: edits must never reach into
 * the right margin (the bytes past keep_bytes, always blank). Brother's
 * encoder never writes there, and at 1200 dpi the printer silently drops a
 * page that does.
 */
static void emit_line(hbp_writer *w)
{
    size_t kb = (size_t)w->g.keep_bytes;
    /*
     * The printer decodes the page in bands of 128 lines (rows 0, 128, 256 ...
     * of the page). Every band starts a new block; a band too big for one
     * block continues in further blocks, which must not run into the next
     * band. A block crossing a band boundary makes the printer drop the page
     * (seen at 1200 dpi, where dense bands overflow a block).
     */
    if (w->emitted % BAND_LINES == 0)
        flush_block(w);
    size_t n = hbp_encode_line(w->line, w->block_lines ? w->ref : block_start_ref(w), kb, w->enc);
    if (w->block_lines && w->block_len + n + 2 > BLOCK_MAX) {
        flush_block(w);
        n = hbp_encode_line(w->line, block_start_ref(w), kb, w->enc);
    }
    memcpy(w->block + w->block_len, w->enc, n);
    w->block_len += n;
    w->block_lines++;
    uint8_t *t = w->ref;
    w->ref = w->line;
    w->line = t;
    w->emitted++;
}

int hbp_page_row(hbp_writer *w, const uint8_t *row)
{
    if (!w->page_open)
        return -1;
    int r = w->row++;
    if (r < w->g.top || w->emitted >= w->g.lines)
        return 0; /* unprintable top/bottom margin */
    size_t lb = (size_t)w->g.line_bytes, kb = (size_t)w->g.keep_bytes;
    memcpy(w->line, row + w->g.left_bytes, kb);
    memset(w->line + kb, 0, lb - kb);
    emit_line(w);
    return 0;
}

int hbp_end_page(hbp_writer *w)
{
    if (!w->page_open)
        return 0;
    /* a short raster (e.g. cancelled job): finish the page with blank lines */
    if (w->emitted < w->g.lines) {
        memset(w->line, 0, (size_t)w->g.line_bytes);
        while (w->emitted < w->g.lines)
            emit_line(w);
    }
    flush_block(w);
    fputs("1030M\f", w->out);
    w->page_open = 0;
    return ferror(w->out) ? -1 : 0;
}

int hbp_end_job(hbp_writer *w)
{
    hbp_end_page(w);
    if (w->job_started) {
        fprintf(w->out, "\033%%-12345X@PJL EOJ NAME=\"%s\"\n\033%%-12345X", w->job.job_name);
        w->job_started = 0;
    }
    fflush(w->out);
    return ferror(w->out) ? -1 : 0;
}
