/*
 * avr_sim.c - bounded host-side ATmega16U2 SFR/register model.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * See avr_sim.h for scope.  Only the registers used by firmware/src/avr_usb.c
 * and avr_uart.c are modeled.  Writes to latched registers are observed on
 * the next register access (or avr_sim_flush()) so read-modify-write
 * sequences such as UEINTX &= ~flag are handled in chronological order.
 */
#include <avr/io.h>
#include <string.h>
#include "avr_sim.h"

avr_sim_t avr_sim;

#define UDINT_IMPL_MASK 0x7Du
#define CFG1_ALLOC 0x02u
#define UEDATX_READ_SENTINEL 0xFFu

enum {
    PK_NONE = 0,
    PK_UDINT,
    PK_UERST,
    PK_UCSR1A,
    PK_UCSR1B,
    PK_UEDATX,
    PK_UDR1,
    PK_UECONX,
    PK_UESTA0X,
    PK_UEINTX
};

extern void avr_sim_USART1_UDRE_vect(void);

static void log_event(uint8_t kind, uint8_t a, uint8_t b)
{
    if (avr_sim.log_count < AVR_SIM_LOG_MAX) {
        avr_sim_ev_t *ev = &avr_sim.log[avr_sim.log_count++];
        ev->kind = kind;
        ev->a = a;
        ev->b = b;
    }
}

static uint8_t bank_index(void)
{
    return (uint8_t)(avr_sim.uenum & 0x03u);
}

static uint8_t ucsr1a_effective(void)
{
    uint8_t v = 0;

    if (avr_sim.ucsr1a_u2x != 0u) {
        v |= (uint8_t)(1u << U2X1);
    }
    if (avr_sim.ucsr1a_txc1 != 0u) {
        v |= (uint8_t)(1u << TXC1);
    }
    if (avr_sim.ucsr1a_udre != 0u) {
        v |= (uint8_t)(1u << UDRE1);
    }
    v |= avr_sim.ucsr1a_rx_status;
    return v;
}

static uint8_t compute_uesta0x(uint8_t ep, uint8_t consume_fail)
{
    avr_sim_bank_t *b = &avr_sim.bank[ep];
    uint8_t v = 0;

    if ((b->cfg1 & CFG1_ALLOC) != 0u) {
        if (b->cfgok_fail_reads != 0u) {
            if (consume_fail != 0u) {
                b->cfgok_fail_reads--;
            }
        } else {
            v |= (uint8_t)(1u << CFGOK);
        }
    }
    if (b->overfi_pending != 0u) {
        v |= (uint8_t)(1u << OVERFI);
    }
    return v;
}

static void reset_bank_fifo(uint8_t ep)
{
    avr_sim_bank_t *b = &avr_sim.bank[ep];

    b->ueintx_flags = 0;
    b->ueintx_tmp = 0;
    b->ueintx_snap = 0;
    b->ueintx_seq = 0;
    b->overfi_pending = 0;
    b->uesta0x_tmp = compute_uesta0x(ep, 0);
    b->uesta0x_snap = b->uesta0x_tmp;
    b->uesta0x_seq = 0;
    b->uebclx = 0;
    b->out_len = 0;
    b->out_rd = 0;
    b->in_len = 0;
}

static void process_udint(void)
{
    if (avr_sim.udint_tmp != avr_sim.udint_snap) {
        uint8_t w = avr_sim.udint_tmp;

        log_event(AVR_SIM_EV_UDINT, w, 0);
        if (avr_sim.udint_write_count <
            (uint8_t)sizeof(avr_sim.udint_writes)) {
            avr_sim.udint_writes[avr_sim.udint_write_count++] = w;
        }
        /* Write zero clears observed flags; one leaves them unchanged. */
        avr_sim.udint_pending &= w;
        avr_sim.udint_pending |= avr_sim.udint_inject_mask;
        avr_sim.udint_inject_mask = 0;
    }
    avr_sim.udint_snap = (uint8_t)(avr_sim.udint_pending & UDINT_IMPL_MASK);
    avr_sim.udint_tmp = avr_sim.udint_snap;
    avr_sim.udint_seq = 0;
}

static void process_uerst(void)
{
    uint8_t w = avr_sim.uerst;

    if (w != avr_sim.uerst_seen) {
        uint8_t ep;

        if (w != 0u) {
            log_event(AVR_SIM_EV_UERST, w, 0);
            for (ep = 0; ep < AVR_SIM_EPS; ep++) {
                if ((w & (uint8_t)(1u << ep)) != 0u) {
                    reset_bank_fifo(ep);
                }
            }
        }
        avr_sim.uerst_seen = w;
    }
    avr_sim.uerst_seq = 0;
}

