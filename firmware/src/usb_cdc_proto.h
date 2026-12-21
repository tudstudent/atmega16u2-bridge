/*
 * usb_cdc_proto.h - portable USB CDC ACM control/data state machine.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 *
 * This module contains no AVR register accesses.  The AVR hardware layer
 * (avr_usb.c) feeds it SETUP packets and OUT data packets and asks it for
 * the next IN packet; the host tests drive the same functions directly.
 *
 * CDC line coding is kept as the seven wire bytes of CDC PSTN 1.2 Table 17
 * (dwDTERate little-endian, bCharFormat, bParityType, bDataBits); no native
 * struct is ever copied to or from the wire.
 */
#ifndef MSP430PROG_USB_CDC_PROTO_H
#define MSP430PROG_USB_CDC_PROTO_H

#include <stdint.h>
#include "fw_config.h"
#include "mode_sel.h"
#include "ring.h"

/* bmRequestType fields. */
#define USB_REQ_DIR_MASK 0x80u
#define USB_REQ_DIR_OUT 0x00u
#define USB_REQ_DIR_IN 0x80u
#define USB_REQ_TYPE_MASK 0x60u
#define USB_REQ_TYPE_STD 0x00u
#define USB_REQ_TYPE_CLASS 0x20u
#define USB_REQ_TYPE_VENDOR 0x40u
#define USB_REQ_RECIP_MASK 0x1Fu
#define USB_REQ_RECIP_DEVICE 0x00u
#define USB_REQ_RECIP_INTERFACE 0x01u
#define USB_REQ_RECIP_ENDPOINT 0x02u

/* Standard requests. */
#define USB_REQ_GET_STATUS 0x00u
#define USB_REQ_CLEAR_FEATURE 0x01u
#define USB_REQ_SET_FEATURE 0x03u
#define USB_REQ_SET_ADDRESS 0x05u
#define USB_REQ_GET_DESCRIPTOR 0x06u
#define USB_REQ_SET_DESCRIPTOR 0x07u
#define USB_REQ_GET_CONFIGURATION 0x08u
#define USB_REQ_SET_CONFIGURATION 0x09u
#define USB_REQ_GET_INTERFACE 0x0Au
#define USB_REQ_SET_INTERFACE 0x0Bu
#define USB_REQ_SYNCH_FRAME 0x0Cu

#define USB_DESC_TYPE_DEVICE 0x01u
#define USB_DESC_TYPE_CONFIGURATION 0x02u
#define USB_DESC_TYPE_STRING 0x03u

/* CDC ACM class requests (PSTN 1.2). */
#define CDC_REQ_SET_LINE_CODING 0x20u
#define CDC_REQ_GET_LINE_CODING 0x21u
#define CDC_REQ_SET_CONTROL_LINE_STATE 0x22u
#define CDC_REQ_SEND_BREAK 0x23u

/* CDC notification: SERIAL_STATE (PSTN 1.2 Table 69). */
#define CDC_NOTIF_SERIAL_STATE 0x20u
#define CDC_SERIAL_STATE_DCD 0x0001u
#define CDC_SERIAL_STATE_DSR 0x0002u
#define CDC_SERIAL_STATE_BREAK 0x0004u
#define CDC_SERIAL_STATE_RING 0x0008u
#define CDC_SERIAL_STATE_FRAMING 0x0010u
#define CDC_SERIAL_STATE_PARITY 0x0020u
#define CDC_SERIAL_STATE_OVERRUN 0x0040u

/* Endpoint addresses used by this function. */
#define USB_EP_ADDR_NOTIFY_IN 0x81u
#define USB_EP_ADDR_BULK_OUT 0x02u
#define USB_EP_ADDR_BULK_IN 0x83u

typedef enum {
    EP0_STATE_IDLE = 0,
    EP0_STATE_DATA_IN,
    EP0_STATE_DATA_OUT,
    EP0_STATE_STATUS_IN,
    EP0_STATE_STATUS_OUT,
    EP0_STATE_STALL
} usb_ep0_state_t;

typedef struct {
    uint8_t zlp_due;          /* last full packet may need a terminating ZLP */
    uint8_t partial_waiting;  /* < 64 bytes queued, waiting for flush timer */
    uint16_t partial_since_ms;
} cdc_in_state_t;

