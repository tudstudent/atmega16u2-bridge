/*
 * Host-test stub for <avr/io.h>.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * Redirects the ATmega16U2 SFRs used by avr_usb.c / avr_uart.c to the
 * bounded register model in host-tests/avr_sim.c.  Bit positions follow
 * avr-libc iom16u2.h / datasheet 7799 so register masks in firmware and
 * tests match the real device.
 */
#ifndef BRIDGE_HOST_STUB_AVR_IO_H
#define BRIDGE_HOST_STUB_AVR_IO_H

#include <stdint.h>
#include "../../avr_sim.h"

#define _BV(bit) (1u << (bit))

/* PLLCSR */
#define PLOCK 0
#define PLLE 1
#define PLLP0 2

/* UCSR1A */
#define U2X1 1
#define UPE1 2
#define DOR1 3
#define FE1 4
#define UDRE1 5
#define TXC1 6

/* UCSR1B */
#define TXEN1 3
#define RXEN1 4
#define UDRIE1 5
#define TXCIE1 6
#define RXCIE1 7

/* UCSR1C */
#define UCSZ10 1
#define UCSZ11 2

/* USBCON / UDCON */
#define FRZCLK 5
#define USBE 7
#define DETACH 0
#define RMWKUP 1

/* UDINT */
#define SUSPI 0
#define SOFI 2
#define EORSTI 3
#define WAKEUPI 4
#define EORSMI 5
#define UPRSMI 6

/* UDADDR */
#define ADDEN 7

/* UEINTX */
#define TXINI 0
#define RXOUTI 2
#define RXSTPI 3
#define FIFOCON 7

/* UECONX */
#define EPEN 0
#define RSTDT 3
#define STALLRQC 4
#define STALLRQ 5

/* UESTA0X */
#define OVERFI 6
#define CFGOK 7

/* Status register (only the global interrupt bit I = bit 7 is modeled for
 * ISR trigger gating and critical-section save/restore). */
#define SREG (avr_sim.sreg)

/* SFR redirections. */
#define PLLCSR (*avr_sim_pllcsr())
#define UDR1 (*avr_sim_udr1())
#define UCSR1A (*avr_sim_ucsr1a())
#define UCSR1B (*avr_sim_ucsr1b())
#define UCSR1C (*avr_sim_ucsr1c())
#define UBRR1 (*avr_sim_ubrr1())
#define USBCON (*avr_sim_usbcon())
#define UDCON (*avr_sim_udcon())
#define UDINT (*avr_sim_udint())
#define UDIEN (*avr_sim_udien())
#define UDADDR (*avr_sim_udaddr())
#define UEINTX (*avr_sim_ueintx())
#define UENUM (*avr_sim_uenum())
#define UERST (*avr_sim_uerst())
#define UECONX (*avr_sim_ueconx())
#define UECFG0X (*avr_sim_uecfg0x())
#define UECFG1X (*avr_sim_uecfg1x())
#define UESTA0X (*avr_sim_uesta0x())
#define UEIENX (*avr_sim_ueienx())
#define UEBCLX (*avr_sim_uebclx())
#define UEDATX (*avr_sim_uedatx())

#endif /* BRIDGE_HOST_STUB_AVR_IO_H */
