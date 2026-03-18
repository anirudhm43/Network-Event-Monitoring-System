# =============================================================================
# Makefile – Network Event Monitoring System
# =============================================================================
# Usage:
#   make          – build server and client binaries into ./bin/
#   make clean    – remove all compiled output
#
# Compiler flags explained:
#   -Wall -Wextra  : enable all common + extra warnings (good practice)
#   -O2            : optimisation level 2 (fast without sacrificing debuggability)
#   -std=c99       : use the C99 standard (for // comments, stdint.h, etc.)
#   -D_POSIX_C_SOURCE=200112L : expose POSIX.1-2001 APIs (nanosleep, localtime_r)
# =============================================================================

CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -std=c99 -D_POSIX_C_SOURCE=200112L

BIN_DIR = bin
SRC_DIR = src

# Default target: build both binaries.
all: $(BIN_DIR)/server $(BIN_DIR)/client

# Create the output directory (order-only prerequisite: the | means
# make won't re-run the recipe just because the directory timestamp changed).
$(BIN_DIR):
	mkdir -p $(BIN_DIR)

# Server binary.  Depends on its source and the shared header.
$(BIN_DIR)/server: $(SRC_DIR)/server.c $(SRC_DIR)/common.h | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(SRC_DIR)/server.c

# Client binary.
$(BIN_DIR)/client: $(SRC_DIR)/client.c $(SRC_DIR)/common.h | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(SRC_DIR)/client.c

# Remove all build artefacts.
clean:
	rm -rf $(BIN_DIR)

# .PHONY tells make these targets are not real files, so it always runs them.
.PHONY: all clean
