/*
 * usb_cdc_proto.h - portable USB CDC ACM control/data state machine.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * This module contains no AVR register accesses.  The AVR hardware layer
 * (avr_usb.c) feeds it SETUP packets and OUT data packets and asks it for
 * the next IN packet; the host tests drive the same functions directly.
 *
 * CDC line coding is kept as the seven wire bytes of CDC PSTN 1.2 Table 17
 * (dwDTERate little-endian, bCharFormat, bParityType, bDataBits); no native
 * struct is ever copied to or from the wire.
 */
#ifndef BRIDGE_USB_CDC_PROTO_H
#define BRIDGE_USB_CDC_PROTO_H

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

/* Wire size of CDC line coding (PSTN 1.2 Table 17). */
#define USB_CDC_LINE_CODING_LEN 7u
/* EP0 scratch capacities; usb_cdc_proto.c statically checks the replies. */
#define USB_CDC_EP0_IN_RAM_SIZE 8u
#define USB_CDC_EP0_OUT_BUF_LEN USB_CDC_LINE_CODING_LEN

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

/*
 * Validate one raw (millisecond, Timer0 tick) sample from the AVR main loop.
 *
 * Timer0 compare-match wraps TCNT0 to 0 in hardware and makes OCF0A pending
 * before the interrupt handler increments s_ms.  A raw read that pairs the
 * stale s_ms with the post-wrap TCNT0 would store a timestamp ~1 ms in the
 * past, so a later sample would appear to expire the partial-flush idle gap
 * or deferred-ZLP grace ~1 ms early.  main.c samples inside a short atomic
 * section and checks OCF0A before and after reading TCNT0/s_ms, retrying
 * after the pending interrupt has run.  Returns 1 for a coherent sample
 * that may be stored, 0 when the caller must retry.  Kept portable so host
 * tests can exercise the straddle cases directly.
 */
static inline uint8_t usb_cdc_time_sample_ok(uint16_t ms_before,
                                             uint16_t ms_after,
                                             uint8_t ocf_before,
                                             uint8_t ocf_after)
{
    return (ms_before == ms_after && ocf_before == 0u && ocf_after == 0u)
               ? 1u
               : 0u;
}

/*
 * Bulk-IN packetizer timing state (B06/T19).  now_ms is the 16-bit
 * millisecond tick (wrap-safe modular differences); now_tick is the
 * sub-millisecond phase within that millisecond in
 * BRIDGE_TIME_TICKS_PER_MS units (Timer0 counts).  Callers must pass a
 * coherent sample as guaranteed by usb_cdc_time_sample_ok()/main.c.
 *
 * Policy summary (see usb_cdc_in_plan() for the executable rules):
 *  - >= 64 queued bytes always produce a full 64-byte packet immediately.
 *  - 1..63 bytes wait for an idle gap of BRIDGE_IN_IDLE_BYTES UART byte
 *    times at the current baud (measured in Timer0 ticks) before flushing a
 *    short packet, with a worst-case bound of BRIDGE_IN_FLUSH_MS from
 *    when the partial packet was first observed.  Continuous 1 Mbaud traffic
 *    keeps resetting the idle timer and forms full packets instead of being
 *    fragmented, while short responses flush in a few byte times.
 *  - After a full packet (zlp_due), an empty ring defers the terminating
 *    ZLP by BRIDGE_IN_ZLP_GRACE_MS so a momentary gap in a continuing
 *    stream does not consume an IN transaction.  If bytes arrive during the
 *    grace they are framed by the partial rule above (a full packet keeps
 *    zlp_due set, a short packet terminates the transfer).  If the ring is
 *    still empty when the grace expires, the ZLP is sent.
 */
