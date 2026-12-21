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

static void set_default_line_coding(usb_cdc_t *u)
{
    /* 1,000,000 baud, 1 stop bit, no parity, 8 data bits (wire order). */
    u->line_coding[0] = 0x40u;
    u->line_coding[1] = 0x42u;
    u->line_coding[2] = 0x0Fu;
    u->line_coding[3] = 0x00u;
    u->line_coding[4] = 0x00u; /* bCharFormat: 1 stop */
    u->line_coding[5] = 0x00u; /* bParityType: none */
    u->line_coding[6] = 0x08u; /* bDataBits: 8 */
}

/* CDC PSTN 1.2 Table 17 field validation; baud is deliberately unrestricted. */
static uint8_t line_coding_valid(const uint8_t c[7])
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
    u->ep0_state = EP0_STATE_IDLE;
}

static void handle_standard(usb_cdc_t *u, uint8_t bm, uint8_t req,
                            uint16_t wvalue, uint16_t windex, uint16_t wlength)
{
    switch (req) {
    case USB_REQ_GET_STATUS: {
        if (wlength != 2u || wvalue != 0u) {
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
        if (bm != 0x80u || wvalue != 0u || windex != 0u || wlength == 0u) {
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
        usb_cdc_data_reset(u);
        ep0_status_in(u);
        return;

    case USB_REQ_GET_INTERFACE:
        if (bm != 0x81u || wvalue != 0u || (windex != 0u && windex != 1u) ||
            wlength == 0u) {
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
        if (bm != 0x21u || wvalue != 0u || wlength != 7u) {
            ep0_stall(u);
            return;
        }
        u->out_len = 7u;
        u->out_got = 0u;
        u->out_is_line_coding = 1u;
        u->ep0_state = EP0_STATE_DATA_OUT;
        return;

    case CDC_REQ_GET_LINE_CODING:
        if (bm != 0xA1u || wvalue != 0u) {
            ep0_stall(u);
            return;
        }
        memcpy(u->in_ram, u->line_coding, 7u);
        ep0_reply_ram(u, 7u, wlength);
        return;

    case CDC_REQ_SET_CONTROL_LINE_STATE:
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
    uint8_t remain;

    *len = 0;

    if (u->ep0_state == EP0_STATE_DATA_IN) {
        if (u->in_zlp) {
            /* Terminating ZLP for a reply that ended on an EP0 packet boundary. */
            u->in_zlp = 0;
            u->ep0_state = EP0_STATE_STATUS_OUT;
            return 1;
        }
        remain = (uint8_t)(u->in_total - u->in_sent);
        n = (remain > (uint8_t)USB_CDC_EP0_MPS) ? (uint8_t)USB_CDC_EP0_MPS : remain;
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
                memcpy(u->line_coding, u->out_buf, 7u);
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

cdc_in_action_t usb_cdc_in_plan(usb_cdc_t *u, const ring_t *rx, uint16_t now_ms,
                                uint8_t *len)
{
    uint8_t avail;

    *len = 0;
    if (!u->configured) {
        return CDC_IN_NONE;
    }
    avail = ring_count(rx);
    if (avail >= (uint8_t)USB_CDC_BULK_MPS) {
        *len = (uint8_t)USB_CDC_BULK_MPS;
        return CDC_IN_DATA;
    }
    if (avail > 0u) {
        if (u->in.zlp_due) {
            /* Data after a full packet terminates the transfer by itself. */
            *len = avail;
            return CDC_IN_DATA;
        }
        if (!u->in.partial_waiting) {
            u->in.partial_waiting = 1;
            u->in.partial_since_ms = now_ms;
            return CDC_IN_NONE;
        }
        if ((uint16_t)(now_ms - u->in.partial_since_ms) >=
            (uint16_t)MSP430PROG_IN_FLUSH_MS) {
            *len = avail;
            return CDC_IN_DATA;
        }
        return CDC_IN_NONE;
    }
    if (u->in.zlp_due) {
        return CDC_IN_ZLP;
    }
    return CDC_IN_NONE;
}

void usb_cdc_in_sent(usb_cdc_t *u, uint8_t len)
{
    u->in.partial_waiting = 0;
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

void usb_cdc_data_reset(usb_cdc_t *u)
{
    memset(&u->in, 0, sizeof(u->in));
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
    /* Error bits are reported once; DCD/DSR stay asserted. */
    u->serial_state &= (CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
    u->notify_pending = 0;
    return 1;
}
