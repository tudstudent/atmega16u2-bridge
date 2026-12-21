/*
 * fw_config.h - compile-time configuration for the MSP430Prog ATmega16U2
 * USB bridge firmware.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 */
#ifndef MSP430PROG_FW_CONFIG_H
#define MSP430PROG_FW_CONFIG_H

#include <stdint.h>

/*
 * USB identity.
 *
 * The defaults keep the Arduino Mega 2560 identity (VID 0x2341, PID 0x0042)
 * so the Arduino IDE and avrdude recognise the board and upload through it.
 * Override on the compiler command line, for example:
 *   -DMSP430PROG_USB_VID=0x1209u -DMSP430PROG_USB_PID=0x4301u
 * String descriptors live in descriptors.c.
 */
#ifndef MSP430PROG_USB_VID
#define MSP430PROG_USB_VID 0x2341u
#endif
#ifndef MSP430PROG_USB_PID
#define MSP430PROG_USB_PID 0x0042u
#endif
#ifndef MSP430PROG_USB_BCD_DEVICE
#define MSP430PROG_USB_BCD_DEVICE 0x0100u
#endif

/* ATmega16U2 runs from the board's 16 MHz resonator (fuses, not PLL). */
#define MSP430PROG_F_CPU 16000000UL

/*
 * Ring buffers.  Both must be powers of two no larger than 128; one slot is
 * reserved to distinguish full from empty, so the usable capacity is
 * SIZE - 1 (127 bytes for a 128-byte buffer).  Together they take 256 bytes
 * of the ATmega16U2's 512 bytes of SRAM.
 */
#define MSP430PROG_RX_RING_SIZE 128u /* UART1 RX -> USB bulk IN  (2560 to PC) */
#define MSP430PROG_TX_RING_SIZE 128u /* USB bulk OUT -> UART1 TX (PC to 2560) */

/*
 * Endpoint packet sizes.  These must match descriptors.c and the endpoint
 * allocation in avr_usb.c.  The ATmega16U2 has only 176 bytes of USB DPRAM:
 *   EP0 control (16) + EP1 interrupt IN (16) + EP2 bulk OUT (64)
 *   + EP3 bulk IN (64) = 160 bytes.
 */
#define USB_CDC_EP0_MPS 16u
#define USB_CDC_NOTIFY_MPS 16u
#define USB_CDC_BULK_MPS 64u

#if (USB_CDC_EP0_MPS + USB_CDC_NOTIFY_MPS + 2 * USB_CDC_BULK_MPS) > 176
#error "USB endpoint buffers exceed the ATmega16U2 176-byte USB DPRAM"
#endif

/* Fixed UART1 rate in probe mode: 16 MHz / 16 / (UBRR+1), U2X=0, UBRR=0. */
#define MSP430PROG_PROBE_BAUD 1000000UL
/* UART1 rate used by the stock Arduino Mega 2560 bootloader. */
#define MSP430PROG_BOOT_DEFAULT_BAUD 115200UL
/* Bootloader pass-through returns to probe mode after this much inactivity. */
#define MSP430PROG_BOOT_IDLE_TIMEOUT_MS 5000u
/* Maximum time a partial (< 64 byte) bulk IN packet waits before flushing. */
#define MSP430PROG_IN_FLUSH_MS 1u

#endif /* MSP430PROG_FW_CONFIG_H */
