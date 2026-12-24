/*
 * usb_cdc_proto.c - portable USB CDC ACM control/data state machine.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 */
#include "usb_cdc_proto.h"
#include "descriptors.h"
#include <string.h>

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/*
 * Compile-time bounds for generated control replies and OUT payloads.
 * Generated RAM replies are GET_STATUS (2), GET_CONFIGURATION (1),
 * GET_INTERFACE (1) and GET_LINE_CODING (7, the largest); the only control
 * OUT data stage is SET_LINE_CODING (7).  The SERIAL_STATE notification is
 * 10 bytes and must fit one EP1 bank.
 */
_Static_assert(USB_CDC_EP0_IN_RAM_SIZE >= USB_CDC_LINE_CODING_LEN,
               "EP0 reply buffer too small for GET_LINE_CODING");
_Static_assert(USB_CDC_EP0_IN_RAM_SIZE >= 2u,
               "EP0 reply buffer too small for GET_STATUS");
_Static_assert(USB_CDC_EP0_OUT_BUF_LEN >= USB_CDC_LINE_CODING_LEN,
               "EP0 OUT buffer too small for SET_LINE_CODING");
_Static_assert(USB_CDC_NOTIFY_MPS >= 10u,
               "EP1 bank too small for CDC SERIAL_STATE notification");

static void ep0_stall(usb_cdc_t *u)
{
    u->ep0_state = EP0_STATE_STALL;
}

static void ep0_status_in(usb_cdc_t *u)
{
    u->ep0_state = EP0_STATE_STATUS_IN;
    u->in_total = 0;
    u->in_sent = 0;
    u->in_zlp = 0;
}

/*
 * Control-read wLength policy (USB 2.0 9.3.5): return min(len, wLength)
 * bytes.  A shorter wLength truncates the reply; wLength == 0 is a valid
 * read with no data stage, completed by the status IN ZLP.  The static
 * assertions above keep every generated reply within in_ram.
 */
static void ep0_reply_ram(usb_cdc_t *u, uint8_t len, uint16_t wlength)
{
    uint16_t n = len;

    if (n > wlength) {
        n = wlength;
    }
    u->in_flash = 0;
    u->in_is_ram = 1;
    u->in_total = n;
    u->in_sent = 0;
    u->in_zlp = 0;
    u->in_wlength = wlength;
    u->ep0_state = (n == 0) ? EP0_STATE_STATUS_IN : EP0_STATE_DATA_IN;
}

static void ep0_reply_flash(usb_cdc_t *u, const uint8_t *p, uint16_t len,
                            uint16_t wlength)
{
    uint16_t n = len;

    if (n > wlength) {
        n = wlength;
    }
    u->in_flash = p;
    u->in_is_ram = 0;
    u->in_total = n;
    u->in_sent = 0;
    u->in_zlp = 0;
    u->in_wlength = wlength;
    u->ep0_state = (n == 0) ? EP0_STATE_STATUS_IN : EP0_STATE_DATA_IN;
}

/* Compile-time guards tying probe baud, divisor and default line coding. */
_Static_assert(MSP430PROG_PROBE_BAUD == LINK_BAUD,
               "probe mode must use the fixed link rate");
_Static_assert(
    ((uint32_t)MSP430PROG_LINK_BAUD_BYTE(0) |
     ((uint32_t)MSP430PROG_LINK_BAUD_BYTE(1) << 8) |
     ((uint32_t)MSP430PROG_LINK_BAUD_BYTE(2) << 16) |
     ((uint32_t)MSP430PROG_LINK_BAUD_BYTE(3) << 24)) == LINK_BAUD,
    "default CDC line coding must reconstruct LINK_BAUD");

static void set_default_line_coding(usb_cdc_t *u)
{
    /* Fixed link rate, 1 stop bit, no parity, 8 data bits (wire order). */
    u->line_coding[0] = MSP430PROG_LINK_BAUD_BYTE(0);
    u->line_coding[1] = MSP430PROG_LINK_BAUD_BYTE(1);
    u->line_coding[2] = MSP430PROG_LINK_BAUD_BYTE(2);
    u->line_coding[3] = MSP430PROG_LINK_BAUD_BYTE(3);
    u->line_coding[4] = 0x00u; /* bCharFormat: 1 stop */
    u->line_coding[5] = 0x00u; /* bParityType: none */
    u->line_coding[6] = 0x08u; /* bDataBits: 8 */
}

