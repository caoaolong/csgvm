CC ?= cc
CJSON_DIR := third_party/cJSON
CFLAGS ?= -std=c11 -Wall -Wextra -g -O2 -Iinclude -I$(CJSON_DIR)
LDFLAGS ?=

BUILD_DIR := build
OBJ_DIR := $(BUILD_DIR)/obj

# 按目录扫描源文件；codegen 属于三端共用，从 CSGC 中排除以免重复链接
COMMON_SRC := $(wildcard src/common/*.c) \
              $(wildcard src/ir/*.c) \
              $(wildcard src/classfile/*.c) \
              src/compiler/codegen.c
CSGC_SRC := $(wildcard src/lexer/*.c) \
            $(filter-out src/compiler/codegen.c,$(wildcard src/compiler/*.c)) \
            $(CJSON_DIR)/cJSON.c
CSGV_SRC := $(wildcard src/vm/*.c)
CSGP_SRC := $(wildcard src/csgp/*.c)

COMMON_OBJ := $(COMMON_SRC:%.c=$(OBJ_DIR)/%.o)
CSGC_OBJ := $(CSGC_SRC:%.c=$(OBJ_DIR)/%.o)
CSGV_OBJ := $(CSGV_SRC:%.c=$(OBJ_DIR)/%.o)
CSGP_OBJ := $(CSGP_SRC:%.c=$(OBJ_DIR)/%.o)

.PHONY: all csgc csgv csgp test test-p1 smoke csit springboot clean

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
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS) -lm -lws2_32 -lwinmm

$(BUILD_DIR)/csgp: $(COMMON_OBJ) $(CSGP_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

# 测试驱动：PowerShell 脚本，全量跑 tests/cases；smoke 为 javac↔csgv / csgc↔java
POWERSHELL ?= powershell.exe

test-p1: all
	@$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tests/p1-parse.ps1

test: all
	@$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tests/test.ps1
	@$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tests/smoke.ps1
	@$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tests/p1-parse.ps1
	@$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tests/csit.ps1

smoke: all
	@$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tests/smoke.ps1

csit: all
	@$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tests/csit.ps1

# P4：Spring Boot 3.0.13 核心模块批编译复现与度量（需先准备 java/ 与 build/deps）
springboot: all
	@$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File scripts/p4-springboot.ps1

clean:
	rm -rf $(BUILD_DIR)
