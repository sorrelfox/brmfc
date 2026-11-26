/*
 * rastertobrmfc - CUPS filter: CUPS raster (1-bit) -> Brother HBP for the
 * Brother MFC-L2700DN.
 *
 *   rastertobrmfc job-id user title copies options [file]
 *
 * Settings come from the raster page header, which the PPD fills in:
 *   HWResolution      300 / 600 / 1200 dpi
 *   PageSize          paper size (points)
 *   Duplex, Tumble    two-sided printing
 *   MediaPosition     0 = Tray 1, 1 = manual feed slot, 2 = automatic
 *   cupsMediaType     0..9, see hbp_media
 *   cupsInteger0      1 = toner save
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cups/cups.h>
#include <cups/raster.h>
#include <cups/sidechannel.h>

#include "hbp.h"
#include "pjlstatus.h"

/* Printer status replies arrive on the CUPS back channel (USB bulk IN). */
static pjl_status pstat;
static pjl_parser pparse;

static void poll_status(double timeout)
{
    char buf[4096];
    ssize_t n;
    while ((n = cupsBackChannelRead(buf, sizeof buf, timeout)) > 0) {
        pjl_parser_feed(&pparse, buf, (size_t)n, &pstat);
        timeout = 0;
    }
}

static volatile sig_atomic_t cancelled;

static void on_sigterm(int sig)
{
    (void)sig;
    cancelled = 1;
}

/* Copy `bits` pixels of src into dst (zeroed, dst_bytes long) starting at pixel x0. */
static void place_row(unsigned char *dst, size_t dst_bytes, const unsigned char *src,
                      unsigned bits, int x0)
{
    memset(dst, 0, dst_bytes);
    size_t xb = (size_t)x0 / 8, nb = ((size_t)bits + 7) / 8;
    int sh = x0 % 8;
    for (size_t i = 0; i < nb; i++) {
        unsigned char v = src[i];
        if (!v)
            continue;
        size_t d = xb + i;
        if (d < dst_bytes)
            dst[d] |= (unsigned char)(v >> sh);
        if (sh && d + 1 < dst_bytes)
            dst[d + 1] |= (unsigned char)(v << (8 - sh));
    }
}

static void job_name_from_title(const char *title, char *out, size_t cap)
{
    size_t n = 0;
    for (const char *p = title ? title : ""; *p && n + 1 < cap && n < 31; p++) {
        unsigned char c = (unsigned char)*p;
        out[n++] = (c >= 0x20 && c < 0x7f && c != '"') ? (char)c : '_';
    }
    out[n] = 0;
    if (!n)
        snprintf(out, cap, "brmfc");
}

