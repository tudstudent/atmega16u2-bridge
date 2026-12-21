# Native host tests for the MSP430Prog ATmega16U2 USB bridge firmware.
#
#   make          build and run test_usb_cdc and the static descriptor check
#   make check    same as make
#   make static   run only the static descriptor layout check
#   make clean    remove build/
#
# Only portable firmware sources are compiled here; the AVR register layer
# (main.c, avr_usb.c, avr_uart.c) is not part of the host build.

CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O1 -g
FW_DIR := ../firmware/src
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
FW_HDRS := $(wildcard $(FW_DIR)/*.h)
TEST_SRC := test_usb_cdc.c
BIN := $(BUILD)/host_tests_16u2$(EXE)

.PHONY: all check static clean

all: static $(BIN)
	@"$(BIN)"

check: all

static: test_descriptors_static.py
	@$(PYTHON) test_descriptors_static.py

$(BIN): $(FW_SRCS) $(FW_HDRS) $(TEST_SRC)
	@$(MKDIR_BUILD)
	$(CC) $(CFLAGS) -I$(FW_DIR) $(FW_SRCS) $(TEST_SRC) -o $@

clean:
	@$(RMDIR_BUILD)
