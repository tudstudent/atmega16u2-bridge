/*
 * fw_config.h - compile-time configuration for the MSP430Prog ATmega16U2
 * USB bridge firmware.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 *
 * Board-specific defaults (pins, clock, link contract, bootloader rate,
 * USB identity/strings, endpoint packet sizes/banks and DPRAM size) live in
 * board_profile.h, which is included here.  This header adds the fixed
 * firmware-level configuration and the compile-time checks that tie the board
 * profile to the descriptor, ring and USB endpoint constraints.
 */
#ifndef MSP430PROG_FW_CONFIG_H
#define MSP430PROG_FW_CONFIG_H

#include <stdint.h>
#include "board_profile.h"

/* USB descriptor field widths must fit their wire fields. */
#if (MSP430PROG_USB_VID > 0xFFFFu) || (MSP430PROG_USB_PID > 0xFFFFu)
#error "MSP430PROG_USB_VID/MSP430PROG_USB_PID must fit 16-bit descriptor fields"
#endif
#if (MSP430PROG_USB_BCD_DEVICE > 0xFFFFu)
#error "MSP430PROG_USB_BCD_DEVICE must fit the 16-bit bcdDevice field"
#endif
#if (MSP430PROG_USB_INTERFACE_PROTOCOL > 0xFFu)
#error "MSP430PROG_USB_INTERFACE_PROTOCOL must fit one byte"
#endif
#if (MSP430PROG_USB_LANGID > 0xFFFFu)
#error "MSP430PROG_USB_LANGID must fit 16 bits"
#endif
/* String descriptor bLength is one byte: at most 126 UTF-16 code units. */
#if (MSP430PROG_USB_MANUFACTURER_CHARS < 1u) || \
    (MSP430PROG_USB_MANUFACTURER_CHARS > 126u)
#error "manufacturer string must be 1..126 UTF-16 code units"
#endif
#if (MSP430PROG_USB_PRODUCT_CHARS < 1u) || \
    (MSP430PROG_USB_PRODUCT_CHARS > 126u)
#error "product string must be 1..126 UTF-16 code units"
#endif

/*
 * Ring buffers.  Both must be powers of two no larger than 128; one slot is
 * reserved to distinguish full from empty, so the usable capacity is
 * SIZE - 1 (127 bytes for a 128-byte buffer).  Together they take 256 bytes
 * of the ATmega16U2's 512 bytes of SRAM.  Sizes must fit ring_init()'s
 * uint8_t size argument and the uint8_t head/tail/mask indices.
 */
#ifndef MSP430PROG_RX_RING_SIZE
#define MSP430PROG_RX_RING_SIZE 128u /* UART1 RX -> USB bulk IN  (2560 to PC) */
#endif
#ifndef MSP430PROG_TX_RING_SIZE
#define MSP430PROG_TX_RING_SIZE 128u /* USB bulk OUT -> UART1 TX (PC to 2560) */
#endif

#if (MSP430PROG_RX_RING_SIZE < 2u) || (MSP430PROG_RX_RING_SIZE > 128u) || \
    (MSP430PROG_RX_RING_SIZE > 255u)
#error "MSP430PROG_RX_RING_SIZE must be 2..128 (fits uint8_t indices)"
#endif
#if ((MSP430PROG_RX_RING_SIZE & (MSP430PROG_RX_RING_SIZE - 1u)) != 0u)
#error "MSP430PROG_RX_RING_SIZE must be a power of two"
#endif
#if (MSP430PROG_TX_RING_SIZE < 2u) || (MSP430PROG_TX_RING_SIZE > 128u) || \
    (MSP430PROG_TX_RING_SIZE > 255u)
#error "MSP430PROG_TX_RING_SIZE must be 2..128 (fits uint8_t indices)"
#endif
#if ((MSP430PROG_TX_RING_SIZE & (MSP430PROG_TX_RING_SIZE - 1u)) != 0u)
#error "MSP430PROG_TX_RING_SIZE must be a power of two"
#endif

/*
 * Endpoint packet sizes and bank allocation.  Sizes must match descriptors.c
 * and the UECFG1X EPSIZE/EPBK encoding in avr_usb.c.  The ATmega16U2 has
 * only 176 bytes of USB DPRAM; the budget check applies the bank multiplier
 * to every endpoint (default: 16*1 + 16*1 + 64*1 + 64*1 = 160 bytes).
 */
