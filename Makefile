# PiDen top-level Makefile. `make` builds bin/piden-ui; other components add their own targets below.
CC      ?= cc
CFLAGS  ?= -O2
CFLAGS  += -std=gnu11 -D_GNU_SOURCE -Wall -Wextra
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 SDL2_ttf SDL2_image 2>/dev/null || sdl2-config --cflags)
SDL_LIBS   := $(shell pkg-config --libs sdl2 SDL2_ttf SDL2_image 2>/dev/null || echo "$$(sdl2-config --libs) -lSDL2_ttf -lSDL2_image")

UI_SRC := $(wildcard src/ui/*.c)
UI_LIB := $(filter-out src/ui/test_evwatch.c,$(UI_SRC))
UI_OBJ := $(patsubst src/ui/%.c,build/ui/%.o,$(UI_LIB))

.PHONY: all ui test clean uitest
all: ui

ui: bin/piden-ui

bin/piden-ui: $(UI_OBJ)
	@mkdir -p bin
	$(CC) $(LDFLAGS) -o $@ $^ $(SDL_LIBS) -lm

build/ui/%.o: src/ui/%.c $(wildcard src/ui/*.h)
	@mkdir -p build/ui
	$(CC) $(CFLAGS) $(SDL_CFLAGS) -c -o $@ $<

build/ui/test_evwatch: src/ui/test_evwatch.c src/ui/evwatch.c src/ui/evwatch.h
	@mkdir -p build/ui
	$(CC) $(CFLAGS) -o $@ src/ui/test_evwatch.c src/ui/evwatch.c

test: build/ui/test_evwatch
	build/ui/test_evwatch
	@if command -v python3 >/dev/null 2>&1 && [ -d tests ] && ls tests/test*.py >/dev/null 2>&1; then python3 -m unittest discover -s tests; fi

uitest: ui
	tools/uitest.sh

clean:
	rm -rf build bin/piden-ui tests/out
