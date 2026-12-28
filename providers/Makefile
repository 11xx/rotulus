PREFIX ?= $(HOME)/.local
OUT ?= ../build/providers
CC ?= cc
WARN = -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wstrict-prototypes -Wmissing-prototypes \
       -Wmissing-variable-declarations -Wvla -Wundef -Wcast-qual -Wwrite-strings -Wformat=2 -Wimplicit-fallthrough
WERROR ?= -Werror
FLAGS = -std=c11 -O2 $(SPEED) -g $(WARN) $(WERROR) $(CFLAGS) -isystem vendor -I.
LIBS = -ljansson -lcrypto -lpng -lm -pthread
HEADERS = $(wildcard *.h)
SERVER = serve.c wire.c
CLIENT = provider_client.c wire.c
PROGRAMS = $(OUT)/ppocr $(OUT)/tesseract $(OUT)/provider-check
.PHONY: all check install accuracy
all: $(PROGRAMS)
$(OUT):
	mkdir -p "$@"
# The loops over pixels and probabilities need the full vectorizer.
$(OUT)/ppocr $(OUT)/test_ppocr $(OUT)/test_parts: SPEED = -O3
$(OUT)/ppocr: assets.c ppocr.c inference.c $(SERVER) $(HEADERS) vendor/onnxruntime_c_api.h | $(OUT)
	$(CC) $(FLAGS) $(filter %.c,$^) -o $@ $(LIBS) -larchive -ldl
$(OUT)/tesseract: tesseract.c $(SERVER) $(HEADERS) | $(OUT)
	$(CC) $(FLAGS) $(filter %.c,$^) -o $@ $(LIBS)
$(OUT)/provider-check: check.c $(CLIENT) $(HEADERS) | $(OUT)
	$(CC) $(FLAGS) $(filter %.c,$^) -o $@ $(LIBS)
$(OUT)/test_client: LIBS += -Wl,--wrap=getgrgid -Wl,--wrap=getpwent
$(OUT)/test_client: tests/test_client.c $(CLIENT) $(HEADERS) | $(OUT)
	$(CC) $(FLAGS) $(filter %.c,$^) -o $@ $(LIBS)
.PHONY: offline manifests
offline: all $(OUT)/test_client
	$(CXX) -std=c++26 -Wall -Wextra -Werror -fsyntax-only -x c++ provider_client.h
	python3 tests/offline.py $(OUT)
check: offline
	$(MAKE) offline OUT=$(OUT)/asan CC=clang CFLAGS="-Wcomma -O1 -fsanitize=address,undefined -fno-omit-frame-pointer"
manifests: $(PROGRAMS)
	install -d -m 0755 "$(PREFIX)/share/ai/providers"
	set -e; for tool in ppocr tesseract; do \
		dest="$(PREFIX)/share/ai/providers/$$tool.json"; \
		$(OUT)/$$tool --manifest "$(PREFIX)/lib/rotulus/$$tool" > "$$dest.new"; \
		chmod 644 "$$dest.new"; mv "$$dest.new" "$$dest"; \
	done
install: all
	install -d -m 0755 "$(PREFIX)/lib/rotulus"
	install -m 755 $(PROGRAMS) "$(PREFIX)/lib/rotulus/"
	$(MAKE) manifests
accuracy: $(OUT)/ppocr
	bash tests/accuracy.sh $(abspath $(OUT)/ppocr)
offline: $(OUT)/test_tesseract $(OUT)/test_ppocr parts
.PHONY: parts
parts: $(OUT)/test_parts
	cd $(OUT) && ./test_parts
$(OUT)/test_parts: tests/test_parts.c assets.c inference.c wire.c $(HEADERS) | $(OUT)
	$(CC) $(FLAGS) -Wno-missing-prototypes -Wl,--wrap=wire_hash tests/test_parts.c wire.c -o $@ $(LIBS) -larchive -ldl
$(OUT)/test_tesseract: tesseract.c $(SERVER) $(HEADERS) | $(OUT)
	$(CC) $(FLAGS) -DTESSERACT='"$(abspath tests/fake_tesseract.py)"' $(filter %.c,$^) -o $@ $(LIBS)
$(OUT)/test_ppocr: assets.c ppocr.c inference.c $(SERVER) $(HEADERS) vendor/onnxruntime_c_api.h | $(OUT)
	$(CC) $(FLAGS) -DPPOCR_CURL='"$(abspath tests/fake_curl.py)"' $(filter %.c,$^) -o $@ $(LIBS) -larchive -ldl
