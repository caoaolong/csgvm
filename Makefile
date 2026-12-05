CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -g -O0 -Iinclude
LDFLAGS ?=

BUILD_DIR := build
OBJ_DIR := $(BUILD_DIR)/obj

COMMON_SRC := src/common/util.c src/classfile/classfile.c
CSGC_SRC := src/compiler/compiler.c src/compiler/main.c
CSGV_SRC := src/vm/vm.c src/vm/main.c

COMMON_OBJ := $(COMMON_SRC:%.c=$(OBJ_DIR)/%.o)
CSGC_OBJ := $(CSGC_SRC:%.c=$(OBJ_DIR)/%.o)
CSGV_OBJ := $(CSGV_SRC:%.c=$(OBJ_DIR)/%.o)

.PHONY: all test clean

all: $(BUILD_DIR)/csgc $(BUILD_DIR)/csgv

$(OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/csgc: $(COMMON_OBJ) $(CSGC_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/csgv: $(COMMON_OBJ) $(CSGV_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

clean:
	rm -rf $(BUILD_DIR)
