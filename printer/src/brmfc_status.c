/*
 * brmfc-status - ask the Brother MFC-L2700DN for its status over USB.
 *
 *   brmfc-status            human-readable status, condition and page count
 *   brmfc-status --cups     the CUPS STATE/ATTR lines the driver would report
 *
 * Exit code: 0 printer ok, 1 printer needs attention, 2 could not ask.
 * Works for the logged-in user (uaccess); while CUPS is printing, the printer
 * interface is busy and the tool says so.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <libusb.h>

#include "pjlstatus.h"

#define VID 0x04f9
#define PID 0x03bc
#define IFACE 0
#define EP_OUT 0x01
#define EP_IN 0x82

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    int cups = argc > 1 && !strcmp(argv[1], "--cups");
    if (argc > 1 && !cups) {
        fprintf(stderr, "usage: %s [--cups]\n", argv[0]);
        return 2;
    }
    libusb_context *ctx;
    if (libusb_init(&ctx)) {
        fputs("brmfc-status: libusb init failed\n", stderr);
        return 2;
    }
    libusb_device_handle *h = libusb_open_device_with_vid_pid(ctx, VID, PID);
    if (!h) {
        fputs("brmfc-status: Brother MFC-L2700DN not found on USB (or no permission)\n", stderr);
        libusb_exit(ctx);
        return 2;
    }
    int reattach = libusb_kernel_driver_active(h, IFACE) == 1;
    if (reattach && libusb_detach_kernel_driver(h, IFACE)) {
        fputs("brmfc-status: cannot detach the usblp driver\n", stderr);
        libusb_close(h);
        libusb_exit(ctx);
        return 2;
    }
    int rc = libusb_claim_interface(h, IFACE);
    if (rc) {
        fprintf(stderr, "brmfc-status: printer interface busy (%s) - probably printing; "
                        "try again when the job is done\n", libusb_error_name(rc));
        if (reattach)
            libusb_attach_kernel_driver(h, IFACE);
        libusb_close(h);
        libusb_exit(ctx);
        return 2;
    }

    unsigned char port = 0;
    libusb_control_transfer(h, 0xa1, 1, 0, 0, &port, 1, 2000); /* GET_PORT_STATUS */

    unsigned char junk[4096];
    int n;
    while (libusb_bulk_transfer(h, EP_IN, junk, sizeof junk, &n, 100) == 0 && n > 0)
        ; /* discard stale replies */

    static const char query[] = "\033%-12345X@PJL\r\n" PJL_STATUS_QUERIES "\033%-12345X";
    libusb_bulk_transfer(h, EP_OUT, (unsigned char *)query, (int)sizeof query - 1, &n, 5000);

    pjl_status st;
    pjl_parser p;
    pjl_status_init(&st);
    pjl_parser_init(&p);
    double end = now() + 5;
    while (now() < end && !(st.have_status && st.pagecount >= 0)) {
        unsigned char buf[4096];
        n = 0;
        libusb_bulk_transfer(h, EP_IN, buf, sizeof buf, &n, 500);
        if (n > 0)
            pjl_parser_feed(&p, (const char *)buf, (size_t)n, &st);
    }

    libusb_release_interface(h, IFACE);
    if (reattach)
        libusb_attach_kernel_driver(h, IFACE);
    libusb_close(h);
    libusb_exit(ctx);

    if (!st.have_status) {
        fputs("brmfc-status: the printer did not answer\n", stderr);
        return 2;
    }
    pjl_condition c = pjl_classify(&st);
    /* The USB port status shows "paper empty" before the PJL status does
     * (e.g. while the printer is still waking up for a waiting job). */
    if (c == PJL_OK && (port & 0x20)) {
        c = PJL_NO_PAPER;
        st.code = 41000;
    }
    if (cups) {
        pjl_report_cups(&st, stdout);
    } else {
        printf("Printer:    Brother MFC-L2700DN\n");
        printf("Display:    %s\n", st.display[0] ? st.display : "-");
        printf("Status:     %s (PJL code %d%s)\n", pjl_condition_name(c), st.code,
               st.online == 0 ? ", offline" : "");
        printf("Paper:      %s\n", port & 0x20 ? "out of paper" : "ok");
        if (st.pagecount >= 0)
            printf("Pages:      %ld printed in total\n", st.pagecount);
        printf("Toner:      %s\n", c == PJL_TONER_EMPTY ? "replace now"
                                   : c == PJL_TONER_LOW ? "low - order a new cartridge"
                                   : "no warning (the printer reports no exact level)");
    }
    return c == PJL_OK ? 0 : 1;
}
