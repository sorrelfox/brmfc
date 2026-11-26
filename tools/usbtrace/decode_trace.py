#!/usr/bin/env python3
"""Decode a usbtrace.bin capture produced by usbtrace.so.

usage: decode_trace.py TRACE.bin [--full] [--dump-in EP OUTFILE]

  --full            print complete hex dumps (default truncates big transfers)
  --dump-in EP F    concatenate every IN payload from endpoint EP (e.g. 0x85)
                    into file F, so the raw scan stream can be analysed
"""
import struct
import sys

REC = struct.Struct("<d5i8s")
KIND = {0: "CTRL", 1: "BULK", 2: "INTR", 3: "EVT "}


def records(path):
    with open(path, "rb") as f:
        data = f.read()
    off = 0
    while off + REC.size <= len(data):
        t, kind, ep, req_len, actual, ret, setup = REC.unpack_from(data, off)
        off += REC.size
        payload = data[off:off + actual]
        off += actual
        yield t, kind, ep, req_len, actual, ret, setup, payload


def printable(b):
    out = []
    for c in b:
        if c == 0x1B:
            out.append("<ESC>")
        elif c == 0x0A:
            out.append("\\n")
        elif 0x20 <= c < 0x7F:
            out.append(chr(c))
        else:
            out.append("<%02x>" % c)
    return "".join(out)


def hexdump(b, limit):
    shown = b if limit is None else b[:limit]
    lines = []
    for i in range(0, len(shown), 16):
        chunk = shown[i:i + 16]
        lines.append("        %06x  %-48s %s" % (
            i, " ".join("%02x" % c for c in chunk),
            "".join(chr(c) if 0x20 <= c < 0x7F else "." for c in chunk)))
    if limit is not None and len(b) > limit:
        lines.append("        ... (%d more bytes)" % (len(b) - limit))
    return "\n".join(lines)


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 1
    path = args[0]
    full = "--full" in args
    dump_ep = dump_file = None
    if "--dump-in" in args:
        i = args.index("--dump-in")
        dump_ep = int(args[i + 1], 0)
        dump_file = open(args[i + 2], "wb")

    timeouts = 0
    for t, kind, ep, req_len, actual, ret, setup, payload in records(path):
        if kind == 3:
            print("%9.4f EVT  %s" % (t, payload.decode(errors="replace")))
            continue
        if kind == 1 and (ep & 0x80) and actual == 0:
            timeouts += 1
            continue  # empty polling read; summarised below
        if timeouts:
            print("%9.4f      (%d empty bulk-IN reads)" % (t, timeouts))
            timeouts = 0
        if kind == 0:
            rt, rq, wv, wi, wl = struct.unpack("<BBHHH", setup)
            print("%9.4f CTRL bmRT=%02x bReq=%02x wValue=%04x wIndex=%04x wLen=%d -> ret=%d  %s" % (
                t, rt, rq, wv, wi, wl, ret, payload.hex(" ")))
            continue
        direction = "IN " if ep & 0x80 else "OUT"
        print("%9.4f BULK %s ep=%02x req=%d got=%d ret=%d" % (t, direction, ep, req_len, actual, ret))
        if payload:
            if len(payload) <= 128 or full:
                print("        " + printable(payload[:200]))
            print(hexdump(payload, None if full else 64))
        if dump_file and (ep & 0x80) and ep == dump_ep:
            dump_file.write(payload)
    if timeouts:
        print("          (%d empty bulk-IN reads)" % timeouts)
    if dump_file:
        dump_file.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
