#!/usr/bin/env python3
"""
brproto.py - independent prototype of the Brother MFC-L2700DN USB scan protocol.

Talks to the scanner directly through libusb-1.0 (ctypes, no pyusb needed) and
uses none of Brother's code. Used to verify the reverse-engineered protocol
before it is implemented in C.

usage:
  brproto.py query                      # ESC Q, ESC D ADF
  brproto.py inquiry RES MODE           # ESC I
  brproto.py scan OUT.png [options]     # full scan
      --res 300 | --res 600,1200        # x,y resolution
      --mode GRAY64|TEXT|ERRDIF|CGRAY|C256
      --comp RLENGTH|NONE|JPEG
      --area x0,y0,x1,y1                # pixels at scan resolution
      --source fb|adf|adf-duplex
      --b 50 --n 50                     # brightness / contrast
      --raw FILE                        # also save raw stream
"""
import ctypes as C
import io
import struct
import sys
import time

VID, PID = 0x04F9, 0x03BC
IFACE, EP_OUT, EP_IN = 1, 0x04, 0x85
LIBUSB_ERROR_TIMEOUT = -7

usb = C.CDLL("libusb-1.0.so.0")
usb.libusb_open_device_with_vid_pid.restype = C.c_void_p
usb.libusb_open_device_with_vid_pid.argtypes = [C.c_void_p, C.c_uint16, C.c_uint16]
usb.libusb_init.argtypes = [C.POINTER(C.c_void_p)]
usb.libusb_claim_interface.argtypes = [C.c_void_p, C.c_int]
usb.libusb_release_interface.argtypes = [C.c_void_p, C.c_int]
usb.libusb_clear_halt.argtypes = [C.c_void_p, C.c_ubyte]
usb.libusb_close.argtypes = [C.c_void_p]
usb.libusb_exit.argtypes = [C.c_void_p]
usb.libusb_control_transfer.argtypes = [C.c_void_p, C.c_uint8, C.c_uint8, C.c_uint16, C.c_uint16,
                                        C.c_char_p, C.c_uint16, C.c_uint]
usb.libusb_bulk_transfer.argtypes = [C.c_void_p, C.c_ubyte, C.c_char_p, C.c_int,
                                     C.POINTER(C.c_int), C.c_uint]
usb.libusb_error_name.restype = C.c_char_p
usb.libusb_error_name.argtypes = [C.c_int]


def err(rc):
    return usb.libusb_error_name(rc).decode()


class Scanner:
    def __init__(self, verbose=True):
        self.verbose = verbose
        self.ctx = C.c_void_p()
        if usb.libusb_init(C.byref(self.ctx)):
            raise OSError("libusb_init failed")
        self.h = usb.libusb_open_device_with_vid_pid(self.ctx, VID, PID)
        if not self.h:
            raise OSError("scanner %04x:%04x not found / no permission" % (VID, PID))
        rc = usb.libusb_claim_interface(self.h, IFACE)
        if rc:
            raise OSError("claim_interface: " + err(rc))
        usb.libusb_clear_halt(self.h, EP_OUT)

    def log(self, *a):
        if self.verbose:
            print(*a, file=sys.stderr)

    # -- low level -------------------------------------------------------
    def control(self, request):
        buf = C.create_string_buffer(5)
        rc = usb.libusb_control_transfer(self.h, 0xC0, request, 0x0002, 0, buf, 5, 5000)
        if rc < 0:
            raise OSError("control %d: %s" % (request, err(rc)))
        return buf.raw[:rc]

    def write(self, data):
        n = C.c_int()
        rc = usb.libusb_bulk_transfer(self.h, EP_OUT, data, len(data), C.byref(n), 5000)
        if rc:
            raise OSError("bulk write: " + err(rc))
        self.log(">>", data)

    def read(self, size=16384, timeout=5000):
        buf = C.create_string_buffer(size)
        n = C.c_int()
        rc = usb.libusb_bulk_transfer(self.h, EP_IN, buf, size, C.byref(n), timeout)
        if rc and rc != LIBUSB_ERROR_TIMEOUT:
            raise OSError("bulk read: " + err(rc))
        return buf.raw[:n.value]

    def drain(self):
        junk = 0
        while True:
            d = self.read(16384, 100)
            if not d:
                return junk
            junk += len(d)

    def read_response(self, timeout=5.0):
        end = time.time() + timeout
        while time.time() < end:
            d = self.read(1024, 500)
            if d:
                return d
        raise TimeoutError("no response")

    # -- session ---------------------------------------------------------
    def open_session(self):
        r = self.control(1)
        self.log("open session ->", r.hex(" "))
        j = self.drain()
        if j:
            self.log("drained %d stale bytes" % j)

    def close_session(self):
        r = self.control(2)
        self.log("close session ->", r.hex(" "))

    def close(self):
        usb.libusb_release_interface(self.h, IFACE)
        usb.libusb_close(self.h)
        usb.libusb_exit(self.ctx)

    # -- commands --------------------------------------------------------
    def cmd(self, letter, params=()):
        body = b"\x1b" + letter.encode() + b"\n" + b"".join(p.encode() + b"\n" for p in params) + b"\x80"
        self.write(body)

    def query(self):
        self.cmd("Q")
        return self.read_response()

    def inquiry(self, res, mode):
        self.cmd("I", ["R=%d,%d" % res, "M=" + mode])
        r = self.read_response()
        # 0x00, u16 length, ascii "x,y,?,wmm,wpx,hmm,hpx," , 0x00
        n = struct.unpack_from("<H", r, 1)[0]
        vals = [int(v) for v in r[3:3 + n].rstrip(b"\x00").decode().strip(",").split(",")]
        return vals

    def adf_status(self):
        self.cmd("D", ["ADF"])
        return self.read_response()[0]

    def start(self, res, mode, comp, area, b=50, n=50, source="fb"):
        p = ["R=%d,%d" % res, "M=" + mode, "C=" + comp]
        if comp == "JPEG":
            p.append("J=MID")
        p += ["B=%d" % b, "N=%d" % n, "A=%d,%d,%d,%d" % area]
        if source.startswith("adf"):
            p.append("D=DUP" if source == "adf-duplex" else "D=SIN")
        p += ["S=NORMAL_SCAN", "P=0", "G=0", "L=0"]
        self.cmd("X", p)