#if (USB_CDC_EP0_MPS != 8u) && (USB_CDC_EP0_MPS != 16u) && \
    (USB_CDC_EP0_MPS != 32u) && (USB_CDC_EP0_MPS != 64u)
#error "USB_CDC_EP0_MPS must be 8, 16, 32 or 64 bytes"
#endif
#if (USB_CDC_NOTIFY_MPS != 8u) && (USB_CDC_NOTIFY_MPS != 16u) && \
    (USB_CDC_NOTIFY_MPS != 32u) && (USB_CDC_NOTIFY_MPS != 64u)
#error "USB_CDC_NOTIFY_MPS must be 8, 16, 32 or 64 bytes"
#endif
#if (USB_CDC_BULK_MPS != 8u) && (USB_CDC_BULK_MPS != 16u) && \
    (USB_CDC_BULK_MPS != 32u) && (USB_CDC_BULK_MPS != 64u)
#error "USB_CDC_BULK_MPS must be 8, 16, 32 or 64 bytes"
#endif

#if (USB_CDC_EP0_BANKS != 1u) && (USB_CDC_EP0_BANKS != 2u)
#error "USB_CDC_EP0_BANKS must be 1 or 2"
#endif
#if (USB_CDC_NOTIFY_BANKS != 1u) && (USB_CDC_NOTIFY_BANKS != 2u)
#error "USB_CDC_NOTIFY_BANKS must be 1 or 2"
#endif
#if (USB_CDC_BULK_OUT_BANKS != 1u) && (USB_CDC_BULK_OUT_BANKS != 2u)
#error "USB_CDC_BULK_OUT_BANKS must be 1 or 2"
#endif
#if (USB_CDC_BULK_IN_BANKS != 1u) && (USB_CDC_BULK_IN_BANKS != 2u)
#error "USB_CDC_BULK_IN_BANKS must be 1 or 2"
#endif

#define MSP430PROG_USB_DPRAM_BUDGET \
    ((USB_CDC_EP0_MPS * USB_CDC_EP0_BANKS) + \
     (USB_CDC_NOTIFY_MPS * USB_CDC_NOTIFY_BANKS) + \
     (USB_CDC_BULK_MPS * USB_CDC_BULK_OUT_BANKS) + \
     (USB_CDC_BULK_MPS * USB_CDC_BULK_IN_BANKS))

#if (MSP430PROG_USB_DPRAM_BYTES > 176u)
#error "ATmega16U2 USB DPRAM is 176 bytes"
#endif
#if (MSP430PROG_USB_DPRAM_BUDGET) > (MSP430PROG_USB_DPRAM_BYTES)
#error "USB endpoint buffers (with bank multipliers) exceed the ATmega16U2 176-byte USB DPRAM"
#endif

/*
 * Fixed internal UART1 link contract: 1,000,000 baud 8N1, fixed at build
 * time.  LINK_BAUD/LINK_U2X/LINK_UBRR defaults are in board_profile.h and
 * are the single source of truth for the probe link rate and its exact
 * divisor; override all three together on the compiler command line or in
 * an alternate board profile.  Default divisor at 16 MHz:
 *   16 MHz / 16 / (UBRR + 1) = 16 MHz / 16 / 1 = 1,000,000 baud (U2X=0).
 */
#if LINK_BAUD == 0UL
#error "LINK_BAUD must be non-zero"
#endif
#if LINK_BAUD == 2000000UL
#error "2 Mbaud is not a supported bridge link rate (fixed 1 Mbaud contract)"
#endif
#if (LINK_U2X != 0) && (LINK_U2X != 1)
#error "LINK_U2X must be 0 or 1"
#endif
#if (LINK_UBRR < 0) || (LINK_UBRR > 4095)
#error "LINK_UBRR must fit the 12-bit UBRR1 register (0..4095)"
#endif

#if LINK_U2X
#define MSP430PROG_LINK_DIV (8UL * ((LINK_UBRR) + 1UL))
#else
#define MSP430PROG_LINK_DIV (16UL * ((LINK_UBRR) + 1UL))
#endif

#if (MSP430PROG_F_CPU % MSP430PROG_LINK_DIV) != 0UL
#error "LINK_U2X/LINK_UBRR do not divide MSP430PROG_F_CPU exactly"
#endif
#if (MSP430PROG_F_CPU / MSP430PROG_LINK_DIV) != LINK_BAUD
#error "LINK_U2X/LINK_UBRR do not generate LINK_BAUD at MSP430PROG_F_CPU"
#endif