/*
 * Reset CDC/bridge operational state to probe defaults on SET_CONFIGURATION.
 * The host-to-2560 pass-through must never survive (re)configuration: PD7/DTR
 * returns high, logical DTR/RTS and line coding return to defaults, and any
 * stale SERIAL_STATE notification/error bits are cancelled.  Selecting the
 * configured state queues one fresh initial DCD|DSR notification; the
 * deconfigured state leaves no notification pending.  Address and
 * configuration selection fields are owned by the caller.
 */
static void reset_bridge_state(usb_cdc_t *u, uint8_t configured)
{
    mode_sel_init(&u->mode);
    set_default_line_coding(u);
    u->control_line_state = 0;
    u->serial_state = CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR;
    u->notify_pending = configured ? 1u : 0u;
}

/*
 * CDC PSTN 1.2 Table 17 field-range validation; dwDTERate is deliberately
 * unrestricted because line coding is virtual metadata for the fixed 1 Mbaud
 * physical link.  bCharFormat 1.5 stop bits is accepted for every supported
 * data width: the 1.5-stop/5-bit convention is not enforced cross-field
 * because bCharFormat is metadata only (the physical link always consumes
 * the 8N1 classification) and rejecting it would add an unnecessary host
 * compatibility break.
 */
static uint8_t line_coding_valid(const uint8_t c[USB_CDC_LINE_CODING_LEN])
{
    if (c[4] > 2u) { /* 0 = 1 stop, 1 = 1.5, 2 = 2 */
        return 0;
    }
    if (c[5] > 4u) { /* 0 = none, 1 = odd, 2 = even, 3 = mark, 4 = space */
        return 0;
    }
    switch (c[6]) {
    case 5u:
    case 6u:
    case 7u:
    case 8u:
    case 16u:
        return 1;
    default:
        return 0;
    }
}

static void reset_transfer(usb_cdc_t *u)
{
    u->in_flash = 0;
    u->in_is_ram = 0;
    u->in_zlp = 0;
    u->in_total = 0;
    u->in_sent = 0;
    u->in_wlength = 0;
    u->out_got = 0;
    u->out_len = 0;
    u->out_is_line_coding = 0;
    /* A new SETUP aborts any earlier SET_ADDRESS whose status stage had not
     * completed yet; the pending address must not leak into this transfer. */
    u->address_pending_valid = 0;
    u->address_changed = 0;
    u->ep0_state = EP0_STATE_IDLE;
}

