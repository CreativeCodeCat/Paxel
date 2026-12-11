CC     ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -O2
SRC    := src/main.c src/proc.c src/fs.c src/repo.c src/build.c src/ui.c
OBJ    := $(SRC:.c=.o)

.PHONY: all clean install uninstall dist package

all: paxel

paxel: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ)

src/%.o: src/%.c $(wildcard src/*.h)
	$(CC) $(CFLAGS) -c -o $@ $<

PREFIX  ?= /usr/local
DESTDIR ?=

install: paxel
	install -Dm 755 paxel $(DESTDIR)$(PREFIX)/bin/paxel

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/paxel

VERSION ?= 0.1.0

# Source tarball for the paxel package (pkgs/system/paxel). Build outputs, the
# repository and the package folders are left out.
dist:
	mkdir -p pkgs/system/paxel
	tar -czf pkgs/system/paxel/paxel-$(VERSION).tar.gz --exclude-vcs \
	    --exclude=./pkgs --exclude=./repo --exclude='*.o' --exclude=./paxel \
	    --transform 's,^\.,paxel-$(VERSION),' .

# Builds the paxel package into the repository (PAXEL_REPO, see README).
package: dist paxel
	sha=$$(sha256sum pkgs/system/paxel/paxel-$(VERSION).tar.gz | cut -d' ' -f1); \
	sed -i "s|^source = paxel-$(VERSION).tar.gz sha256=.*|source = paxel-$(VERSION).tar.gz sha256=$$sha|" pkgs/system/paxel/PKGFILE
	./paxel build system/paxel

clean:
	rm -f $(OBJ) paxel