static void process_ucsr1a(void)
{
    if (avr_sim.ucsr1a_tmp != avr_sim.ucsr1a_snap) {
        uint8_t w = avr_sim.ucsr1a_tmp;

        log_event(AVR_SIM_EV_UCSR1A_WR, w, 0);
        /* TXC1 is cleared by writing one; writing zero has no effect. */
        if ((w & (uint8_t)(1u << TXC1)) != 0u) {
            avr_sim.ucsr1a_txc1 = 0;
        }
        avr_sim.ucsr1a_u2x =
            ((w & (uint8_t)(1u << U2X1)) != 0u) ? 1u : 0u;
    }
    avr_sim.ucsr1a_snap = ucsr1a_effective();
    avr_sim.ucsr1a_tmp = avr_sim.ucsr1a_snap;
    avr_sim.ucsr1a_seq = 0;
}

static void process_ucsr1b(void)
{
    if (avr_sim.ucsr1b_tmp != avr_sim.ucsr1b_snap) {
        uint8_t w = avr_sim.ucsr1b_tmp;

        log_event(AVR_SIM_EV_UCSR1B_WR, w, 0);
        avr_sim.ucsr1b = w;
        avr_sim.ucsr1b_write_count++;
    }
    avr_sim.ucsr1b_snap = avr_sim.ucsr1b;
    avr_sim.ucsr1b_tmp = avr_sim.ucsr1b_snap;
    avr_sim.ucsr1b_seq = 0;
}

static void process_ueconx(uint8_t ep)
{
    avr_sim_bank_t *b = &avr_sim.bank[ep];

    if (b->ueconx_tmp != b->ueconx_snap) {
        uint8_t w = b->ueconx_tmp;

        log_event(AVR_SIM_EV_UECONX, ep, w);
        b->ueconx_enabled =
            ((w & (uint8_t)(1u << EPEN)) != 0u) ? 1u : 0u;
        /* Manual 21.18.10 p.214-215 / 21.11 p.201: clearing EPEN (or
         * writing zero to UECONX) does not clear a pending STALLRQ.  A
         * pending stall request persists until software writes STALLRQC,
         * the controller sends the STALL handshake, or a new SETUP token
         * arrives (the latter two via avr_sim_bank_stall_sent() /
         * avr_sim_bank_new_setup()). */
        if ((w & (uint8_t)(1u << STALLRQ)) != 0u) {
            b->ueconx_stall_req = 1;
            b->stallrq_count++;
        }
        if ((w & (uint8_t)(1u << RSTDT)) != 0u) {
            b->rst_dt_count++;
        }
        if ((w & (uint8_t)(1u << STALLRQC)) != 0u) {
            b->ueconx_stall_req = 0;
            b->stallrqc_count++;
        }
    }
    b->ueconx_snap = (uint8_t)(
        (b->ueconx_enabled != 0u ? (uint8_t)(1u << EPEN) : 0u) |
        (b->ueconx_stall_req != 0u ? (uint8_t)(1u << STALLRQ) : 0u));
    b->ueconx_tmp = b->ueconx_snap;
    b->ueconx_seq = 0;
}

static void process_uesta0x(uint8_t ep)
{
    avr_sim_bank_t *b = &avr_sim.bank[ep];

    if (b->uesta0x_tmp != b->uesta0x_snap) {
        uint8_t w = b->uesta0x_tmp;

        log_event(AVR_SIM_EV_UESTA0X, ep, w);
        /* OVERFI is cleared by writing zero; CFGOK is read-only. */
        if ((w & (uint8_t)(1u << OVERFI)) == 0u) {
            b->overfi_pending = 0;
        }
    }
    b->uesta0x_snap = compute_uesta0x(ep, 0);
    b->uesta0x_tmp = b->uesta0x_snap;
    b->uesta0x_seq = 0;
}

static void process_ueintx(uint8_t ep)
{
    avr_sim_bank_t *b = &avr_sim.bank[ep];

    if (b->ueintx_tmp != b->ueintx_snap) {
        uint8_t w = b->ueintx_tmp;
        uint8_t cleared = (uint8_t)(b->ueintx_flags & (uint8_t)~w);

        log_event(AVR_SIM_EV_UEINTX, ep, cleared);
        if (cleared != 0u) {
            b->ueintx_clear_count++;
        }
        b->ueintx_flags &= w;
    }
    if (ep == 0u) {
        b->ueintx_flags &= (uint8_t)~(1u << FIFOCON);
    }
    b->ueintx_tmp = b->ueintx_flags;
    b->ueintx_snap = b->ueintx_flags;
    b->ueintx_seq = 0;
}

