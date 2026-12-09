# Host build of the receiver core tests: make -C test
CC ?= cc
CFLAGS ?= -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined

SOURCES := test_lbj.c ../protocol/pocsag.c ../protocol/lbj.c ../protocol/loco_types.c ../lbj_store.c

.PHONY: test clean
test: build/test_lbj
	./build/test_lbj

build/test_lbj: $(SOURCES) $(wildcard ../protocol/*.h) ../lbj_store.h
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SOURCES)

clean:
	rm -rf build
