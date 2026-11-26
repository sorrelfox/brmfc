/*
 * pjlstatus.h - printer status via PJL (INFO STATUS / INFO PAGECOUNT) for the
 * Brother MFC-L2700DN, and its translation into CUPS printer-state-reasons.
 *
 * The printer has no toner gauge it will report over USB; what it reports is
 * the condition its display shows (ready, sleep, toner low, replace toner,
 * drum, no paper, jam, cover open ...) as a PJL status code plus the display
 * text. See docs/PRINTER-PROTOCOL.md, "Status".
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PJLSTATUS_H
#define PJLSTATUS_H

#include <stddef.h>
#include <stdio.h>

/* PJL commands to put inside a job (or send on their own, wrapped in UEL). */
#define PJL_STATUS_QUERIES "@PJL INFO STATUS\r\n@PJL INFO PAGECOUNT\r\n"

typedef struct {
    int have_status;     /* a STATUS reply was parsed */
    int code;            /* PJL status code */
    int online;          /* 1, 0, -1 unknown */
    char display[160];   /* display text, UTF-8 */
    long pagecount;      /* -1 unknown */
} pjl_status;

typedef enum {
    PJL_OK,             /* ready, sleeping, printing, warming up ... */
    PJL_TONER_LOW,
    PJL_TONER_EMPTY,    /* replace toner / no toner cartridge */
    PJL_DRUM_NEAR_END,
    PJL_DRUM_END,
    PJL_NO_PAPER,
    PJL_PAPER_JAM,
    PJL_COVER_OPEN,
    PJL_SERVICE,        /* machine error, needs service */
    PJL_OTHER           /* anything else the operator must look at */
} pjl_condition;

typedef struct {
    char buf[8192];
    size_t len;
} pjl_parser;

void pjl_status_init(pjl_status *st);
void pjl_parser_init(pjl_parser *p);

/* Feed bytes read from the printer. Returns 1 if a STATUS reply completed. */
int pjl_parser_feed(pjl_parser *p, const char *data, size_t n, pjl_status *st);

pjl_condition pjl_classify(const pjl_status *st);
const char *pjl_condition_name(pjl_condition c);

/* Write CUPS "STATE:"/"ATTR:"/"INFO:" lines describing the status to f
 * (stderr in a filter). Clears reasons that no longer apply. */
void pjl_report_cups(const pjl_status *st, FILE *f);

/* Decode printer display bytes (ISO-8859-5 or ISO-8859-1) to UTF-8. */
void pjl_display_to_utf8(const unsigned char *in, size_t n, char *out, size_t cap);

#endif
