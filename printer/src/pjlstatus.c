/*
 * pjlstatus.c - parse PJL status replies and report them to CUPS.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "pjlstatus.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void pjl_status_init(pjl_status *st)
{
    memset(st, 0, sizeof *st);
    st->online = -1;
    st->pagecount = -1;
}

void pjl_parser_init(pjl_parser *p)
{
    p->len = 0;
}

/* ---- display text ------------------------------------------------------ */

static size_t put_utf8(char *out, size_t cap, size_t o, unsigned cp)
{
    char tmp[4];
    size_t n;
    if (cp < 0x80) {
        tmp[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        tmp[0] = (char)(0xc0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3f));
        n = 2;
    } else {
        tmp[0] = (char)(0xe0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        tmp[2] = (char)(0x80 | (cp & 0x3f));
        n = 3;
    }
    if (o + n >= cap)
        return o;
    memcpy(out + o, tmp, n);
    return o + n;
}

static unsigned iso8859_5(unsigned char c)
{
    if (c < 0xa1)
        return c;
    if (c == 0xad)
        return 0x00ad;
    if (c == 0xf0)
        return 0x2116; /* numero sign */
    if (c == 0xfd)
        return 0x00a7; /* section sign */
    return 0x0400 + (c - 0xa0); /* 0xA1..0xFF -> U+0401..U+045F */
}

/*
 * The printer sends its display text in the charset of its menu language and
 * does not say which (INQUIRE LANG is unsupported). In ISO-8859-5 text the
 * words consist entirely of bytes >= 0xC0; in ISO-8859-1 such bytes are
 * occasional accented letters.
 */
void pjl_display_to_utf8(const unsigned char *in, size_t n, char *out, size_t cap)
{
    size_t high = 0, ascii = 0, o = 0;
    for (size_t i = 0; i < n; i++) {
        if (in[i] >= 0xc0)
            high++;
        else if (isalpha(in[i]))
            ascii++;
    }
    int iso8859_5_text = high > ascii;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        unsigned char c = in[i];
        unsigned cp = c < 0x80 ? c : iso8859_5_text ? iso8859_5(c) : c;
        if (cp < 0x20)
            cp = ' ';
        o = put_utf8(out, cap, o, cp);
    }
    out[o] = 0;
    while (o && out[o - 1] == ' ')
        out[--o] = 0;
}

/* ---- reply parsing ----------------------------------------------------- */

static int parse_reply(char *r, pjl_status *st)
{
    int is_status = strstr(r, "INFO STATUS") || strstr(r, "USTATUS DEVICE");
    int got = 0;
    char *save = NULL;
    for (char *line = strtok_r(r, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        while (*line == ' ' || *line == '\t')
            line++;
        if (!strncmp(line, "CODE=", 5) && is_status) {
            st->code = atoi(line + 5);
            got = 1;
        } else if (!strncmp(line, "DISPLAY=", 8) && is_status) {
            char *s = line + 8;
            size_t n = strlen(s);
            if (n && s[0] == '"') {
                s++;
                n--;
            }
            if (n && s[n - 1] == '"')
                n--;
            pjl_display_to_utf8((const unsigned char *)s, n, st->display, sizeof st->display);
        } else if (!strncmp(line, "ONLINE=", 7) && is_status) {
            st->online = !strncmp(line + 7, "TRUE", 4);
        } else if (!strncmp(line, "PAGECOUNT=", 10)) {
            st->pagecount = atol(line + 10);
        }
    }
    if (got)
        st->have_status = 1;
    return got;
}

int pjl_parser_feed(pjl_parser *p, const char *data, size_t n, pjl_status *st)
{
    int status = 0;
    for (size_t i = 0; i < n; i++) {
        char c = data[i];
        if (c == '\f') { /* end of one reply */
            p->buf[p->len] = 0;
            char *start = strstr(p->buf, "@PJL");
            if (start && parse_reply(start, st))
                status = 1;
            p->len = 0;
            continue;
        }
        if (c == 0)
            continue;
        if (p->len + 1 < sizeof p->buf)
            p->buf[p->len++] = c;
        else
            p->len = 0; /* runaway garbage: start over */
    }
    return status;
}

/* ---- classification ---------------------------------------------------- */

/* case-insensitive substring search (ASCII and U+0400 block keywords) */
static int has(const char *text, const char *word)
{
    char a[sizeof ((pjl_status *)0)->display];
    size_t n = strlen(text);
    if (n >= sizeof a)
        n = sizeof a - 1;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)text[i];
        a[i] = (char)(c < 0x80 ? tolower(c) : c);
    }
    a[n] = 0;
    /* fold capitals U+0410..U+042F (encoded D0 90..D0 AF) to lower case */
    for (size_t i = 0; i + 1 < n; i++) {
        unsigned char c0 = (unsigned char)a[i], c1 = (unsigned char)a[i + 1];
        if (c0 == 0xd0 && c1 >= 0x90 && c1 <= 0x9f)
            a[i + 1] = (char)(c1 + 0x20);
        else if (c0 == 0xd0 && c1 >= 0xa0 && c1 <= 0xaf) {
            a[i] = (char)0xd1;
            a[i + 1] = (char)(c1 - 0x20);
        }
    }
    return strstr(a, word) != NULL;
}

