Name:           brmfc
Version:        1.2.1
Release:        1%{?dist}
Summary:        Open-source printer and scanner driver for the Brother MFC-L2700DN
License:        GPL-2.0-or-later
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  make
BuildRequires:  pkgconfig(libusb-1.0)
BuildRequires:  cups-devel
BuildRequires:  systemd-rpm-macros
# for %%check (round-trip tests of the print encoder)
BuildRequires:  ghostscript
BuildRequires:  python3

Requires:       cups
Requires:       cups-filters
Requires:       cups-client
Requires:       sane-backends
Requires:       libusb1
Recommends:     system-config-printer-udev

# Replaces Brother's proprietary scanner driver and its USB helper.
Obsoletes:      brscan4 < 0.4.12
Obsoletes:      brotherlegacyusb < 1.1.2

%description
brmfc is a free replacement for Brother's discontinued Linux drivers for the
Brother MFC-L2700DN multifunction laser printer (USB 04f9:03bc).

Printer: a CUPS raster filter (rastertobrmfc) and PPD that speak the printer's
native host-based raster language (PJL + PCL compression mode 1030).
300/600/1200 dpi, duplex, toner save, tray and media selection. Printer
warnings (toner low, replace toner, drum, no paper, jam, cover open) are
reported to CUPS and the desktop; brmfc-status shows them on the command line.
No 32-bit binaries. The PPD carries the printer's IEEE-1284 device ID, so CUPS and the
desktop printer settings pick it automatically.

Scanner: a SANE backend (brmfc) usable by every scanning application:
lineart, halftone, gray and lossless 24-bit colour, 100-2400 dpi, flatbed and
document feeder. Includes the brmfc-scan command-line tool.

%prep
%autosetup

%build
%make_build -C scanner CFLAGS="%{optflags}" LDFLAGS="%{build_ldflags}"
%make_build -C printer CFLAGS="%{optflags}" LDFLAGS="%{build_ldflags}"

%check
make -C scanner check
make -C printer check

%install
install -D -m 0755 scanner/build/libsane-brmfc.so.1 %{buildroot}%{_libdir}/sane/libsane-brmfc.so.1
install -D -m 0644 scanner/conf/brmfc.conf %{buildroot}%{_sysconfdir}/sane.d/brmfc.conf
install -D -m 0644 scanner/conf/dll.d/brmfc %{buildroot}%{_sysconfdir}/sane.d/dll.d/brmfc
install -D -m 0644 scanner/conf/60-brmfc.rules %{buildroot}%{_udevrulesdir}/60-brmfc.rules
install -D -m 0755 scanner/build/brmfc-scan %{buildroot}%{_bindir}/brmfc-scan
install -D -m 0755 printer/build/rastertobrmfc %{buildroot}%{_prefix}/lib/cups/filter/rastertobrmfc
install -D -m 0755 printer/build/commandtobrmfc %{buildroot}%{_prefix}/lib/cups/filter/commandtobrmfc
install -D -m 0755 printer/build/brmfc-status %{buildroot}%{_bindir}/brmfc-status
install -D -m 0644 printer/build/ppd/brmfcl27.ppd %{buildroot}%{_datadir}/ppd/brmfc/brmfcl27.ppd
install -D -m 0755 packaging/brmfc-setup-printer %{buildroot}%{_sbindir}/brmfc-setup-printer

%post
# scanner: let the logged-in user open the USB device (uaccess)
udevadm control --reload-rules >/dev/null 2>&1 || :
udevadm trigger --subsystem-match=usb --attr-match=idVendor=04f9 --attr-match=idProduct=03bc >/dev/null 2>&1 || :
# printer: create a queue right away if the printer is connected (on upgrade:
# refresh the PPD of existing brmfc queues), then read toner/paper status
%{_sbindir}/brmfc-setup-printer --quiet || :

%preun
if [ $1 -eq 0 ]; then
    %{_sbindir}/brmfc-setup-printer --remove --quiet || :
fi

%postun
if [ $1 -eq 0 ]; then
    udevadm control --reload-rules >/dev/null 2>&1 || :
fi

%files
%license COPYING
%doc README.md docs/PROTOCOL.md docs/PRINTER-PROTOCOL.md docs/OFFICIAL-DRIVERS.md
%{_libdir}/sane/libsane-brmfc.so.1
%config(noreplace) %{_sysconfdir}/sane.d/brmfc.conf
%config(noreplace) %{_sysconfdir}/sane.d/dll.d/brmfc
%{_udevrulesdir}/60-brmfc.rules
%{_bindir}/brmfc-scan
%{_bindir}/brmfc-status
%{_prefix}/lib/cups/filter/rastertobrmfc
%{_prefix}/lib/cups/filter/commandtobrmfc
%dir %{_datadir}/ppd/brmfc
%{_datadir}/ppd/brmfc/brmfcl27.ppd
%{_sbindir}/brmfc-setup-printer

%changelog
* Thu Nov 26 2026 brmfc project - 1.2.1-1
- Fix 1200 dpi printing (pages were silently discarded by the printer):
  raster blocks never cross the printer's 128-line bands, 1200 dpi uses
  Brother's "HQ1200" mode (full paper speed), and lines are encoded with
  Brother's own rules (only changed bytes, no 2-byte repeats, skips < 1024
  bytes, nothing written into the right margin). Verified on paper.

* Thu Nov 26 2026 brmfc project - 1.2.0-1
- Document feeder: pages end where the paper ends (no white padding to the
  maximum length); new advanced option "Detect page length". Multi-page
  feeder scanning verified on the device.

* Thu Nov 26 2026 brmfc project - 1.1.0-1
- Printer status: toner low / replace toner, drum, no paper, paper jam and
  cover open are reported to CUPS (on every job and on "Refresh supply
  levels"); the printer's own display message is passed on. New
  brmfc-status command.

* Thu Nov 26 2026 brmfc project - 1.0.0-1
- First release: CUPS printer driver (HBP) and SANE scanner backend for the
  Brother MFC-L2700DN; replaces brscan4.
