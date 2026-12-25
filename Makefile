CC ?= gcc
CLANG ?= clang
AR ?= ar
PREFIX ?= $(HOME)/.local
DEPS_PREFIX ?= $(HOME)/.local
PKG_CONFIG_SEARCH = $(PREFIX)/lib/pkgconfig:$(DEPS_PREFIX)/lib/pkgconfig$(if $(PKG_CONFIG_PATH),:$(PKG_CONFIG_PATH),)

CFLAGS_BASE = -std=c11 -O2 -g -Iinclude -Isrc -isystem build/proto -isystem $(DEPS_PREFIX)/include \
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
    -Wstrict-prototypes -Wmissing-prototypes -Wmissing-variable-declarations \
    -Wvla -Wundef -Wcast-qual -Wwrite-strings -Wformat=2 -Wimplicit-fallthrough
CFLAGS_STRICT = $(CFLAGS_BASE) -Werror
CFLAGS_PROTO = -std=c11 -O2 -Ibuild/proto $(PKG_WL_CFLAGS)
PKG_PNG_CFLAGS := $(shell pkg-config --cflags libpng)
PKG_PNG_LIBS := $(shell pkg-config --libs libpng)
PKG_WL_CFLAGS := $(shell pkg-config --cflags wayland-client)
PKG_WL_LIBS := $(shell pkg-config --libs wayland-client)
PKG_USH_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_SEARCH) pkg-config --cflags umber-shell-host umber)
PKG_USH_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_SEARCH) pkg-config --static --libs umber-shell-host umber)

WL_PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols 2>/dev/null)
ifeq ($(WL_PROTO_DIR),)
WL_PROTO_DIR := /usr/share/wayland-protocols
endif

PROTO_XML_EXT_TOP = /usr/share/wayland-protocols/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml
PROTO_XML_EXT_SRC = /usr/share/wayland-protocols/staging/ext-image-capture-source/ext-image-capture-source-v1.xml
PROTO_XML_EXT_COPY = /usr/share/wayland-protocols/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml
PROTO_XML_XDG_OUT = /usr/share/wayland-protocols/unstable/xdg-output/xdg-output-unstable-v1.xml
PROTO_XML_WLR_SC = proto/wlr-screencopy-unstable-v1.xml
PROTO_XML_COLOR_MGMT = $(WL_PROTO_DIR)/staging/color-management/color-management-v1.xml
PROTO_XML_XDG_SHELL = /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
PROTO_XML_VIEWPORTER = /usr/share/wayland-protocols/stable/viewporter/viewporter.xml
PROTO_XML_FRAC_SCALE = /usr/share/wayland-protocols/staging/fractional-scale/fractional-scale-v1.xml
NESTED_HYPRLAND ?= /home/lobo/code/umber-gallery/tools/nested-hyprland/run.sh

PROTO_HDRS = \
	build/proto/ext-foreign-toplevel-list-v1-client-protocol.h \
	build/proto/ext-image-capture-source-v1-client-protocol.h \
	build/proto/ext-image-copy-capture-v1-client-protocol.h \
	build/proto/xdg-output-unstable-v1-client-protocol.h \
	build/proto/wlr-screencopy-unstable-v1-client-protocol.h \
	build/proto/color-management-v1-client-protocol.h

PROTO_OBJS = \
	build/proto/ext-foreign-toplevel-list-v1.o \
	build/proto/ext-image-capture-source-v1.o \
	build/proto/ext-image-copy-capture-v1.o \
	build/proto/xdg-output-unstable-v1.o \
	build/proto/wlr-screencopy-unstable-v1.o \
	build/proto/color-management-v1.o