static void handle_standard(usb_cdc_t *u, uint8_t bm, uint8_t req,
                            uint16_t wvalue, uint16_t windex, uint16_t wlength)
{
    /* USB 2.0 9.2: interface/endpoint-addressed standard requests are only
     * defined in the Configured state.  Device-recipient requests
     * (GET_DESCRIPTOR, SET_ADDRESS, GET/SET_CONFIGURATION, GET_STATUS device)
     * stay available in Default and Address states. */
    if ((bm & USB_REQ_RECIP_MASK) != USB_REQ_RECIP_DEVICE && !u->configured) {
        ep0_stall(u);
        return;
    }

    switch (req) {
    case USB_REQ_GET_STATUS: {
        /* wValue must be zero; wLength is handled by ep0_reply_ram's
         * min(reply, wLength) policy (0 = status-only read, 1 = truncated). */
        if (wvalue != 0u) {
            ep0_stall(u);
            return;
        }
        if (bm == 0x80u) { /* device */
            if (windex != 0u) {
                ep0_stall(u);
                return;
            }
            /* Bus powered, remote wakeup not supported. */
            u->in_ram[0] = 0x00u;
            u->in_ram[1] = 0x00u;
            ep0_reply_ram(u, 2u, wlength);
            return;
        }
        if (bm == 0x81u) { /* interface */
            if (windex != 0u && windex != 1u) {
                ep0_stall(u);
                return;
            }
            u->in_ram[0] = 0x00u;
            u->in_ram[1] = 0x00u;
            ep0_reply_ram(u, 2u, wlength);
            return;
        }
        if (bm == 0x82u) { /* endpoint */
            uint8_t halted = 0;
            switch (windex) {
            case 0x00u:
            case 0x80u:
                halted = 0;
                break;
            case USB_EP_ADDR_NOTIFY_IN:
                halted = u->ep_halt[1];
                break;
            case USB_EP_ADDR_BULK_OUT:
                halted = u->ep_halt[2];
                break;
            case USB_EP_ADDR_BULK_IN:
                halted = u->ep_halt[3];
                break;
            default:
                ep0_stall(u);
                return;
            }
            u->in_ram[0] = halted ? 1u : 0u;
            u->in_ram[1] = 0x00u;
            ep0_reply_ram(u, 2u, wlength);
            return;
        }
        ep0_stall(u);
        return;
    }

    case USB_REQ_CLEAR_FEATURE:
    case USB_REQ_SET_FEATURE: {
        uint8_t ep;
        if (wlength != 0u) {
            ep0_stall(u);
            return;
        }
        if (bm == 0x02u) { /* endpoint */
            if (wvalue != 0u) { /* only ENDPOINT_HALT */
                ep0_stall(u);
                return;
            }
            if (windex == USB_EP_ADDR_NOTIFY_IN) {
                ep = 1;
            } else if (windex == USB_EP_ADDR_BULK_OUT) {
                ep = 2;
            } else if (windex == USB_EP_ADDR_BULK_IN) {
                ep = 3;
            } else {
                ep0_stall(u);
                return;
            }
            u->ep_halt[ep] = (req == USB_REQ_SET_FEATURE) ? 1u : 0u;
            /* Flag every CLEAR_FEATURE(ENDPOINT_HALT) so the HAL issues
             * RSTDT even when the endpoint was already unhalted; a following
             * SET_FEATURE supersedes a not-yet-applied toggle reset. */
            u->ep_toggle_reset[ep] =
                (req == USB_REQ_CLEAR_FEATURE) ? 1u : 0u;
            /* T29: flag the rare halt/toggle change so HAL poll_data can
             * skip the per-iteration halt comparison in the idle hot path. */
            u->halt_dirty = 1;
            ep0_status_in(u);
            return;
        }
        /* Device remote wakeup is not advertised; other recipients unknown. */
        ep0_stall(u);
        return;
    }

    case USB_REQ_SET_ADDRESS:
        if (bm != 0x00u || wvalue > 0x7Fu || windex != 0u || wlength != 0u) {
            ep0_stall(u);
            return;
        }
        u->address_pending = (uint8_t)wvalue;
        u->address_pending_valid = 1;
        ep0_status_in(u);
        return;

    case USB_REQ_GET_DESCRIPTOR: {
        const uint8_t *p;
        uint16_t len = 0;
        uint8_t dtype;
        uint8_t didx;

        if (bm != 0x80u) {
            ep0_stall(u);
            return;
        }
        dtype = (uint8_t)(wvalue >> 8);
        didx = (uint8_t)(wvalue & 0xFFu);
        switch (dtype) {
        case USB_DESC_TYPE_DEVICE:
            if (didx != 0u || windex != 0u) {
                ep0_stall(u);
                return;
            }
            p = usb_desc_device(&len);
            break;
        case USB_DESC_TYPE_CONFIGURATION:
            if (didx != 0u || windex != 0u) {
                ep0_stall(u);
                return;
            }
            p = usb_desc_config(&len);
            break;
        case USB_DESC_TYPE_STRING:
            if (didx >= USB_DESC_STRING_COUNT) {
                ep0_stall(u);
                return;
            }
            if (didx == 0u) {
                if (windex != 0u) {
                    ep0_stall(u);
                    return;
                }
            } else if (windex != USB_DESC_LANGID) {
                ep0_stall(u);
                return;
            }
            p = usb_desc_string(didx, &len);
            break;
        default:
            /* Device qualifier, other-speed config, BOS, interface, ... */
            ep0_stall(u);
            return;
        }
        if (p == 0 || len == 0u) {
            ep0_stall(u);
            return;
        }
        ep0_reply_flash(u, p, len, wlength);
        return;
    }

    case USB_REQ_SET_DESCRIPTOR:
        ep0_stall(u);
        return;

    case USB_REQ_GET_CONFIGURATION:
        if (bm != 0x80u || wvalue != 0u || windex != 0u) {
            ep0_stall(u);
            return;
        }
        u->in_ram[0] = u->config_value;
        ep0_reply_ram(u, 1u, wlength);
        return;

    case USB_REQ_SET_CONFIGURATION:
        if (bm != 0x00u || wvalue > 1u || windex != 0u || wlength != 0u) {
            ep0_stall(u);
            return;
        }
        u->config_value = (uint8_t)wvalue;
        u->configured = (wvalue != 0u) ? 1u : 0u;
        u->config_generation++;
        memset(u->ep_halt, 0, sizeof(u->ep_halt));
        memset(u->ep_toggle_reset, 0, sizeof(u->ep_toggle_reset));
        /* sync_endpoints() clears/reallocates every data endpoint and resets
         * s_hw_halt, so no separate halt sync is pending after configure. */
        u->halt_dirty = 0;
        reset_bridge_state(u, u->configured);
        usb_cdc_data_reset(u);
        ep0_status_in(u);
        return;

    case USB_REQ_GET_INTERFACE:
        if (bm != 0x81u || wvalue != 0u || (windex != 0u && windex != 1u)) {
            ep0_stall(u);
            return;
        }
        u->in_ram[0] = 0x00u; /* alternate setting 0 */
        ep0_reply_ram(u, 1u, wlength);
        return;

    case USB_REQ_SET_INTERFACE:
        if (bm != 0x01u || wvalue != 0u || (windex != 0u && windex != 1u) ||
            wlength != 0u) {
            ep0_stall(u);
            return;
        }
        ep0_status_in(u);
        return;

    default: /* SYNCH_FRAME and unknown standard requests */
        ep0_stall(u);
        return;
    }
}

