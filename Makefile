CC ?= cc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -D_CRT_SECURE_NO_WARNINGS -Iinclude
LDFLAGS ?=

ifeq ($(OS),Windows_NT)
EXE ?= .exe
endif
EXE ?=

BUILD := build
SRC_CORE := src/back/cgen.c src/back/tccrt.c $(BUILD)/tcc_blob.c \
            src/common.c src/diag.c src/platform.c src/encoding.c \
            src/ir/lir.c src/ir/verify.c src/ir/dump.c src/ir/opt.c \
            src/x64/encode.c src/x64/disasm.c src/x64/stubs.c src/x64/regalloc.c src/x64/isel.c src/x64/abi.c \
            src/obj/obj.c src/obj/coff.c src/obj/elf.c src/obj/read.c src/obj/inspect.c src/link/pe.c src/link/elf64.c \
            src/front/lexer.c src/front/parser.c src/front/lower.c src/front/front.c \
            src/runtime/minirt.c src/runtime/putrt.c src/demo/hello_pe.c src/demo/isel_pe.c src/demo/cinterop.c \
            src/cc/tcc_bridge.c
SRC_GTC := src/gtc.c
SRC_TEST := tests/unit/test_main.c

TCC_LIB := vendor/tinycc/libtcc.a
DEFS := -DGT_EMBED_TCC
ifeq ($(wildcard $(TCC_LIB)),)
DEFS += -DGT_NO_TCC
LIBS :=
else
DEFS += -DGT_HAVE_TCC -Ivendor/tinycc
LIBS := $(TCC_LIB)
ifeq ($(OS),Windows_NT)
LIBS += -luser32 -lgdi32
else
LIBS += -ldl -lm
endif
endif

.PHONY: all test clean

all: $(BUILD)/gtc$(EXE) $(BUILD)/gtc_unit_tests$(EXE)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/tcc_blob.c: tools/gen_blob.c tools/gen_tcc_blob.sh | $(BUILD)
	bash tools/gen_tcc_blob.sh

$(BUILD)/gtc$(EXE): $(SRC_GTC) $(SRC_CORE) | $(BUILD)
	$(CC) $(CFLAGS) $(DEFS) -o $@ $(SRC_GTC) $(SRC_CORE) $(LIBS) $(LDFLAGS)

$(BUILD)/gtc_unit_tests$(EXE): $(SRC_TEST) $(SRC_CORE) | $(BUILD)
	$(CC) $(CFLAGS) $(DEFS) -o $@ $(SRC_TEST) $(SRC_CORE) $(LIBS) $(LDFLAGS)

test: $(BUILD)/gtc_unit_tests$(EXE)
	./$(BUILD)/gtc_unit_tests$(EXE)

clean:
	rm -rf $(BUILD)
