/*
 * avr_usb.h - ATmega16U2 USB device controller hardware layer.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 *
 * Polled (no USB interrupts): the main loop calls usb_hw_poll() and all
 * access to the USB endpoint registers happens in one context, so there is
 * no UENUM race with the USART1 RX interrupt.
 */
#ifndef MSP430PROG_AVR_USB_H
#define MSP430PROG_AVR_USB_H

#include <stdint.h>

/* PLL, USBCON, EP0 setup and D+ attach. */
void usb_hw_init(void);

/* Service general USB events, EP0 control transfers, configuration changes,
 * CDC bulk endpoints and endpoint halt state.  now_ms drives the IN flush
 * timer. */
void usb_hw_poll(uint16_t now_ms);

#endif /* MSP430PROG_AVR_USB_H */
