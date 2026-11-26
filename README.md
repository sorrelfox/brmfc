# brmfc

**Open-source Linux printer and scanner driver for the Brother MFC-L2700DN.**

Brother no longer supports this machine on Linux. Its drivers are closed
source, and parts of the print driver are 32-bit-only binaries that no longer
run on current 64-bit distributions. brmfc replaces them with free drivers for
both halves of the device:

| | |
|---|---|
| **Printer** | CUPS filter + PPD that speak the printer's native raster language (PJL + PCL, compression mode 1030) |
| **Scanner** | SANE backend usable by every scanning application, plus the `brmfc-scan` command-line tool |
| **Status** | toner, drum, paper, jam and cover warnings in the desktop printer settings, plus the `brmfc-status` tool |
| **Package** | one RPM that installs everything and sets up the printer automatically |

No Brother code is included. Everything was written from scratch from the
observed protocols, documented in [`docs/`](docs/).

## Features

**Printing**
* 300, 600 and 1200 dpi (1200 = Brother's "HQ1200")
* Two-sided printing (long and short edge)
* Tray 1, manual feed slot, media types, toner save
* A4, Letter, Legal, Executive, Folio, A5, A6, B5, B6, envelopes (#10, DL,
  C5, Monarch), 4×6 and postcard
* Output checked against Brother's own encoder: identical page bitmaps and
  print-job headers in 25 test cases (resolutions, paper sizes, duplex, manual
  feed, toner save)
* The PPD carries the printer's IEEE-1284 ID, so CUPS, `system-config-printer`
  and the desktop printer settings choose it automatically

**Printer status**
* Toner low, replace toner, drum near end of life, replace drum, no paper,
  paper jam, cover open: shown in the desktop printer settings and print
  dialogs, together with the printer's own display message
* Refreshed on every print job and with "Refresh supply levels"
* The printer reports no toner percentage, only these conditions

**Scanning**
* Lineart, halftone, 8-bit gray and **lossless** 24-bit colour (Brother's
  driver always uses JPEG)
* 100–600 dpi optical. 1200 dpi (gray/lineart) and 2400 dpi (colour) use the
  scanner's real vertical resolution and interpolate only horizontally.
* Flatbed (210 × 291 mm) and document feeder (up to 349.7 mm, multi-page).
  Feeder pages end where the paper ends.
* Correct scan geometry: 100 × 100 mm gives 100 × 100 mm, where Brother's
  driver comes out about 2 mm short
* Reports "feeder empty", "paper jam", "cover open" and "busy"; Ctrl-C cancels cleanly

## Install

### Fedora (RPM)

```sh
sudo dnf install gcc make rpm-build libusb1-devel cups-devel ghostscript python3
git clone https://github.com/sorrelfox/brmfc.git
cd brmfc
make rpm
sudo dnf install dist/brmfc-*.x86_64.rpm
```

On installation:

* **Printer:** if the printer is connected by USB, a queue
  `Brother_MFC_L2700DN` is created right away. It becomes the default if no
  default printer exists. When plugged in later, the printer is set up
  automatically by `system-config-printer-udev`.
* **Scanner:** every SANE application (Skanpage, Skanlite, Simple Scan,
  XSane, gscan2pdf, `scanimage`) lists *Brother MFC-L2700DN* as
  `brmfc:libusb:…`.
* Brother's `brscan4` and `brotherlegacyusb` packages are replaced, if
  installed.

`sudo dnf remove brmfc` uninstalls everything, including the print queues
that use the driver.

### Other distributions (from source)

You need a C compiler, `make`, the libusb-1.0 and CUPS development headers,
CUPS' `ppdc` tool, and Ghostscript and Python 3 for the tests.

```sh
make && make check
sudo make -C scanner install            # SANE backend, config, udev rule, brmfc-scan
sudo make -C printer install            # CUPS filters, PPD, brmfc-status
sudo packaging/brmfc-setup-printer      # create the print queue (printer connected)
```

## Usage

Print from any application, or with `lp`:

```sh
lp -d Brother_MFC_L2700DN document.pdf
lp -d Brother_MFC_L2700DN -o Duplex=DuplexNoTumble -o Resolution=1200dpi document.pdf
```

Check the printer:

```sh
$ brmfc-status
Printer:    Brother MFC-L2700DN
Display:    Ready
Status:     ok (PJL code 10001)
Paper:      ok
Pages:      1414 printed in total
Toner:      no warning (the printer reports no exact level)
```

Scan with any SANE application, or on the command line:

```sh
brmfc-scan --mode Color --resolution 300 -o page.pnm
brmfc-scan --mode Gray --resolution 600 -l 20 -t 30 -x 80 -y 50 -o crop.pnm   # mm
brmfc-scan --source ADF --mode Gray --resolution 300 --batch 'page-%02d.pnm'
scanimage -d brmfc:libusb:001:005 --mode Color --resolution 300 --format=png -o page.png
```

Tips:

* By default CUPS shrinks a page by about 4% when its content reaches into the
  printer's 4 mm unprintable border. To always print at 100%:
  `lpoptions -p Brother_MFC_L2700DN -o print-scaling=none`.
* At 1200 dpi small text is sharpest, but halftoned grays print darker.
  Prefer 600 dpi for photos.
* If a scanning application mishandles feeder pages of detected length, turn
  off the advanced option *Detect page length* (`--fixed-length` in
  `brmfc-scan`).

## How it works

The protocols were recovered by observing Brother's drivers and confirmed on
the device:

* [`docs/PRINTER-PROTOCOL.md`](docs/PRINTER-PROTOCOL.md): the print data
  format: PJL job header, PCL raster in compression mode 1030, page geometry,
  the 128-line band rule, and status codes.
* [`docs/PROTOCOL.md`](docs/PROTOCOL.md): the USB scanner protocol: session
  control, `ESC I/D/X/R` commands, the image stream, colour planes, status
  bytes and the document feeder.
* [`docs/OFFICIAL-DRIVERS.md`](docs/OFFICIAL-DRIVERS.md): what Brother's
  packages contain and where they fall short.

## Repository layout

```
printer/       CUPS filters (rastertobrmfc, commandtobrmfc), brmfc-status, PPD source, tests
scanner/       SANE backend, brmfc-scan, configuration, udev rule, tests
packaging/     RPM spec and the print-queue setup script
docs/          protocol documentation
tools/hbp/     print-stream decoder, comparison with Brother's encoder, raw USB print tool
tools/usbtrace/  LD_PRELOAD logger for USB traffic of SANE backends that dlopen libusb
tools/proto/   Python prototype of the scanner protocol
```

`make check` runs the offline tests (no printer needed):
* the scanner image decoder;
* printer encode → decode round trips at 300, 600 and 1200 dpi, including the
  printer's band and offset rules;
* the status parser.

`tools/hbp/compare_reference.py` compares the encoder with Brother's
`rawtobr3`. It needs Brother's `mfcl2700dnlpr` package, which isn't
included; see `docs/PRINTER-PROTOCOL.md`.

## Other models

Brother laser MFPs of the same generation probably use the same protocols.
For the scanner, add the USB ID to `/etc/sane.d/brmfc.conf`
(e.g. `usb 0x04f9 0x0331 MFC-L2700DW`); it then appears as "(untested)". The
printer filter has only been tested with the MFC-L2700DN. Reports are welcome.

## Limitations

* USB only: no network printing or scanning
* The scanner's *Scan* key isn't supported
* No toner percentage: the printer doesn't report one
* At 2400 dpi colour, a few lines can show thin colour fringes that come from
  the scanner itself

## License

GPL-2.0-or-later, see [`COPYING`](COPYING).

Brother and MFC are trademarks of Brother Industries, Ltd. This project is not
affiliated with or endorsed by Brother.
