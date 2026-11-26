# brmfc printer driver: CUPS filters + PPD for the Brother MFC-L2700DN
#
#   make          build/rastertobrmfc, build/commandtobrmfc, build/brmfc-status,
#                 build/ppd/brmfcl27.ppd and the test tools
#   make check    encoder round-trip and status-parser tests (no printer needed)

CC      ?= gcc
CFLAGS  ?= -O2 -g
override CFLAGS += -std=gnu11 -Wall -Wextra
override CPPFLAGS += -Isrc
CUPS_LIBS := $(shell pkg-config --libs cups 2>/dev/null || echo -lcups)
USB_CFLAGS := $(shell pkg-config --cflags libusb-1.0)
USB_LIBS := $(shell pkg-config --libs libusb-1.0)
CUPS_SERVERBIN ?= /usr/lib/cups
PPDDIR ?= /usr/share/ppd/brmfc
BINDIR ?= /usr/local/bin
DESTDIR ?=

B := build

all: $(B)/rastertobrmfc $(B)/commandtobrmfc $(B)/brmfc-status $(B)/hbp_rawtest \
     $(B)/pjl_test $(B)/ppd/brmfcl27.ppd

$(B):
	mkdir -p $(B)

$(B)/%.o: src/%.c src/hbp.h src/pjlstatus.h | $(B)
	$(CC) $(CPPFLAGS) $(USB_CFLAGS) $(CFLAGS) -c -o $@ $<

$(B)/rastertobrmfc: $(B)/rastertobrmfc.o $(B)/hbp.o $(B)/pjlstatus.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(CUPS_LIBS) -lm

$(B)/commandtobrmfc: $(B)/commandtobrmfc.o $(B)/pjlstatus.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(CUPS_LIBS)

$(B)/brmfc-status: $(B)/brmfc_status.o $(B)/pjlstatus.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(USB_LIBS)

$(B)/hbp_rawtest: tests/hbp_rawtest.c $(B)/hbp.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(B)/hbp.o -lm

$(B)/pjl_test: tests/pjl_test.c $(B)/pjlstatus.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(B)/pjlstatus.o

$(B)/ppd/brmfcl27.ppd: ppd/brmfc.drv | $(B)
	mkdir -p $(B)/ppd
	ppdc -d $(B)/ppd $<

check: all
	$(B)/pjl_test
	tests/roundtrip.sh $(B)

install: all
	install -D -m 0755 $(B)/rastertobrmfc $(DESTDIR)$(CUPS_SERVERBIN)/filter/rastertobrmfc
	install -D -m 0755 $(B)/commandtobrmfc $(DESTDIR)$(CUPS_SERVERBIN)/filter/commandtobrmfc
	install -D -m 0644 $(B)/ppd/brmfcl27.ppd $(DESTDIR)$(PPDDIR)/brmfcl27.ppd
	install -D -m 0755 $(B)/brmfc-status $(DESTDIR)$(BINDIR)/brmfc-status

clean:
	rm -rf $(B)

.PHONY: all check install clean