static pjl_condition classify_text(const char *d)
{
    /* Brother's own display wording for the printer's menu languages (when
     * no keyword matches, the status code decides and the text is passed on
     * verbatim) */
    int replace = has(d, "replace") || has(d, "замени") || has(d, "заменить") ||
                  has(d, "ended") || has(d, "empty") || has(d, "end of life") ||
                  has(d, "stop") || has(d, "законч") || has(d, "ersetz") ||
                  has(d, "remplac") || has(d, "sostitu") || has(d, "reempl");
    if (has(d, "toner") || has(d, "тонер"))
        return replace || has(d, "нет тонера") || has(d, "no toner") ? PJL_TONER_EMPTY
                                                                      : PJL_TONER_LOW;
    if (has(d, "drum") || has(d, "барабан") || has(d, "trommel") || has(d, "tambour") ||
        has(d, "tamburo"))
        return replace ? PJL_DRUM_END : PJL_DRUM_NEAR_END;
    if (has(d, "jam") || has(d, "замят") || has(d, "stau") || has(d, "bourrage") ||
        has(d, "inceppa") || has(d, "atasco"))
        return PJL_PAPER_JAM;
    if (has(d, "cover") || has(d, "крышк") || has(d, "abdeck") || has(d, "capot") ||
        has(d, "coperchio") || has(d, "cubierta") || has(d, "open") || has(d, "открыт"))
        return PJL_COVER_OPEN;
    if (has(d, "paper") || has(d, "бумаг") || has(d, "papier") || has(d, "carta") ||
        has(d, "papel"))
        return PJL_NO_PAPER;
    return PJL_OTHER;
}

pjl_condition pjl_classify(const pjl_status *st)
{
    if (!st->have_status)
        return PJL_OK;
    int c = st->code;
    /* Codes follow the PJL reference: 10xxx informational, 3xxxx/40000
     * power save, 4xxxx operator intervention, 5xxxx hardware errors. */
    if (c == 10006 || c == 40038)
        return PJL_TONER_LOW;
    if (c == 40010)
        return PJL_TONER_EMPTY;
    if (c == 40021)
        return PJL_COVER_OPEN;
    if (c == 40022 || (c >= 42000 && c < 43000) || (c >= 44000 && c < 45000))
        return PJL_PAPER_JAM;
    if (c >= 41000 && c < 42000)
        return PJL_NO_PAPER;
    if (c >= 50000 && c < 60000)
        return PJL_SERVICE;
    if ((c >= 10000 && c < 11000) || (c >= 35000 && c < 36000) || c == 40000) {
        /* informational, but Brother also flags "Toner Low" this way */
        if (st->display[0] && (has(st->display, "toner") || has(st->display, "тонер") ||
                               has(st->display, "drum") || has(st->display, "барабан")))
            return classify_text(st->display);
        return PJL_OK;
    }
    /* any other condition: decide from the display text */
    return st->display[0] ? classify_text(st->display) : PJL_OTHER;
}

const char *pjl_condition_name(pjl_condition c)
{
    switch (c) {
    case PJL_OK: return "ok";
    case PJL_TONER_LOW: return "toner low";
    case PJL_TONER_EMPTY: return "replace toner";
    case PJL_DRUM_NEAR_END: return "drum near end of life";
    case PJL_DRUM_END: return "replace drum";
    case PJL_NO_PAPER: return "no paper";
    case PJL_PAPER_JAM: return "paper jam";
    case PJL_COVER_OPEN: return "cover open";
    case PJL_SERVICE: return "machine error";
    case PJL_OTHER: return "needs attention";
    }
    return "?";
}

/* ---- CUPS reporting ---------------------------------------------------- */

static const char *const all_reasons[] = {
    "toner-low-warning", "toner-empty-error", "opc-near-eol-warning", "opc-life-over-warning",
    "media-empty-error", "media-jam-error", "cover-open-error", "other-error", "other-warning",
};

static const char *reason_for(pjl_condition c)
{
    switch (c) {
    case PJL_TONER_LOW: return "toner-low-warning";
    case PJL_TONER_EMPTY: return "toner-empty-error";
    case PJL_DRUM_NEAR_END: return "opc-near-eol-warning";
    case PJL_DRUM_END: return "opc-life-over-warning";
    case PJL_NO_PAPER: return "media-empty-error";
    case PJL_PAPER_JAM: return "media-jam-error";
    case PJL_COVER_OPEN: return "cover-open-error";
    case PJL_SERVICE: return "other-error";
    case PJL_OTHER: return "other-warning";
    default: return NULL;
    }
}

void pjl_report_cups(const pjl_status *st, FILE *f)
{
    if (!st->have_status)
        return;
    pjl_condition c = pjl_classify(st);
    const char *reason = reason_for(c);

    fputs("STATE: -", f);
    for (size_t i = 0; i < sizeof all_reasons / sizeof all_reasons[0]; i++)
        if (!reason || strcmp(reason, all_reasons[i]))
            fprintf(f, " %s", all_reasons[i]);
    fputc('\n', f);
    if (reason)
        fprintf(f, "STATE: + %s\n", reason);

    /* The printer has no toner gauge: -3 = "unknown, not empty", 0 = empty. */
    char msg[sizeof st->display];
    size_t j = 0;
    for (size_t i = 0; st->display[i] && j + 1 < sizeof msg; i++)
        if (st->display[i] != '\'' && st->display[i] != '"')
            msg[j++] = st->display[i];
    msg[j] = 0;
    fprintf(f, "ATTR: marker-colors=#000000 marker-names='Black Toner' marker-types=toner "
               "marker-levels=%d marker-low-levels=10 marker-high-levels=100 "
               "marker-message='%s'\n",
            c == PJL_TONER_EMPTY ? 0 : -3, c == PJL_OK ? "" : msg);
    if (c != PJL_OK && st->display[0])
        fprintf(f, "%s: %s\n", c == PJL_TONER_LOW || c == PJL_DRUM_NEAR_END ? "INFO" : "WARNING",
                st->display);
    fprintf(f, "DEBUG: brmfc: printer status %d \"%s\" -> %s; page count %ld\n", st->code,
            st->display, pjl_condition_name(c), st->pagecount);
}