static void handle_class(usb_cdc_t *u, uint8_t bm, uint8_t req,
                         uint16_t wvalue, uint16_t windex, uint16_t wlength)
{
    /* Every supported CDC request is interface-addressed and therefore only
     * valid once the device is configured (USB 2.0 9.2, CDC PSTN 1.2). */
    if (!u->configured) {
        ep0_stall(u);
        return;
    }
    /* All supported CDC ACM requests target the communications interface 0. */
    if (bm == 0x21u || bm == 0xA1u) {
        if (windex != 0u) {
            ep0_stall(u);
            return;
        }
    } else {
        ep0_stall(u);
        return;
    }

    switch (req) {
    case CDC_REQ_SET_LINE_CODING:
        if (bm != 0x21u || wvalue != 0u ||
            wlength != USB_CDC_LINE_CODING_LEN) {
            ep0_stall(u);
            return;
        }
        u->out_len = USB_CDC_LINE_CODING_LEN;
        u->out_got = 0u;
        u->out_is_line_coding = 1u;
        u->ep0_state = EP0_STATE_DATA_OUT;
        return;

    case CDC_REQ_GET_LINE_CODING:
        if (bm != 0xA1u || wvalue != 0u) {
            ep0_stall(u);
            return;
        }
        memcpy(u->in_ram, u->line_coding, USB_CDC_LINE_CODING_LEN);
        ep0_reply_ram(u, (uint8_t)USB_CDC_LINE_CODING_LEN, wlength);
        return;

    case CDC_REQ_SET_CONTROL_LINE_STATE:
        /* CDC PSTN 1.2 Table 18: wValue bit 0 = DTR, bit 1 = RTS; bits
         * 15..2 are reserved and must be zero.  Stall malformed values
         * (reject reserved bits) without changing DTR/RTS state. */
        if (bm != 0x21u || wvalue > 0x0003u || wlength != 0u) {
            ep0_stall(u);
            return;
        }
        u->control_line_state = (uint8_t)wvalue;
        mode_sel_on_control_line(&u->mode, (uint8_t)(wvalue & 0x01u),
                                 (uint8_t)((wvalue >> 1) & 0x01u));
        ep0_status_in(u);
        return;

    default:
        /* SEND_BREAK is not advertised in the ACM descriptor; neither are
         * encapsulated commands, comm features or unknown class requests. */
        ep0_stall(u);
        return;
    }
}

void usb_cdc_init(usb_cdc_t *u)
{
    memset(u, 0, sizeof(*u));
    mode_sel_init(&u->mode);
    set_default_line_coding(u);
    u->ep0_state = EP0_STATE_IDLE;
    u->serial_state = CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR;
}

void usb_cdc_bus_reset(usb_cdc_t *u)
{
    uint8_t keep_seq = u->data_flush_seq;

    memset(u, 0, sizeof(*u));
    u->data_flush_seq = (uint8_t)(keep_seq + 1u);
    mode_sel_init(&u->mode);
    set_default_line_coding(u);
    u->ep0_state = EP0_STATE_IDLE;
    u->serial_state = CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR;
}

void usb_cdc_suspend(usb_cdc_t *u, uint8_t suspended)
{
    u->suspended = suspended ? 1u : 0u;
}

void usb_cdc_setup(usb_cdc_t *u, const uint8_t setup[8])
{
    uint8_t bm;
    uint8_t req;
    uint16_t wvalue;
    uint16_t windex;
    uint16_t wlength;

    memcpy(u->setup, setup, 8u);
    /* A new SETUP always aborts the previous data/status stage. */
    reset_transfer(u);

    bm = setup[0];
    req = setup[1];
    wvalue = get_le16(setup + 2);
    windex = get_le16(setup + 4);
    wlength = get_le16(setup + 6);

    switch (bm & USB_REQ_TYPE_MASK) {
    case USB_REQ_TYPE_STD:
        handle_standard(u, bm, req, wvalue, windex, wlength);
        break;
    case USB_REQ_TYPE_CLASS:
        handle_class(u, bm, req, wvalue, windex, wlength);
        break;
    default:
        ep0_stall(u);
        break;
    }
}

