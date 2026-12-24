/*
 * avr_usb.h - ATmega16U2 USB device controller hardware layer.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * Polled (no USB interrupts): the main loop calls usb_hw_poll() and all
 * access to the USB endpoint registers happens in one context, so there is
 * no UENUM race with the USART1 RX interrupt.
 */
#ifndef BRIDGE_AVR_USB_H
#define BRIDGE_AVR_USB_H

#include <stdint.h>

/* PLL, USBCON, EP0 setup and D+ attach. */
void usb_hw_init(void);

/*
 * Sticky USB hardware fault diagnostics (USB_HW_DIAG_* bits).  Bits only
 * accumulate, so handled faults stay visible until the next reset:
 *   PLL_FAIL    PLL never locked; init stayed detached and disabled USB/PLL.
 *   CFGOK_EPn   Endpoint n failed CFGOK after bounded retries; it was freed,
 *               disabled and is skipped (EP0 failure detaches the device).
 *   OVERFI_EPn  An OUT packet overflowed the EP0/EP2 bank; OVERFI was cleared
 *               and the truncated packet was stalled (EP0) or discarded and
 *               reported as SERIAL_STATE OverRun (EP2).
 */
#define USB_HW_DIAG_PLL_FAIL 0x01u
#define USB_HW_DIAG_CFGOK_EP0 0x02u
#define USB_HW_DIAG_CFGOK_EP1 0x04u
#define USB_HW_DIAG_CFGOK_EP2 0x08u
#define USB_HW_DIAG_CFGOK_EP3 0x10u
#define USB_HW_DIAG_OVERFI_EP0 0x20u
#define USB_HW_DIAG_OVERFI_EP2 0x40u

uint8_t usb_hw_diag(void);

/*
 * Polled USB servicing is split into two phases so main() can apply UART
 * mode/baud changes and flush data before any bulk endpoint traffic is
 * serviced in the same poll cycle:
 *   usb_hw_poll_control(): bus reset, EP0 requests, endpoint configuration.
 *                          The idle EP0 fast path avoids the full control
 *                          state machine when no setup/OUT/IN event is due.
 *   usb_hw_poll_data(now_ms, now_tick): halt sync (only when state changed),
 *                          then bulk endpoints in priority order EP3 IN,
 *                          EP2 OUT, EP1 notification.  now_ms is the 16-bit
 *                          1 ms tick and now_tick is the Timer0 sub-ms phase
 *                          (BRIDGE_TIME_TICKS_PER_MS counts per ms) used
 *                          for the partial-packet idle gap; the 16-bit ms
 *                          tick also drives the deferred-ZLP grace window.
 *                          EP3/EP1 are skipped when no data/ZLP/notification
 *                          is pending.
 */
void usb_hw_poll_control(void);
void usb_hw_poll_data(uint16_t now_ms, uint8_t now_tick);

/*
 * Discard pending bulk endpoint bank contents while keeping the endpoints
 * configured and enabled (manual 21.3): both EP2 OUT and EP3 IN for a full
 * mode/baud flush, or EP3 IN only for the RX-only overflow flush.
 */
void usb_hw_flush_data_endpoints(void);
void usb_hw_flush_in_endpoint(void);

#endif /* BRIDGE_AVR_USB_H */
