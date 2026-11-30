# dpicore - portable C11 DPI-bypass engine
#
# Targets:
#   make            build the static library
#   make test       build + run the full test suite (normal build)
#   make asan       build + run under ASan+UBSan (leak detection on)
#   make clean
#
# Works on Linux (poll backend) and macOS (kqueue backend).
# All sources are LF-only and compiled as C11.

CC      ?= clang
CSTD    := -std=c11
WARN    := -Wall -Wextra -Werror
DEFS    := -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 $(EXTRA_DEFS)
INCS    := -Iinclude -Isrc -I../tests
OPT     ?= -O2 -g
SAN     ?=
BUILD   ?= build
ROOT    := ..
PTHREAD := -pthread

CFLAGS_ALL := $(CSTD) $(WARN) $(DEFS) $(INCS) $(OPT) $(SAN)
LDFLAGS_ALL := $(PTHREAD) $(SAN)

LIB     := $(BUILD)/libdpicore.a
TESTBIN := $(BUILD)/dpicore_tests

CORE_SRC := $(wildcard src/*.c)
TEST_SRC := $(wildcard $(ROOT)/tests/*.c)
HDRS     := $(wildcard include/*.h src/*.h $(ROOT)/tests/*.h)

MOCK_DEF := -DMOCK_SERVER_PATH='"$(abspath $(ROOT)/tests/mock_server.py)"'

.PHONY: all lib test asan clean

all: lib

lib: $(LIB)

$(LIB): $(CORE_SRC) $(HDRS)
	@mkdir -p $(BUILD)/obj
	@set -e; for f in $(CORE_SRC); do \
		o=$(BUILD)/obj/$$(basename $$f .c).o; \
		echo "  CC  $$f"; \
		$(CC) $(CFLAGS_ALL) -c $$f -o $$o; \
	done
	@echo "  AR  $@"
	@$(AR) rcs $@ $(BUILD)/obj/*.o

$(TESTBIN): $(CORE_SRC) $(TEST_SRC) $(HDRS)
	@mkdir -p $(BUILD)
	@echo "  LD  $@"
	@$(CC) $(CFLAGS_ALL) $(MOCK_DEF) -o $@ $(CORE_SRC) $(TEST_SRC) $(LDFLAGS_ALL)

# Detect OS for ASan leak detection (Linux only)
UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Linux)
  ASAN_LEAK_OPT := detect_leaks=1:
else
  ASAN_LEAK_OPT :=
endif

test: $(TESTBIN)
	@echo "== running dpicore tests =="
	@cd $(ROOT) && ASAN_OPTIONS=$(ASAN_LEAK_OPT)abort_on_error=1:strict_string_checks=1 \
		UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
		./core/$(TESTBIN)

asan:
	@$(MAKE) --no-print-directory BUILD=build/asan OPT="-O1 -g -fno-omit-frame-pointer" \
		SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" test

clean:
	@rm -rf build
