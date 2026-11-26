/*
 * brmfc_internal.h - device state shared by the core and its tests.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef BRMFC_INTERNAL_H
#define BRMFC_INTERNAL_H

#include <signal.h>

#include "brmfc.h"

/* Device scan window derived from the user parameters. */
typedef struct {
    int dev_xres, dev_yres; /* resolution the scanner actually uses */
    int xscale, yscale;     /* integer upscaling to the user resolution */
    int x0, y0, w, h;       /* window in device pixels (A=x0,y0,x0+w,y0+h) */
    int dev_bpl;            /* bytes per decoded device line (per plane) */
    int out_lines;          /* output lines for a full-length page */
    int variable;           /* stop at the paper end instead of padding */
} br_plan_t;

struct br_dev {
    libusb_device_handle *h;
    const br_model *model;
    int iface, ep_out, ep_in;
    int claimed, session;
    int after_query; /* ESC Q sent: scanner ignores commands until a new session */

    /* offline replay of a recorded stream (tests) */
    const uint8_t *replay;
    size_t replay_len, replay_pos;

    /* job / page state */
    int job_active;  /* ESC X sent, job-end byte not yet seen */
    int page_active; /* a page is being delivered */
    int page_ended;  /* page-end block received */
    volatile sig_atomic_t cancel_requested;
    volatile sig_atomic_t in_io;
    br_params p;
    br_plan_t pl;
    br_frame f;
    int dev_lines; /* device lines decoded on this page */
    int paper_end; /* variable-length page: the scanner ended the page */
    int lines_out; /* output lines delivered on this page */
    int warned_jpeg;

    /* receive buffer: unread bytes are rx[rx_start .. rx_end) */
    uint8_t *rx;
    size_t rx_start, rx_end, rx_cap;

    /* line assembly */
    uint8_t *plane[3]; /* Cr, Y, Cb */
    unsigned plane_mask;
    uint8_t *dline;
    uint8_t *unpack;
    size_t unpack_cap;
    uint8_t *rgb;
    uint8_t *out;   /* current output line */
    size_t out_pos; /* bytes of `out` already delivered */
    int out_repeat; /* extra copies still owed (vertical upscaling) */
};

br_status br_plan(const br_params *p, int dev_xres, int dev_yres, int max_w, int max_h,
                  br_plan_t *pl, br_frame *f);

void br_request_cancel(br_dev *d);
int br_in_io(const br_dev *d);

br_status br_replay_start(const uint8_t *stream, size_t len, const br_params *p, int dev_xres,
                          int dev_yres, br_dev **out, br_frame *frame);
void br_replay_free(br_dev *d);

#endif
