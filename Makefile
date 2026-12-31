.DEFAULT_GOAL := all

CC ?= gcc
CXX ?= g++
CLANG ?= clang
AR ?= ar
LD ?= ld
OBJCOPY ?= objcopy
WERROR ?= -Werror
VERSION := $(strip $(file <VERSION))
CLI_VERSION = -DROTULUS_VERSION='"$(VERSION)"'
PREFIX ?= $(HOME)/.local
DEPS_PREFIX ?= $(HOME)/.local
PKG_CONFIG_SEARCH = $(PREFIX)/lib/pkgconfig:$(DEPS_PREFIX)/lib/pkgconfig$(if $(PKG_CONFIG_PATH),:$(PKG_CONFIG_PATH),)

CFLAGS_BASE = -std=c11 -O2 -g -Iinclude -Isrc -isystem build/proto -isystem $(DEPS_PREFIX)/include \
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
    -Wstrict-prototypes -Wmissing-prototypes -Wmissing-variable-declarations \
    -Wvla -Wundef -Wcast-qual -Wwrite-strings -Wformat=2 -Wimplicit-fallthrough
CFLAGS_STRICT = $(CFLAGS_BASE) $(WERROR)
# Nothing reads the floating-point exception flags, and without them loops with a choice in them run in vectors.
CFLAGS_FLOAT = -fno-trapping-math
CFLAGS_LIB = $(CFLAGS_STRICT) -O3 $(CFLAGS_FLOAT) -ffunction-sections -fdata-sections
CFLAGS_PROTO = -std=c11 -O2 -ffunction-sections -fdata-sections -Ibuild/proto $(PKG_WL_CFLAGS)
CFLAGS_SANITIZED = $(CFLAGS_STRICT) -Wcomma -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
PKG_PNG_CFLAGS := $(shell pkg-config --cflags libpng)
PKG_PNG_LIBS := $(shell pkg-config --libs libpng)
PKG_WL_CFLAGS := $(shell pkg-config --cflags wayland-client)
PKG_WL_LIBS := $(shell pkg-config --libs wayland-client)
PKG_TITELLUS_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_SEARCH) pkg-config --cflags titellus-convert)
PKG_TITELLUS_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_SEARCH) pkg-config --static --libs titellus-convert)
PKG_USH_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_SEARCH) pkg-config --cflags umber-shell-host umber)
PKG_USH_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_SEARCH) pkg-config --static --libs umber-shell-host umber)

# The siblings are linked statically, so a newer archive needs a new link.
USH_ARCHIVES := $(foreach dir,$(sort $(patsubst -L%,%,$(filter -L%,$(PKG_USH_LIBS)))),$(wildcard $(dir)/libush_*.a $(dir)/libumber*.a $(dir)/libgishur*.a))

WL_PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols 2>/dev/null)
ifeq ($(WL_PROTO_DIR),)
WL_PROTO_DIR := /usr/share/wayland-protocols
endif

PROTO_XML_EXT_TOP = $(WL_PROTO_DIR)/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml
PROTO_XML_EXT_SRC = $(WL_PROTO_DIR)/staging/ext-image-capture-source/ext-image-capture-source-v1.xml
PROTO_XML_EXT_COPY = $(WL_PROTO_DIR)/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml
PROTO_XML_XDG_OUT = $(WL_PROTO_DIR)/unstable/xdg-output/xdg-output-unstable-v1.xml
PROTO_XML_WLR_SC = proto/wlr-screencopy-unstable-v1.xml
PROTO_XML_WINDOWS = proto/hyprland-workspace-image-capture-source-v1.xml
PROTO_XML_WORKSPACE = $(WL_PROTO_DIR)/staging/ext-workspace/ext-workspace-v1.xml
PROTO_XML_COLOR_MGMT = $(WL_PROTO_DIR)/staging/color-management/color-management-v1.xml
PROTO_XML_XDG_SHELL = $(WL_PROTO_DIR)/stable/xdg-shell/xdg-shell.xml
PROTO_XML_VIEWPORTER = $(WL_PROTO_DIR)/stable/viewporter/viewporter.xml
PROTO_XML_FRAC_SCALE = $(WL_PROTO_DIR)/staging/fractional-scale/fractional-scale-v1.xml
# The folder that holds the clones of the sibling projects, also when this is a linked worktree.
SIBLINGS := $(shell realpath -m "$$(git rev-parse --path-format=absolute --git-common-dir 2>/dev/null || echo .git)/../..")
# Hyprland that no monitor shows, for the desktop tests: https://github.com/11xx/umber-gallery
NESTED_HYPRLAND ?= $(SIBLINGS)/umber-gallery/tools/nested-hyprland/run.sh

PROTO_HDRS = \
	build/proto/ext-image-capture-source-v1-client-protocol.h \
	build/proto/ext-image-copy-capture-v1-client-protocol.h \
	build/proto/xdg-output-unstable-v1-client-protocol.h \
	build/proto/wlr-screencopy-unstable-v1-client-protocol.h \
	build/proto/color-management-v1-client-protocol.h \
	build/proto/ext-workspace-v1-client-protocol.h \
	build/proto/hyprland-workspace-image-capture-source-v1-client-protocol.h

PROTO_OBJS = \
	build/proto/ext-foreign-toplevel-list-v1.o \
	build/proto/ext-image-capture-source-v1.o \
	build/proto/ext-image-copy-capture-v1.o \
	build/proto/xdg-output-unstable-v1.o \
	build/proto/wlr-screencopy-unstable-v1.o \
	build/proto/color-management-v1.o \
	build/proto/ext-workspace-v1.o \
	build/proto/hyprland-workspace-image-capture-source-v1.o

