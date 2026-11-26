/*
 * pjl_test - offline tests for the PJL status parser and its mapping to CUPS.
 * Replies are built the way the MFC-L2700DN sends them; the display text is
 * ISO-8859-1 or ISO-8859-5, depending on the printer's menu language.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "pjlstatus.h"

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

/* UTF-8 (U+0400 block) -> ISO-8859-5 bytes, as the printer would send them */
static size_t to_iso8859_5(const char *utf8, char *out)
{
    const unsigned char *s = (const unsigned char *)utf8;
    size_t o = 0;
    while (*s) {
        if (*s < 0x80) {
            out[o++] = (char)*s++;
        } else {
            unsigned cp = ((s[0] & 0x1f) << 6) | (s[1] & 0x3f);
            s += 2;
            out[o++] = (char)(cp - 0x0400 + 0xa0);
        }
    }
    out[o] = 0;
    return o;
}

static pjl_status reply(int code, const char *display_utf8, int iso8859_5)
{
    char disp[256], msg[512];
    if (iso8859_5)
        to_iso8859_5(display_utf8, disp);
    else
        snprintf(disp, sizeof disp, "%s", display_utf8);
    int n = snprintf(msg, sizeof msg,
                     "@PJL INFO STATUS\r\nCODE=%d\r\nDISPLAY=\"%s\"\r\nONLINE=TRUE\r\n\f"
                     "@PJL INFO PAGECOUNT\r\nPAGECOUNT=1410\r\n\f",
                     code, disp);
    pjl_status st;
    pjl_parser p;
    pjl_status_init(&st);
    pjl_parser_init(&p);
    /* feed in odd-sized pieces, as USB reads may split replies */
    for (int i = 0; i < n; i += 7)
        pjl_parser_feed(&p, msg + i, (size_t)(n - i < 7 ? n - i : 7), &st);
    return st;
}

int main(void)
{
    /* a real reply the printer gave while asleep (ISO-8859-5 menu text) */
    static const char real[] = "@PJL INFO STATUS\r\nCODE=40000\r\nDISPLAY=\"\xc1\xdf\xef\xe9\xd8\xd9 "
                               "\xe0\xd5\xd6\xd8\xdc\"\r\nONLINE=TRUE\r\n\f";
    pjl_status st;
    pjl_parser p;
    pjl_status_init(&st);
    pjl_parser_init(&p);
    CHECK(pjl_parser_feed(&p, real, sizeof real - 1, &st) == 1, "real reply parsed");
    CHECK(st.code == 40000 && st.online == 1, "code %d online %d", st.code, st.online);
    CHECK(!strcmp(st.display, "Спящий режим"), "display decoded: \"%s\"", st.display);
    CHECK(pjl_classify(&st) == PJL_OK, "sleep is ok");

    struct {
        int code;
        const char *text;
        int iso8859_5;
        pjl_condition want;
    } cases[] = {
        {10001, "Готов", 1, PJL_OK},
        {10023, "Печать", 1, PJL_OK},
        {10001, "Ready", 0, PJL_OK},
        {10006, "Мало тонера", 1, PJL_TONER_LOW},
        {40038, "Toner Low", 0, PJL_TONER_LOW},
        {10001, "Мало тонера", 1, PJL_TONER_LOW},         /* informational code + text */
        {40010, "Замените тонер", 1, PJL_TONER_EMPTY},
        {40999, "Замените тонер", 1, PJL_TONER_EMPTY},    /* unknown code: text decides */
        {40999, "Replace Toner", 0, PJL_TONER_EMPTY},
        {10001, "Скоро замена барабана", 1, PJL_DRUM_NEAR_END},
        {40999, "Замените фотобарабан", 1, PJL_DRUM_END},
        {40021, "Крышка открыта", 1, PJL_COVER_OPEN},
        {40999, "Крышка открыта", 1, PJL_COVER_OPEN},
        {41302, "Нет бумаги", 1, PJL_NO_PAPER},
        {40999, "No Paper", 0, PJL_NO_PAPER},
        {42110, "Замятие внутри", 1, PJL_PAPER_JAM},
        {40999, "Замятие сзади", 1, PJL_PAPER_JAM},
        {50100, "Ошибка 50", 1, PJL_SERVICE},
        {40999, "Что-то ещё", 1, PJL_OTHER},
        /* the same conditions with an English printer menu */
        {40000, "Sleep", 0, PJL_OK},
        {40000, "Deep Sleep", 0, PJL_OK},
        {10023, "Printing", 0, PJL_OK},
        {10001, "Toner Low", 0, PJL_TONER_LOW},
        {40010, "Replace Toner", 0, PJL_TONER_EMPTY},
        {40999, "Toner Ended", 0, PJL_TONER_EMPTY},
        {10001, "Drum End Soon", 0, PJL_DRUM_NEAR_END},
        {40999, "Replace Drum", 0, PJL_DRUM_END},
        {40999, "Drum Stop", 0, PJL_DRUM_END},
        {40021, "Cover is Open", 0, PJL_COVER_OPEN},
        {40999, "Front Cover is Open", 0, PJL_COVER_OPEN},
        {41302, "No Paper", 0, PJL_NO_PAPER},
        {40999, "No Paper Fed Tray1", 0, PJL_NO_PAPER},
        {42110, "Jam Inside", 0, PJL_PAPER_JAM},
        {40999, "Jam Rear", 0, PJL_PAPER_JAM},
        {40999, "Jam Duplex", 0, PJL_PAPER_JAM},
        {50100, "Print Unable 1A", 0, PJL_SERVICE},
        {40999, "Size Mismatch", 0, PJL_OTHER},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pjl_status s = reply(cases[i].code, cases[i].text, cases[i].iso8859_5);
        CHECK(s.have_status && s.pagecount == 1410, "case %zu parsed", i);
        CHECK(!strcmp(s.display, cases[i].text), "case %zu display \"%s\"", i, s.display);
        CHECK(pjl_classify(&s) == cases[i].want, "case %zu (%d \"%s\"): got %s, want %s", i,
              cases[i].code, cases[i].text, pjl_condition_name(pjl_classify(&s)),
              pjl_condition_name(cases[i].want));
    }

    /* the CUPS report sets the right reason and clears the others */
    pjl_status s = reply(10006, "Мало тонера", 1);
    char out[2048] = "";
    FILE *f = fmemopen(out, sizeof out, "w");
    pjl_report_cups(&s, f);
    fclose(f);
    CHECK(strstr(out, "STATE: + toner-low-warning\n") != NULL, "adds toner-low-warning:\n%s", out);
    CHECK(strstr(out, " media-empty-error") && !strstr(out, "- toner-low-warning"),
          "clears the other reasons only");
    CHECK(strstr(out, "marker-message='Мало тонера'") != NULL, "localized marker message");
    s = reply(10001, "Готов", 1);
    f = fmemopen(out, sizeof out, "w");
    pjl_report_cups(&s, f);
    fclose(f);
    CHECK(!strstr(out, "STATE: +") && strstr(out, " toner-low-warning"), "ready clears all");

    /* Latin-1 display text stays Latin-1 */
    char latin[] = "Fach \xfc" "berpr\xfc" "fen";
    char utf[64];
    pjl_display_to_utf8((unsigned char *)latin, strlen(latin), utf, sizeof utf);
    CHECK(!strcmp(utf, "Fach überprüfen"), "latin-1 decoding: %s", utf);

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("all status tests passed");
    return 0;
}
