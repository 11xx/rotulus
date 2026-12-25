CC ?= gcc
CLANG ?= clang
PREFIX ?= $(HOME)/.local
CFLAGS_BASE = -std=c11 -O2 -g -Iinclude -Isrc -isystem build/proto -isystem $(PREFIX)/include \
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
    -Wstrict-prototypes -Wmissing-prototypes -Wmissing-variable-declarations \
    -Wvla -Wundef -Wcast-qual -Wwrite-strings -Wformat=2 -Wimplicit-fallthrough
CFLAGS_STRICT = $(CFLAGS_BASE) -Werror
CFLAGS_PROTO = -std=c11 -O2 -Ibuild/proto $(PKG_WL_CFLAGS)
PKG_PNG_CFLAGS := $(shell pkg-config --cflags libpng)
PKG_PNG_LIBS := $(shell pkg-config --libs libpng)
PKG_WL_CFLAGS := $(shell pkg-config --cflags wayland-client)
PKG_WL_LIBS := $(shell pkg-config --libs wayland-client)
PKG_USH_CFLAGS := $(shell PKG_CONFIG_PATH=$(PREFIX)/lib/pkgconfig pkg-config --cflags umber-shell-host umber)
PKG_USH_LIBS := $(shell PKG_CONFIG_PATH=$(PREFIX)/lib/pkgconfig pkg-config --static --libs umber-shell-host umber)

PROTO_XML_EXT_TOP = /usr/share/wayland-protocols/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml
PROTO_XML_EXT_SRC = /usr/share/wayland-protocols/staging/ext-image-capture-source/ext-image-capture-source-v1.xml
PROTO_XML_EXT_COPY = /usr/share/wayland-protocols/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml
PROTO_XML_XDG_OUT = /usr/share/wayland-protocols/unstable/xdg-output/xdg-output-unstable-v1.xml
PROTO_XML_WLR_SC = proto/wlr-screencopy-unstable-v1.xml
PROTO_XML_XDG_SHELL = /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
PROTO_XML_VIEWPORTER = /usr/share/wayland-protocols/stable/viewporter/viewporter.xml
PROTO_XML_FRAC_SCALE = /usr/share/wayland-protocols/staging/fractional-scale/fractional-scale-v1.xml
NESTED_HYPRLAND ?= /home/lobo/code/umber-gallery/tools/nested-hyprland/run.sh

PROTO_HDRS = \
	build/proto/ext-foreign-toplevel-list-v1-client-protocol.h \
	build/proto/ext-image-capture-source-v1-client-protocol.h \
	build/proto/ext-image-copy-capture-v1-client-protocol.h \
	build/proto/xdg-output-unstable-v1-client-protocol.h \
	build/proto/wlr-screencopy-unstable-v1-client-protocol.h

PROTO_OBJS = \
	build/proto/ext-foreign-toplevel-list-v1.o \
	build/proto/ext-image-capture-source-v1.o \
	build/proto/ext-image-copy-capture-v1.o \
	build/proto/xdg-output-unstable-v1.o \
	build/proto/wlr-screencopy-unstable-v1.o

