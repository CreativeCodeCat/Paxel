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
# reef reads its vendor completions from here, whatever PREFIX is
REEF_COMPLETIONS_DIR ?= /usr/share/reef/vendor_completions.d

install: paxel
	install -Dm 755 paxel $(DESTDIR)$(PREFIX)/bin/paxel
	install -Dm 644 man/paxel.1 $(DESTDIR)$(PREFIX)/share/man/man1/paxel.1
	install -Dm 644 completions/paxel.fish $(DESTDIR)$(PREFIX)/share/fish/vendor_completions.d/paxel.fish
	install -Dm 644 completions/paxel.bash $(DESTDIR)$(PREFIX)/share/bash-completion/completions/paxel
	install -Dm 644 completions/_paxel $(DESTDIR)$(PREFIX)/share/zsh/site-functions/_paxel
	install -Dm 644 completions/paxel.json $(DESTDIR)$(REEF_COMPLETIONS_DIR)/paxel.json
	install -Dm 644 tldr/paxel.md $(DESTDIR)$(PREFIX)/share/tldr/pages/common/paxel.md

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/paxel
	rm -f $(DESTDIR)$(PREFIX)/share/man/man1/paxel.1
	rm -f $(DESTDIR)$(PREFIX)/share/fish/vendor_completions.d/paxel.fish
	rm -f $(DESTDIR)$(PREFIX)/share/bash-completion/completions/paxel
	rm -f $(DESTDIR)$(PREFIX)/share/zsh/site-functions/_paxel
	rm -f $(DESTDIR)$(REEF_COMPLETIONS_DIR)/paxel.json
	rm -f $(DESTDIR)$(PREFIX)/share/tldr/pages/common/paxel.md

VERSION ?= 0.1.0

# Source tarball for the paxel package (pkgs/sprite/paxel). Build outputs, the
# repository and the package folders are left out.
dist:
	mkdir -p pkgs/sprite/paxel
	tar -czf pkgs/sprite/paxel/paxel-$(VERSION).tar.gz --exclude-vcs \
	    --exclude=./pkgs --exclude=./repo --exclude='*.o' --exclude=./paxel \
	    --transform 's,^\.,paxel-$(VERSION),' .

# Builds the paxel package into the repository (PAXEL_MIRROR, see README).
package: dist paxel
	sha=$$(sha256sum pkgs/sprite/paxel/paxel-$(VERSION).tar.gz | cut -d' ' -f1); \
	sed -i "s|^source = paxel-$(VERSION).tar.gz sha256=.*|source = paxel-$(VERSION).tar.gz sha256=$$sha|" pkgs/sprite/paxel/PKGFILE
	./paxel build sprite/paxel

clean:
	rm -f $(OBJ) paxel
