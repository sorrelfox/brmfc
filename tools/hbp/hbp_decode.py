#!/usr/bin/env python3
"""
hbp_decode.py - decode a Brother HBP print stream (PJL + PCL "ESC *b1030m"
raster, as produced by Brother's rawtobr3 or by brmfc's rastertobrmfc) back
into 1-bit page bitmaps. Used to verify the encoder.

usage: hbp_decode.py STREAM.hbp WIDTH_PX [--pbm PREFIX] [--compare RAW.bit]
       RAW.bit = concatenated pages of 1-bit rows (gs -sDEVICE=bit), MSB first.
"""
import re
import sys


def read_overflow(d, pos, base):
    while True:
        b = d[pos]
        pos += 1
        base += b
        if b != 255:
            return base, pos


MAX_OFFSET_SEEN = [0]  # longest skip met while decoding (the printer rejects >= 1024)


def decode_line(d, pos, ref):
    n = d[pos]
    pos += 1
    if n == 0xFF:                       # blank line
        return bytes(len(ref)), pos
    line = bytearray(ref)               # n edits relative to the previous line
    x = 0
    for _ in range(n):
        op = d[pos]
        pos += 1
        if op & 0x80:                   # repeat: 1 OO CCCCC
            off, cnt = (op >> 5) & 3, op & 0x1F
            if off == 3:
                off, pos = read_overflow(d, pos, off)
            if cnt == 31:
                cnt, pos = read_overflow(d, pos, cnt)
            cnt += 2
            MAX_OFFSET_SEEN[0] = max(MAX_OFFSET_SEEN[0], off)
            x += off
            line[x:x + cnt] = bytes([d[pos]]) * cnt
            pos += 1
        else:                           # substitute: 0 OOOO CCC
            off, cnt = (op >> 3) & 0xF, op & 7
            if off == 15:
                off, pos = read_overflow(d, pos, off)
            if cnt == 7:
                cnt, pos = read_overflow(d, pos, cnt)
            cnt += 1
            MAX_OFFSET_SEEN[0] = max(MAX_OFFSET_SEEN[0], off)
            x += off
            line[x:x + cnt] = d[pos:pos + cnt]
            pos += cnt
        x += cnt
    return bytes(line[:len(ref)]), pos


def decode(d, width, reset_per_block=True):
    """Decode all pages. The printer reads the back of a duplex sheet with the
    reference reset at every block, and simplex pages with the reference
    carried over; a valid stream must decode identically both ways."""
    bpl = (width + 7) // 8
    pages = []
    pos = 0
    while True:
        m = re.compile(rb"\x1b\*b1030m").search(d, pos)
        if not m:
            break
        pos = m.end()
        lines = []
        while True:
            m2 = re.compile(rb"(\d+)([wW]|M)").match(d, pos)
            if not m2:
                raise ValueError("bad block at %d: %r" % (pos, d[pos:pos + 20]))
            if m2.group(2) == b"M":         # "1030M" closes the page's raster group
                pos = m2.end()
                break
            size = int(m2.group(1))
            pos = m2.end()
            end = pos + size
            nlines = (d[pos] << 8) | d[pos + 1]
            pos += 2
            if reset_per_block or not lines:
                ref = bytes(bpl)
            for _ in range(nlines):
                ref, pos = decode_line(d, pos, ref)
                lines.append(ref)
            if pos != end:
                raise ValueError("block size mismatch: at %d, expected %d" % (pos, end))
        pages.append(lines)
    return pages


def band_crossings(d, band=128):
    """Blocks that run from one 128-line band into the next (the printer drops
    such pages). Returns a list of (page, first_row, lines)."""
    bad = []
    pos = 0
    page = 0
    while True:
        m = re.compile(rb"\x1b\*b1030m").search(d, pos)
        if not m:
            return bad
        pos = m.end()
        page += 1
        row = 0
        while True:
            m2 = re.compile(rb"(\d+)([wW]|M)").match(d, pos)
            if m2.group(2) == b"M":
                pos = m2.end()
                break
            size = int(m2.group(1))
            n = (d[m2.end()] << 8) | d[m2.end() + 1]
            if n and row // band != (row + n - 1) // band:
                bad.append((page, row, n))
            row += n
            pos = m2.end() + size


def main():
    a = sys.argv[1:]
    if len(a) < 2:
        print(__doc__)
        return 2
    d = open(a[0], "rb").read()
    width = int(a[1])
    bpl = (width + 7) // 8
    pages = decode(d, width)
    carried = decode(d, width, reset_per_block=False)
    print("%d page(s): %s lines; blocks self-contained (same result both ways): %s" % (
        len(pages), [len(p) for p in pages], pages == carried))
    if "--pbm" in a:
        prefix = a[a.index("--pbm") + 1]
        for i, p in enumerate(pages):
            with open("%s-%d.pbm" % (prefix, i + 1), "wb") as f:
                f.write(b"P4\n%d %d\n" % (width, len(p)))
                f.write(b"".join(p))
    if "--compare" in a:
        raw = open(a[a.index("--compare") + 1], "rb").read()
        rows = [raw[i:i + bpl] for i in range(0, len(raw), bpl)]
        got = [l for p in pages for l in p]
        n = min(len(rows), len(got))
        bad = [i for i in range(n) if rows[i] != got[i]]
        print("compared %d rows (source %d, decoded %d): %d differ%s" % (
            n, len(rows), len(got), len(bad), (" first at %d" % bad[0]) if bad else ""))
        return 1 if bad or len(rows) != len(got) else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
