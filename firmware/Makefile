# Standalone ATmega16U2 USB bridge firmware
#
#   make            build build/atmega16u2_bridge.elf and .hex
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
#
# Board profile / build overrides (defaults live in src/board_profile.h):
#   make EXTRA_CFLAGS="-DMSP430PROG_USB_BCD_DEVICE=0x0101u"
#   make CPPFLAGS="-DMSP430PROG_USB_VID=0x1209u -DMSP430PROG_USB_PID=0x4301u"
#   make BOARD_PROFILE=path/to/my_board.h
#   make clean && make USB_PROFILE=msp430prog   # legacy MSP430Prog identity
#   make clean && make USB_PROFILE=atmegaprog   # ATmegaProg identity
# BOARD_PROFILE and USB_PROFILE (profiles/$(USB_PROFILE).h) are force-included
# before src/board_profile.h; their #ifndef-guarded definitions take precedence
# and missing macros fall back to the Mega 2560 defaults / neutral ATmega16U2
# USB identity.  If both are given, BOARD_PROFILE is included first and wins
# for any macro it defines.  A missing profile file fails immediately with an
# error.  The profile headers are build dependencies, and switching profiles
# requires "make clean" (as with any flag change) so all objects rebuild with
# the selected identity.  The default board profile and neutral USB identity
# are unchanged without overrides.
#
# Code-size tuning (T17/B07):
#   LTO=1 (default) compiles and links with -flto across translation units.
#   src/avr_uart.c is deliberately built with -fno-lto: its hand-written RX
#   ISR inline assembly refers to the file-scope symbols s_rx_ring and
#   s_rx_storage by name, so keeping that object out of LTO guarantees the
#   assembler resolves them to the real symbols before the LTO link stage.
#   src/avr_uart.c also uses -O2 for the TX ISR hot path (RX ISR is
#   hand-scheduled naked asm and is unaffected).  Use "make LTO=0" to
#   disable LTO; run "make clean" after changing flags.

MCU ?= atmega16u2
F_CPU ?= 16000000UL
BOARD_PROFILE ?=
USB_PROFILE ?=
EXTRA_CFLAGS ?=
CPPFLAGS ?=
LTO ?= 1
BUILD := build
OBJ := $(BUILD)/obj
PROFILES_DIR := profiles
TARGET := $(BUILD)/atmega16u2_bridge

USB_PROFILE_FILE := $(PROFILES_DIR)/$(USB_PROFILE).h
ifneq ($(strip $(USB_PROFILE)),)
  ifeq ($(wildcard $(USB_PROFILE_FILE)),)
    $(error USB profile file not found: $(USB_PROFILE_FILE) (for USB_PROFILE=$(USB_PROFILE)); available profiles: $(basename $(notdir $(wildcard $(PROFILES_DIR)/*.h))))
  endif
endif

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

ifeq ($(LTO),1)
  LTO_CFLAGS := -flto
  AVR_UART_LTO_FLAG := -fno-lto
else
  LTO_CFLAGS :=
  AVR_UART_LTO_FLAG :=
endif

CFLAGS := -mmcu=$(MCU) -DF_CPU=$(F_CPU) -Os $(LTO_CFLAGS) -std=c11 \
          -Wall -Wextra -Werror \
          -ffunction-sections -fdata-sections -fno-strict-aliasing -Isrc
# Optional alternate/override board profile and USB identity profile
# force-included before the source include of board_profile.h; every profile
# macro is #ifndef-guarded.  BOARD_PROFILE is included first so it wins over
# USB_PROFILE for any macro it defines; -D/CPPFLAGS/EXTRA_CFLAGS win over both.
BOARD_PROFILE_FLAGS := $(if $(strip $(BOARD_PROFILE)),-include $(BOARD_PROFILE))
USB_PROFILE_FLAGS := $(if $(strip $(USB_PROFILE)),-include $(USB_PROFILE_FILE))
PROFILE_DEPS := $(if $(strip $(BOARD_PROFILE)),$(BOARD_PROFILE)) \
                $(if $(strip $(USB_PROFILE)),$(USB_PROFILE_FILE))
ALL_CFLAGS := $(CPPFLAGS) $(BOARD_PROFILE_FLAGS) $(USB_PROFILE_FLAGS) $(CFLAGS) $(EXTRA_CFLAGS)
# Keep the RX ISR assembly unit non-LTO (assembly symbol references) and
# target the TX ISR hot path with -O2; appended after ALL_CFLAGS so it
# overrides the global -Os/-flto for this object only.
AVR_UART_CFLAGS := -O2 $(AVR_UART_LTO_FLAG)
LDFLAGS := -mmcu=$(MCU) $(LTO_CFLAGS) -Wl,--gc-sections -Wl,-Map=$(TARGET).map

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

$(OBJ)/%.o: src/%.c $(HDRS) $(PROFILE_DEPS)
	@$(MKDIR_OBJ)
	$(AVR_GCC) $(ALL_CFLAGS) -c $< -o $@

# avr_uart.c contains the naked RX ISR inline asm that references
# s_rx_ring/s_rx_storage by symbol name; keep it out of LTO and give the
# UART driver its targeted -O2 tuning.
$(OBJ)/avr_uart.o: src/avr_uart.c $(HDRS) $(PROFILE_DEPS)
	@$(MKDIR_OBJ)
	$(AVR_GCC) $(ALL_CFLAGS) $(AVR_UART_CFLAGS) -c $< -o $@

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
