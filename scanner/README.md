# brmfc — open-source scanner driver for the Brother MFC-L2700DN

A SANE backend (`libsane-brmfc.so.1`) plus a stand-alone CLI (`brmfc-scan`) for
the scanner of the Brother MFC-L2700DN (USB `04f9:03bc`). It replaces
Brother's closed `brscan4` backend and is written from the reverse-engineered
protocol in [../docs/PROTOCOL.md](../docs/PROTOCOL.md).

* Plain C11. The only dependency is **libusb-1.0**. No JPEG library and no
  `sane-backends-devel` are needed (the SANE API header is bundled).
* Works with every SANE frontend: `scanimage`, Simple Scan, Skanlite,
  XSane, gscan2pdf, NAPS2, …
* Modes: **Lineart** (B&W), **Halftone** (error diffusion), **Gray** (8-bit),
  **Color** (24-bit, **lossless**; Brother's driver always uses JPEG).
* Resolutions: 100, 150, 200, 300, 400, 600 dpi optical; 1200 and 2400 dpi
  use the scanner's real 1200 (gray) / 2400 (colour) lines-per-inch and only
  interpolate the 600 dpi width.
* Flatbed (A4/Letter glass, 210 × 291 mm) and automatic document feeder
  (up to 349.7 mm long).
* Proper status reporting: feeder empty, paper jam, cover open, busy.
* Clean cancel (Ctrl-C in `scanimage` stops the scanner within seconds).

## Install

Normally installed together with the printer driver as one RPM; see
[../README.md](../README.md). The steps below build and install the scanner part alone.

## Build

```sh
sudo dnf install gcc make libusb1-devel        # Fedora
# sudo apt install gcc make libusb-1.0-0-dev   # Debian/Ubuntu
make            # -> build/libsane-brmfc.so.1, build/brmfc-scan, build/stream_test
make check      # offline decoder tests, no scanner needed
```

## Try it without installing

```sh
build/brmfc-scan -L
build/brmfc-scan --info                                   # raw protocol dump
build/brmfc-scan --mode Color --resolution 300 -o page.pnm
build/brmfc-scan --mode Gray --resolution 600 -l 20 -t 30 -x 80 -y 50 -o crop.pnm
build/brmfc-scan --source ADF --mode Gray --resolution 300 --batch 'page-%03d.pnm'

# the same through the real SANE stack (scanimage) from the build directory:
make scanimage-local
SANE_CONFIG_DIR=$PWD/build/sane.d LD_LIBRARY_PATH=$PWD/build \
    scanimage -d brmfc:libusb:001:017 --mode Color --resolution 300 --format=png -o page.png
```

`-l -t -x -y` are millimetres (left, top, width, height), as in `scanimage`.

## Install from source

```sh
sudo make install
```

This installs:

| File | Purpose |
|---|---|
| `<sane libdir>/libsane-brmfc.so.1` (e.g. `/usr/lib64/sane/`) | the backend |
| `/etc/sane.d/dll.d/brmfc` | enables it in SANE's dll loader |
| `/etc/sane.d/brmfc.conf` | optional extra USB IDs |
| `/etc/udev/rules.d/60-brmfc.rules` | lets the logged-in user open the scanner |
| `/usr/local/bin/brmfc-scan` | CLI tool |

Then every SANE application lists **"Brother MFC-L2700DN"** with the device
name `brmfc:libusb:BBB:DDD`.

Brother's backend can stay installed alongside; the scanner then appears
twice (`brother4:` and `brmfc:`). To use only brmfc, remove `brscan4`
(`sudo dnf remove brscan4`). The udev rule above replaces the one that
package provided.

`sudo make uninstall` removes everything again.

## Debugging

```sh
SANE_DEBUG_BRMFC=2 scanimage ...     # protocol steps
SANE_DEBUG_BRMFC=3 scanimage ...     # + every command sent
SANE_DEBUG_BRMFC=4 scanimage ...     # + every USB read
```

## Other models

Brother laser MFPs of the same generation probably use the same protocol
(MFC-L2700DW, MFC-L2700D, MFC-L2680W, DCP-L25xx, …). Add their IDs to
`/etc/sane.d/brmfc.conf`:

```
usb 0x04f9 0x0331 MFC-L2700DW
```

They will appear as "(untested)". Use `SANE_DEBUG_BRMFC=3` if something
fails.

## Layout

```
src/brmfc.h            public API of the protocol core
src/brmfc_core.c       USB session, ESC commands, stream parser, decoders
src/brmfc_internal.h   device state (shared with tests)
src/sane_brmfc.c       SANE backend glue (options, sane_* entry points)
src/brmfc_scan.c       brmfc-scan CLI (calls the SANE entry points directly)
tests/stream_test.c    offline decoder tests and recorded-stream decoder
include/sane/sane.h    SANE 1.0 API header (from the published standard)
conf/                  brmfc.conf, dll.d entry, udev rule
```

## Status / known limitations

* Tested on the MFC-L2700DN over USB:
  * flatbed in all four modes;
  * 100–600 dpi, plus 1200 and 2400 dpi;
  * full-page and cropped scans;
  * cancelling mid-scan;
  * the empty-feeder error;
  * through `scanimage`.
* The decoder reproduces Brother's output **bit for bit** on recorded gray,
  B&W and halftone scans.
* Document feeder tested with a stack of three sheets: correct order, one job,
  and each page as long as the paper. The scanner stops at the paper's end,
  and the page length is reported as unknown (SANE `lines = -1`) so no white
  is added. Turn this off with the advanced option *Detect page length*
  (`brmfc-scan --fixed-length`) if an application can't handle it.
* At 2400 dpi colour, a few lines can show thin magenta fringes (0.27 % of
  pixels in a test crop; 0.06 % at 1200 dpi; none seen at 300 dpi). They are
  in the scanner's raw data: the colour planes arrive complete and in order.
  The likely cause is RGB exposure offsets at 1/2400 inch per line. The
  device's own JPEG mode hides them through chroma subsampling.
* No network scanning (USB only) and no *Scan*-key support.
