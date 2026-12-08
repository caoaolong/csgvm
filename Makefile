CC ?= cc
CJSON_DIR := third_party/cJSON
CFLAGS ?= -std=c11 -Wall -Wextra -g -O0 -Iinclude -I$(CJSON_DIR)
LDFLAGS ?=

BUILD_DIR := build
OBJ_DIR := $(BUILD_DIR)/obj

COMMON_SRC := src/common/util.c src/ir/ir.c src/classfile/classfile.c src/compiler/codegen.c
CSGC_SRC := src/lexer/lexer.c src/compiler/compiler.c src/compiler/parser.c src/compiler/ast.c src/compiler/sema.c src/compiler/lower.c src/compiler/main.c src/compiler/ir_json.c src/compiler/ast_json.c $(CJSON_DIR)/cJSON.c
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
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# 头文件依赖：改 include/*.h 时自动重编受影响的 .o
DEPS := $(COMMON_OBJ:.o=.d) $(CSGC_OBJ:.o=.d) $(CSGV_OBJ:.o=.d) $(CSGP_OBJ:.o=.d)
-include $(DEPS)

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
	@sh tests/run.sh
	@sh tests/test_ir.sh
	@sh tests/test_ast.sh

clean:
	rm -rf $(BUILD_DIR)
