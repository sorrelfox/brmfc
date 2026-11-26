# brmfc - open-source SANE backend for the Brother MFC-L2700DN scanner
#
#   make                 build backend, CLI tool and tests into build/
#   make check           offline decoder tests (no scanner needed)
#   sudo make install    install the SANE backend, config and udev rule
#   sudo make uninstall
#
# Only libusb-1.0 (and its -devel headers) is required. The SANE API header
# is bundled in include/; set SANE_INCLUDE=/usr/include to use the system one.

CC       ?= gcc
CFLAGS   ?= -O2 -g
override CFLAGS += -std=gnu11 -Wall -Wextra -fPIC -fvisibility=hidden
SANE_INCLUDE ?= include
override CPPFLAGS += -I$(SANE_INCLUDE) -Isrc $(shell pkg-config --cflags libusb-1.0)
LIBS     := $(shell pkg-config --libs libusb-1.0) -lm

# Where the SANE dll backend looks for libsane-<name>.so.1
SANE_LIBDIR ?= $(firstword $(wildcard /usr/lib64/sane /usr/lib/x86_64-linux-gnu/sane /usr/lib/aarch64-linux-gnu/sane /usr/lib/sane))
SANE_CONFDIR ?= /etc/sane.d
UDEV_RULESDIR ?= /etc/udev/rules.d
BINDIR ?= /usr/local/bin
DESTDIR ?=

B := build
CORE := $(B)/brmfc_core.o
BACKEND := $(B)/libsane-brmfc.so.1

all: $(BACKEND) $(B)/brmfc-scan $(B)/stream_test

$(B):
	mkdir -p $(B)

$(B)/%.o: src/%.c src/brmfc.h src/brmfc_internal.h | $(B)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(B)/stream_test.o: tests/stream_test.c src/brmfc.h src/brmfc_internal.h | $(B)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(BACKEND): $(B)/sane_brmfc.o $(CORE)
	$(CC) $(LDFLAGS) -shared -Wl,-soname,libsane-brmfc.so.1 -Wl,--no-undefined -o $@ $^ $(LIBS)
	ln -sf libsane-brmfc.so.1 $(B)/libsane-brmfc.so

$(B)/brmfc-scan: $(B)/brmfc_scan.o $(B)/sane_brmfc.o $(CORE)
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)

$(B)/stream_test: $(B)/stream_test.o $(CORE)
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)

check: $(B)/stream_test
	$(B)/stream_test --selftest

# Run scanimage against the freshly built backend without installing it.
scanimage-local: $(BACKEND)
	mkdir -p $(B)/sane.d && echo brmfc > $(B)/sane.d/dll.conf && cp conf/brmfc.conf $(B)/sane.d/
	@echo "SANE_CONFIG_DIR=$(abspath $(B)/sane.d) LD_LIBRARY_PATH=$(abspath $(B)) scanimage -L"
	SANE_CONFIG_DIR=$(abspath $(B)/sane.d) LD_LIBRARY_PATH=$(abspath $(B)) scanimage -L

install: $(BACKEND) $(B)/brmfc-scan
	@test -n "$(SANE_LIBDIR)" || { echo "SANE_LIBDIR not found; pass SANE_LIBDIR=..."; exit 1; }
	install -D -m 0755 $(BACKEND) $(DESTDIR)$(SANE_LIBDIR)/libsane-brmfc.so.1
	ln -sf libsane-brmfc.so.1 $(DESTDIR)$(SANE_LIBDIR)/libsane-brmfc.so
	install -D -m 0644 conf/brmfc.conf $(DESTDIR)$(SANE_CONFDIR)/brmfc.conf
	install -D -m 0644 conf/dll.d/brmfc $(DESTDIR)$(SANE_CONFDIR)/dll.d/brmfc
	install -D -m 0644 conf/60-brmfc.rules $(DESTDIR)$(UDEV_RULESDIR)/60-brmfc.rules
	install -D -m 0755 $(B)/brmfc-scan $(DESTDIR)$(BINDIR)/brmfc-scan
	-udevadm control --reload-rules && udevadm trigger --subsystem-match=usb --attr-match=idVendor=04f9

uninstall:
	rm -f $(DESTDIR)$(SANE_LIBDIR)/libsane-brmfc.so.1 $(DESTDIR)$(SANE_LIBDIR)/libsane-brmfc.so
	rm -f $(DESTDIR)$(SANE_CONFDIR)/brmfc.conf $(DESTDIR)$(SANE_CONFDIR)/dll.d/brmfc
	rm -f $(DESTDIR)$(UDEV_RULESDIR)/60-brmfc.rules $(DESTDIR)$(BINDIR)/brmfc-scan

clean:
	rm -rf $(B)

.PHONY: all check install uninstall clean scanimage-local
