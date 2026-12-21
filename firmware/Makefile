# MSP430Prog ATmega16U2 USB bridge firmware
#
#   make            build build/msp430prog_16u2.elf and .hex
#   make size       print flash/RAM usage and enforce the Mega 2560 budget
#   make clean      remove build/
#   make flash-isp  program through the 16U2 6-pin ICSP header (avrdude)
#   make flash-dfu  program through the stock Atmel DFU bootloader
#   make host-tests run the native protocol / mode-selector / ring tests
#
# Toolchain: avr-gcc with -mmcu=atmega16u2 support (avr-gcc 7.3 from
# PlatformIO's toolchain-atmelavr package works).  Either put avr-gcc on
# PATH or pass TOOLCHAIN_DIR=/path/to/toolchain-atmelavr/bin, e.g.
#   make TOOLCHAIN_DIR=C:/Users/me/.platformio/packages/toolchain-atmelavr/bin
#
# Programming over ICSP (default: USBasp):
#   make flash-isp ISP_PROG=usbasp ISP_PORT=usb
#   make flash-isp ISP_PROG=stk500v1 ISP_PORT=COM5 ISP_BAUD=19200  (Arduino as ISP)
# The recipe uses avrdude -D (no chip erase) so the stock 4 KiB DFU
# bootloader at 0x3000-0x3FFF is preserved; fuses are never written.
#
# Programming over DFU (16U2 RESET shorted to GND, 03EB:2FEF):
#   make flash-dfu DFU_PROGRAMMER=dfu-programmer

MCU := atmega16u2
F_CPU := 16000000UL
BUILD := build
OBJ := $(BUILD)/obj
TARGET := $(BUILD)/msp430prog_16u2

ifneq ($(TOOLCHAIN_DIR),)
  AVR_GCC := $(TOOLCHAIN_DIR)/avr-gcc
  AVR_OBJCOPY := $(TOOLCHAIN_DIR)/avr-objcopy
  AVR_SIZE := $(TOOLCHAIN_DIR)/avr-size
else
  AVR_GCC ?= avr-gcc
  AVR_OBJCOPY ?= avr-objcopy
  AVR_SIZE ?= avr-size
endif

PYTHON ?= python
ISP_PROG ?= usbasp
ISP_PORT ?= usb
ISP_BAUD ?= 115200
AVRDUDE ?= avrdude
DFU_PROGRAMMER ?= dfu-programmer

ifeq ($(OS),Windows_NT)
  MKDIR_OBJ = if not exist "$(OBJ)" mkdir "$(OBJ)"
  RMDIR_BUILD = if exist "$(BUILD)" rmdir /S /Q "$(BUILD)"
else
  MKDIR_OBJ = mkdir -p "$(OBJ)"
  RMDIR_BUILD = rm -rf "$(BUILD)"
endif

CFLAGS := -mmcu=$(MCU) -DF_CPU=$(F_CPU) -Os -std=c11 -Wall -Wextra -Werror \
          -ffunction-sections -fdata-sections -fno-strict-aliasing -Isrc
LDFLAGS := -mmcu=$(MCU) -Wl,--gc-sections -Wl,-Map=$(TARGET).map

SRCS := \
	src/main.c \
	src/avr_usb.c \
	src/avr_uart.c \
	src/usb_cdc_proto.c \
	src/mode_sel.c \
	src/ring.c \
	src/descriptors.c

OBJS := $(addprefix $(OBJ)/,$(notdir $(SRCS:.c=.o)))
HDRS := $(wildcard src/*.h)

.PHONY: all size clean flash-isp flash-dfu host-tests

# Build the image and enforce the flash/RAM budget by default.
all: $(TARGET).hex size

$(OBJ)/%.o: src/%.c $(HDRS)
	@$(MKDIR_OBJ)
	$(AVR_GCC) $(CFLAGS) -c $< -o $@

$(TARGET).elf: $(OBJS)
	$(AVR_GCC) $(LDFLAGS) $(OBJS) -o $@

$(TARGET).hex: $(TARGET).elf
	$(AVR_OBJCOPY) -O ihex -R .eeprom $< $@

size: $(TARGET).elf
	@$(AVR_SIZE) --format=avr --mcu=$(MCU) $(TARGET).elf
	@$(PYTHON) tools/check_size.py "$(AVR_SIZE)" "$(TARGET).elf"

flash-isp: $(TARGET).hex
	$(AVRDUDE) -c $(ISP_PROG) -p $(MCU) -P $(ISP_PORT) -b $(ISP_BAUD) -D -U flash:w:$(TARGET).hex:i

flash-dfu: $(TARGET).hex
	$(DFU_PROGRAMMER) atmega16u2 erase
	$(DFU_PROGRAMMER) atmega16u2 flash $(TARGET).hex
	$(DFU_PROGRAMMER) atmega16u2 reset

host-tests:
	$(MAKE) -C ../host-tests

clean:
	@$(RMDIR_BUILD)
