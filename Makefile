# =============================================================================
# Makefile – Network Event Monitoring System
# =============================================================================
# Usage:
#   make          – build server and client binaries into ./bin/
#   make clean    – remove all compiled output
#
# Compiler flags:
#   -Wall -Wextra          : enable all common + extra warnings
#   -O2                    : optimisation level 2
#   -std=c99               : C99 standard (stdint.h, // comments, etc.)
#   -D_POSIX_C_SOURCE=...  : expose POSIX APIs (nanosleep, localtime_r, pthread)
#
# Server links -lpthread for the HTTP dashboard thread.
# =============================================================================

CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -std=c99 -D_POSIX_C_SOURCE=200112L

BIN_DIR = bin
SRC_DIR = src

all: $(BIN_DIR)/server $(BIN_DIR)/client

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

# Server now uses pthreads for the HTTP dashboard — link with -lpthread
$(BIN_DIR)/server: $(SRC_DIR)/server.c $(SRC_DIR)/common.h | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(SRC_DIR)/server.c -lpthread

# Client is unchanged — no extra libraries needed
$(BIN_DIR)/client: $(SRC_DIR)/client.c $(SRC_DIR)/common.h | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(SRC_DIR)/client.c

clean:
	rm -f $(BIN_DIR)/server $(BIN_DIR)/client

.PHONY: all clean
