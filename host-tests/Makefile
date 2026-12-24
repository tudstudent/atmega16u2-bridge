# Native host tests for the MSP430Prog ATmega16U2 USB bridge firmware.
#
#   make          build and run test_usb_cdc, the AVR HAL simulation tests
#                 and the static descriptor check
#   make check    same as make
#   make static   run only the static descriptor layout check
#   make clean    remove build/
#
# test_usb_cdc links only the portable firmware sources (ring, mode_sel,
# descriptors, usb_cdc_proto).  test_avr_hal additionally compiles the real
# avr_usb.c and avr_uart.c against host-tests/stubs/avr/*.h and the bounded
# SFR/FIFO model in avr_sim.c.  That simulation checks register sequences and
# state transitions (PLL/CFGOK failure, UDINT race handling, SET_ADDRESS
# sequencing, OVERFI, halt/toggle/FIFO ordering, UART apply/TX/ISR latching)
# and does not claim silicon timing/electrical correctness.
#
# Bench-only paths not simulated here (documented for T23/E02/E03/E07):
# main.c Timer0 init order, activity-before-tick and flush-before-bulk loop
# ordering, LED timing, asynchronous ISR/main concurrency, USB transceiver/
# bus-reset/toggle behavior, DPRAM allocation physics, PLL lock timing,
# USART baud accuracy/TXC timing and host enumeration.

CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O1 -g
FW_DIR := ../firmware/src
STUB_DIR := stubs
BUILD := build
PYTHON ?= python

ifeq ($(OS),Windows_NT)
  EXE := .exe
  MKDIR_BUILD = if not exist "$(BUILD)" mkdir "$(BUILD)"
  RMDIR_BUILD = if exist "$(BUILD)" rmdir /S /Q "$(BUILD)"
else
  EXE :=
  MKDIR_BUILD = mkdir -p "$(BUILD)"
  RMDIR_BUILD = rm -rf "$(BUILD)"
endif

FW_SRCS := \
	$(FW_DIR)/ring.c \
	$(FW_DIR)/mode_sel.c \
	$(FW_DIR)/descriptors.c \
	$(FW_DIR)/usb_cdc_proto.c
FW_AVR_SRCS := $(FW_SRCS) $(FW_DIR)/avr_usb.c $(FW_DIR)/avr_uart.c
FW_HDRS := $(wildcard $(FW_DIR)/*.h)
STUB_HDRS := $(wildcard $(STUB_DIR)/avr/*.h $(STUB_DIR)/util/*.h) avr_sim.h
TEST_SRC := test_usb_cdc.c
HAL_TEST_SRC := test_avr_hal.c
SIM_SRC := avr_sim.c
BIN := $(BUILD)/host_tests_16u2$(EXE)
HAL_BIN := $(BUILD)/host_avr_hal_tests$(EXE)

.PHONY: all check static clean

all: static $(BIN) $(HAL_BIN)
	@"$(BIN)"
	@"$(HAL_BIN)"

check: all

static: test_descriptors_static.py
	@$(PYTHON) test_descriptors_static.py

$(BIN): $(FW_SRCS) $(FW_HDRS) $(TEST_SRC)
	@$(MKDIR_BUILD)
	$(CC) $(CFLAGS) -I$(FW_DIR) $(FW_SRCS) $(TEST_SRC) -o $@

$(HAL_BIN): $(FW_AVR_SRCS) $(FW_HDRS) $(STUB_HDRS) $(SIM_SRC) $(HAL_TEST_SRC)
	@$(MKDIR_BUILD)
	$(CC) $(CFLAGS) -I$(STUB_DIR) -I$(FW_DIR) $(FW_AVR_SRCS) $(SIM_SRC) $(HAL_TEST_SRC) -o $@

clean:
	@$(RMDIR_BUILD)