static void process_udatx(void)
{
    avr_sim_bank_t *b = &avr_sim.bank[avr_sim.udatx_active_bank];

    if (b->udatx_tmp != b->udatx_snap) {
        /* A write captures the byte into the endpoint IN FIFO. */
        if (b->in_len < AVR_SIM_FIFO_MAX) {
            b->in_buf[b->in_len++] = b->udatx_tmp;
        }
        b->udatx_write_count++;
    } else {
        /* A read consumes the next OUT FIFO byte, if any. */
        if (b->out_rd < b->out_len) {
            b->out_rd++;
        }
    }
    b->udatx_snap = b->udatx_tmp;
    avr_sim.udatx_seq = 0;
}

static void process_udr1(void)
{
    if (avr_sim.udr1_tmp != avr_sim.udr1_snap) {
        uint8_t v = avr_sim.udr1_tmp;

        if (avr_sim.ucsr1a_udre == 0u) {
            /* Manual 18.11.1 p.167: data written to UDR1 while UDRE1 is
             * clear is ignored by the transmitter. */
            avr_sim.uart_tx_ignored_writes++;
        } else {
            log_event(AVR_SIM_EV_UDR1_TX, v, 0);
            if (avr_sim.uart_tx_len < AVR_SIM_TX_MAX) {
                avr_sim.uart_tx_bytes[avr_sim.uart_tx_len++] = v;
            }
            avr_sim.uart_tx_write_count++;
            /* Writing UDR1 clears UDRE1 (transmit buffer now full).  TXC1
             * is not affected by a UDR1 write: it is only cleared by
             * writing one to UCSR1A.TXC1 or by a transmit-complete event
             * (manual 18.11.2 p.167-168). */
            avr_sim.ucsr1a_udre = 0;
        }
    } else {
        avr_sim.uart_rx_reads++;
        /* Manual 18.11.1/18.7.1: reading UDR1 clears FE1, DOR1 and UPE1.
         * Modeling this makes a UCSR1A-after-UDR1 read order lose the flags. */
        avr_sim.ucsr1a_rx_status = 0;
    }
    avr_sim.udr1_snap = avr_sim.udr1_tmp;
    avr_sim.udr1_seq = 0;
}

static void process_pending(void)
{
    for (;;) {
        uint8_t kind = PK_NONE;
        uint8_t sel_ep = 0;
        uint32_t best = 0;
        uint8_t e;

#define CONSIDER(k, epv, seqv)                                                 \
        do {                                                                   \
            uint32_t s_ = (seqv);                                              \
            if (s_ != 0u && (best == 0u || s_ < best)) {                       \
                best = s_;                                                     \
                kind = (k);                                                    \
                sel_ep = (epv);                                                \
            }                                                                  \
        } while (0)

        CONSIDER(PK_UDINT, 0, avr_sim.udint_seq);
        CONSIDER(PK_UERST, 0, avr_sim.uerst_seq);
        CONSIDER(PK_UCSR1A, 0, avr_sim.ucsr1a_seq);
        CONSIDER(PK_UCSR1B, 0, avr_sim.ucsr1b_seq);
        CONSIDER(PK_UEDATX, 0, avr_sim.udatx_seq);
        CONSIDER(PK_UDR1, 0, avr_sim.udr1_seq);
        for (e = 0; e < AVR_SIM_EPS; e++) {
            CONSIDER(PK_UECONX, e, avr_sim.bank[e].ueconx_seq);
            CONSIDER(PK_UESTA0X, e, avr_sim.bank[e].uesta0x_seq);
            CONSIDER(PK_UEINTX, e, avr_sim.bank[e].ueintx_seq);
        }
#undef CONSIDER
        if (kind == PK_NONE) {
            break;
        }
        switch (kind) {
        case PK_UDINT:
            process_udint();
            break;
        case PK_UERST:
            process_uerst();
            break;
        case PK_UCSR1A:
            process_ucsr1a();
            break;
        case PK_UCSR1B:
            process_ucsr1b();
            break;
        case PK_UEDATX:
            process_udatx();
            break;
        case PK_UDR1:
            process_udr1();
            break;
        case PK_UECONX:
            process_ueconx(sel_ep);
            break;
        case PK_UESTA0X:
            process_uesta0x(sel_ep);
            break;
        case PK_UEINTX:
            process_ueintx(sel_ep);
            break;
        default:
            break;
        }
    }
}