uint8_t usb_cdc_ep0_next_in(usb_cdc_t *u, uint8_t *buf, uint8_t *len)
{
    uint8_t i;
    uint8_t n;
    uint16_t remain;

    *len = 0;

    if (u->ep0_state == EP0_STATE_DATA_IN) {
        if (u->in_zlp) {
            /* Terminating ZLP for a reply that ended on an EP0 packet boundary. */
            u->in_zlp = 0;
            u->ep0_state = EP0_STATE_STATUS_OUT;
            return 1;
        }
        /* in_total never exceeds the source reply length; keep the full
         * 16-bit remaining count so replies > 255 bytes cannot truncate. */
        remain = (uint16_t)(u->in_total - u->in_sent);
        n = (remain > (uint16_t)USB_CDC_EP0_MPS)
                ? (uint8_t)USB_CDC_EP0_MPS
                : (uint8_t)remain;
        for (i = 0; i < n; i++) {
            uint16_t idx = (uint16_t)(u->in_sent + i);
            if (u->in_is_ram) {
                buf[i] = u->in_ram[idx];
            } else {
                buf[i] = USB_DESC_READ(u->in_flash + idx);
            }
        }
        u->in_sent = (uint16_t)(u->in_sent + n);
        *len = n;
        if (u->in_sent >= u->in_total) {
            if (u->in_sent < u->in_wlength &&
                (u->in_sent % (uint16_t)USB_CDC_EP0_MPS) == 0u) {
                u->in_zlp = 1;
            } else {
                u->ep0_state = EP0_STATE_STATUS_OUT;
            }
        }
        return 1;
    }

    if (u->ep0_state == EP0_STATE_STATUS_IN) {
        u->ep0_state = EP0_STATE_IDLE;
        if (u->address_pending_valid) {
            u->address = u->address_pending;
            u->address_pending_valid = 0;
            u->address_changed = 1;
        }
        return 1; /* len stays 0: zero-length status packet */
    }

    return 0;
}

void usb_cdc_ep0_out(usb_cdc_t *u, const uint8_t *data, uint8_t len)
{
    uint32_t baud;

    if (u->ep0_state == EP0_STATE_STATUS_OUT) {
        if (len != 0u) {
            ep0_stall(u);
            return;
        }
        u->ep0_state = EP0_STATE_IDLE;
        return;
    }

    if (u->ep0_state == EP0_STATE_DATA_OUT) {
        if (len == 0u || (uint16_t)u->out_got + len > u->out_len) {
            ep0_stall(u);
            return;
        }
        memcpy(u->out_buf + u->out_got, data, len);
        u->out_got = (uint8_t)(u->out_got + len);
        if (u->out_got == u->out_len) {
            if (u->out_is_line_coding) {
                if (!line_coding_valid(u->out_buf)) {
                    ep0_stall(u);
                    return;
                }
                memcpy(u->line_coding, u->out_buf, USB_CDC_LINE_CODING_LEN);
                baud = get_le32(u->out_buf);
                mode_sel_on_line_coding(&u->mode, baud, u->out_buf[4],
                                        u->out_buf[5], u->out_buf[6]);
                u->out_is_line_coding = 0;
            }
            u->ep0_state = EP0_STATE_STATUS_IN;
            return;
        }
        /* Short packet before wLength bytes arrived: malformed write. */
        if (len < (uint8_t)USB_CDC_EP0_MPS) {
            ep0_stall(u);
        }
        return;
    }

    /* OUT data or status arriving when none is expected. */
    ep0_stall(u);
}

void usb_cdc_ep0_stall(usb_cdc_t *u)
{
    /* Discard any partially received control OUT data; the HAL has already
     * stalled the endpoint in hardware.  The next SETUP restarts cleanly. */
    u->out_got = 0;
    u->out_len = 0;
    u->out_is_line_coding = 0;
    ep0_stall(u);
}

