/*
 * hbp.h - Brother HBP (host-based printing) raster encoder for the
 * MFC-L2700DN and other Brother "Laser Type1" printers.
 *
 * Output format (see docs/PRINTER-PROTOCOL.md):
 *   PJL job header -> "@PJL ENTER LANGUAGE = PCL" -> PCL page setup ->
 *   per page: ESC *b1030m, blocks of mode-1030 compressed lines, "1030M", FF
 *   -> PJL end of job.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HBP_H
#define HBP_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef enum { HBP_TRAY_TRAY1, HBP_TRAY_MANUAL, HBP_TRAY_AUTO, HBP_TRAY_MP } hbp_tray;

typedef enum {
    HBP_MEDIA_PLAIN,
    HBP_MEDIA_THIN,
    HBP_MEDIA_THICK,
    HBP_MEDIA_THICKER,
    HBP_MEDIA_BOND,
    HBP_MEDIA_TRANSPARENCY,
    HBP_MEDIA_ENVELOPE,
    HBP_MEDIA_ENV_THICK,
    HBP_MEDIA_ENV_THIN,
    HBP_MEDIA_RECYCLED,
    HBP_MEDIA_COUNT
} hbp_media;

typedef enum { HBP_SIMPLEX, HBP_DUPLEX_LONG, HBP_DUPLEX_SHORT } hbp_duplex;

typedef struct {
    int resolution;          /* 300, 600 or 1200 (square) */
    double page_w_pt, page_h_pt; /* paper size in PostScript points */
    hbp_tray tray;
    hbp_media media;
    hbp_duplex duplex;
    int toner_save;
    int status_query;        /* add PJL INFO STATUS / PAGECOUNT to the job header */
    char job_name[48];
} hbp_settings;

/* Page geometry the printer expects for a raster of width x height pixels. */
typedef struct {
    int src_w, src_h;   /* incoming raster */
    int top;            /* rows dropped at top (and bottom) */
    int left_bytes;     /* bytes dropped at the left */
    int keep_bytes;     /* printable bytes per line */
    int line_bytes;     /* bytes per transmitted line (= ceil(src_w/8)) */
    int lines;          /* transmitted lines */
} hbp_geometry;

int hbp_geometry_for(int resolution, int width_px, int height_px, hbp_geometry *g);

/* PCL paper-size code used by Brother's driver; 0 if the size is unknown. */
int hbp_paper_code(double w_pt, double h_pt);

/* Full-page bitmap size (pixels) Brother's driver uses for a paper size. */
void hbp_page_pixels(double w_pt, double h_pt, int res, int *w, int *h);

/* Encode one line against the previous one. `out` needs 2*n + 1024 bytes.
 * Returns the number of bytes written. */
size_t hbp_encode_line(const uint8_t *line, const uint8_t *ref, size_t n, uint8_t *out);

/* ---- streaming writer --------------------------------------------------- */

typedef struct hbp_writer hbp_writer;

hbp_writer *hbp_writer_new(FILE *out);
void hbp_writer_free(hbp_writer *w);

/* Writes the PJL header and PCL setup on the first call; again (PCL setup
 * only) if paper size or resolution change between pages. */
int hbp_begin_page(hbp_writer *w, const hbp_settings *s, int width_px, int height_px);

/* Feed every raster row of the page (1 bit per pixel, MSB first, 1 = black),
 * top to bottom; rows outside the printable area are dropped here. */
int hbp_page_row(hbp_writer *w, const uint8_t *row);

int hbp_end_page(hbp_writer *w);
int hbp_end_job(hbp_writer *w); /* PJL end of job; safe if no page was written */

#endif