void avr_sim_reset(void)
{
    memset(&avr_sim, 0, sizeof(avr_sim));
    avr_sim.pll_lock_after_reads = 1;
    avr_sim.ucsr1a_txc1 = 1;
    avr_sim.ucsr1a_udre = 1;
    avr_sim.uart_rx_data = 0xFFu;
    avr_sim.ucsr1a_snap = ucsr1a_effective();
    avr_sim.ucsr1a_tmp = avr_sim.ucsr1a_snap;
}

void avr_sim_flush(void)
{
    process_pending();
}

void avr_sim_bank_set_out(uint8_t ep, const uint8_t *data, uint8_t len)
{
    avr_sim_bank_t *b = &avr_sim.bank[ep & 0x03u];
    uint8_t n = len;

    if (n > AVR_SIM_FIFO_MAX) {
        n = AVR_SIM_FIFO_MAX;
    }
    if (n != 0u) {
        memcpy(b->out_data, data, n);
    }
    b->out_len = n;
    b->out_rd = 0;
}

void avr_sim_bank_clear_in(uint8_t ep)
{
    avr_sim_bank_t *b = &avr_sim.bank[ep & 0x03u];

    b->in_len = 0;
    b->udatx_write_count = 0;
}

static void clear_stall_req_on_protocol_event(uint8_t ep)
{
    avr_sim_bank_t *b;

    process_pending();
    b = &avr_sim.bank[ep & 0x03u];
    /* Manual 21.18.10 p.214: STALLRQ is cleared by hardware when the STALL
     * handshake is sent or a new SETUP token is received. */
    b->ueconx_stall_req = 0;
    b->ueconx_snap =
        (b->ueconx_enabled != 0u) ? (uint8_t)(1u << EPEN) : 0u;
    b->ueconx_tmp = b->ueconx_snap;
}

void avr_sim_bank_stall_sent(uint8_t ep)
{
    clear_stall_req_on_protocol_event(ep);
}

void avr_sim_bank_new_setup(uint8_t ep)
{
    clear_stall_req_on_protocol_event(ep);
}

void avr_sim_delay_ms(uint16_t ms)
{
    (void)ms;
    avr_sim.delay_ms_calls++;
}

/* ------------------------------------------------------------------ */
/* SFR accessors                                                       */
/* ------------------------------------------------------------------ */

volatile uint8_t *avr_sim_uenum(void)
{
    process_pending();
    avr_sim.uenum_selects++;
    return &avr_sim.uenum;
}

volatile uint8_t *avr_sim_uerst(void)
{
    process_pending();
    avr_sim.uerst_seq = ++avr_sim.seq_counter;
    return &avr_sim.uerst;
}

volatile uint8_t *avr_sim_ueconx(void)
{
    avr_sim_bank_t *b;

    process_pending();
    b = &avr_sim.bank[bank_index()];
    b->ueconx_tmp = b->ueconx_snap;
    b->ueconx_seq = ++avr_sim.seq_counter;
    return &b->ueconx_tmp;
}

volatile uint8_t *avr_sim_uecfg0x(void)
{
    process_pending();
    return &avr_sim.bank[bank_index()].cfg0;
}

volatile uint8_t *avr_sim_uecfg1x(void)
{
    process_pending();
    return &avr_sim.bank[bank_index()].cfg1;
}

volatile uint8_t *avr_sim_uesta0x(void)
{
    avr_sim_bank_t *b;

    process_pending();
    b = &avr_sim.bank[bank_index()];
    b->uesta0x_tmp = compute_uesta0x(bank_index(), 1);
    b->uesta0x_snap = b->uesta0x_tmp;
    b->uesta0x_seq = ++avr_sim.seq_counter;
    return &b->uesta0x_tmp;
}

volatile uint8_t *avr_sim_ueintx(void)
{
    avr_sim_bank_t *b;
    uint8_t ep;

    process_pending();
    avr_sim.ueintx_accesses++;
    ep = bank_index();
    b = &avr_sim.bank[ep];
    if (ep == 0u) {
        b->ueintx_flags &= (uint8_t)~(1u << FIFOCON);
    }
    b->ueintx_tmp = b->ueintx_flags;
    b->ueintx_snap = b->ueintx_tmp;
    b->ueintx_seq = ++avr_sim.seq_counter;
    return &b->ueintx_tmp;
}

volatile uint8_t *avr_sim_ueienx(void)
{
    process_pending();
    return &avr_sim.bank[bank_index()].ueienx;
}

volatile uint8_t *avr_sim_uebclx(void)
{
    process_pending();
    return &avr_sim.bank[bank_index()].uebclx;
}