/*
 * Sub-millisecond elapsed time between two coherent (ms, tick) samples from
 * main.c's combined coherent sample/latch block.  The 16-bit millisecond
 * difference is modular,
 * so samples that straddle the 0xFFFF -> 0x0000 wrap still yield the correct
 * small positive delta.  The sampler rejects a compare-match straddle (old
 * s_ms paired with post-wrap TCNT0), so stored timestamps cannot appear
 * ~1 ms older than they are and trigger an early partial flush or ZLP grace
 * expiry.  The clamp is only a defensive guard against a bogus future
 * timestamp.
 *
 * T29 hot-path form: with the default 1 ms cap every timing threshold is at
 * most MSP430PROG_TIME_TICKS_PER_MS (250 ticks), so comparing modular ms and
 * signed sub-ms phases in 16-bit arithmetic is exactly equivalent to the
 * original 32-bit elapsed_ticks() calculation (including the negative-tick
 * clamp and 16-bit wrap) without a per-poll multiply:
 *   - dms >= 2 implies at least 2*TPM - (TPM - 1) = TPM + 1 ticks, above
 *     every valid threshold;
 *   - dms == 0/1 gives ticks = now_tick - since_tick (+ TPM for dms == 1)
 *     in the exact int16 range -249..499.
 * Non-default MSP430PROG_IN_FLUSH_MS builds keep the full 32-bit helper.
 */
#define MSP430PROG_IN_FLUSH_TICKS                                      \
    ((uint32_t)MSP430PROG_IN_FLUSH_MS *                                 \
     (uint32_t)MSP430PROG_TIME_TICKS_PER_MS)
#define MSP430PROG_IN_MAX_TICKS                                        \
    ((MSP430PROG_IN_FLUSH_TICKS > 0xFFFFUL)                            \
         ? 0xFFFFUL                                                    \
         : ((MSP430PROG_IN_FLUSH_TICKS == 0UL) ? 1UL                   \
                                               : MSP430PROG_IN_FLUSH_TICKS))
#define MSP430PROG_PROBE_BYTE_TICKS                                    \
    ((10UL * (uint32_t)MSP430PROG_TIME_TICKS_PER_MS * 1000UL +         \
      MSP430PROG_PROBE_BAUD - 1UL) /                                   \
     MSP430PROG_PROBE_BAUD)
#define MSP430PROG_PROBE_IDLE_RAW                                      \
    (((MSP430PROG_PROBE_BYTE_TICKS == 0UL) ? 1UL                       \
                                           : MSP430PROG_PROBE_BYTE_TICKS) * \
     (uint32_t)MSP430PROG_IN_IDLE_BYTES)
#define MSP430PROG_PROBE_IDLE_TICKS                                    \
    ((MSP430PROG_PROBE_IDLE_RAW == 0UL)                                \
         ? 1UL                                                         \
         : ((MSP430PROG_PROBE_IDLE_RAW > MSP430PROG_IN_MAX_TICKS)      \
                ? MSP430PROG_IN_MAX_TICKS                              \
                : MSP430PROG_PROBE_IDLE_RAW))

#if MSP430PROG_IN_FLUSH_MS == 1u
#define IN_TIMING_FAST 1
#define IN_FLUSH_THRESHOLD ((uint16_t)MSP430PROG_IN_FLUSH_TICKS)

_Static_assert(MSP430PROG_TIME_TICKS_PER_MS <= 0xFFUL,
               "fast timing threshold must fit 8-bit tick comparisons");
_Static_assert(MSP430PROG_IN_MAX_TICKS <= 0xFFUL,
               "fast timing thresholds must fit 8-bit tick comparisons");

/*
 * T30 hot-path form: with 1 ms flush / TPM ticks per ms every valid threshold
 * is <= TPM <= 255, so the modular (ms, tick) comparison is exactly:
 *   dms > 1: elapsed >= TPM + 1 > threshold -> true
 *   dms == 0: elapsed = now_tick - since_tick in [-TPM+1, TPM-1]; true iff
 *             now_tick >= since_tick and 8-bit difference >= threshold
 *   dms == 1: elapsed = TPM + now_tick - since_tick in [1, 2*TPM-1];
 *             if now_tick >= since_tick it is >= TPM >= threshold, else it is
 *             TPM - (since_tick - now_tick) >= threshold iff
 *             (since_tick - now_tick) <= TPM - threshold.
 * This is algebraically identical to the previous int16/32-bit check
 * (including the negative-tick clamp and 16-bit ms wrap) with 8-bit compares.
 */
static uint8_t elapsed_ticks_ge(uint16_t now_ms, uint8_t now_tick,
                                uint16_t since_ms, uint8_t since_tick,
                                uint16_t threshold)
{
    uint16_t dms = (uint16_t)(now_ms - since_ms);
    uint8_t th = (uint8_t)threshold;

    if (dms > 1u) {
        return 1u;
    }
    if (dms == 0u) {
        if (now_tick < since_tick) {
            return 0u;
        }
        return ((uint8_t)(now_tick - since_tick) >= th) ? 1u : 0u;
    }
    if (now_tick >= since_tick) {
        return 1u;
    }
    return ((uint8_t)(since_tick - now_tick) <=
            (uint8_t)((uint8_t)MSP430PROG_TIME_TICKS_PER_MS - th))
               ? 1u
               : 0u;
}
#else
#define IN_TIMING_FAST 0
#define IN_FLUSH_THRESHOLD MSP430PROG_IN_FLUSH_TICKS