ENGINE_SRCS := $(wildcard src/engine/*.c)
ENGINE_HDRS := $(wildcard src/engine/*.h)
ENGINE_TESTS := $(patsubst tests/engine/%.c,build/engine/%,$(wildcard tests/engine/test_*.c))
ENGINE_LIBS := $(PKG_PNG_LIBS) $(shell pkg-config --libs liblz4 libjxl libjxl_threads)
ENGINE_CFLAGS := $(PKG_PNG_CFLAGS) $(shell pkg-config --cflags liblz4 libjxl libjxl_threads)

SCENES_CORE_SRCS = tests/scenes/glyphs.c tests/scenes/draw_prim.c tests/scenes/content_map.c \
	tests/scenes/content_grid.c tests/scenes/content.c tests/scenes/video_pipe.c \
	tests/scenes/scenes_effects.c tests/scenes/scenes_paths.c tests/scenes/scenes.c \
	tests/scenes/random_scene.c tests/scenes/score_png.c tests/scenes/score.c
SCENES_HDRS := $(wildcard tests/scenes/*.h)
SCENES_PAGE_SRCS := $(ENGINE_SRCS)
SCENES_LIBS := $(ENGINE_LIBS)
SCENES_CFLAGS := $(ENGINE_CFLAGS)

LIB_SRCS = $(ENGINE_SRCS) src/image.c src/wayland_capture.c src/screen_stream.c src/screen_stream_fmt.c
LIB_OBJS = $(patsubst %.c,build/obj/%.o,$(LIB_SRCS))

CLI_UNIT_SRCS = src/config.c src/session.c src/cli_signals.c src/cli_opts.c src/cli_output.c src/cli_unmark.c
CLI_SRCS = $(CLI_UNIT_SRCS) src/overlay.c src/cli_capture.c src/main.c
CLI_HDRS = src/config.h src/session.h src/overlay.h src/overlay_geom.h src/screen_stream.h src/screen_stream_fmt.h \
	src/wayland_capture.h src/cli_signals.h src/cli_opts.h src/cli_output.h src/cli_unmark.h src/cli_capture.h

PUBLIC_HDRS := $(wildcard include/rotulus/*.h)

# Every tests/engine/test_NAME.c is one program linked with the whole engine, plain and sanitized.
build/engine:
	mkdir -p build/engine

build/engine/test_scenes: tests/engine/test_scenes.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) $(SCENES_HDRS) $(ENGINE_HDRS) src/image.c include/rotulus/rotulus.h | build/engine
	$(CC) $(CFLAGS_STRICT) -O3 $(SCENES_CFLAGS) $(PKG_USH_CFLAGS) -Itests/scenes tests/engine/test_scenes.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) src/image.c -o $@ -Wl,--as-needed $(SCENES_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread
	$(CLANG) $(CFLAGS_STRICT) -Wcomma -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(SCENES_CFLAGS) $(PKG_USH_CFLAGS) -Itests/scenes tests/engine/test_scenes.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) src/image.c -o $@.asan -Wl,--as-needed $(SCENES_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

build/engine/test_canvas_fault: TEST_LDFLAGS = -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=pwrite -Wl,--wrap=pread -Wl,--wrap=open -Wl,--wrap=mkostemp

build/engine/%: tests/engine/%.c $(ENGINE_SRCS) $(ENGINE_HDRS) $(wildcard tests/engine/*.h) src/image.c include/rotulus/rotulus.h | build/engine
	$(CC) $(CFLAGS_STRICT) -O3 $(ENGINE_CFLAGS) $(PKG_USH_CFLAGS) $< $(ENGINE_SRCS) src/image.c -o $@ $(ENGINE_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread $(TEST_LDFLAGS)
	$(CLANG) $(CFLAGS_STRICT) -Wcomma -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ENGINE_CFLAGS) $(PKG_USH_CFLAGS) $< $(ENGINE_SRCS) src/image.c -o $@.asan $(ENGINE_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread $(TEST_LDFLAGS)

engine-test: $(ENGINE_TESTS)
	set -e; for t in $(ENGINE_TESTS); do echo "== $$t"; $$t; $$t.asan; done

build/scenes:
	mkdir -p build/scenes

build/scenes/runner: tests/scenes/runner.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) $(SCENES_HDRS) $(ENGINE_HDRS) src/image.c include/rotulus/rotulus.h | build/scenes
	$(CC) $(CFLAGS_STRICT) -O3 $(SCENES_CFLAGS) $(PKG_USH_CFLAGS) -Itests/scenes tests/scenes/runner.c $(SCENES_CORE_SRCS) $(SCENES_PAGE_SRCS) src/image.c -o $@ -Wl,--as-needed $(SCENES_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

scenes: build/scenes/runner
	./build/scenes/runner

scenes-random: build/scenes/runner
	./build/scenes/runner --random 0 --seconds 30 --seed 1

.PHONY: engine-test fmt-test stream-test scenes scenes-random e2e all check core-test sanitized corpus install clean

all: build/rotulus build/librotulus.a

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

build/proto/color-management-v1-client-protocol.h: $(PROTO_XML_COLOR_MGMT) | build/proto
	wayland-scanner client-header $< $@
build/proto/color-management-v1.c: $(PROTO_XML_COLOR_MGMT) | build/proto
	wayland-scanner private-code $< $@
build/proto/color-management-v1.o: build/proto/color-management-v1.c build/proto/color-management-v1-client-protocol.h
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

build/obj/%.o: %.c $(PROTO_HDRS) $(ENGINE_HDRS) $(CLI_HDRS) $(PUBLIC_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_STRICT) -O3 $(ENGINE_CFLAGS) $(PKG_WL_CFLAGS) $(PKG_USH_CFLAGS) -c $< -o $@

build/librotulus.a: $(LIB_OBJS) $(PROTO_OBJS)
	rm -f $@
	$(AR) rcs $@ $(LIB_OBJS) $(PROTO_OBJS)

build/rotulus: $(CLI_SRCS) $(CLI_HDRS) build/librotulus.a
	$(CC) $(CFLAGS_STRICT) $(ENGINE_CFLAGS) $(PKG_WL_CFLAGS) $(PKG_USH_CFLAGS) $(CLI_SRCS) build/librotulus.a \
		-o $@ $(ENGINE_LIBS) $(PKG_WL_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

build/stream:
	mkdir -p build/stream

build/stream/pattern_client: $(STREAM_CLIENT_HDRS) $(STREAM_CLIENT_OBJS) tests/stream/pattern_client.c tests/stream/pattern.h | build/stream
	$(CC) $(CFLAGS_STRICT) $(PKG_WL_CFLAGS) tests/stream/pattern_client.c $(STREAM_CLIENT_OBJS) -o $@ $(PKG_WL_LIBS) -lm

build/stream/test_fmt: src/screen_stream_fmt.c src/screen_stream_fmt.h src/overlay_geom.h tests/stream/test_fmt.c include/rotulus/rotulus.h | build/stream
	$(CC) $(CFLAGS_STRICT) $(PKG_WL_CFLAGS) src/screen_stream_fmt.c tests/stream/test_fmt.c -o $@ -lm
	$(CLANG) $(CFLAGS_STRICT) -Wcomma -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(PKG_WL_CFLAGS) src/screen_stream_fmt.c tests/stream/test_fmt.c -o $@.asan -lm

fmt-test: build/stream/test_fmt
	./build/stream/test_fmt
	./build/stream/test_fmt.asan

build/stream/test_stream: $(PROTO_HDRS) $(PROTO_OBJS) src/wayland_capture.c src/screen_stream.c src/screen_stream_fmt.c src/image.c src/wayland_capture.h src/wayland_capture_internal.h src/screen_stream.h src/screen_stream_fmt.h tests/stream/test_stream.c tests/stream/pattern.h include/rotulus/rotulus.h | build/stream
	$(CC) $(CFLAGS_STRICT) $(PKG_PNG_CFLAGS) $(PKG_WL_CFLAGS) src/wayland_capture.c src/screen_stream.c src/screen_stream_fmt.c src/image.c tests/stream/test_stream.c $(PROTO_OBJS) -o $@ $(PKG_PNG_LIBS) $(PKG_WL_LIBS) -lm

stream-test: build/stream/pattern_client build/stream/test_stream
	$(NESTED_HYPRLAND) tests/stream/run.sh build/stream /tmp/out/pattern_client /tmp/out/test_stream
	NESTED_SCALE=1.25 $(NESTED_HYPRLAND) tests/stream/run.sh build/stream /tmp/out/pattern_client /tmp/out/test_stream

build/e2e:
	mkdir -p build/e2e

build/e2e/scroll_client: $(STREAM_CLIENT_HDRS) $(STREAM_CLIENT_OBJS) tests/e2e/scroll_client.c | build/e2e
	$(CC) $(CFLAGS_STRICT) $(PKG_WL_CFLAGS) tests/e2e/scroll_client.c $(STREAM_CLIENT_OBJS) -o $@ $(PKG_WL_LIBS) -lm

e2e: build/rotulus build/e2e/scroll_client
	cp -f build/rotulus build/e2e/rotulus
	$(NESTED_HYPRLAND) tests/e2e/run.sh build/e2e /tmp/out/rotulus /tmp/out/scroll_client
	python3 tests/e2e/verify.py build/rotulus build/e2e/run

build/test_rotulus: $(CLI_UNIT_SRCS) $(CLI_HDRS) tests/test_rotulus.c build/librotulus.a
	$(CC) $(CFLAGS_STRICT) $(ENGINE_CFLAGS) $(PKG_USH_CFLAGS) $(CLI_UNIT_SRCS) tests/test_rotulus.c build/librotulus.a \
		-o $@ $(ENGINE_LIBS) $(PKG_WL_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

build/test_rotulus_asan: $(CLI_UNIT_SRCS) $(ENGINE_SRCS) $(LIB_PAGE_SRC) src/image.c $(CLI_HDRS) $(ENGINE_HDRS) tests/test_rotulus.c $(PUBLIC_HDRS) | build/proto
	$(CLANG) $(CFLAGS_STRICT) -Wcomma -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
		$(ENGINE_CFLAGS) $(PKG_USH_CFLAGS) $(CLI_UNIT_SRCS) $(ENGINE_SRCS) $(LIB_PAGE_SRC) src/image.c tests/test_rotulus.c \
		-o $@ $(ENGINE_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

build/corpus_runner: tests/corpus_runner.c build/librotulus.a
	$(CC) $(CFLAGS_STRICT) $(ENGINE_CFLAGS) $(PKG_USH_CFLAGS) tests/corpus_runner.c build/librotulus.a \
		-o $@ $(ENGINE_LIBS) $(PKG_WL_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

core-test: build/test_rotulus build/rotulus
	./build/test_rotulus

sanitized: build/test_rotulus_asan build/rotulus
	ASAN_OPTIONS=detect_leaks=1 ./build/test_rotulus_asan

corpus: build/corpus_runner
	./build/corpus_runner

check: build/rotulus build/librotulus.a fmt-test core-test sanitized corpus

install: build/rotulus build/librotulus.a
	mkdir -p $(PREFIX)/bin $(PREFIX)/lib $(PREFIX)/lib/pkgconfig $(PREFIX)/include/rotulus
	install -m 0755 build/rotulus $(PREFIX)/bin/rotulus
	install -m 0644 build/librotulus.a $(PREFIX)/lib/librotulus.a
	install -m 0644 include/rotulus/*.h $(PREFIX)/include/rotulus/
	printf 'prefix=%s\nexec_prefix=$${prefix}\nlibdir=$${exec_prefix}/lib\nincludedir=$${prefix}/include\n\nName: rotulus\nDescription: Wayland screen capture stream, stitching engine, break marks, and streaming image writer\nVersion: 0.2.0\nRequires.private: wayland-client libpng liblz4 libjxl libjxl_threads umber-shell-host umber\nLibs: -L$${libdir} -lrotulus\nLibs.private: -lm -pthread -ldl\nCflags: -I$${includedir}\n' '$(PREFIX)' > $(PREFIX)/lib/pkgconfig/rotulus.pc
	chmod 0644 $(PREFIX)/lib/pkgconfig/rotulus.pc

clean:
	rm -rf build
