# Bridge tests and a compile check of the GL helper. `make -C bridge test` needs SDL2 development files
# (libsdl2-dev) and runs headless (SDL_VIDEODRIVER=dummy, SDL virtual joysticks); no GPU, no display.
CC       ?= cc
SDL_CFLAGS := $(shell sdl2-config --cflags 2>/dev/null || pkg-config --cflags sdl2)
SDL_LIBS   := $(shell sdl2-config --libs 2>/dev/null || pkg-config --libs sdl2)
CFLAGS   ?= -O2 -g
WARN     := -std=c99 -Wall -Wextra -pedantic

all: test_bridge piden_scale_gles2.o

test_bridge: test_bridge.c piden_bridge.c piden_bridge.h
	$(CC) $(CFLAGS) $(WARN) $(SDL_CFLAGS) test_bridge.c piden_bridge.c -o $@ $(SDL_LIBS) -lm

# Compile check only: the GL helper needs a GL context, which `make test` does not have.
piden_scale_gles2.o: piden_scale_gles2.c piden_scale_gles2.h piden_bridge.h
	$(CC) $(CFLAGS) $(WARN) $(SDL_CFLAGS) -c piden_scale_gles2.c -o $@

test: test_bridge piden_scale_gles2.o
	SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy ./test_bridge

clean:
	rm -f test_bridge piden_scale_gles2.o

.PHONY: all test clean
