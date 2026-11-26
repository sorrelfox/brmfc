/*
 * hbp_rawtest - encode raw 1-bit page bitmaps (Ghostscript "-sDEVICE=bit"
 * output: rows of ceil(W/8) bytes, MSB first, 1 = black, pages concatenated)
 * with the brmfc HBP encoder. Used to compare against Brother's rawtobr3.
 *
 *   hbp_rawtest W H RES PAPER_W_PT PAPER_H_PT [duplex|tumble] [manual] [toner] < in.bit > out.hbp
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hbp.h"

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr, "usage: %s W H RES PAPER_W_PT PAPER_H_PT [duplex|tumble] [manual] [toner]\n",
                argv[0]);
        return 2;
    }
    int w = atoi(argv[1]), h = atoi(argv[2]);
    hbp_settings s;
    memset(&s, 0, sizeof s);
    s.resolution = atoi(argv[3]);
    s.page_w_pt = atof(argv[4]);
    s.page_h_pt = atof(argv[5]);
    s.tray = HBP_TRAY_TRAY1;
    snprintf(s.job_name, sizeof s.job_name, "hbp_rawtest");
    for (int i = 6; i < argc; i++) {
        if (!strcmp(argv[i], "duplex"))
            s.duplex = HBP_DUPLEX_LONG;
        else if (!strcmp(argv[i], "tumble"))
            s.duplex = HBP_DUPLEX_SHORT;
        else if (!strcmp(argv[i], "manual"))
            s.tray = HBP_TRAY_MANUAL;
        else if (!strcmp(argv[i], "toner"))
            s.toner_save = 1;
    }
    size_t bpl = ((size_t)w + 7) / 8;
    unsigned char *row = malloc(bpl);
    hbp_writer *wr = hbp_writer_new(stdout);
    int pages = 0;
    for (;;) {
        int c = getchar();
        if (c == EOF)
            break;
        ungetc(c, stdin);
        if (hbp_begin_page(wr, &s, w, h)) {
            fprintf(stderr, "bad geometry\n");
            return 1;
        }
        for (int y = 0; y < h; y++) {
            if (fread(row, 1, bpl, stdin) != bpl)
                memset(row, 0, bpl);
            hbp_page_row(wr, row);
        }
        hbp_end_page(wr);
        pages++;
    }
    hbp_end_job(wr);
    hbp_writer_free(wr);
    free(row);
    fprintf(stderr, "%d page(s)\n", pages);
    return 0;
}
