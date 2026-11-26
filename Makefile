# brmfc - open-source printer + scanner driver for the Brother MFC-L2700DN
#
#   make          build scanner (SANE backend, brmfc-scan) and printer (CUPS filter, PPD)
#   make check    offline tests for both
#   make rpm      build an installable RPM into dist/
#   make clean

NAME    := brmfc
VERSION := $(shell sed -n 's/^Version: *//p' packaging/brmfc.spec)
DIST    := dist
TOP     := $(CURDIR)/$(DIST)/rpmbuild

all:
	$(MAKE) -C scanner
	$(MAKE) -C printer

check: all
	$(MAKE) -C scanner check
	$(MAKE) -C printer check

tarball:
	mkdir -p $(DIST)
	tar --transform 's,^,$(NAME)-$(VERSION)/,' --exclude='build' --exclude='__pycache__' \
	    -czf $(DIST)/$(NAME)-$(VERSION).tar.gz \
	    Makefile README.md COPYING docs scanner printer packaging tools

rpm: tarball
	mkdir -p $(TOP)/SOURCES $(TOP)/SPECS
	cp $(DIST)/$(NAME)-$(VERSION).tar.gz $(TOP)/SOURCES/
	cp packaging/brmfc.spec $(TOP)/SPECS/
	rpmbuild --define '_topdir $(TOP)' -ba $(TOP)/SPECS/brmfc.spec
	cp $(TOP)/RPMS/*/$(NAME)-$(VERSION)-*.rpm $(TOP)/SRPMS/$(NAME)-$(VERSION)-*.src.rpm $(DIST)/
	@echo; echo "Install with:  sudo dnf install $(DIST)/$$(cd $(DIST) && ls $(NAME)-$(VERSION)-*.x86_64.rpm 2>/dev/null || ls $(NAME)-$(VERSION)-*.$$(uname -m).rpm)"

clean:
	$(MAKE) -C scanner clean
	$(MAKE) -C printer clean
	rm -rf $(DIST)

.PHONY: all check tarball rpm clean
