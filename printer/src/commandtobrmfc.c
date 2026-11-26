/*
 * commandtobrmfc - CUPS command filter for the Brother MFC-L2700DN.
 *
 *   commandtobrmfc job-id user title copies options [file]
 *
 * Handles "ReportLevels" (what "Refresh supply levels" in the printer
 * settings sends): asks the printer for its status over the CUPS back
 * channel and reports toner/paper/cover conditions to CUPS. Nothing is
 * printed.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <cups/cups.h>
#include <cups/sidechannel.h>

#include "pjlstatus.h"

static int report_levels(void)
{
    fputs("\033%-12345X@PJL\r\n" PJL_STATUS_QUERIES "\033%-12345X", stdout);
    fflush(stdout);

    pjl_status st;
    pjl_parser p;
    pjl_status_init(&st);
    pjl_parser_init(&p);
    for (int i = 0; i < 10 && !(st.have_status && st.pagecount >= 0); i++) {
        char buf[4096];
        ssize_t n = cupsBackChannelRead(buf, sizeof buf, 1.0);
        if (n > 0)
            pjl_parser_feed(&p, buf, (size_t)n, &st);
        else if (n < 0 && i > 2)
            break;
    }
    if (!st.have_status) {
        fputs("WARNING: The printer did not answer the status query.\n", stderr);
        return 0;
    }
    pjl_report_cups(&st, stderr);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 6 || argc > 7) {
        fprintf(stderr, "Usage: %s job-id user title copies options [file]\n", argv[0]);
        return 1;
    }
    FILE *in = stdin;
    if (argc == 7 && !(in = fopen(argv[6], "r"))) {
        perror("ERROR: Unable to open command file");
        return 1;
    }
    char line[1024];
    int status = 0;
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        char *cmd = line;
        while (*cmd == ' ' || *cmd == '\t')
            cmd++;
        if (!*cmd || *cmd == '#')
            continue;
        if (!strncasecmp(cmd, "ReportLevels", 12))
            status |= report_levels();
        else
            fprintf(stderr, "DEBUG: brmfc: ignoring unsupported command \"%s\"\n", cmd);
    }
    if (in != stdin)
        fclose(in);
    return status;
}
