# Host build of the receiver core tests: make -C test
CC ?= cc
CFLAGS ?= -std=gnu11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined

SOURCES := test_lbj.c ../protocol/pocsag.c ../protocol/lbj.c ../protocol/loco_types.c ../lbj_store.c

.PHONY: test render clean
test: build/test_lbj
	./build/test_lbj

build/test_lbj: $(SOURCES) $(wildcard ../protocol/*.h) ../lbj_store.h
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SOURCES)

# Screens, font file and log on the host: make -C test render U8G2=<u8g2>/csrc
# Draws with u8g2 (https://github.com/olikraus/u8g2), the library the firmware's
# canvas is built on, behind stand-ins for the Flipper headers (shim/).
# Output: build/screens.
U8G2 ?= ../../downloads/u8g2/src/csrc
U8G2_OBJECTS := $(patsubst $(U8G2)/%.c,build/u8g2/%.o,$(wildcard $(U8G2)/*.c))
RENDER_SOURCES := render.c shim/shim.c ../views/lbj_draw.c ../lbj_font.c ../lbj_log.c \
	../lbj_timetable.c ../lbj_names.c \
	../lbj_store.c ../protocol/lbj.c ../protocol/pocsag.c ../protocol/loco_types.c
RENDER_FLAGS := -Ishim -I$(U8G2) -DSHIM_ASSETS_DIR='"../files"' -DSHIM_DATA_DIR='"build/screens"'

render: build/render
	@mkdir -p build/screens
	./build/render build/screens

build/u8g2/%.o: $(U8G2)/%.c
	@mkdir -p build/u8g2
	$(CC) -O1 -c -o $@ $<

build/libu8g2.a: $(U8G2_OBJECTS)
	$(AR) rcs $@ $^

build/render: $(RENDER_SOURCES) build/libu8g2.a $(wildcard shim/*.h shim/*/*.h ../*.h ../views/*.h)
	$(CC) $(CFLAGS) $(RENDER_FLAGS) -o $@ $(RENDER_SOURCES) build/libu8g2.a -lz

clean:
	rm -rf build
