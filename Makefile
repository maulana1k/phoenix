CC     ?= cc
PREFIX ?= /usr/local
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
SRC    := $(wildcard src/*.c)

phoenix: $(SRC) src/phoenix.h
	$(CC) $(CFLAGS) -o $@ $(SRC)

asan: $(SRC) src/phoenix.h
	$(CC) -std=c11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -o phoenix-asan $(SRC)

test: phoenix asan
	./phoenix-asan selftest
	./tests/run.sh ./phoenix

install: phoenix
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 phoenix $(DESTDIR)$(PREFIX)/bin/phoenix

clean:
	rm -f phoenix phoenix-asan
	rm -rf tests/tmp

.PHONY: asan test install clean