typedef struct {
    uint16_t zlp_since_ms;       /* ms tick when deferred ZLP grace started */
    uint16_t partial_since_ms;   /* ms tick when partial packet first seen */
    uint16_t partial_activity_ms;/* ms tick of last observed byte activity */
    uint16_t partial_idle_ticks; /* idle-gap threshold in Timer0 ticks */
    uint8_t zlp_due;             /* last full packet may need a terminating ZLP */
    uint8_t zlp_waiting;         /* empty ring after full packet; grace running */
    uint8_t partial_waiting;     /* 1..63 bytes queued, waiting for flush */
    uint8_t partial_since_tick;  /* sub-ms phase when partial first seen */
    uint8_t partial_activity_tick; /* sub-ms phase of last byte activity */
    uint8_t partial_last_count;  /* ring_count at last partial observation */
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
    uint8_t suspended;            /* API state for suspend policy (A19/T22) */
    uint8_t ep_halt[4];           /* 1..3 = EP1/EP2/EP3 halt feature state */
    uint8_t ep_toggle_reset[4];   /* 1..3 = CLEAR_FEATURE(HALT) needs RSTDT */
    uint8_t halt_dirty;           /* set when HAL must sync halt/toggle state */

    /* CDC state. */
    uint8_t control_line_state;   /* bit 0 DTR, bit 1 RTS */
    uint8_t line_coding[USB_CDC_LINE_CODING_LEN]; /* wire format */

    /* Control endpoint transfer state. */
    uint8_t ep0_state;
    uint8_t setup[8];
    const uint8_t *in_flash;      /* source for descriptor replies */
    uint8_t in_ram[USB_CDC_EP0_IN_RAM_SIZE]; /* generated replies */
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
    uint8_t out_buf[USB_CDC_EP0_OUT_BUF_LEN];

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
/* Suspend-state setter retained as portable API/test coverage for the
 * pending suspend policy decision (A19/T22).  The current polled HAL just
 * acknowledges SUSPI without toggling suspend state, so this helper is not
 * called by the firmware and --gc-sections drops it from the image. */
void usb_cdc_suspend(usb_cdc_t *u, uint8_t suspended);

/*
 * Control endpoint.  Request handling follows USB 2.0 state and CDC rules:
 *  - Device-recipient standard requests (GET_DESCRIPTOR, SET_ADDRESS,
 *    GET/SET_CONFIGURATION, GET_STATUS device) work in Default, Address and
 *    Configured states.  Interface/endpoint-recipient standard requests and
 *    all CDC class (interface) requests stall unless the device is configured,
 *    and stall again after SET_CONFIGURATION(0).
 *  - Control-read replies use min(reply_len, wLength) semantics: a shorter
 *    wLength truncates the reply, and wLength == 0 completes the read with
 *    only the status IN ZLP.  Requests with a required wLength (no-data
 *    requests require 0; SET_LINE_CODING requires 7) still validate it.
 *  - Line coding is validated by PSTN 1.2 Table 17 field ranges (baud
 *    unrestricted, bCharFormat 0..2, bParityType 0..4, bDataBits
 *    5/6/7/8/16).  1.5 stop bits is accepted with any supported data width
 *    because line coding is virtual metadata for the fixed 8N1 link.
 *  - SET_CONTROL_LINE_STATE rejects wValue bits 15..2 (reserved, must be
 *    zero) by stalling without changing DTR/RTS.
 *
 * A valid SET_CONFIGURATION (deconfiguration to 0, configuration 0 -> 1, or
 * re-setting configuration 1) resets the bridge to probe/default CDC state:
 * probe mode with PD7/DTR high, coding_valid and logical DTR/RTS cleared,
 * line coding back to the LINK_BAUD 8N1 default, stale SERIAL_STATE
 * notifications/error bits cleared, halts cleared and the data packetizer
 * reset.  Address and the new configuration selection are retained as
 * required by USB.  Selecting configuration 1 additionally queues one fresh
 * initial SERIAL_STATE notification reporting DCD|DSR; deconfiguration to 0
 * leaves no notification pending.
 */
void usb_cdc_setup(usb_cdc_t *u, const uint8_t setup[8]);
/*
 * Fill buf with the next control IN packet (len 0 = terminating/status ZLP)
 * and advance the control transfer.  Returns 1 when a packet should be sent
 * (only call it when the EP0 IN bank is free).
 */
uint8_t usb_cdc_ep0_next_in(usb_cdc_t *u, uint8_t *buf, uint8_t *len);
/* Feed one received control OUT packet (data or status stage). */
void usb_cdc_ep0_out(usb_cdc_t *u, const uint8_t *data, uint8_t len);
/*
 * Abort the current control transfer and stall it without accepting any
 * further OUT data (used by the HAL when OVERFI shows an OUT bank overflow).
 * The next SETUP starts a fresh transfer as usual.
 */
void usb_cdc_ep0_stall(usb_cdc_t *u);

/* Bulk IN packetizer (2560 -> PC). */
cdc_in_action_t usb_cdc_in_plan(usb_cdc_t *u, const ring_t *rx, uint16_t now_ms,
                                uint8_t now_tick, uint8_t *len);
/*
 * T30 hot-path variant: the caller passes the already-sampled ring byte
 * count (0..127) so the AVR HAL can snapshot head/tail/mask once and reuse
 * the same tail/index snapshot for the copy.  Semantics are identical to
 * usb_cdc_in_plan(); the public wrapper computes ring_count(rx).
 */
cdc_in_action_t usb_cdc_in_plan_avail(usb_cdc_t *u, uint8_t avail,
                                      uint16_t now_ms, uint8_t now_tick,
                                      uint8_t *len);
void usb_cdc_in_sent(usb_cdc_t *u, uint8_t len);
/*
 * Reset only the bulk IN packetizer state (zlp_due, deferred-ZLP grace and
 * partial wait), without requesting a ring flush.  The HAL calls this when
 * CLEAR_FEATURE(HALT) resets a halted EP3 IN FIFO and discards an armed
 * bank, so no stale ZLP or partial-packet state remains while queued ring
 * bytes stay intact.
 */
void usb_cdc_in_reset(usb_cdc_t *u);

/* Bulk OUT acceptance rule (PC -> 2560). */
cdc_out_action_t usb_cdc_out_plan(usb_cdc_t *u, uint16_t tx_free, uint8_t packet_len);

/* Abandon pending bulk packet state and request a ring flush. */
void usb_cdc_data_reset(usb_cdc_t *u);

/* Note bulk payload activity (keeps bootloader pass-through alive).
 * Portable API/test helper: the firmware bulk path calls mode_sel_activity()
 * from usb_cdc_out_plan() directly, so --gc-sections drops this wrapper from
 * the firmware image while the host tests still exercise it. */
void usb_cdc_activity(usb_cdc_t *u);

/* Report latched UART errors through CDC SERIAL_STATE notifications. */
void usb_cdc_report_error(usb_cdc_t *u, uint16_t serial_state_bits);
/*
 * SERIAL_STATE behaviour: DCD and DSR are permanently asserted and included
 * in every notification; Break and Ring are never asserted (SEND_BREAK is not
 * advertised and there is no ring-indicator input).  Error bits are reported
 * once, then cleared back to the DCD|DSR baseline.  Configuration 1 queues an
 * initial DCD|DSR notification; SET_CONFIGURATION(0) and bus reset clear any
 * pending notification.
 *
 * If a notification is pending, build the 10-byte SERIAL_STATE packet and
 * clear the pending flag.  Returns 1 when out[0..9] is valid.
 */
uint8_t usb_cdc_serial_state_notification(usb_cdc_t *u, uint8_t out[10]);

#endif /* BRIDGE_USB_CDC_PROTO_H */
