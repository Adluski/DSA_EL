# Live shop website: C index as a shared library + Python server.
CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra
SAN = -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined

.PHONY: lib test bench run clean
lib: liveindex.so

liveindex.so: liveindex.c ../index/*.h
	$(CC) $(CFLAGS) -fPIC -shared -o $@ liveindex.c -lm

test: build/test_live
	./build/test_live

build/test_live: test_live.c liveindex.c ../index/*.h | build
	$(CC) $(CFLAGS) $(SAN) -o $@ test_live.c liveindex.c -lm

bench: build/bench_live
	./build/bench_live 100000
	./build/bench_live 1000000

build/bench_live: test_live.c liveindex.c ../index/*.h | build
	$(CC) $(CFLAGS) -o $@ test_live.c liveindex.c -lm

run: lib
	python3 server.py

build:
	mkdir -p build

clean:
	rm -rf build liveindex.so
