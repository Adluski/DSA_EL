CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra
HEADERS := $(wildcard index/*.h) common/gen.h
MODULES := wavelet pgm query

.PHONY: menu gui gui-setup demo test bench clean
menu gui gui-setup:
	$(MAKE) -C app $@

demo: build/demo-wavelet build/demo-query
	@set -e; for program in $^; do ./$$program; done

test: $(addprefix build/test-,$(MODULES))
	@set -e; for program in $^; do ./$$program; done

bench: $(addprefix build/bench-,$(MODULES))
	@set -e; for program in $^; do ./$$program; done

build/demo-%: examples/%.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Iindex -o $@ $< -lm

build/test-%: tests/%.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Iindex -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined -o $@ $< -lm

build/bench-%: benchmarks/%.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Iindex -o $@ $< -lm

build:
	mkdir -p build

clean:
	rm -rf build
	$(MAKE) -C app clean
