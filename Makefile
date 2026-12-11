CC     ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -O2
SRC    := src/main.c src/proc.c src/fs.c src/repo.c src/build.c src/ui.c
OBJ    := $(SRC:.c=.o)

.PHONY: all clean

all: paxel

paxel: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ)

src/%.o: src/%.c $(wildcard src/*.h)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJ) paxel
