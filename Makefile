CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -g -O0 -Iinclude
LDFLAGS ?=

BUILD_DIR := build
OBJ_DIR := $(BUILD_DIR)/obj

COMMON_SRC := src/common/util.c src/classfile/classfile.c src/compiler/codegen.c
CSGC_SRC := src/compiler/compiler.c src/compiler/parser.c src/compiler/main.c
CSGV_SRC := src/vm/vm.c src/vm/main.c
CSGP_SRC := src/csgp/csgp.c src/csgp/main.c

COMMON_OBJ := $(COMMON_SRC:%.c=$(OBJ_DIR)/%.o)
CSGC_OBJ := $(CSGC_SRC:%.c=$(OBJ_DIR)/%.o)
CSGV_OBJ := $(CSGV_SRC:%.c=$(OBJ_DIR)/%.o)
CSGP_OBJ := $(CSGP_SRC:%.c=$(OBJ_DIR)/%.o)

.PHONY: all csgc csgv csgp test clean

all: $(BUILD_DIR)/csgc $(BUILD_DIR)/csgv $(BUILD_DIR)/csgp

csgc: $(BUILD_DIR)/csgc
csgv: $(BUILD_DIR)/csgv
csgp: $(BUILD_DIR)/csgp

$(OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/csgc: $(COMMON_OBJ) $(CSGC_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/csgv: $(COMMON_OBJ) $(CSGV_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/csgp: $(COMMON_OBJ) $(CSGP_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

test: all
	./$(BUILD_DIR)/csgc tests/Main.java -o $(BUILD_DIR)/Main.class
	./$(BUILD_DIR)/csgv $(BUILD_DIR)/Main.class
	./$(BUILD_DIR)/csgp $(BUILD_DIR)/Main.class
	./$(BUILD_DIR)/csgc tests/expr.java -o $(BUILD_DIR)/Expr.class
	@./$(BUILD_DIR)/csgv $(BUILD_DIR)/Expr.class > $(BUILD_DIR)/expr.out
	@printf '9\n8\n' > $(BUILD_DIR)/expr.expected
	@diff -u $(BUILD_DIR)/expr.expected $(BUILD_DIR)/expr.out
	./$(BUILD_DIR)/csgp $(BUILD_DIR)/Expr.class -c

clean:
	rm -rf $(BUILD_DIR)
