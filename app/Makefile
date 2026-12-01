# Text menu over the combined index. Outputs go in build/.
CC = gcc
CFLAGS = -std=c11 -Wall -Wextra
HEADERS = ../index/query.h ../index/wavelet.h ../index/pgm.h ../common/gen.h

# GUI: raylib is installed by Homebrew on macOS, vendored on Linux.
UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
RL_CFLAGS := $(shell pkg-config --cflags raylib)
RL_LIBS := $(shell pkg-config --libs raylib)
else
RL = vendor/raylib-5.5_linux_amd64
RL_CFLAGS := -isystem vendor -isystem $(RL)/include
RL_LIBS := $(RL)/lib/libraylib.a -lGL -lm -lpthread -ldl -lrt -lX11
endif

.PHONY: menu gui gui-setup clean

menu: build/menu
	./build/menu

build/menu: menu.c $(HEADERS) | build
	$(CC) $(CFLAGS) -O2 -o $@ menu.c -lm

gui-setup:
	@echo "The GUI uses raylib directly."

gui: build/gui
	./build/gui

build/gui: gui.c $(HEADERS) | build
	$(CC) $(CFLAGS) -O2 $(RL_CFLAGS) -isystem vendor -o $@ gui.c $(RL_LIBS)

build:
	mkdir -p build

clean:
	rm -rf build