static uint32_t elapsed_ticks(uint16_t now_ms, uint8_t now_tick,
                              uint16_t since_ms, uint8_t since_tick)
{
    uint32_t dms = (uint16_t)(now_ms - since_ms);
    int32_t ticks = (int32_t)(dms * (uint32_t)MSP430PROG_TIME_TICKS_PER_MS) +
                    (int32_t)now_tick - (int32_t)since_tick;

    return (ticks > 0) ? (uint32_t)ticks : 0u;
}

static uint8_t elapsed_ticks_ge(uint16_t now_ms, uint8_t now_tick,
                                uint16_t since_ms, uint8_t since_tick,
                                uint32_t threshold)
{
    return (elapsed_ticks(now_ms, now_tick, since_ms, since_tick) >= threshold)
               ? 1u
               : 0u;
}
#endif

/*
 * Idle-gap threshold for a partial bulk-IN packet, in Timer0 ticks:
 * MSP430PROG_IN_IDLE_BYTES UART byte times (10 bits each) at the current
 * UART baud, rounded up to whole ticks and capped at the worst-case
 * MSP430PROG_IN_FLUSH_MS window.  Computed once when a partial packet starts
 * waiting, never on the full-packet/ISR hot path.  Kept out-of-line so the
 * divide/32-bit arithmetic does not inflate the packetizer hot path, and the
 * common fixed probe rate resolves to a compile-time constant (9 ticks at
 * 1 Mbaud / 250 ticks per ms).
 */
static uint16_t __attribute__((noinline))
partial_idle_ticks(uint32_t baud)
{
    uint32_t max_ticks = (uint32_t)MSP430PROG_IN_MAX_TICKS;
    uint32_t byte_ticks;
    uint32_t gap;

    if (baud == 0UL) {
        baud = MSP430PROG_PROBE_BAUD;
    }
    if (baud == MSP430PROG_PROBE_BAUD) {
        return (uint16_t)MSP430PROG_PROBE_IDLE_TICKS;
    }
    /* ceil(10 bits * ticks_per_ms * 1000 ms/s / baud) */
    byte_ticks = (10UL *
                      (uint32_t)MSP430PROG_TIME_TICKS_PER_MS * 1000UL +
                  baud - 1UL) /
                 baud;
    if (byte_ticks == 0UL) {
        byte_ticks = 1UL;
    }
    gap = byte_ticks * (uint32_t)MSP430PROG_IN_IDLE_BYTES;
    if (gap == 0UL) {
        gap = 1UL;
    }
    if (gap > max_ticks) {
        gap = max_ticks;
    }
    return (uint16_t)gap;
}

