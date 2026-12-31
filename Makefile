CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -g -O2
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

$(BUILD_DIR)/csgv: src/csgv/main.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)

clean:
	rm -rf $(BUILD_DIR)
