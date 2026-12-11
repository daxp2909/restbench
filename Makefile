# restbench — build file
#
# Two builds from one source tree:
#
#   make host        build for your workstation (Linux/WSL/macOS) and run tests
#   make target      build for QNX 8.0 with qcc          (on the QEMU guest)
#
# The host build exists so the scheduler, protection rules, fault injection and
# DUT can all be developed and tested without an SDP install. The target build
# is the same code, compiled by qcc against the QNX headers.

# ---------------------------------------------------------------- configuration

QNX_TARGET_ARCH ?= gcc_ntox86_64
QNX_CC          ?= qcc -V$(QNX_TARGET_ARCH)
CC_HOST         ?= cc

CFLAGS_COMMON  := -std=c11 -O2 -Wall -Wextra -Wpedantic
CFLAGS_HOST    := $(CFLAGS_COMMON) -pthread -D_GNU_SOURCE
LDFLAGS_HOST   := -pthread -lrt
LDFLAGS_TARGET := -lsocket

BUILD := build

# ---------------------------------------------------------------------- sources

RB_CORE := src/restbusd/protection.c \
           src/restbusd/state.c     \
           src/restbusd/sched.c     \
           src/restbusd/report.c    \
           src/restbusd/can_virtual.c \
           src/restbusd/can_libcan.c

RB_MAIN := src/restbusd/main.c
DUT_MAIN := src/dut/dut.c

# ------------------------------------------------------------------ host targets

.PHONY: all host target clean test test-all test-integration dbc fault-matrix evidence help

all: help

help:
	@echo "restbench build"
	@echo "  make host          build restbusd + dut + tests for this workstation"
	@echo "  make test          run the C protection tests"
	@echo "  make test-py       run the Python reference tests"
	@echo "  make test-integration  run the fault matrix as a pass/fail test"
	@echo "  make test-all      run every test suite"
	@echo "  make fault-matrix  run all five fault scenarios and print evidence"
	@echo "  make target        build for QNX 8.0 (run this on the QEMU guest)"
	@echo "  make dbc           regenerate src/restbusd/frames.h from the DBC"
	@echo "  make clean         remove build artefacts"

host: $(BUILD)/restbusd $(BUILD)/dut $(BUILD)/host_test

$(BUILD):
	@mkdir -p $(BUILD)

$(BUILD)/restbusd: $(RB_CORE) $(RB_MAIN) | $(BUILD)
	$(CC_HOST) $(CFLAGS_HOST) -o $@ $(RB_CORE) $(RB_MAIN) $(LDFLAGS_HOST)

$(BUILD)/dut: src/dut/dut.c src/restbusd/protection.c src/restbusd/can_virtual.c | $(BUILD)
	$(CC_HOST) $(CFLAGS_HOST) -o $@ src/dut/dut.c \
	    src/restbusd/protection.c src/restbusd/can_virtual.c $(LDFLAGS_HOST)

$(BUILD)/host_test: src/restbusd/host_test.c src/restbusd/protection.c | $(BUILD)
	$(CC_HOST) $(CFLAGS_COMMON) -o $@ src/restbusd/host_test.c \
	    src/restbusd/protection.c

test: $(BUILD)/host_test
	@echo "== C protection tests =="
	@$(BUILD)/host_test

test-py:
	@echo "== Python reference tests =="
	@python3 host/restctl.py selftest

test-integration: host
	@python3 tests/test_integration.py

test-all: test test-py test-integration
	@echo ""
	@echo "all suites passed"

fault-matrix: host
	@sh scripts/fault_matrix.sh

evidence: fault-matrix

dbc:
	python3 tools/gen_frames.py

# ----------------------------------------------------------------- QNX targets

# Run these ON the QEMU guest, with QNX SDP 8.0 sourced:
#     source ~/qnx800/qnxsdp-env.sh
target: $(BUILD)/restbusd_target $(BUILD)/dut_target

$(BUILD)/restbusd_target: $(RB_CORE) $(RB_MAIN) | $(BUILD)
	$(QNX_CC) $(CFLAGS_COMMON) -o $@ $(RB_CORE) $(RB_MAIN) $(LDFLAGS_TARGET)

$(BUILD)/dut_target: src/dut/dut.c src/restbusd/protection.c src/restbusd/can_virtual.c | $(BUILD)
	$(QNX_CC) $(CFLAGS_COMMON) -o $@ src/dut/dut.c \
	    src/restbusd/protection.c src/restbusd/can_virtual.c

clean:
	rm -rf $(BUILD)
	rm -f /dev/shm/restbench_bus
