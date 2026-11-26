# What is in Brother's official Linux drivers (`official-drivers/`)

Analysed 2026-11-26 on Fedora (glibc 2.44, x86_64). All packages are
proprietary binaries from Brother; none ships source code.

## Overview

| Package | Version | Arch | Purpose | Works here? |
|---|---|---|---|---|
| `brscan4` | 0.4.11-2 | x86_64, i386 | **SANE scanner backend** `libsane-brother4.so` | yes (basic flatbed scans work) |
| `brscan-skey` | 0.3.6-0 | x86_64, i386 | daemon for the scanner's *Scan* key | not tested |
| `brother-udev-rule-type1` | 1.0.2-0 | noarch | udev rule for scanner permissions | yes, uses deprecated syntax |
| `mfcl2700dnlpr` | 3.2.0-2 | **i386 only** | printer filter (LPD) | **no**: 32-bit binaries, no 32-bit glibc installed |
| `mfcl2700dncupswrapper` | 3.2.0-2 | i386 | CUPS wrapper + PPD for the above | depends on the above |
| `brgenml1lpr` / `brgenml1cupswrapper` | 3.1.0-1 | **i386 only** | "Brother Generic Laser" printer driver | same 32-bit problem |
| `brmfcfaxdrv` | 2.0.2-3 | x86_64 (+ i686, armv7l binaries inside) | PC-FAX send driver | not tested |
| `linux-brprinter-installer` | 2.2.6-1 | bash script | downloads and installs the packages above | — |

Also installed on this machine (not in the folder): `brotherlegacyusb 1.1.1`
(`/opt/brother/legacyusb/ippusbdisable.sh`). It writes udev rules that stop
`ipp-usb` from claiming Brother devices. That doesn't matter for the
MFC-L2700DN, which has no IPP-over-USB interface.

## brscan4: the scanner backend

* `/usr/lib64/sane/libsane-brother4.so.1.0.7`, a closed-source SANE backend
  registered as `brother4` in `/etc/sane.d/dll.conf`. Its symbol table is
  stripped but every internal function is exported (`MakeupScanStartCmd`,
  `PageScan`, `GetStatusCode`, `decode_line`, …), which made the protocol
  easy to recover.
* **Model table**: `/opt/brother/scanner/brscan4/models4/ext_14.ini` has
  `0x03bc,213,1,"MFC-L2700DN",133,4`. Siblings with the same signature include
  MFC-L2680W (0x03bb), MFC-L2700DW (0x0331), MFC-L2700D (0x0373) and
  FAX-L2700DN (0x0335).
* **libusb is loaded at run time** with `dlopen`: libusb-1.0 or libusb-0.1,
  overridable with `brscan4_forcelibusbver=100|014`. **libjpeg** is loaded
  the same way (`libjpeg.so.62` / `.8`), and `jpeg_decompress_struct` sizes
  are checked at run time. If either library is missing or has an unexpected
  ABI, scanning fails in non-obvious ways.
* Coordinates with `brscan-skey` through System V semaphores. To find the
  semaphore key it runs `popen("brscan-skey -h query-semid")`, i.e. a
  shell command, on every open.
* Colour scans are always transferred as **JPEG** (`C=JPEG J=MID`), even
  though the scanner can send lossless data. Each page is written to
  `/tmp/brscan_jpeg_PAGE%d_XXXXXX` before decoding.
* The geometry code shifts the window by ~2.1 mm and rounds widths down to
  multiples of 16/32 px. A 100 × 100 mm scan at 100 dpi comes out at
  384 × 385 px instead of 394 × 394.
* It offers 100 … **9600 dpi**. Everything above 600 × 1200 (gray) or
  600 × 2400 (colour) is software interpolation.
* Brightness and contrast are only active in B&W modes; the scanner ignores
  them for gray and colour.
* The network part (`brsaneconfig4`, `brsanenetdevice4.cfg`) speaks the same
  protocol over TCP after a `+OK 200` greeting.

Full protocol: [PROTOCOL.md](PROTOCOL.md).

## brscan-skey: the Scan key daemon

`brscan-skey` (shell wrapper) starts `brscan-skey-exe`, which watches the
machine's *Scan* key. Over USB it uses the same libusb `dlopen` scheme; over
the network it uses SNMP registration plus a UDP listener on port **54925**.
On a key press it runs `script/scanto{file,image,ocr,email}.sh`, which call
`skey-scanimage`.

Points to know:
* It contacts the printer's web interface with
  `curl -X POST https://<printer>/phoenix/mib --insecure --digest --user Public:0000`:
  TLS verification is disabled and factory-default credentials are used.
* It writes debug output to `/tmp/brscanskey_curl_out` / `_err`.

`brmfc` doesn't implement the Scan key. It isn't needed to scan from the
computer.

## Printer driver (mfcl2700dnlpr + cupswrapper)

Pipeline: CUPS → `brother_lpdwrapper_MFCL2700DN` (Perl) →
`filter_MFCL2700DN` (Perl) → Ghostscript renders the page → **`rawtobr3`**
converts the raster to the printer's language → printer.
`rawtobr3` and `brprintconflsr3` are **32-bit i386 ELF executables**. This
machine has no 32-bit runtime (`glibc.i686` isn't installed and
`/lib/ld-linux.so.2` is missing), so the official print filter **can't run**
here.

`brgenml1*` is Brother's generic laser driver with the same architecture and
the same 32-bit-only binaries.

brmfc replaces this with a native 64-bit CUPS filter; see [PRINTER-PROTOCOL.md](PRINTER-PROTOCOL.md).

## brother-udev-rule-type1

`NN-brother-mfp-type1.rules` sets `ENV{libsane_matched}="yes"` for any Brother
USB interface of class/subclass/protocol `ff/ff/ff`, so systemd gives the
logged-in user access. It still uses the long-deprecated `SYSFS{}` match key,
which current udev ignores with a warning. The working match is the
`ATTRS{}` line next to it. The rule installed by `brscan4`
(`65-brother-brscan4-libsane-type1.rules`) is the same file.

## linux-brprinter-installer

A 1600-line bash script that downloads the packages from Brother's servers
(installing `wget` with `yum`/`dnf` if necessary), installs them with
`rpm`/`dpkg`, writes the udev rule above, and registers a network scanner
with `brsaneconfig4 -a`.

## Observed behaviour of brscan4 on this machine

* `scanimage -L` finds `brother4:bus11;dev1` and basic flatbed scans work
  (gray and colour, 100–600 dpi).
* The issues found are the design limitations listed above: lossy colour,
  shifted and shortened geometry, interpolated "resolutions", an x86-only
  closed binary, `popen` of a helper on every open, and a 32-bit-only printer
  driver.
* The open-source replacement is `brmfc`: the scanner in `scanner/`, the printer in `printer/`, packaged as one RPM.