volatile uint8_t *avr_sim_uedatx(void)
{
    avr_sim_bank_t *b;
    uint8_t ep;

    process_pending();
    ep = bank_index();
    b = &avr_sim.bank[ep];
    b->udatx_tmp = (b->out_rd < b->out_len)
                       ? b->out_data[b->out_rd]
                       : (uint8_t)UEDATX_READ_SENTINEL;
    b->udatx_snap = b->udatx_tmp;
    avr_sim.udatx_active_bank = ep;
    avr_sim.udatx_seq = ++avr_sim.seq_counter;
    return &b->udatx_tmp;
}

volatile uint8_t *avr_sim_udaddr(void)
{
    process_pending();
    return &avr_sim.udaddr;
}

volatile uint8_t *avr_sim_udcon(void)
{
    process_pending();
    return &avr_sim.udcon;
}

volatile uint8_t *avr_sim_usbcon(void)
{
    process_pending();
    return &avr_sim.usbcon;
}

volatile uint8_t *avr_sim_udien(void)
{
    process_pending();
    return &avr_sim.udien;
}

volatile uint8_t *avr_sim_udint(void)
{
    process_pending();
    avr_sim.udint_snap =
        (uint8_t)(avr_sim.udint_pending & UDINT_IMPL_MASK);
    avr_sim.udint_tmp = avr_sim.udint_snap;
    avr_sim.udint_seq = ++avr_sim.seq_counter;
    return &avr_sim.udint_tmp;
}

volatile uint8_t *avr_sim_pllcsr(void)
{
    process_pending();
    if ((avr_sim.pllcsr & (uint8_t)(1u << PLLE)) == 0u) {
        avr_sim.pllcsr &= (uint8_t)~(1u << PLOCK);
        avr_sim.pll_reads_while_enabled = 0;
    } else {
        avr_sim.pll_reads_while_enabled++;
        if (avr_sim.pll_lock_after_reads != 0u &&
            avr_sim.pll_reads_while_enabled >= avr_sim.pll_lock_after_reads) {
            avr_sim.pllcsr |= (uint8_t)(1u << PLOCK);
        }
    }
    return &avr_sim.pllcsr;
}

volatile uint8_t *avr_sim_ucsr1a(void)
{
    process_pending();
    avr_sim.ucsr1a_accesses++;
    if (avr_sim.txc1_release_reads != 0u) {
        avr_sim.txc1_release_reads--;
        if (avr_sim.txc1_release_reads == 0u) {
            avr_sim.ucsr1a_txc1 = 1u;
        }
    }
    avr_sim.ucsr1a_snap = ucsr1a_effective();
    avr_sim.ucsr1a_tmp = avr_sim.ucsr1a_snap;
    avr_sim.ucsr1a_seq = ++avr_sim.seq_counter;
    avr_sim.ucsr1a_access_order = ++avr_sim.uart_access_count;
    return &avr_sim.ucsr1a_tmp;
}

volatile uint8_t *avr_sim_ucsr1b(void)
{
    process_pending();
    avr_sim.ucsr1b_snap = avr_sim.ucsr1b;
    avr_sim.ucsr1b_tmp = avr_sim.ucsr1b_snap;
    avr_sim.ucsr1b_seq = ++avr_sim.seq_counter;
    return &avr_sim.ucsr1b_tmp;
}

volatile uint8_t *avr_sim_ucsr1c(void)
{
    process_pending();
    return &avr_sim.ucsr1c;
}

volatile uint16_t *avr_sim_ubrr1(void)
{
    process_pending();
    return &avr_sim.ubrr1;
}

volatile uint8_t *avr_sim_udr1(void)
{
    process_pending();
    avr_sim.udr1_tmp = avr_sim.uart_rx_data;
    avr_sim.udr1_snap = avr_sim.udr1_tmp;
    avr_sim.udr1_seq = ++avr_sim.seq_counter;
    avr_sim.udr1_access_order = ++avr_sim.uart_access_count;
    return &avr_sim.udr1_tmp;
}

uint8_t avr_sim_uart_tx_irq_pending(void)
{
    process_pending();
    if ((avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1)) != 0u &&
        avr_sim.ucsr1a_udre != 0u &&
        (avr_sim.sreg & 0x80u) != 0u) {
        return 1u;
    }
    return 0u;
}

uint8_t avr_sim_uart_tx_irq_run(void)
{
    if (!avr_sim_uart_tx_irq_pending()) {
        return 0u;
    }
    avr_sim.uart_tx_irq_count++;
    avr_sim_USART1_UDRE_vect();
    process_pending();
    return 1u;
}
