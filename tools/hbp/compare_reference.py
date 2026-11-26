#!/usr/bin/env python3
"""
compare_reference.py - compare brmfc's HBP encoder with Brother's rawtobr3.

Renders PostScript test pages with Ghostscript, encodes them with Brother's
32-bit rawtobr3 (run through a private i686 glibc, see docs/PRINTER-PROTOCOL.md)
and with printer/build/hbp_rawtest, then checks that
  * both streams decode to identical page bitmaps, and
  * the PJL/PCL job headers are byte-identical (job name aside).

usage: compare_reference.py I686_ROOT RAWTOBR3 HBP_RAWTEST WORKDIR PS_FILE...
"""
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hbp_decode  # noqa: E402

PAPERS = {  # rc name: (width px @600, height px @600, width pt, height pt)
    "A4": (4961, 7016, 595.3, 841.9), "Letter": (5100, 6600, 612, 792),
    "Legal": (5100, 8400, 612, 1008), "A5": (3505, 4960, 419.5, 595.3),
    "Exective": (4350, 6300, 522, 756), "Com-10": (2475, 5700, 297, 684),
    "DL": (2599, 5197, 311.8, 623.6), "A6": (2480, 3496, 297.6, 419.5),
}


def main():
    root, rawtobr3, mine_bin, work, *ps_files = sys.argv[1:]
    cases = []
    for ps in ps_files:
        for paper, res in [("A4", 600), ("A4", 300), ("A4", 1200), ("Letter", 600),
                           ("Legal", 600), ("A5", 600), ("Exective", 300), ("Com-10", 600),
                           ("DL", 600), ("A6", 1200)]:
            cases.append((ps, paper, res, []))
    cases += [(ps_files[0], "A4", 600, ["duplex"]), (ps_files[0], "A4", 600, ["tumble"]),
              (ps_files[0], "A4", 600, ["manual"]), (ps_files[0], "A4", 600, ["toner"]),
              (ps_files[0], "Letter", 300, ["manual", "tumble", "toner"])]
    failures = 0
    tot_ref = tot_mine = 0
    for ps, paper, res, flags in cases:
        w6, h6, wpt, hpt = PAPERS[paper]
        gw, gh = {300: (w6 // 2, h6 // 2), 600: (w6, h6), 1200: (w6 * 2, h6 * 2)}[res]
        bits = subprocess.run(["gs", "-q", "-dNOPAUSE", "-dSAFER", "-sDEVICE=bit", "-r%d" % res,
                               "-g%dx%d" % (gw, gh), "-sOutputFile=-", ps, "-c", "quit"],
                              capture_output=True, check=True).stdout
        rc = os.path.join(work, "rc")
        with open(rc, "w") as f:
            f.write("[MFCL2700DN]\nResolution=%s\nPaperSource=%s\nDuplex=%s\nDuplexType=%s\n"
                    "PaperType=%s\nMedia=PlainPaper\nCopies=1\nSleep=PrinterDefault\n"
                    "TonerSaveMode=%s\n" % (
                        "HQ1200B" if res == 1200 else res,  # Brother's "HQ1200"
                        "Manual" if "manual" in flags else "Tray1",
                        "ON" if ("duplex" in flags or "tumble" in flags) else "OFF",
                        "Short" if "tumble" in flags else "Long", paper,
                        "ON" if "toner" in flags else "OFF"))
        ref = subprocess.run([os.path.join(root, "usr/lib/ld-linux.so.2"), "--library-path",
                              os.path.join(root, "usr/lib"), rawtobr3, "-rc", rc, "-flags",
                              "0000000000000000", "-offset", "0", "-ps", "%dx%d" % (w6, h6)],
                             input=bits, capture_output=True, check=True).stdout
        mine = subprocess.run([mine_bin, str(gw), str(gh), str(res), str(wpt), str(hpt)] + flags,
                              input=bits, capture_output=True, check=True).stdout
        # Brother's stream is decoded with the reference carried over (its 1200 dpi
        # output is only correct that way); ours must give the same page under both
        # decoding rules the printer uses (see PRINTER-PROTOCOL.md).
        pr = hbp_decode.decode(ref, gw, False)
        ref_self = pr == hbp_decode.decode(ref, gw, True)
        pm = hbp_decode.decode(mine, gw, True)
        if pm != hbp_decode.decode(mine, gw, False):
            print("   brmfc stream is NOT self-contained per block")
            pm = []
        name_re = re.compile(rb'NAME="[^"]*"')
        hr = name_re.sub(b"NAME", ref[:ref.find(b"\x1b*b1030m")])
        hm = name_re.sub(b"NAME", mine[:mine.find(b"\x1b*b1030m")])
        tr = name_re.sub(b"NAME", ref[ref.rfind(b"1030M"):])
        tm = name_re.sub(b"NAME", mine[mine.rfind(b"1030M"):])
        ok_pages = len(pr) > 0 and pr == pm
        ok_hdr = hr == hm and tr == tm
        tot_ref += len(ref)
        tot_mine += len(mine)
        print("%-14s %-8s %4d dpi %-22s pages %d/%d bitmaps %s  header %s  size ref %7d mine %7d%s" % (
            os.path.basename(ps), paper, res, ",".join(flags) or "-", len(pr), len(pm),
            "IDENTICAL" if ok_pages else "DIFFER", "same" if ok_hdr else "DIFFERS",
            len(ref), len(mine), "" if ref_self else "  (Brother's blocks not self-contained)"))
        if not ok_hdr:
            print("   ref :", hr[-80:], tr[:40])
            print("   mine:", hm[-80:], tm[:40])
        failures += (not ok_pages) + (not ok_hdr)
    print("total stream size: Brother %d bytes, brmfc %d bytes (%.1f%%)" % (
        tot_ref, tot_mine, 100.0 * tot_mine / max(tot_ref, 1)))
    print("ALL CASES MATCH" if not failures else "%d mismatch(es)" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
