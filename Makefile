CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -pedantic
LDLIBS ?= -lX11 -lm

all: night_signal

night_signal: game.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

run: night_signal
	./night_signal

clean:
	rm -f night_signal

.PHONY: all run clean