/* Probe mode always uses the fixed link rate; keep one source of truth. */
#define MSP430PROG_PROBE_BAUD LINK_BAUD

/* Little-endian CDC dwDTERate wire bytes derived from the fixed LINK_BAUD. */
#define MSP430PROG_LINK_BAUD_BYTE(n) \
    ((uint8_t)((LINK_BAUD >> (8u * (n))) & 0xFFUL))

/*
 * Timer0 timebase used for sub-millisecond bulk-IN framing decisions.
 * main.c runs Timer0 in CTC mode with clk/64, so one count is 64/F_CPU
 * seconds (4 us at 16 MHz); OCR0A = ticks_per_ms - 1 produces the 1 ms
 * millisecond tick while TCNT0 provides the sub-millisecond phase within
 * that millisecond.  The phase must fit the uint8_t now_tick argument.
 */
#define MSP430PROG_TIMER0_PRESCALE 64UL
#define MSP430PROG_TIMER0_CLK_HZ \
    (MSP430PROG_F_CPU / MSP430PROG_TIMER0_PRESCALE)
#if (MSP430PROG_F_CPU % MSP430PROG_TIMER0_PRESCALE) != 0UL
#error "MSP430PROG_F_CPU must divide by the Timer0 prescaler"
#endif
#if (MSP430PROG_TIMER0_CLK_HZ % 1000UL) != 0UL
#error "MSP430PROG_F_CPU/64 must be an exact multiple of 1000 Hz for 1 ms ticks"
#endif
#define MSP430PROG_TIME_TICKS_PER_MS \
    (MSP430PROG_TIMER0_CLK_HZ / 1000UL)
#if (MSP430PROG_TIME_TICKS_PER_MS < 16UL) || \
    (MSP430PROG_TIME_TICKS_PER_MS > 255UL)
#error "Timer0 ticks per millisecond must fit 16..255 (8-bit OCR0A/TCNT0)"
#endif

/*
 * Bulk-IN partial-packet policy (B06/T19).
 *
 * idle gap: a partial (1..63 byte) packet is flushed after the line has
 *   been idle for MSP430PROG_IN_IDLE_BYTES UART byte times (10 bit times
 *   each at the current UART baud), rounded up to whole Timer0 ticks.
 *   At the fixed 1 Mbaud probe rate that is 3 byte times = ~36 us instead
 *   of waiting for the next 1 ms timer tick, while a continuous 1 Mbaud
 *   stream (a byte every ~10 us) keeps resetting the idle timer and reaches
 *   a full 64-byte packet before any short packet is emitted.
 * worst case: regardless of continuing activity, a partial packet is
 *   flushed no later than MSP430PROG_IN_FLUSH_MS after it was first seen
 *   (the hardware 1 ms tick granularity bound).  The idle gap is therefore
 *   capped at the worst-case window.
 * ZLP grace: after a full 64-byte packet, an empty RX ring waits
 *   MSP430PROG_IN_ZLP_GRACE_MS before consuming an IN transaction with the
 *   terminating ZLP, so a momentarily empty ring during a continuous stream
 *   does not waste a whole USB IN slot.  The exact 64-byte boundary still
 *   terminates with a ZLP (or a short packet if any byte arrives).
 */
#ifndef MSP430PROG_IN_FLUSH_MS
#define MSP430PROG_IN_FLUSH_MS 1u
#endif
#if (MSP430PROG_IN_FLUSH_MS < 1u) || (MSP430PROG_IN_FLUSH_MS > 0xFFFFu)
#error "MSP430PROG_IN_FLUSH_MS must be 1..65535 (fits uint16 ms comparisons)"
#endif
#ifndef MSP430PROG_IN_IDLE_BYTES
#define MSP430PROG_IN_IDLE_BYTES 3u
#endif
#if (MSP430PROG_IN_IDLE_BYTES < 1u) || (MSP430PROG_IN_IDLE_BYTES > 16u)
#error "MSP430PROG_IN_IDLE_BYTES must be 1..16"
#endif
#ifndef MSP430PROG_IN_ZLP_GRACE_MS
#define MSP430PROG_IN_ZLP_GRACE_MS 1u
#endif
#if (MSP430PROG_IN_ZLP_GRACE_MS < 1u) || \
    (MSP430PROG_IN_ZLP_GRACE_MS > 0xFFFFu)
#error "MSP430PROG_IN_ZLP_GRACE_MS must be 1..65535 (fits uint16 ms comparisons)"
#endif

#endif /* MSP430PROG_FW_CONFIG_H */