int main(int argc, char **argv)
{
    if (argc < 6 || argc > 7) {
        fprintf(stderr, "Usage: %s job-id user title copies options [file]\n", argv[0]);
        return 1;
    }
    int fd = 0;
    if (argc == 7 && (fd = open(argv[6], O_RDONLY)) < 0) {
        perror("ERROR: Unable to open raster file");
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigterm;
    sigaction(SIGTERM, &sa, NULL);

    pjl_status_init(&pstat);
    pjl_parser_init(&pparse);
    cups_raster_t *ras = cupsRasterOpen(fd, CUPS_RASTER_READ);
    hbp_writer *w = hbp_writer_new(stdout);
    if (!ras || !w) {
        fputs("ERROR: Unable to start the filter\n", stderr);
        return 1;
    }

    cups_page_header2_t h;
    unsigned char *row = NULL, *sheet_row = NULL;
    size_t row_cap = 0, sheet_cap = 0;
    int page = 0, status = 0;
    char job_name[48];
    job_name_from_title(argv[3], job_name, sizeof job_name);

    while (!cancelled && cupsRasterReadHeader2(ras, &h)) {
        page++;
        int invert;
        if (h.cupsBitsPerColor != 1 || h.cupsBitsPerPixel != 1) {
            fprintf(stderr, "ERROR: Unsupported raster: %u bits per pixel (need 1)\n",
                    h.cupsBitsPerPixel);
            status = 1;
            break;
        }
        if (h.cupsColorSpace == CUPS_CSPACE_K)
            invert = 0;
        else if (h.cupsColorSpace == CUPS_CSPACE_W || h.cupsColorSpace == CUPS_CSPACE_SW)
            invert = 1;
        else {
            fprintf(stderr, "ERROR: Unsupported colour space %d\n", (int)h.cupsColorSpace);
            status = 1;
            break;
        }
        int res = (int)h.HWResolution[0];
        if (res != (int)h.HWResolution[1] || (res != 300 && res != 600 && res != 1200)) {
            fprintf(stderr, "ERROR: Unsupported resolution %ux%u\n", h.HWResolution[0],
                    h.HWResolution[1]);
            status = 1;
            break;
        }

        hbp_settings s;
        memset(&s, 0, sizeof s);
        s.resolution = res;
        s.page_w_pt = h.PageSize[0];
        s.page_h_pt = h.PageSize[1];
        s.tray = h.MediaPosition == 1 ? HBP_TRAY_MANUAL
                 : h.MediaPosition == 2 ? HBP_TRAY_AUTO : HBP_TRAY_TRAY1;
        s.media = h.cupsMediaType < HBP_MEDIA_COUNT ? (hbp_media)h.cupsMediaType : HBP_MEDIA_PLAIN;
        s.duplex = !h.Duplex ? HBP_SIMPLEX : h.Tumble ? HBP_DUPLEX_SHORT : HBP_DUPLEX_LONG;
        s.toner_save = h.cupsInteger[0] != 0;
        s.status_query = 1;
        snprintf(s.job_name, sizeof s.job_name, "%s", job_name);

        /*
         * CUPS rasterises only the imageable area (the PPD declares 12 pt
         * margins). Brother's encoder works on the full sheet, so rebuild
         * full-page rows with the raster at its place on the sheet; the
         * encoder then drops the unprintable border exactly like Brother's.
         */
        int pw, ph;
        hbp_page_pixels(s.page_w_pt, s.page_h_pt, res, &pw, &ph);
        double sheet_h = h.cupsPageSize[1] > 0 ? h.cupsPageSize[1] : h.PageSize[1];
        double bb_left = h.cupsImagingBBox[0], bb_top = h.cupsImagingBBox[3];
        if (h.cupsImagingBBox[2] <= 0) {
            bb_left = h.ImagingBoundingBox[0];
            bb_top = h.ImagingBoundingBox[3];
        }
        int x0 = bb_top > 0 ? (int)lround(bb_left * res / 72.0) : 0;
        int y0 = bb_top > 0 ? (int)lround((sheet_h - bb_top) * res / 72.0) : 0;
        if (x0 < 0 || (int)h.cupsWidth >= pw)
            x0 = 0;
        if (y0 < 0 || (int)h.cupsHeight >= ph)
            y0 = 0;

        if (page == 1)
            fprintf(stderr, "DEBUG: brmfc: raster %ux%u at +%d+%d on %dx%d sheet, %d dpi, paper "
                            "%ux%u pt (code %d), duplex %d, tray %u, media %u, toner save %d\n",
                    h.cupsWidth, h.cupsHeight, x0, y0, pw, ph, res, h.PageSize[0], h.PageSize[1],
                    hbp_paper_code(s.page_w_pt, s.page_h_pt), s.duplex, h.MediaPosition,
                    h.cupsMediaType, s.toner_save);
        fprintf(stderr, "INFO: Printing page %d\n", page);

        size_t sheet_bpl = ((size_t)pw + 7) / 8;
        if (h.cupsBytesPerLine > row_cap || sheet_bpl > sheet_cap) {
            free(row);
            free(sheet_row);
            row_cap = h.cupsBytesPerLine;
            sheet_cap = sheet_bpl;
            row = malloc(row_cap);
            sheet_row = malloc(sheet_cap);
            if (!row || !sheet_row) {
                fputs("ERROR: Out of memory\n", stderr);
                status = 1;
                break;
            }
        }
        if (hbp_begin_page(w, &s, pw, ph)) {
            fputs("ERROR: Unsupported page geometry\n", stderr);
            status = 1;
            break;
        }
        unsigned last_bits = h.cupsWidth % 8, ry = 0;
        for (int fy = 0; fy < ph && !cancelled && !status; fy++) {
            if (fy < y0 || ry >= h.cupsHeight) {
                memset(sheet_row, 0, sheet_bpl);
            } else {
                if (cupsRasterReadPixels(ras, row, h.cupsBytesPerLine) != h.cupsBytesPerLine) {
                    fputs("ERROR: Short raster data\n", stderr);
                    status = 1;
                    break;
                }
                ry++;
                if (invert)
                    for (unsigned i = 0; i < h.cupsBytesPerLine; i++)
                        row[i] = (unsigned char)~row[i];
                if (last_bits) /* padding bits past the edge must stay white */
                    row[(h.cupsWidth - 1) / 8] &= (unsigned char)(0xff << (8 - last_bits));
                place_row(sheet_row, sheet_bpl, row, h.cupsWidth, x0);
            }
            hbp_page_row(w, sheet_row);
        }
        /* keep the raster stream in sync if it is taller than the sheet */
        while (!status && !cancelled && ry < h.cupsHeight) {
            if (cupsRasterReadPixels(ras, row, h.cupsBytesPerLine) != h.cupsBytesPerLine)
                break;
            ry++;
        }
        hbp_end_page(w);
        fprintf(stderr, "PAGE: %d 1\n", page);
        poll_status(0);
        if (status)
            break;
    }

    hbp_end_job(w);
    /* give the printer a moment to answer the status query if it has not yet */
    for (int i = 0; i < 6 && page && !pstat.have_status; i++)
        poll_status(0.5);
    pjl_report_cups(&pstat, stderr);
    if (!page && !cancelled)
        fputs("ERROR: No pages found\n", stderr);
    hbp_writer_free(w);
    free(row);
    free(sheet_row);
    cupsRasterClose(ras);
    if (fd)
        close(fd);
    return status || (!page && !cancelled);
}