cdc_in_action_t usb_cdc_in_plan_avail(usb_cdc_t *u, uint8_t avail,
                                      uint16_t now_ms, uint8_t now_tick,
                                      uint8_t *len)
{
    *len = 0;
    if (!u->configured) {
        return CDC_IN_NONE;
    }
    if (avail >= (uint8_t)USB_CDC_BULK_MPS) {
        /* A full packet always goes out immediately.  If zlp_due was set,
         * usb_cdc_in_sent() keeps it set: the next full packet continues the
         * same host transfer and the terminating ZLP/short packet is decided
         * after the final packet. */
        u->in.zlp_waiting = 0;
        *len = (uint8_t)USB_CDC_BULK_MPS;
        return CDC_IN_DATA;
    }
    if (avail > 0u) {
        /* 1..63 bytes: data after a full packet is framed by the same
         * partial rule.  A short flush terminates the transfer (clearing
         * zlp_due in usb_cdc_in_sent()); reaching 64 bytes instead sends a
         * full packet above and keeps zlp_due set.  Data arriving during the
         * deferred-ZLP grace cancels the empty-ring graceful wait. */
        u->in.zlp_waiting = 0;
        if (!u->in.partial_waiting) {
            u->in.partial_waiting = 1;
            u->in.partial_since_ms = now_ms;
            u->in.partial_since_tick = now_tick;
            u->in.partial_activity_ms = now_ms;
            u->in.partial_activity_tick = now_tick;
            u->in.partial_last_count = avail;
            /* Fixed probe baud resolves to the compile-time idle gap;
             * avoid the out-of-line divide helper call in the common case.
             * partial_idle_ticks() still handles every pass-through rate. */
            if (u->mode.uart_baud == MSP430PROG_PROBE_BAUD) {
                u->in.partial_idle_ticks =
                    (uint16_t)MSP430PROG_PROBE_IDLE_TICKS;
            } else {
                u->in.partial_idle_ticks =
                    partial_idle_ticks(u->mode.uart_baud);
            }
            return CDC_IN_NONE;
        }
        if (avail != u->in.partial_last_count) {
            /* New bytes keep arriving: restart the idle-gap window. */
            u->in.partial_last_count = avail;
            u->in.partial_activity_ms = now_ms;
            u->in.partial_activity_tick = now_tick;
        }
        if (elapsed_ticks_ge(now_ms, now_tick,
                             u->in.partial_activity_ms,
                             u->in.partial_activity_tick,
                             u->in.partial_idle_ticks) ||
            elapsed_ticks_ge(now_ms, now_tick,
                             u->in.partial_since_ms,
                             u->in.partial_since_tick,
                             IN_FLUSH_THRESHOLD)) {
            *len = avail;
            return CDC_IN_DATA;
        }
        return CDC_IN_NONE;
    }
    /* Empty ring. */
    u->in.partial_waiting = 0;
    if (u->in.zlp_due) {
        /* Defer the terminating ZLP for a bounded grace period: during a
         * continuous stream the next byte is typically only ~10 us away, so
         * consuming an IN transaction with a ZLP would waste a host slot. */
        if (!u->in.zlp_waiting) {
            u->in.zlp_waiting = 1;
            u->in.zlp_since_ms = now_ms;
        }
        if ((uint16_t)(now_ms - u->in.zlp_since_ms) >=
            (uint16_t)MSP430PROG_IN_ZLP_GRACE_MS) {
            return CDC_IN_ZLP;
        }
    }
    return CDC_IN_NONE;
}

cdc_in_action_t usb_cdc_in_plan(usb_cdc_t *u, const ring_t *rx,
                                uint16_t now_ms, uint8_t now_tick, uint8_t *len)
{
    return usb_cdc_in_plan_avail(u, ring_count(rx), now_ms, now_tick, len);
}

void usb_cdc_in_sent(usb_cdc_t *u, uint8_t len)
{
    u->in.partial_waiting = 0;
    u->in.zlp_waiting = 0;
    u->in.zlp_due = (len == (uint8_t)USB_CDC_BULK_MPS) ? 1u : 0u;
}

cdc_out_action_t usb_cdc_out_plan(usb_cdc_t *u, uint16_t tx_free,
                                  uint8_t packet_len)
{
    if (!u->configured) {
        return CDC_OUT_RECYCLE;
    }
    if (packet_len == 0u || packet_len > (uint8_t)USB_CDC_BULK_MPS) {
        /* OUT ZLPs and impossible byte counts are recycled, never delivered. */
        return CDC_OUT_RECYCLE;
    }
    if (tx_free < packet_len) {
        /* Leave the OUT bank occupied so the USB controller NAKs the host. */
        return CDC_OUT_BACKPRESSURE;
    }
    mode_sel_activity(&u->mode);
    return CDC_OUT_ACCEPT;
}

void usb_cdc_in_reset(usb_cdc_t *u)
{
    memset(&u->in, 0, sizeof(u->in));
}

void usb_cdc_data_reset(usb_cdc_t *u)
{
    usb_cdc_in_reset(u);
    u->data_flush_seq++;
}

void usb_cdc_activity(usb_cdc_t *u)
{
    mode_sel_activity(&u->mode);
}

void usb_cdc_report_error(usb_cdc_t *u, uint16_t serial_state_bits)
{
    u->serial_state |= serial_state_bits;
    u->notify_pending = 1;
}

uint8_t usb_cdc_serial_state_notification(usb_cdc_t *u, uint8_t out[10])
{
    if (!u->notify_pending) {
        return 0;
    }
    out[0] = 0xA1u; /* device-to-host, class, interface */
    out[1] = CDC_NOTIF_SERIAL_STATE;
    out[2] = 0x00u;
    out[3] = 0x00u;
    out[4] = 0x00u; /* wIndex: communications interface 0 */
    out[5] = 0x00u;
    out[6] = 0x02u; /* wLength = 2 */
    out[7] = 0x00u;
    out[8] = (uint8_t)(u->serial_state & 0xFFu);
    out[9] = (uint8_t)(u->serial_state >> 8);
    /* Error bits are reported once; DCD/DSR stay asserted and Break/Ring
     * are never generated. */
    u->serial_state &= (CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
    u->notify_pending = 0;
    return 1;
}
