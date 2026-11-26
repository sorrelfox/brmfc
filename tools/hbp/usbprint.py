#!/usr/bin/env python3
"""
usbprint.py - send a print-ready file (e.g. HBP from rastertobrmfc) straight
to the Brother MFC-L2700DN over USB, without CUPS and without root.

The usblp kernel driver owns the printer interface (0); it is detached for the
duration of the job and re-attached afterwards. Needs read/write access to the
USB device node, which the logged-in user normally has (uaccess).

usage: usbprint.py FILE
"""
import ctypes as C
import sys

VID, PID, IFACE, EP_OUT = 0x04F9, 0x03BC, 0, 0x01

usb = C.CDLL("libusb-1.0.so.0")
usb.libusb_open_device_with_vid_pid.restype = C.c_void_p
usb.libusb_open_device_with_vid_pid.argtypes = [C.c_void_p, C.c_uint16, C.c_uint16]
usb.libusb_init.argtypes = [C.POINTER(C.c_void_p)]
for name in ("libusb_kernel_driver_active", "libusb_detach_kernel_driver",
             "libusb_attach_kernel_driver", "libusb_claim_interface", "libusb_release_interface"):
    getattr(usb, name).argtypes = [C.c_void_p, C.c_int]
usb.libusb_bulk_transfer.argtypes = [C.c_void_p, C.c_ubyte, C.c_char_p, C.c_int,
                                     C.POINTER(C.c_int), C.c_uint]
usb.libusb_close.argtypes = [C.c_void_p]
usb.libusb_exit.argtypes = [C.c_void_p]
usb.libusb_error_name.restype = C.c_char_p
usb.libusb_error_name.argtypes = [C.c_int]


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    data = open(sys.argv[1], "rb").read()
    ctx = C.c_void_p()
    usb.libusb_init(C.byref(ctx))
    h = usb.libusb_open_device_with_vid_pid(ctx, VID, PID)
    if not h:
        print("printer not found or no permission")
        return 1
    reattach = usb.libusb_kernel_driver_active(h, IFACE) == 1
    if reattach:
        rc = usb.libusb_detach_kernel_driver(h, IFACE)
        if rc:
            print("detach usblp: %s" % usb.libusb_error_name(rc).decode())
            return 1
    rc = usb.libusb_claim_interface(h, IFACE)
    if rc:
        print("claim: %s" % usb.libusb_error_name(rc).decode())
    else:
        sent = 0
        while sent < len(data):
            chunk = data[sent:sent + 65536]
            n = C.c_int()
            rc = usb.libusb_bulk_transfer(h, EP_OUT, chunk, len(chunk), C.byref(n), 60000)
            sent += n.value
            if rc:
                print("write failed after %d bytes: %s" % (sent, usb.libusb_error_name(rc).decode()))
                break
        print("sent %d of %d bytes" % (sent, len(data)))
        usb.libusb_release_interface(h, IFACE)
    if reattach:
        usb.libusb_attach_kernel_driver(h, IFACE)
    usb.libusb_close(h)
    usb.libusb_exit(ctx)
    return 0 if not rc else 1


if __name__ == "__main__":
    sys.exit(main())