# ---------------------------------------------------------------------------
STATUS = {0x80: "job end (no more pages)", 0x81: "next page", 0x83: "cancel ack",
          0xE3: "cancel ack", 0x84: "duplex front", 0x85: "duplex back",
          0xC2: "no document", 0xC3: "paper jam", 0xEA: "paper jam", 0xC4: "cover open"}


def unpackbits(src):
    out = bytearray()
    i = 0
    while i < len(src):
        n = src[i]
        i += 1
        if n < 128:
            out += src[i:i + n + 1]
            i += n + 1
        elif n > 128:
            out += bytes([src[i]]) * (257 - n)
            i += 1
    return bytes(out)


class StreamParser:
    """Incremental parser for the scan data stream."""

    def __init__(self):
        self.buf = bytearray()
        self.events = []

    def feed(self, data):
        self.buf += data
        out = []
        while self.buf:
            t = self.buf[0]
            if t >= 0x80:
                if t == 0x82:  # page end, 10-byte block
                    if len(self.buf) < 10:
                        break
                    out.append(("page_end", bytes(self.buf[:10])))
                    del self.buf[:10]
                else:  # single status byte
                    out.append(("status", t))
                    del self.buf[:1]
                continue
            if len(self.buf) < 12:
                break
            ln = struct.unpack_from("<H", self.buf, 10)[0]
            if len(self.buf) < 12 + ln:
                break
            out.append(("block", t, bytes(self.buf[1:10]), bytes(self.buf[12:12 + ln])))
            del self.buf[:12 + ln]
        return out