typedef enum {
    CDC_IN_NONE = 0,
    CDC_IN_DATA,
    CDC_IN_ZLP
} cdc_in_action_t;

typedef enum {
    CDC_OUT_RECYCLE = 0,
    CDC_OUT_BACKPRESSURE,
    CDC_OUT_ACCEPT
} cdc_out_action_t;

typedef struct usb_cdc {
    /* Device state. */
    uint8_t address;
    uint8_t address_changed;      /* set when address becomes usable (after status IN) */
    uint8_t configured;
    uint8_t config_value;
    uint8_t config_generation;    /* increments on every SET_CONFIGURATION */
    uint8_t data_flush_seq;       /* increments when rings must be flushed */
    uint8_t suspended;
    uint8_t ep_halt[4];           /* 1..3 = EP1/EP2/EP3 halt feature state */

    /* CDC state. */
    uint8_t control_line_state;   /* bit 0 DTR, bit 1 RTS */
    uint8_t line_coding[7];       /* wire format, see header comment */

    /* Control endpoint transfer state. */
    uint8_t ep0_state;
    uint8_t setup[8];
    const uint8_t *in_flash;      /* source for descriptor replies */
    uint8_t in_ram[8];            /* source for small generated replies */
    uint8_t in_is_ram;
    uint8_t in_zlp;
    uint16_t in_total;
    uint16_t in_sent;
    uint16_t in_wlength;
    uint8_t address_pending;       /* SET_ADDRESS value awaiting status IN */
    uint8_t address_pending_valid; /* cleared when a new SETUP aborts it */
    uint8_t out_got;
    uint8_t out_len;
    uint8_t out_is_line_coding;
    uint8_t out_buf[7];

    /* Bulk data path. */
    cdc_in_state_t in;
    uint16_t serial_state;
    uint8_t notify_pending;

    /* Mode selector (probe / bootloader pass-through). */
    mode_sel_t mode;
} usb_cdc_t;

void usb_cdc_init(usb_cdc_t *u);

/* USB bus reset: default state, address 0, unconfigured, probe mode. */
void usb_cdc_bus_reset(usb_cdc_t *u);
void usb_cdc_suspend(usb_cdc_t *u, uint8_t suspended);

/* Control endpoint. */
void usb_cdc_setup(usb_cdc_t *u, const uint8_t setup[8]);
/*
 * Fill buf with the next control IN packet (len 0 = terminating/status ZLP)
 * and advance the control transfer.  Returns 1 when a packet should be sent
 * (only call it when the EP0 IN bank is free).
 */
uint8_t usb_cdc_ep0_next_in(usb_cdc_t *u, uint8_t *buf, uint8_t *len);
/* Feed one received control OUT packet (data or status stage). */
void usb_cdc_ep0_out(usb_cdc_t *u, const uint8_t *data, uint8_t len);

/* Bulk IN packetizer (2560 -> PC). */
cdc_in_action_t usb_cdc_in_plan(usb_cdc_t *u, const ring_t *rx, uint16_t now_ms,
                                uint8_t *len);
void usb_cdc_in_sent(usb_cdc_t *u, uint8_t len);

/* Bulk OUT acceptance rule (PC -> 2560). */
cdc_out_action_t usb_cdc_out_plan(usb_cdc_t *u, uint16_t tx_free, uint8_t packet_len);

/* Abandon pending bulk packet state and request a ring flush. */
void usb_cdc_data_reset(usb_cdc_t *u);

/* Note bulk payload activity (keeps bootloader pass-through alive). */
void usb_cdc_activity(usb_cdc_t *u);

/* Report latched UART errors through CDC SERIAL_STATE notifications. */
void usb_cdc_report_error(usb_cdc_t *u, uint16_t serial_state_bits);
/*
 * If a notification is pending, build the 10-byte SERIAL_STATE packet and
 * clear the pending flag.  Returns 1 when out[0..9] is valid.
 */
uint8_t usb_cdc_serial_state_notification(usb_cdc_t *u, uint8_t out[10]);

#endif /* MSP430PROG_USB_CDC_PROTO_H */
