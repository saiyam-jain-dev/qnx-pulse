ARCH ?= x86_64
QCC ?= qcc
HOST_CC ?= gcc
CFLAGS_COMMON = -std=c11 -O2 -Wall -Wextra -Werror -Iinclude
QNX_CFLAGS = -Vgcc_nto$(ARCH) $(CFLAGS_COMMON) -D_QNX_SOURCE

BUILD_DIR = build
QNX_DIR = $(BUILD_DIR)/qnx-$(ARCH)
HOST_DIR = $(BUILD_DIR)/host

CORE_SRC = src/pulseguard_core.c src/telemetry_bridge.c

.PHONY: all target-qnx host-sim test clean

all: host-sim test

target-qnx:
	mkdir -p $(QNX_DIR)
	$(QCC) $(QNX_CFLAGS) -o $(QNX_DIR)/pulseguard_resmgr \
		$(CORE_SRC) src/pulseguard_resmgr.c -lsocket
	$(QCC) $(QNX_CFLAGS) -o $(QNX_DIR)/worker_sim \
		src/worker_sim.c -lsocket

host-sim:
	mkdir -p $(HOST_DIR)
	$(HOST_CC) $(CFLAGS_COMMON) -pthread -o $(HOST_DIR)/pulseguard_resmgr \
		$(CORE_SRC) src/pulseguard_resmgr.c
	$(HOST_CC) $(CFLAGS_COMMON) -pthread -o $(HOST_DIR)/worker_sim \
		src/worker_sim.c

test:
	mkdir -p $(HOST_DIR)
	$(HOST_CC) $(CFLAGS_COMMON) -pthread -o $(HOST_DIR)/test_pulseguard \
		$(CORE_SRC) tests/test_pulseguard.c
	./$(HOST_DIR)/test_pulseguard

clean:
	rm -rf $(BUILD_DIR)
