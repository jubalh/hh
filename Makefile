# SPDX-License-Identifier: MIT
# (C) 2026 Michael Vetter <jubalh@iodoru.org>
.POSIX:

VERSION   = 0.1
PREFIX    = /usr/local
MANPREFIX = $(PREFIX)/share/man

CC        = cc
CFLAGS    = -O2
CPPFLAGS  = -DVERSION=\"$(VERSION)\" -D_DEFAULT_SOURCE `pkg-config --cflags libstrophe 2>/dev/null || echo ""`
LDLIBS    = `pkg-config --libs libstrophe 2>/dev/null || echo "-lstrophe"`

SRC = hh.c
OBJ = $(SRC:.c=.o)

all: hh

.c.o:
	$(CC) -c $(CFLAGS) $(CPPFLAGS) $<

hh: $(OBJ)
	$(CC) -o $@ $(OBJ) $(LDFLAGS) $(LDLIBS)

install: all
	mkdir -p $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(MANPREFIX)/man1
	install -m 755 hh $(DESTDIR)$(PREFIX)/bin/hh
	sed "s/VERSION/$(VERSION)/g" < hh.1 > $(DESTDIR)$(MANPREFIX)/man1/hh.1
	chmod 644 $(DESTDIR)$(MANPREFIX)/man1/hh.1

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/hh
	rm -f $(DESTDIR)$(MANPREFIX)/man1/hh.1

dist: clean
	mkdir -p hh-$(VERSION)
	cp -R Makefile README.md LICENSE hh.c hh.1 hh-$(VERSION)
	tar -czf hh-$(VERSION).tar.gz hh-$(VERSION)
	rm -rf hh-$(VERSION)

clean:
	rm -f hh hh.o hh-$(VERSION).tar.gz

.PHONY: all install uninstall dist clean