ENGINE_SRCS := $(wildcard src/engine/*.c)
# titellus is compiled in by its header and linked statically, so a newer one counts like a source.
TITELLUS_FILES := $(wildcard $(patsubst -L%,%/libtitellus*.a,$(filter -L%,$(PKG_TITELLUS_LIBS))) \
	$(patsubst -I%,%/titellus*.h,$(filter -I%,$(PKG_TITELLUS_CFLAGS))))
ENGINE_HDRS := $(wildcard src/engine/*.h) $(TITELLUS_FILES)
ENGINE_TESTS := $(patsubst tests/engine/%.c,build/engine/%,$(wildcard tests/engine/test_*.c))
ENGINE_LIBS := $(PKG_PNG_LIBS) $(shell pkg-config --libs liblz4) $(PKG_TITELLUS_LIBS)
ENGINE_CFLAGS := $(PKG_PNG_CFLAGS) $(shell pkg-config --cflags liblz4) $(PKG_TITELLUS_CFLAGS)

SCENES_CORE_SRCS = tests/scenes/glyphs.c tests/scenes/draw_prim.c tests/scenes/content_map.c \
	tests/scenes/content_grid.c tests/scenes/content.c tests/scenes/video_pipe.c \
	tests/scenes/scenes_effects.c tests/scenes/scenes_paths.c tests/scenes/scenes.c \
	tests/scenes/random_scene.c tests/scenes/score_png.c tests/scenes/score.c
SCENES_HDRS := $(wildcard tests/scenes/*.h)
# Tests link the engine's objects, which are compiled once plain and once sanitized.
ENGINE_OBJS := $(patsubst %.c,build/obj/%.o,$(ENGINE_SRCS) src/image.c)
SCENES_OBJS := $(patsubst %.c,build/obj/%.o,$(SCENES_CORE_SRCS)) $(ENGINE_OBJS)

LIB_BASE_SRCS = src/image.c
LIB_IO_SRCS = src/engine/writer.c src/engine/picture.c src/engine/strips.c src/engine/mark.c src/engine/datamatrix.c
LIB_PAGE_SRCS = src/engine/crew.c src/engine/plane.c src/engine/anchors.c src/engine/canvas.c \
	src/engine/motion.c src/engine/motion_fft.c src/engine/motion_verify.c src/engine/page.c src/engine/page_fixed.c \
	src/engine/page_match.c src/engine/pane_find.c src/engine/panes.c
LIB_STREAM_SRCS = src/wayland_capture.c src/wayland_windows.c src/screen_stream.c src/screen_stream_fmt.c
LIB_SRCS = $(LIB_BASE_SRCS) $(LIB_IO_SRCS) $(LIB_PAGE_SRCS) $(LIB_STREAM_SRCS)

LIB_BASE_OBJS = $(patsubst %.c,build/obj/%.o,$(LIB_BASE_SRCS))
LIB_IO_OBJS = $(patsubst %.c,build/obj/%.o,$(LIB_IO_SRCS))
LIB_PAGE_OBJS = $(patsubst %.c,build/obj/%.o,$(LIB_PAGE_SRCS))
LIB_STREAM_OBJS = $(patsubst %.c,build/obj/%.o,$(LIB_STREAM_SRCS))

BASE_PUBLIC_SYMS = rot_status_name rot_cut_kind_name rot_image_alloc rot_image_free rot_png_read
IO_PUBLIC_SYMS = rot_picture_format rot_picture_write rot_picture_write_cancel rot_strips_write rot_strips_free \
	rot_picture_open rot_picture_close rot_mark_height rot_mark_draw rot_marks_find rot_marks_free \
	rot_mark_encode rot_mark_decode
PAGE_PUBLIC_SYMS = rot_page_open rot_page_close rot_page_add rot_page_confirm rot_page_statistics rot_page_live_info \
	rot_page_finish rot_page_parts
STREAM_PUBLIC_SYMS = rot_wl_open rot_wl_close rot_wl_capabilities rot_wl_resolve_output rot_wl_grab \
	rot_screen_stream_open rot_screen_stream_close rot_screen_stream_scale rot_screen_stream_outputs rot_screen_stream_next \
	rot_screen_stream_prepare_poll rot_screen_stream_finish_poll rot_screen_stream_cancel_poll
ALL_PUBLIC_SYMS = $(BASE_PUBLIC_SYMS) $(IO_PUBLIC_SYMS) $(PAGE_PUBLIC_SYMS) $(STREAM_PUBLIC_SYMS)

CLI_CFLAGS = -Iproviders $(shell pkg-config --cflags jansson libcrypto)
CLI_DEPS = $(shell pkg-config --libs jansson libcrypto)
CLI_UNIT_SRCS = providers/provider_client.c providers/wire.c \
	src/store.c src/config_edit.c src/cli_recent.c src/clipboard.c \
	src/config.c src/actions.c src/session.c src/cli_signals.c src/cli_opts.c src/cli_output.c src/cli_unmark.c
SELECT_PROTO = build/proto/presentation-time.o build/proto/cursor-shape-v1.o build/proto/tablet-v2.o
build/proto/shelf_fonts.h: $(wildcard fonts/*.ttf) Makefile | build/proto
	{ for font in $(filter %.ttf,$^); do xxd -i "$$font"; done; } | sed 's/^unsigned/static const unsigned/' > $@

build/rotulus build/rotulus.asan build/test_shelf build/shelf/rotulus: build/proto/shelf_fonts.h

# The command loads these libraries when it first calls them. src/lazy_*.c stand in for them in its link.
soname = '"$(shell objdump -p $$(pkg-config --variable=libdir $(1))/$(1).so | awk '/SONAME/ { print $$2 }')"'
LAZY_CFLAGS := -DROT_SONAME_CRYPTO=$(call soname,libcrypto) -DROT_SONAME_SYSTEMD=$(call soname,libsystemd)
LAZY_SRCS = src/lazy.c src/lazy_crypto.c src/lazy_systemd.c
CLI_LINK_LIBS = -Wl,--as-needed $(PKG_TITELLUS_LIBS) $(PKG_PNG_LIBS) $(shell pkg-config --libs liblz4 jansson) $(PKG_WL_LIBS) $(PKG_USH_LIBS) \
	-lm -ldl -lpthread

SHELF_SRCS = $(wildcard src/shelf*.c)
CLI_SRCS = $(CLI_UNIT_SRCS) $(LAZY_SRCS) $(SHELF_SRCS) src/cli_actions.c src/cli_text.c src/text_provider.c src/hyprland.c src/scroll_end.c src/beneath.c src/selector.c src/layer_clear.c src/overlay.c \
	src/cli_snip.c src/cli_capture.c src/main.c
CLI_HDRS = $(wildcard src/shelf*.h) src/motion.h src/lazy.h providers/provider_client.h providers/wire.h src/cli_text.h src/text_provider.h src/beneath.h src/hyprland.h src/scroll_end.h src/selector.h \
	src/layer_clear.h src/store.h src/config_edit.h src/cli_recent.h src/clipboard.h src/cli_snip.h \
	src/config.h src/session.h src/overlay.h src/overlay_geom.h src/screen_stream.h src/screen_stream_fmt.h \
	src/wayland_capture.h src/wayland_capture_internal.h src/cli_signals.h src/cli_opts.h src/cli_output.h \
	src/cli_unmark.h src/cli_capture.h src/actions.h src/cli_actions.h

PUBLIC_HDRS := $(wildcard include/rotulus/*.h)

.PHONY: all check engine-test fmt-test scenes scenes-random scenes-joins core-test sanitized corpus lib-abi-test install clean

all: build/rotulus build/librotulus.a build/rotulus.pc

# Every tests/engine/test_NAME.c is one program linked with the whole engine, plain and sanitized.
build/engine:
	mkdir -p build/engine

build/engine/test_scenes: TEST_CFLAGS = -Itests/scenes
build/engine/test_scenes: TEST_OBJS = $(SCENES_OBJS)
build/engine/test_scenes: $(SCENES_OBJS) $(SCENES_OBJS:build/obj/%=build/sanitized/%)

build/engine/test_canvas_fault: TEST_LDFLAGS = -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=pwrite -Wl,--wrap=pread -Wl,--wrap=open -Wl,--wrap=mkostemp -Wl,--wrap=mkdir
build/engine/test_page: TEST_LDFLAGS = -Wl,--wrap=pwrite
# Files of another writer, and another reader.
build/engine/test_writer build/engine/test_jxl: TEST_LDFLAGS = $(shell pkg-config --cflags --libs libjxl)
build/engine/test_writer: TEST_LDFLAGS += -Wl,--wrap=lstat

TEST_OBJS = $(ENGINE_OBJS)
build/engine/%: tests/engine/%.c $(ENGINE_OBJS) $(ENGINE_OBJS:build/obj/%=build/sanitized/%) $(wildcard tests/engine/*.h) tests/work_count.h | build/engine
	$(CC) $(CFLAGS_STRICT) -O3 $(CFLAGS_FLOAT) $(ENGINE_CFLAGS) $(TEST_CFLAGS) $< $(TEST_OBJS) -o $@ $(ENGINE_LIBS) -lm -lpthread $(TEST_LDFLAGS)
	$(CLANG) $(CFLAGS_SANITIZED) $(ENGINE_CFLAGS) $(TEST_CFLAGS) $< $(TEST_OBJS:build/obj/%=build/sanitized/%) -o $@.asan $(ENGINE_LIBS) -lm -lpthread $(TEST_LDFLAGS)

ENGINE_RUNS := $(ENGINE_TESTS:build/engine/%=run-%) $(ENGINE_TESTS:build/engine/%=run-%.asan)
.PHONY: $(ENGINE_RUNS)
$(filter-out %.asan,$(ENGINE_RUNS)): run-%: build/engine/%
	./$<
$(filter %.asan,$(ENGINE_RUNS)): run-%.asan: build/engine/%
	./$<.asan

engine-test: $(ENGINE_RUNS)

build/scenes:
	mkdir -p build/scenes

build/scenes/runner: tests/scenes/runner.c $(SCENES_OBJS) | build/scenes
	$(CC) $(CFLAGS_STRICT) -O3 $(ENGINE_CFLAGS) -Itests/scenes $< $(SCENES_OBJS) -o $@ -Wl,--as-needed $(ENGINE_LIBS) -lm -lpthread

scenes: build/scenes/runner
	./build/scenes/runner

scenes-joins: build/scenes/runner
	./build/scenes/runner --joins

scenes-random: build/scenes/runner
	./build/scenes/runner --random 0 --seconds 30 --seed 1

build/proto:
	mkdir -p build/proto

build/proto/ext-foreign-toplevel-list-v1.c: $(PROTO_XML_EXT_TOP) | build/proto
	wayland-scanner private-code $< $@
build/proto/ext-foreign-toplevel-list-v1.o: build/proto/ext-foreign-toplevel-list-v1.c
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

build/proto/ext-workspace-v1-client-protocol.h: $(PROTO_XML_WORKSPACE) | build/proto
	wayland-scanner client-header $< $@
build/proto/ext-workspace-v1.c: $(PROTO_XML_WORKSPACE) | build/proto
	wayland-scanner private-code $< $@
build/proto/ext-workspace-v1.o: build/proto/ext-workspace-v1.c build/proto/ext-workspace-v1-client-protocol.h
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

build/proto/hyprland-workspace-image-capture-source-v1-client-protocol.h: $(PROTO_XML_WINDOWS) | build/proto
	wayland-scanner client-header $< $@
build/proto/hyprland-workspace-image-capture-source-v1.c: $(PROTO_XML_WINDOWS) | build/proto
	wayland-scanner private-code $< $@
build/proto/hyprland-workspace-image-capture-source-v1.o: build/proto/hyprland-workspace-image-capture-source-v1.c build/proto/hyprland-workspace-image-capture-source-v1-client-protocol.h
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

OBJ_HDRS = $(PROTO_HDRS) $(ENGINE_HDRS) $(CLI_HDRS) $(PUBLIC_HDRS)
build/obj/%.o: %.c $(OBJ_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_LIB) $(ENGINE_CFLAGS) $(PKG_WL_CFLAGS) -c $< -o $@
build/obj/tests/scenes/%.o build/sanitized/tests/scenes/%.o: $(SCENES_HDRS)

# The command's own sources, shared by its variants and tests.
CLI_OBJ_CFLAGS = $(ENGINE_CFLAGS) $(PKG_WL_CFLAGS) $(PKG_USH_CFLAGS) $(CLI_VERSION) $(CLI_CFLAGS) $(LAZY_CFLAGS)
CLI_OBJ_HDRS = VERSION Makefile $(OBJ_HDRS) $(SELECT_PROTO) $(USH_ARCHIVES) build/proto/shelf_fonts.h
build/cli/%.o: %.c $(CLI_OBJ_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_STRICT) $(CLI_OBJ_CFLAGS) -c $< -o $@
build/sanitized/%.o: %.c $(CLI_OBJ_HDRS)
	@mkdir -p $(dir $@)
	$(CLANG) $(CFLAGS_SANITIZED) $(CLI_OBJ_CFLAGS) -c $< -o $@
cli_objs = $(patsubst %.c,build/cli/%.o,$(1))
sanitized_objs = $(patsubst %.c,build/sanitized/%.o,$(1))

build/lib:
	mkdir -p build/lib

build/lib/rotulus_base.o: $(LIB_BASE_OBJS) Makefile | build/lib
	printf '%s\n' $(BASE_PUBLIC_SYMS) > build/lib/base.syms
	$(LD) -r $(LIB_BASE_OBJS) -o $@.raw
	$(OBJCOPY) --keep-global-symbols=build/lib/base.syms $@.raw $@
	rm -f $@.raw

build/lib/rotulus_io.o: $(LIB_IO_OBJS) Makefile | build/lib
	printf '%s\n' $(IO_PUBLIC_SYMS) > build/lib/io.syms
	$(LD) -r $(LIB_IO_OBJS) -o $@.raw
	$(OBJCOPY) --keep-global-symbols=build/lib/io.syms $@.raw $@
	rm -f $@.raw

build/lib/rotulus_page.o: $(LIB_PAGE_OBJS) Makefile | build/lib
	printf '%s\n' $(PAGE_PUBLIC_SYMS) > build/lib/page.syms
	$(LD) -r $(LIB_PAGE_OBJS) -o $@.raw
	$(OBJCOPY) --keep-global-symbols=build/lib/page.syms $@.raw $@
	rm -f $@.raw

build/lib/rotulus_stream.o: $(LIB_STREAM_OBJS) $(PROTO_OBJS) Makefile | build/lib
	printf '%s\n' $(STREAM_PUBLIC_SYMS) > build/lib/stream.syms
	$(LD) -r $(LIB_STREAM_OBJS) $(PROTO_OBJS) -o $@.raw
	$(OBJCOPY) --keep-global-symbols=build/lib/stream.syms $@.raw $@
	rm -f $@.raw

build/librotulus.a: build/lib/rotulus_base.o build/lib/rotulus_io.o build/lib/rotulus_page.o build/lib/rotulus_stream.o
	rm -f $@
	$(AR) rcs $@ $^

build/rotulus.pc: Makefile VERSION | build/lib
	printf 'prefix=%s\nexec_prefix=$${prefix}\nlibdir=$${exec_prefix}/lib\nincludedir=$${prefix}/include\n\nName: rotulus\nDescription: Wayland screen capture stream, stitching engine, break marks, and streaming image writer\nVersion: $(VERSION)\nRequires.private: wayland-client libpng liblz4 titellus-convert\nLibs: -L$${libdir} -lrotulus\nLibs.private: -lm\nCflags: -I$${includedir}\n' '$(PREFIX)' > $@

build/proto/presentation-time.c build/proto/presentation-time-client-protocol.h &: $(WL_PROTO_DIR)/stable/presentation-time/presentation-time.xml | build/proto
	wayland-scanner client-header $< build/proto/presentation-time-client-protocol.h
	wayland-scanner private-code $< build/proto/presentation-time.c
build/proto/cursor-shape-v1.c build/proto/cursor-shape-v1-client-protocol.h &: $(WL_PROTO_DIR)/staging/cursor-shape/cursor-shape-v1.xml | build/proto
	wayland-scanner client-header $< build/proto/cursor-shape-v1-client-protocol.h
	wayland-scanner private-code $< build/proto/cursor-shape-v1.c
build/proto/tablet-v2.c: $(WL_PROTO_DIR)/stable/tablet/tablet-v2.xml | build/proto
	wayland-scanner private-code $< $@
build/proto/cursor-shape-v1.o: build/proto/cursor-shape-v1-client-protocol.h
build/proto/presentation-time.o: build/proto/presentation-time-client-protocol.h
$(SELECT_PROTO): %.o: %.c
	$(CC) $(CFLAGS_PROTO) -c $< -o $@

build/rotulus: $(call cli_objs,$(CLI_SRCS)) $(SELECT_PROTO) build/librotulus.a $(USH_ARCHIVES)
	$(CC) $(filter %.o %librotulus.a,$^) -o $@ $(CLI_LINK_LIBS)

build/rotulus.asan: $(call sanitized_objs,$(CLI_SRCS) $(LIB_SRCS)) $(SELECT_PROTO) $(PROTO_OBJS) $(USH_ARCHIVES)
	$(CLANG) -fsanitize=address,undefined $(filter %.o,$^) -o $@ $(CLI_LINK_LIBS)

build/stream:
	mkdir -p build/stream

build/stream/pattern_client: $(STREAM_CLIENT_HDRS) $(STREAM_CLIENT_OBJS) tests/stream/pattern_client.c tests/stream/pattern.h | build/stream
	$(CC) $(CFLAGS_STRICT) $(PKG_WL_CFLAGS) tests/stream/pattern_client.c $(STREAM_CLIENT_OBJS) -o $@ $(PKG_WL_LIBS) -lm

build/stream/test_fmt: src/screen_stream_fmt.c src/screen_stream_fmt.h src/overlay_geom.h tests/stream/test_fmt.c tests/work_count.h include/rotulus/rotulus.h | build/stream
	$(CC) $(CFLAGS_STRICT) $(PKG_WL_CFLAGS) src/screen_stream_fmt.c tests/stream/test_fmt.c -o $@ -lm
	$(CLANG) $(CFLAGS_SANITIZED) $(PKG_WL_CFLAGS) src/screen_stream_fmt.c tests/stream/test_fmt.c -o $@.asan -lm

POLL_TEST_SRCS = src/wayland_capture.c src/wayland_windows.c src/screen_stream_fmt.c src/image.c tests/stream/test_poll.c
build/stream/test_poll: $(PROTO_HDRS) $(PROTO_OBJS) $(POLL_TEST_SRCS) src/screen_stream.c src/wayland_capture_internal.h src/screen_stream_fmt.h $(PUBLIC_HDRS) | build/stream
	$(CLANG) $(CFLAGS_SANITIZED) $(PKG_PNG_CFLAGS) $(PKG_WL_CFLAGS) \
		$(POLL_TEST_SRCS) $(PROTO_OBJS) -o $@ $(PKG_PNG_LIBS) $(PKG_WL_LIBS) -lm

fmt-test: build/stream/test_fmt build/stream/test_poll
	./build/stream/test_fmt
	./build/stream/test_fmt.asan
	./build/stream/test_poll

build/stream/test_stream: $(PROTO_HDRS) $(PROTO_OBJS) src/wayland_capture.c src/wayland_windows.c src/screen_stream.c src/screen_stream_fmt.c src/image.c src/wayland_capture.h src/wayland_capture_internal.h src/screen_stream.h src/screen_stream_fmt.h tests/stream/test_stream.c tests/stream/pattern.h include/rotulus/rotulus.h | build/stream
	$(CC) $(CFLAGS_STRICT) $(PKG_PNG_CFLAGS) $(PKG_WL_CFLAGS) src/wayland_capture.c src/wayland_windows.c src/screen_stream.c src/screen_stream_fmt.c src/image.c tests/stream/test_stream.c $(PROTO_OBJS) -o $@ $(PKG_PNG_LIBS) $(PKG_WL_LIBS) -lm

build/e2e:
	mkdir -p build/e2e

build/e2e/scroll_client: $(STREAM_CLIENT_HDRS) $(STREAM_CLIENT_OBJS) tests/e2e/scroll_client.c | build/e2e
	$(CC) $(CFLAGS_STRICT) $(PKG_WL_CFLAGS) tests/e2e/scroll_client.c $(STREAM_CLIENT_OBJS) -o $@ $(PKG_WL_LIBS) -lm

# The command in nested desktops that no monitor shows. ONLY names some of them.
DESKTOP = python3 tests/e2e/desktop.py "$(NESTED_HYPRLAND)" $(ONLY)
.PHONY: desktop desktop-all desktop-speed
desktop desktop-all desktop-speed: build/rotulus build/shelf/rotulus build/shelf/receiver build/e2e/scroll_client build/stream/pattern_client build/stream/test_stream
desktop:
	$(DESKTOP)
desktop-all:
	$(DESKTOP) --all
desktop-speed:
	$(DESKTOP) --speed

STORE_WRAP = -Wl,--wrap=rot_session_now_ms,--wrap=lstat,--wrap=mkdir,--wrap=rename,--wrap=renameat2,--wrap=json_dumpfd
build/test_store: tests/test_store.c $(call cli_objs,$(CLI_UNIT_SRCS)) $(call sanitized_objs,$(CLI_UNIT_SRCS)) build/librotulus.a
	$(CC) $(CFLAGS_STRICT) $(ENGINE_CFLAGS) $(CLI_CFLAGS) $< $(call cli_objs,$(CLI_UNIT_SRCS)) build/librotulus.a \
		-o $@ $(ENGINE_LIBS) $(CLI_DEPS) $(STORE_WRAP) -lm -lpthread
	$(CLANG) $(CFLAGS_SANITIZED) $(ENGINE_CFLAGS) $(CLI_CFLAGS) $< $(call sanitized_objs,$(CLI_UNIT_SRCS)) build/librotulus.a \
		-o $@.asan $(ENGINE_LIBS) $(CLI_DEPS) $(STORE_WRAP) -lm -lpthread

build/test_rotulus: tests/test_rotulus.c $(call cli_objs,$(CLI_UNIT_SRCS)) build/librotulus.a
	$(CC) $(CFLAGS_STRICT) $(ENGINE_CFLAGS) $(CLI_CFLAGS) $^ -o $@ $(ENGINE_LIBS) $(CLI_DEPS) -lm -lpthread

build/test_rotulus_asan: tests/test_rotulus.c $(call sanitized_objs,$(CLI_UNIT_SRCS) $(ENGINE_SRCS) src/image.c)
	$(CLANG) $(CFLAGS_SANITIZED) $(ENGINE_CFLAGS) $(CLI_CFLAGS) $^ -o $@ $(ENGINE_LIBS) $(CLI_DEPS) -lm -lpthread

build/corpus_runner: tests/corpus_runner.c build/librotulus.a
	$(CC) $(CFLAGS_STRICT) $(ENGINE_CFLAGS) tests/corpus_runner.c build/librotulus.a \
		-o $@ $(ENGINE_LIBS) -lm -lpthread

core-test: build/test_rotulus build/rotulus build/test_store
	test "$$(./build/rotulus --version)" = "rotulus $(VERSION)"
	! LD_TRACE_LOADED_OBJECTS=1 ./build/rotulus | grep -E 'libcrypto|libsystemd'
	./build/test_rotulus
	./build/test_store

sanitized: build/test_rotulus_asan build/rotulus.asan build/test_store
	ROTULUS_BIN=./build/rotulus.asan ASAN_OPTIONS=detect_leaks=1 ./build/test_rotulus_asan
	ASAN_OPTIONS=detect_leaks=1 ./build/test_store.asan

corpus: build/corpus_runner
	./build/corpus_runner

lib-abi-test: build/librotulus.a build/rotulus.pc $(PROTO_HDRS) $(PROTO_OBJS) $(PUBLIC_HDRS)
	@mkdir -p build/abi
	@set -e; \
	printf '%s\n' $(ALL_PUBLIC_SYMS) | sort > build/abi/expected.syms; \
	nm -g --defined-only build/librotulus.a | awk 'NF == 3 { print $$3 }' | sort > build/abi/actual.syms; \
	diff -u build/abi/expected.syms build/abi/actual.syms; \
	if grep -iE 'umber|sdl3' build/rotulus.pc; then echo "FAIL: rotulus.pc mentions umber or sdl3"; exit 1; fi; \
	PKG_CONFIG_PATH=build:$(PKG_CONFIG_SEARCH) pkg-config --validate rotulus; \
	printf '#include <rotulus/rotulus.h>\n#include <rotulus/page.h>\n#include <rotulus/writer.h>\n#include <rotulus/mark.h>\n#include <rotulus/stream.h>\nint main(void) { rot_page *p = NULL; rot_page_live_info(p, NULL); rot_page_close(p); rot_wl_close(NULL); rot_strips_free(NULL); rot_marks_free(NULL); return rot_status_name(ROT_OK) == NULL; }\n' > build/abi/c11_check.c; \
	$(CC) -std=c11 -Wall -Wextra -Wpedantic -Wstrict-prototypes -Werror -Iinclude build/abi/c11_check.c build/librotulus.a -o build/abi/c11_check $(ENGINE_LIBS) $(PKG_WL_LIBS) -lm -lpthread; \
	./build/abi/c11_check; \
	cp build/abi/c11_check.c build/abi/cpp26_check.cc; \
	$(CXX) -std=c++26 -Wall -Wextra -Wpedantic -Werror -Iinclude build/abi/cpp26_check.cc build/librotulus.a -o build/abi/cpp26_check $(ENGINE_LIBS) $(PKG_WL_LIBS) -lm -lpthread; \
	./build/abi/cpp26_check; \
	printf '#include <rotulus/stream.h>\n#include <wayland-client.h>\n#include "xdg-output-unstable-v1-client-protocol.h"\n#include "wlr-screencopy-unstable-v1-client-protocol.h"\n#include "ext-image-copy-capture-v1-client-protocol.h"\n#include "color-management-v1-client-protocol.h"\nint main(void) { volatile const void *a = &zxdg_output_manager_v1_interface; volatile const void *b = &zwlr_screencopy_manager_v1_interface; volatile const void *c = &ext_image_copy_capture_manager_v1_interface; volatile const void *d = &wp_color_manager_v1_interface; rot_wl_close(NULL); rot_screen_stream_close(NULL); return (a && b && c && d) ? 0 : 1; }\n' > build/abi/wl_coexist.c; \
	$(CC) -std=c11 -Wall -Wextra -Wpedantic -Werror -Iinclude -isystem build/proto $(PKG_WL_CFLAGS) build/abi/wl_coexist.c $(PROTO_OBJS) build/librotulus.a -o build/abi/wl_coexist $(ENGINE_LIBS) $(PKG_WL_LIBS) -lm -lpthread; \
	./build/abi/wl_coexist; \
	printf '#include <rotulus/rotulus.h>\n#include <rotulus/writer.h>\n#include <rotulus/mark.h>\nint main(void) { rot_picture *pic = NULL; rot_row_source src = {0}; if (rot_picture_open("/nonexistent-rotulus-abi-test.png", &pic, &src) == ROT_OK) { rot_picture_close(pic); } rot_marks_free(NULL); return rot_status_name(ROT_ERR_NO_SPACE) == NULL; }\n' > build/abi/headless_check.c; \
	$(CC) -std=c11 -Wall -Wextra -Wpedantic -Werror -Wl,--gc-sections -Iinclude build/abi/headless_check.c build/librotulus.a -o build/abi/headless_check $(PKG_PNG_LIBS) $(PKG_TITELLUS_LIBS) -lm -lpthread; \
	./build/abi/headless_check; \
	echo "lib-abi-test: OK"

# Every check at once, as many at a time as there are processors, each with its output in one piece.
JOBS ?= $(shell nproc)
check:
	+$(MAKE) --no-print-directory -j$(JOBS) -Otarget check-all

.PHONY: check-all
check-all: build/rotulus build/librotulus.a build/rotulus.pc fmt-test core-test sanitized engine-test lib-abi-test corpus scenes-joins

install: WERROR =
install: build/rotulus build/librotulus.a build/rotulus.pc
	mkdir -p $(PREFIX)/bin $(PREFIX)/lib $(PREFIX)/lib/pkgconfig $(PREFIX)/include/rotulus
	install -Dm 0644 -t $(PREFIX)/share/doc/rotulus fonts/*-OFL.txt
	install -m 0755 build/rotulus $(PREFIX)/bin/rotulus
	install -m 0644 build/librotulus.a $(PREFIX)/lib/librotulus.a
	install -m 0644 include/rotulus/*.h $(PREFIX)/include/rotulus/
	printf 'prefix=%s\nexec_prefix=$${prefix}\nlibdir=$${exec_prefix}/lib\nincludedir=$${prefix}/include\n\nName: rotulus\nDescription: Wayland screen capture stream, stitching engine, break marks, and streaming image writer\nVersion: $(VERSION)\nRequires.private: wayland-client libpng liblz4 titellus-convert\nLibs: -L$${libdir} -lrotulus\nLibs.private: -lm\nCflags: -I$${includedir}\n' '$(PREFIX)' > $(PREFIX)/lib/pkgconfig/rotulus.pc
	chmod 0644 $(PREFIX)/lib/pkgconfig/rotulus.pc

clean:
	rm -rf build

.PHONY: providers provider-check provider-test accuracy provider-install
all: providers
check-all: provider-test text-test
install: provider-install

.PHONY: bench-text
bench-text: build/rotulus
	$(MAKE) -C providers all
	python3 tests/bench/text.py build $(BENCH_BASE:%=%/build)
.PHONY: text-test
text-test: build/rotulus build/rotulus.asan
	python3 tests/test_text.py build/rotulus
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 python3 tests/test_text.py build/rotulus.asan

.PHONY: actions-test
actions-test: build/rotulus build/rotulus.asan
	python3 tests/test_actions.py build/rotulus
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 python3 tests/test_actions.py build/rotulus.asan
check-all: actions-test

PKG_CONFIG ?= pkg-config
PROVIDER_MISSING := $(strip $(foreach module,jansson libarchive openssl,$(shell $(PKG_CONFIG) --exists $(module) || echo $(module))))
ifneq ($(PROVIDER_MISSING),)
providers provider-check provider-test provider-install accuracy: provider-deps
.PHONY: provider-deps
provider-deps:
	@echo "Skipping providers, missing pkg-config modules $(PROVIDER_MISSING)" >&2
	@test "$(ROTULUS_PROVIDERS_REQUIRED)" != 1
else
providers provider-check:
	$(MAKE) -C providers all

provider-test:
	$(MAKE) -C providers check

accuracy:
	$(MAKE) -C providers accuracy

provider-install:
	$(MAKE) -C providers install PREFIX="$(PREFIX)" WERROR="$(WERROR)"
endif

SHELF_UNIT_SRCS = tests/test_shelf.c src/shelf_socket.c src/shelf_layout.c src/shelf_draw.c src/shelf_moves.c src/shelf_images.c src/shelf_spines.c src/shelf_pills.c src/shelf_colour.c src/shelf_bits.c src/shelf_roll.c src/shelf_liquid.c src/shelf_water.c src/shelf_ground.c src/shelf_card.c \
	src/shelf_panel.c src/shelf_settings.c src/shelf_picker.c src/config.c src/actions.c providers/provider_client.c providers/wire.c
SHELF_TEST_LIBS = build/librotulus.a $(CLI_DEPS) $(ENGINE_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread
build/test_shelf: $(call cli_objs,$(SHELF_UNIT_SRCS)) $(call sanitized_objs,$(SHELF_UNIT_SRCS)) build/librotulus.a $(USH_ARCHIVES)
	$(CC) $(call cli_objs,$(SHELF_UNIT_SRCS)) $(SHELF_TEST_LIBS) -o $@
	$(CLANG) -fsanitize=address,undefined $(call sanitized_objs,$(SHELF_UNIT_SRCS)) $(SHELF_TEST_LIBS) -o $@.asan

.PHONY: shelf-test
shelf-test: build/test_shelf
	./build/test_shelf
	./build/test_shelf.asan

check-all: shelf-test

UMBER_SHELL_SOURCE ?= $(SIBLINGS)/umber-shell
build/shelf:
	mkdir -p $@

build/shelf/receiver: tests/e2e/shelf_receiver.c $(UMBER_SHELL_SOURCE)/tests/drag/test_drag.c $(USH_ARCHIVES) | build/shelf
	$(CC) $(CFLAGS_STRICT) $(PKG_WL_CFLAGS) $(PKG_USH_CFLAGS) -I$(UMBER_SHELL_SOURCE) $< -o $@ $(PKG_WL_LIBS) $(PKG_USH_LIBS) -lm -ldl -lpthread

build/shelf/rotulus: $(call cli_objs,$(CLI_SRCS) tests/e2e/shelf_probe.c) $(SELECT_PROTO) build/librotulus.a $(USH_ARCHIVES) | build/shelf
	$(CC) $(filter %.o %librotulus.a,$^) -o $@ $(CLI_LINK_LIBS) \
		-Wl,--wrap=rot_page_add,--wrap=ush_layer_cpu_target_draw,--wrap=rot_shelf_frame

# Every benchmark takes turns with the checkout that BENCH_BASE names, which has the same binaries built. BENCH_ROWS is
# an expression that selects rows.
.PHONY: bench
bench:
	for part in text png jxl scroll capture pile; do echo "== $$part"; $(MAKE) --no-print-directory bench-$$part || exit 1; done

BENCH_ROUNDS ?= 15
BENCH_CACHE ?= $(or $(XDG_CACHE_HOME),$(HOME)/.cache)
# Older checkouts need libjxl.
BENCH_LIBS = $(shell pkg-config --libs --silence-errors libjxl libjxl_threads)
BENCH_TREES = $(if $(BENCH_BASE),base=$(BENCH_BASE)) new=.
BENCH_DRAW_SRCS = tests/bench/bench.c tests/bench/pictures.c $(filter tests/scenes/content%.c tests/scenes/glyphs.c tests/scenes/draw_prim.c,$(SCENES_CORE_SRCS))

.PHONY: bench-png bench-jxl bench-scroll
bench-png bench-jxl bench-scroll: build/librotulus.a
	@mkdir -p build/bench
	@set -e; builds=; for tree in $(BENCH_TREES); do name=$${tree%%=*}; dir=$${tree#*=}; \
	$(CC) -std=c11 -O2 -I$$dir/include -I$$dir/src -I$$dir/providers -Itests/scenes -Itests/bench $(ENGINE_CFLAGS) $(CLI_CFLAGS) \
		tests/bench/$(@:bench-%=%).c $(BENCH_DRAW_SRCS) $$(printf "$$dir/%s " $(CLI_UNIT_SRCS)) $$dir/build/obj/src/screen_stream_fmt.o $$dir/build/librotulus.a \
		-o build/bench/$(@:bench-%=%)-$$name $(ENGINE_LIBS) $(BENCH_LIBS) $(CLI_DEPS) -lm -lpthread; \
	builds="$$builds $$name=build/bench/$(@:bench-%=%)-$$name"; done; \
	XDG_CACHE_HOME=$(BENCH_CACHE) python3 tests/bench/compare.py --rounds $(BENCH_ROUNDS) --rows '$(BENCH_ROWS)' $$builds

# BENCH is select, shelf or commands. The nested desktop shows on no monitor.
BENCH ?= select
OUTPUTS ?= 1
RUNS ?= 10
SCALE ?= 1
build/bench/capture:
	mkdir -p $@/bin $@/tests

build/bench/capture/run: tests/bench/capture_run.c | build/bench/capture
	$(CC) $(CFLAGS_STRICT) $< -o $@

build/bench/capture/probe.so: tests/bench/capture_probe.c | build/bench/capture
	$(CC) $(CFLAGS_STRICT) $(PKG_WL_CFLAGS) -fPIC -shared $< -o $@ $(PKG_WL_LIBS)

.PHONY: bench-capture
bench-capture: build/bench/capture/run build/bench/capture/probe.so build/shelf/rotulus build/e2e/scroll_client
	cp build/shelf/rotulus build/bench/capture/bin/new
	rm -f build/bench/capture/bin/base
	$(if $(BENCH_BASE),cp $(BENCH_BASE)/build/shelf/rotulus build/bench/capture/bin/base)
	cp build/e2e/scroll_client build/bench/capture/
	cp tests/bench/capture.py tests/e2e/snip.py tests/e2e/verify.py build/bench/capture/tests/
	NESTED_TIMEOUT=120 NESTED_SCALE=$(SCALE) $(NESTED_HYPRLAND) tests/bench/capture.sh build/bench/capture $(BENCH) $(OUTPUTS) $(RUNS)

build/bench:
	mkdir -p $@

build/bench/rotulus: $(call cli_objs,$(CLI_SRCS) tests/bench/pile_probe.c) $(SELECT_PROTO) build/librotulus.a $(USH_ARCHIVES) | build/bench
	$(CC) $(filter %.o %librotulus.a,$^) -o $@ $(CLI_LINK_LIBS) \
		-Wl,--wrap=poll,--wrap=ush_layer_cpu_target_draw,--wrap=rot_shelf_arrange

.PHONY: bench-pile
bench-pile: build/bench/rotulus build/e2e/scroll_client
	bash tests/bench/pile.sh "$(NESTED_HYPRLAND)" build/bench $(BENCH_BASE:%=%/build/bench/rotulus)