def do_scan(args):
    from PIL import Image

    out = args[0]
    opt = {"--res": "300", "--mode": "GRAY64", "--comp": None, "--area": None,
           "--source": "fb", "--b": "50", "--n": "50", "--raw": None}
    i = 1
    while i < len(args):
        opt[args[i]] = args[i + 1]
        i += 2
    res = tuple(int(v) for v in (opt["--res"] + "," + opt["--res"]).split(",")[:2])
    mode = opt["--mode"]
    comp = opt["--comp"] or ("JPEG" if mode == "CGRAY" else "RLENGTH")

    s = Scanner()
    s.open_session()
    try:
        inq = s.inquiry(res, mode)
        print("inquiry:", inq, file=sys.stderr)
        res = (inq[0], inq[1])
        if opt["--area"]:
            area = tuple(int(v) for v in opt["--area"].split(","))
        else:
            area = (0, 0, inq[4] // 16 * 16, inq[6])
        adf = s.adf_status()
        print("ADF status: 0x%02x %s" % (adf, STATUS.get(adf, "document present?")), file=sys.stderr)
        s.start(res, mode, comp, area, int(opt["--b"]), int(opt["--n"]), opt["--source"])
        parser = StreamParser()
        raw = bytearray()
        pages = []
        cur = {"lines": [], "jpeg": bytearray(), "types": {}}
        t0 = time.time()
        done = False
        last_data = time.time()
        while not done:
            d = s.read(65536, 1000)
            if not d:
                if time.time() - last_data > 60:
                    raise TimeoutError("scanner stopped sending data")
                continue
            last_data = time.time()
            raw += d
            for ev in parser.feed(d):
                if ev[0] == "block":
                    _, t, hdr, payload = ev
                    cur["types"][t] = cur["types"].get(t, 0) + 1
                    cur.setdefault("hdr", hdr)
                    if t in (0x42, 0x46, 0x4A, 0x4E, 0x52, 0x56):
                        cur["lines"].append((t, unpackbits(payload)))
                    elif t == 0x64:
                        cur["jpeg"] += payload
                    else:
                        cur["lines"].append((t, payload))
                elif ev[0] == "page_end":
                    print("page end %s after %.1fs, block types %s" % (
                        ev[1].hex(" "), time.time() - t0,
                        {hex(k): v for k, v in cur["types"].items()}), file=sys.stderr)
                    pages.append(cur)
                    cur = {"lines": [], "jpeg": bytearray(), "types": {}}
                else:
                    st = ev[1]
                    print("status 0x%02x: %s" % (st, STATUS.get(st, "?")), file=sys.stderr)
                    if st != 0x81:
                        done = True
        if opt["--raw"]:
            open(opt["--raw"], "wb").write(raw)
    finally:
        s.close_session()
        s.close()

    for pn, pg in enumerate(pages):
        name = out if len(pages) == 1 else out.replace(".", "-%d." % (pn + 1), 1)
        if pg["jpeg"]:
            im = Image.open(io.BytesIO(bytes(pg["jpeg"])))
        else:
            lines = pg["lines"]
            types = sorted(set(t for t, _ in lines))
            lens = sorted(set(len(l) for _, l in lines))
            print("page %d: %d lines, types %s, decoded lengths %s" % (
                pn + 1, len(lines), [hex(t) for t in types], lens[:8]), file=sys.stderr)
            w = max(lens)
            data = b"".join(l.ljust(w, b"\xff") for _, l in lines)
            if mode in ("TEXT", "ERRDIF"):
                im = Image.frombytes("1", (w * 8, len(lines)), data)
                im = Image.eval(im.convert("L"), lambda v: 255 - v)
            elif mode == "CGRAY" or mode == "C256":
                im = interpret_color(lines, w)
            else:
                im = Image.frombytes("L", (w, len(lines)), data)
        im.save(name)
        print("saved %s %s %s" % (name, im.size, im.mode), file=sys.stderr)


def interpret_color(lines, w):
    """Raw colour arrives as one block per plane and line: 0x44 Cr, 0x48 Y, 0x4C Cb
    (0x46/0x4A/0x4E when PackBits-compressed). Convert with the JFIF formulas."""
    from PIL import Image
    planes = {0x44: [], 0x48: [], 0x4C: []}
    for t, data in lines:
        planes.setdefault(t & ~0x02, []).append(data.ljust(w, b"\x80")[:w])
    n = min(len(planes[0x44]), len(planes[0x48]), len(planes[0x4C]))
    y = Image.frombytes("L", (w, n), b"".join(planes[0x48][:n]))
    cb = Image.frombytes("L", (w, n), b"".join(planes[0x4C][:n]))
    cr = Image.frombytes("L", (w, n), b"".join(planes[0x44][:n]))
    return Image.merge("YCbCr", (y, cb, cr)).convert("RGB")


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    cmd = sys.argv[1]
    if cmd == "query":
        s = Scanner()
        s.open_session()
        try:
            q = s.query()
            print("Q (%d bytes): %s" % (len(q), q.hex(" ")))
            # After ESC Q the scanner ignores further commands until the
            # session is restarted; ESC D is only answered after ESC I.
            s.close_session()
            s.open_session()
            s.inquiry((300, 300), "GRAY64")
            st = s.adf_status()
            print("ADF status: 0x%02x %s" % (st, STATUS.get(st, "document present?")))
        finally:
            s.close_session()
            s.close()
    elif cmd == "inquiry":
        s = Scanner()
        s.open_session()
        try:
            print(s.inquiry((int(sys.argv[2]), int(sys.argv[2])), sys.argv[3]))
        finally:
            s.close_session()
            s.close()
    elif cmd == "scan":
        do_scan(sys.argv[2:])
    return 0


if __name__ == "__main__":
    sys.exit(main())
