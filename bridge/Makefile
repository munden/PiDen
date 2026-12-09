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

# The defaults pidenctl uses (DEFAULTS in piden/bindings.py), as ini lines, so the bridge's copy cannot drift.
defaults.generated.ini: ../piden/bindings.py
	cd .. && python3 -s -c 'from piden import bindings; print("\n".join("%s = %s" % kv for kv in bindings.DEFAULTS))' > bridge/$@ || rm -f bridge/$@

test: test_bridge piden_scale_gles2.o defaults.generated.ini
	SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy ./test_bridge $(wildcard defaults.generated.ini)

clean:
	rm -f test_bridge piden_scale_gles2.o defaults.generated.ini

.PHONY: all test clean
