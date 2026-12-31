CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -g -O0
LDFLAGS ?=

BUILD_DIR := build

.PHONY: all csgc csgz csgv clean

all: csgc csgz csgv

csgc: $(BUILD_DIR)/csgc
csgz: $(BUILD_DIR)/csgz
csgv: $(BUILD_DIR)/csgv

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/csgc: src/csgc/main.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)

$(BUILD_DIR)/csgz: src/csgz/main.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)

MINIZ_SRCS := third_party/miniz/miniz.c third_party/miniz/miniz_tdef.c third_party/miniz/miniz_tinfl.c third_party/miniz/miniz_zip.c
MINIZ_HDRS := $(wildcard third_party/miniz/*.h)
CSGV_SRCS := src/csgv/main.c src/csgv/jar_file.c src/csgv/classfile.c src/csgv/opcode.c src/csgv/vm.c third_party/argparse/argparse.c $(MINIZ_SRCS)

$(BUILD_DIR)/csgv: $(CSGV_SRCS) $(MINIZ_HDRS) src/csgv/jar_file.h src/csgv/classfile.h src/csgv/opcode.h src/csgv/vm.h third_party/argparse/argparse.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Isrc/csgv -Ithird_party/argparse -Ithird_party/miniz $(CSGV_SRCS) -o $@ $(LDFLAGS)

clean:
	rm -rf $(BUILD_DIR)
