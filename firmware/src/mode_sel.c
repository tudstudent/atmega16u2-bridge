/*
 * mode_sel.c - USB CDC line-coding / DTR mode selector.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 */
#include "mode_sel.h"
#include "fw_config.h"
#include <string.h>

_Static_assert(MSP430PROG_PROBE_BAUD == LINK_BAUD,
               "probe mode must use the fixed link rate");

static void set_uart(mode_sel_t *m, uint32_t baud)
{
    if (m->uart_baud != baud) {
        m->uart_baud = baud;
        m->uart_dirty = 1;
    }
}

static void enter_probe(mode_sel_t *m)
{
    m->mode = MODE_PROBE;
    m->dtr_out_high = 1;
    m->coding_valid = 0;
    m->idle_ms = 0;
    set_uart(m, MSP430PROG_PROBE_BAUD);
}

static void enter_boot(mode_sel_t *m, uint32_t uart_baud)
{
    m->mode = MODE_BOOTLOADER;
    m->dtr_out_high = 0;
    m->idle_ms = 0;
    set_uart(m, uart_baud);
}

/*
 * Return the UART baud for the currently stored host coding, or 0 when the
 * coding is not eligible for bootloader pass-through.
 */
static uint32_t coding_target_baud(const mode_sel_t *m)
{
    if (!m->coding_8n1) {
        return 0;
    }
    if (m->coding_baud == 1200UL) {
        /* 1200-baud touch: maintenance entry at the 2560 bootloader rate. */
        return MSP430PROG_BOOT_DEFAULT_BAUD;
    }
    if (mode_sel_baud_whitelisted(m->coding_baud)) {
        return m->coding_baud;
    }
    return 0;
}

void mode_sel_init(mode_sel_t *m)
{
    memset(m, 0, sizeof(*m));
    m->mode = MODE_PROBE;
    m->dtr_out_high = 1;
    m->uart_baud = MSP430PROG_PROBE_BAUD;
    m->uart_dirty = 1;
    m->coding_baud = MSP430PROG_PROBE_BAUD;
    m->coding_8n1 = 1;
    m->coding_valid = 0;
}

uint8_t mode_sel_baud_whitelisted(uint32_t baud)
{
    switch (baud) {
    case 9600UL:
    case 19200UL:
    case 38400UL:
    case 57600UL:
    case 115200UL:
    case 230400UL:
    case 250000UL:
        return 1;
    default:
        return 0;
    }
}

uint8_t mode_sel_baud_params(uint32_t baud, uint8_t *u2x, uint16_t *ubrr)
{
    uint32_t ub;

    if (baud == 0) {
        return 0;
    }
    if (baud == MSP430PROG_PROBE_BAUD) {
        /*
         * Fixed probe link: build-time constants only, resolved before the
         * bootloader whitelist so whitelist changes can never alter it.
         */
        *u2x = (uint8_t)LINK_U2X;
        *ubrr = (uint16_t)LINK_UBRR;
        return 1;
    }
    /* Everything below is bootloader pass-through eligibility/rates only. */
    if (baud == 57600UL) {
        /* Same exception the Arduino core makes for 57600 at 16 MHz. */
        ub = (MSP430PROG_F_CPU / (16UL * baud)) - 1UL;
        *u2x = 0;
        *ubrr = (uint16_t)ub;
        return 1;
    }
    if (!mode_sel_baud_whitelisted(baud)) {
        return 0;
    }
    /* U2X=1: round(F_CPU / (8 * baud)) - 1. */
    ub = (MSP430PROG_F_CPU + 4UL * baud) / (8UL * baud);
    if (ub < 1UL) {
        ub = 1UL;
    }
    if (ub > 4096UL) {
        return 0;
    }
    *u2x = 1;
    *ubrr = (uint16_t)(ub - 1UL);
    return 1;
}

void mode_sel_on_line_coding(mode_sel_t *m, uint32_t baud, uint8_t stop_code,
                             uint8_t parity, uint8_t data_bits)
{
    uint32_t target;

    m->coding_baud = baud;
    m->coding_8n1 = (stop_code == 0 && parity == 0 && data_bits == 8) ? 1u : 0u;
    m->coding_valid = 1;

    target = coding_target_baud(m);
    if (target == 0) {
        /* Virtual/non-whitelisted rates (460800, 2 Mbaud, ...) and non-8N1
         * framing stay in probe mode; never select a physical link rate. */
        enter_probe(m);
        return;
    }
    if (m->mode == MODE_BOOTLOADER) {
        /* Already bridging for the bootloader: retune, never re-pulse reset. */
        set_uart(m, target);
        m->idle_ms = 0;
        return;
    }
    if (m->dtr) {
        /*
         * Hosts that assert DTR before setting the line coding (for example
         * a tty opened first and tcsetattr() afterwards) land here.
         */
        enter_boot(m, target);
    }
    /* DTR deasserted: stay in probe mode, armed for a DTR 0 -> 1 edge. */
}

void mode_sel_on_control_line(mode_sel_t *m, uint8_t dtr, uint8_t rts)
{
    uint8_t prev_dtr = m->dtr;

    m->dtr = dtr ? 1u : 0u;
    m->rts = rts ? 1u : 0u;

    if (m->mode == MODE_BOOTLOADER) {
        /*
         * A standard avrdude/Arduino reset pulse asserts DTR only briefly
         * and then releases it before opening the STK500 session.  Stay in
         * pass-through and keep the selected baud: PD7 mirrors logical DTR
         * (asserted -> low reset pulse, released -> high) like the stock
         * Arduino 16U2 firmware.  A DTR change restarts the idle window;
         * DTR re-assertion while already in pass-through drives PD7 low
         * again (a new reset edge) without changing mode or UART rate.
         */
        m->dtr_out_high = m->dtr ? 0u : 1u;
        if (m->dtr != prev_dtr) {
            m->idle_ms = 0;
        }
        return;
    }

    if (m->dtr) {
        if (!prev_dtr && m->coding_valid) {
            uint32_t target = coding_target_baud(m);
            if (target != 0) {
                enter_boot(m, target);
            }
        }
        /* Otherwise stay in probe mode; PD7 stays high, no reset pulse. */
    }
}

void mode_sel_activity(mode_sel_t *m)
{
    if (m->mode == MODE_BOOTLOADER) {
        m->idle_ms = 0;
    }
}

void mode_sel_tick(mode_sel_t *m, uint16_t elapsed_ms)
{
    if (m->mode != MODE_BOOTLOADER || elapsed_ms == 0) {
        return;
    }
    if ((uint32_t)m->idle_ms + elapsed_ms >= MSP430PROG_BOOT_IDLE_TIMEOUT_MS) {
        enter_probe(m);
    } else {
        m->idle_ms = (uint16_t)(m->idle_ms + elapsed_ms);
    }
}
