/*
 * brmfc - open-source USB scanner driver for the Brother MFC-L2700DN.
 *
 * Core protocol library: USB session handling, the ESC command set, the
 * scan-data stream parser and all image decoding. It has no SANE dependency;
 * sane_brmfc.c wraps it as a SANE backend.
 *
 * The protocol is documented in docs/PROTOCOL.md.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef BRMFC_H
#define BRMFC_H

#include <stddef.h>
#include <stdint.h>

#include <libusb.h>

#define BR_VENDOR_ID 0x04f9

/* Resolutions offered to the user (dpi, same in X and Y). */
#define BR_NUM_RESOLUTIONS 8
extern const int br_resolutions[BR_NUM_RESOLUTIONS];

/* Scan-area limits (mm). Flatbed from the ESC I reply (2480 x 3437 px at
 * 300 dpi); feeder length from the ESC Q capability block (3497 = 349.7 mm). */
#define BR_FB_WIDTH_MM (2480 * 25.4 / 300.0)  /* 209.97 */
#define BR_FB_HEIGHT_MM (3437 * 25.4 / 300.0) /* 290.99 */
#define BR_ADF_HEIGHT_MM 349.7

typedef enum {
    BR_OK = 0,
    BR_EOF,             /* end of page */
    BR_ERR_IO,
    BR_ERR_NOMEM,
    BR_ERR_INVAL,
    BR_ERR_BUSY,
    BR_ERR_NO_DOCS,
    BR_ERR_JAMMED,
    BR_ERR_COVER_OPEN,
    BR_ERR_DEVICE,      /* service error / unexpected status from the device */
    BR_ERR_CANCELLED,
    BR_ERR_TIMEOUT,
    BR_ERR_PROTO,       /* reply did not match the protocol */
    BR_ERR_ACCESS,
    BR_ERR_NOT_FOUND
} br_status;

typedef enum { BR_MODE_LINEART, BR_MODE_HALFTONE, BR_MODE_GRAY, BR_MODE_COLOR } br_mode;
typedef enum { BR_SRC_FLATBED, BR_SRC_ADF } br_source;

typedef struct {
    uint16_t pid;
    const char *name;
    int has_adf;
    int tested;
} br_model;

typedef struct {
    br_mode mode;
    br_source source;
    int resolution;                 /* user dpi, one of br_resolutions */
    double tl_x, tl_y, br_x, br_y;  /* mm */
    int brightness, contrast;       /* -50..50, lineart/halftone only */
    int adf_auto_length;            /* feeder: page ends where the paper ends */
} br_params;

/* What the caller receives for one page. */
typedef struct {
    int pixels_per_line;
    int lines;    /* -1: not known in advance (feeder, page ends with the paper) */
    int bytes_per_line;
    int depth;    /* 1 or 8 */
    int channels; /* 1 or 3 (RGB, interleaved) */
} br_frame;

/* Reply to ESC I. */
typedef struct {
    int xres, yres, unknown, max_w_mm, max_w_px, max_h_mm, max_h_px;
} br_inquiry;

typedef struct br_dev br_dev;

/* ---- logging ---------------------------------------------------------- */
extern int br_debug_level;
void br_debug_init(void);
void br_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* ---- helpers ---------------------------------------------------------- */
const char *br_strstatus(br_status s);
const br_model *br_lookup_model(uint16_t pid);
int br_add_model(uint16_t pid, const char *name); /* from brmfc.conf */

/* Device-side resolution the scanner will use for a user resolution
 * (firmware limits: X <= 600; Y <= 1200 gray/lineart, <= 2400 colour). */
void br_device_resolution(br_mode mode, br_source src, int res, int *xres, int *yres);

/* Compute the page frame for a parameter set without touching the device. */
br_status br_compute_frame(const br_params *p, br_frame *f);

/* ---- device ----------------------------------------------------------- */
br_status br_open(libusb_device *udev, const br_model *model, br_dev **out);
void br_close(br_dev *d);
const br_model *br_dev_model(const br_dev *d);

/* Raw protocol access (used by brmfc-scan --info). */
br_status br_session_begin(br_dev *d);
void br_session_end(br_dev *d);
br_status br_query(br_dev *d, uint8_t *buf, size_t cap, size_t *len);
br_status br_inquire(br_dev *d, int xres, int yres, br_mode mode, br_inquiry *inq);
br_status br_adf_status(br_dev *d, uint8_t *status);

/* ---- scanning --------------------------------------------------------- */

/*
 * Start a page. For the flatbed, or the first ADF page, this opens a session
 * and sends ESC X. For later ADF pages it waits for the scanner to feed the
 * next sheet; BR_ERR_NO_DOCS means the feeder is empty (job finished).
 */
br_status br_start(br_dev *d, const br_params *p, br_frame *frame);

/* Read image bytes of the current page. Returns BR_EOF at the end of page. */
br_status br_read(br_dev *d, uint8_t *buf, size_t max, size_t *len);

/* Abort any running job and release the scanner. Safe to call when idle. */
void br_cancel(br_dev *d);

/* ---- decoding (exposed for the offline stream test) ------------------- */
size_t br_unpackbits(const uint8_t *src, size_t n, uint8_t *dst, size_t cap);
void br_ycc_to_rgb(const uint8_t *cr, const uint8_t *y, const uint8_t *cb, uint8_t *rgb, int n);

#endif