ENGINE_SRCS := $(wildcard src/engine/*.c)
ENGINE_TESTS := $(patsubst tests/engine/%.c,build/engine/%,$(wildcard tests/engine/test_*.c))
ENGINE_LIBS := $(PKG_PNG_LIBS) $(shell pkg-config --libs liblz4 libjxl libjxl_threads)
ENGINE_CFLAGS := $(PKG_PNG_CFLAGS) $(shell pkg-config --cflags liblz4 libjxl libjxl_threads)

SCENES_CORE_SRCS = tests/scenes/glyphs.c tests/scenes/draw_prim.c tests/scenes/content_map.c \
	tests/scenes/content_grid.c tests/scenes/content.c tests/scenes/video_pipe.c \
	tests/scenes/scenes_effects.c tests/scenes/scenes_paths.c tests/scenes/scenes.c \
	tests/scenes/random_scene.c tests/scenes/score_png.c tests/scenes/score.c
SCENES_HDRS := $(wildcard tests/scenes/*.h)
SCENES_PAGE_SRCS := $(if $(wildcard src/engine/page.c),$(ENGINE_SRCS),tests/scenes/standin_page.c)
SCENES_LIBS := $(if $(wildcard src/engine/page.c),$(ENGINE_LIBS),$(PKG_PNG_LIBS))
SCENES_CFLAGS := $(if $(wildcard src/engine/page.c),$(ENGINE_CFLAGS),$(PKG_PNG_CFLAGS))

CORE_SRCS = src/image.c src/strips.c src/align.c
APP_SRCS = $(CORE_SRCS) src/config.c src/cursor.c src/session.c src/wayland_capture.c src/screen_stream.c src/overlay.c src/main.c

# Every tests/engine/test_NAME.c is one program linked with the whole engine, plain and sanitized.
build/engine:
	mkdir -p build/engine

build/engine/test_scenes: tests/engine/test_scenes.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) $(SCENES_HDRS) $(wildcard src/engine/*.h) src/image.c include/rotulus/rotulus.h | build/engine
	$(CC) $(CFLAGS_STRICT) -O3 $(SCENES_CFLAGS) $(PKG_USH_CFLAGS) -Itests/scenes tests/engine/test_scenes.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) src/image.c -o $@ -Wl,--as-needed $(SCENES_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread
	$(CLANG) $(CFLAGS_STRICT) -Wcomma -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(SCENES_CFLAGS) $(PKG_USH_CFLAGS) -Itests/scenes tests/engine/test_scenes.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) src/image.c -o $@.asan -Wl,--as-needed $(SCENES_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

build/engine/test_canvas_fault: TEST_LDFLAGS = -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=pwrite -Wl,--wrap=pread -Wl,--wrap=open -Wl,--wrap=mkostemp

build/engine/%: tests/engine/%.c $(ENGINE_SRCS) $(wildcard src/engine/*.h) $(wildcard tests/engine/*.h) src/image.c include/rotulus/rotulus.h | build/engine
	$(CC) $(CFLAGS_STRICT) -O3 $(ENGINE_CFLAGS) $(PKG_USH_CFLAGS) $< $(ENGINE_SRCS) src/image.c -o $@ $(ENGINE_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread $(TEST_LDFLAGS)
	$(CLANG) $(CFLAGS_STRICT) -Wcomma -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ENGINE_CFLAGS) $(PKG_USH_CFLAGS) $< $(ENGINE_SRCS) src/image.c -o $@.asan $(ENGINE_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread $(TEST_LDFLAGS)

engine-test: $(ENGINE_TESTS)
	set -e; for t in $(ENGINE_TESTS); do echo "== $$t"; $$t; $$t.asan; done

build/scenes:
	mkdir -p build/scenes

build/scenes/runner: tests/scenes/runner.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) $(SCENES_HDRS) $(wildcard src/engine/*.h) src/image.c include/rotulus/rotulus.h | build/scenes
	$(CC) $(CFLAGS_STRICT) -O3 $(SCENES_CFLAGS) $(PKG_USH_CFLAGS) -Itests/scenes tests/scenes/runner.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) src/image.c -o $@ -Wl,--as-needed $(SCENES_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

scenes: build/scenes/runner
	./build/scenes/runner

scenes-random: build/scenes/runner
	./build/scenes/runner --random 0 --seconds 30 --seed 1

.PHONY: engine-test stream-test scenes scenes-random all check core-test sanitized corpus install clean

all: build/rotulus

build/proto:
	mkdir -p build/proto

build/proto/ext-foreign-toplevel-list-v1-client-protocol.h: $(PROTO_XML_EXT_TOP) | build/proto
	wayland-scanner client-header $< $@
build/proto/ext-foreign-toplevel-list-v1.c: $(PROTO_XML_EXT_TOP) | build/proto
	wayland-scanner private-code $< $@
build/proto/ext-foreign-toplevel-list-v1.o: build/proto/ext-foreign-toplevel-list-v1.c build/proto/ext-foreign-toplevel-list-v1-client-protocol.h
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

build/proto/ext-image-capture-source-v1-client-protocol.h: $(PROTO_XML_EXT_SRC) | build/proto
	wayland-scanner client-header $< $@
build/proto/ext-image-capture-source-v1.c: $(PROTO_XML_EXT_SRC) | build/proto
	wayland-scanner private-code $< $@
build/proto/ext-image-capture-source-v1.o: build/proto/ext-image-capture-source-v1.c build/proto/ext-image-capture-source-v1-client-protocol.h
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

build/proto/ext-image-copy-capture-v1-client-protocol.h: $(PROTO_XML_EXT_COPY) | build/proto
	wayland-scanner client-header $< $@
build/proto/ext-image-copy-capture-v1.c: $(PROTO_XML_EXT_COPY) | build/proto
	wayland-scanner private-code $< $@
build/proto/ext-image-copy-capture-v1.o: build/proto/ext-image-copy-capture-v1.c build/proto/ext-image-copy-capture-v1-client-protocol.h
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

build/proto/xdg-output-unstable-v1-client-protocol.h: $(PROTO_XML_XDG_OUT) | build/proto
	wayland-scanner client-header $< $@
build/proto/xdg-output-unstable-v1.c: $(PROTO_XML_XDG_OUT) | build/proto
	wayland-scanner private-code $< $@
build/proto/xdg-output-unstable-v1.o: build/proto/xdg-output-unstable-v1.c build/proto/xdg-output-unstable-v1-client-protocol.h
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

build/proto/wlr-screencopy-unstable-v1-client-protocol.h: $(PROTO_XML_WLR_SC) | build/proto
	wayland-scanner client-header $< $@
build/proto/wlr-screencopy-unstable-v1.c: $(PROTO_XML_WLR_SC) | build/proto
	wayland-scanner private-code $< $@
build/proto/wlr-screencopy-unstable-v1.o: build/proto/wlr-screencopy-unstable-v1.c build/proto/wlr-screencopy-unstable-v1-client-protocol.h
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

build/proto/xdg-shell-client-protocol.h: $(PROTO_XML_XDG_SHELL) | build/proto
	wayland-scanner client-header $< $@
build/proto/xdg-shell.c: $(PROTO_XML_XDG_SHELL) | build/proto
	wayland-scanner private-code $< $@
build/proto/xdg-shell.o: build/proto/xdg-shell.c build/proto/xdg-shell-client-protocol.h
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

build/proto/viewporter-client-protocol.h: $(PROTO_XML_VIEWPORTER) | build/proto
	wayland-scanner client-header $< $@
build/proto/viewporter.c: $(PROTO_XML_VIEWPORTER) | build/proto
	wayland-scanner private-code $< $@
build/proto/viewporter.o: build/proto/viewporter.c build/proto/viewporter-client-protocol.h
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

build/proto/fractional-scale-v1-client-protocol.h: $(PROTO_XML_FRAC_SCALE) | build/proto
	wayland-scanner client-header $< $@
build/proto/fractional-scale-v1.c: $(PROTO_XML_FRAC_SCALE) | build/proto
	wayland-scanner private-code $< $@
build/proto/fractional-scale-v1.o: build/proto/fractional-scale-v1.c build/proto/fractional-scale-v1-client-protocol.h
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

STREAM_CLIENT_HDRS = \
	build/proto/xdg-shell-client-protocol.h \
	build/proto/viewporter-client-protocol.h \
	build/proto/fractional-scale-v1-client-protocol.h

STREAM_CLIENT_OBJS = \
	build/proto/xdg-shell.o \
	build/proto/viewporter.o \
	build/proto/fractional-scale-v1.o

build/stream:
	mkdir -p build/stream

build/stream/pattern_client: $(STREAM_CLIENT_HDRS) $(STREAM_CLIENT_OBJS) tests/stream/pattern_client.c tests/stream/pattern.h | build/stream
	$(CC) $(CFLAGS_STRICT) $(PKG_WL_CFLAGS) tests/stream/pattern_client.c $(STREAM_CLIENT_OBJS) -o $@ $(PKG_WL_LIBS) -lm

build/stream/test_stream: $(PROTO_HDRS) $(PROTO_OBJS) src/wayland_capture.c src/screen_stream.c src/image.c src/wayland_capture.h src/wayland_capture_internal.h src/screen_stream.h tests/stream/test_stream.c tests/stream/pattern.h include/rotulus/rotulus.h | build/stream
	$(CC) $(CFLAGS_STRICT) $(PKG_PNG_CFLAGS) $(PKG_WL_CFLAGS) src/wayland_capture.c src/screen_stream.c src/image.c tests/stream/test_stream.c $(PROTO_OBJS) -o $@ $(PKG_PNG_LIBS) $(PKG_WL_LIBS) -lm

stream-test: build/stream/pattern_client build/stream/test_stream
	$(NESTED_HYPRLAND) tests/stream/run.sh build/stream /tmp/out/pattern_client /tmp/out/test_stream
	NESTED_SCALE=1.25 $(NESTED_HYPRLAND) tests/stream/run.sh build/stream /tmp/out/pattern_client /tmp/out/test_stream

build/rotulus: $(PROTO_HDRS) $(PROTO_OBJS) $(APP_SRCS) include/rotulus/rotulus.h
	$(CC) $(CFLAGS_STRICT) $(PKG_PNG_CFLAGS) $(PKG_WL_CFLAGS) $(PKG_USH_CFLAGS) $(APP_SRCS) $(PROTO_OBJS) \
		-o $@ $(PKG_PNG_LIBS) $(PKG_WL_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

build/test_rotulus: $(CORE_SRCS) src/config.c src/cursor.c src/session.c src/session.h tests/test_rotulus.c include/rotulus/rotulus.h | build/proto
	$(CC) $(CFLAGS_STRICT) $(PKG_PNG_CFLAGS) $(CORE_SRCS) src/config.c src/cursor.c src/session.c tests/test_rotulus.c -o $@ $(PKG_PNG_LIBS) -lm

build/test_rotulus_asan: $(CORE_SRCS) src/config.c src/cursor.c src/session.c src/session.h tests/test_rotulus.c include/rotulus/rotulus.h | build/proto
	$(CLANG) $(CFLAGS_STRICT) -Wcomma -fsanitize=address,undefined -fno-omit-frame-pointer \
		$(PKG_PNG_CFLAGS) $(CORE_SRCS) src/config.c src/cursor.c src/session.c tests/test_rotulus.c -o $@ $(PKG_PNG_LIBS) -lm

build/corpus_runner: $(CORE_SRCS) tests/corpus_runner.c include/rotulus/rotulus.h | build/proto
	$(CC) $(CFLAGS_STRICT) $(PKG_PNG_CFLAGS) $(CORE_SRCS) tests/corpus_runner.c -o $@ $(PKG_PNG_LIBS) -lm

core-test: build/test_rotulus build/rotulus
	./build/test_rotulus

sanitized: build/test_rotulus_asan build/rotulus
	ASAN_OPTIONS=detect_leaks=1 ./build/test_rotulus_asan

corpus: build/corpus_runner
	./build/corpus_runner

check: build/rotulus core-test sanitized corpus

install: build/rotulus
	mkdir -p $(PREFIX)/bin
	install -m 0755 build/rotulus $(PREFIX)/bin/rotulus

clean:
	rm -rf build
