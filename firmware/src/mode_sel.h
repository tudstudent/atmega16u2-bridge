/*
 * mode_sel.h - USB CDC line-coding / DTR mode selector.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * Pure C (no AVR registers) so the rules can be exercised by host tests.
 * The selector decides whether the bridge is in probe mode (UART1 fixed at
 * 1 Mbaud) or in bootloader pass-through mode (UART1 follows the host's
 * requested baud and the ATmega2560 is reset once on entry).
 *
 * Rules (see atmega16u2/README.md for the full description):
 *   1. Probe mode is the default.  Host line coding is stored as CDC
 *      metadata only; UART1 stays at 1,000,000 8N1.  PD7/DTR stays high
 *      (not asserted), so DTR/RTS activity in probe mode never resets the
 *      ATmega2560.
 *   2. Bootloader pass-through needs BOTH:
 *        - a fresh SET_LINE_CODING since the last time probe mode was
 *          entered, with 8N1 framing and a baud in the whitelist
 *          {9600, 19200, 38400, 57600, 115200, 230400, 250000} or 1200;
 *        - logical DTR asserted (SET_CONTROL_LINE_STATE bit 0), either as
 *          a 0 -> 1 edge after the coding arrived or with the coding
 *          arriving while DTR is already asserted.
 *      On entry UART1 switches to the requested baud (1200 selects the
 *      115200 bootloader rate, the "1200-baud touch") and dtr_out_high goes
 *      low, producing the falling edge that C7 couples into the 2560 RESET.
 *   3. While in pass-through: another whitelisted 8N1 coding retunes UART1
 *      without a new reset; any other baud/framing or
 *      BRIDGE_BOOT_IDLE_TIMEOUT_MS of inactivity returns to probe mode.
 *      DTR deassert does NOT end pass-through: it releases PD7 high (stock
 *      DTR polarity) and keeps the mode and selected UART rate, so the
 *      standard avrdude/Arduino DTR reset pulse works.  DTR re-assertion
 *      while already in pass-through drives PD7 low again (a new reset
 *      edge) without changing mode or rate.  Any DTR change in pass-through
 *      restarts the idle window.
 *   4. Leaving pass-through (ineligible/non-8N1 coding or idle timeout)
 *      clears coding_valid, so a stale 115200 coding plus a DTR edge (for
 *      example OpenOCD opening the port DTR-first after an upload) cannot
 *      enter pass-through.  OpenOCD's 460800 is not whitelisted either.
 */
#ifndef BRIDGE_MODE_SEL_H
#define BRIDGE_MODE_SEL_H

#include <stdint.h>

typedef enum {
    MODE_PROBE = 0,
    MODE_BOOTLOADER = 1
} bridge_mode_t;

typedef struct {
    uint8_t mode;          /* bridge_mode_t */
    uint8_t dtr;           /* logical host DTR (SET_CONTROL_LINE_STATE bit 0) */
    uint8_t rts;           /* logical host RTS (bit 1), stored only */
    uint8_t dtr_out_high;  /* PD7 pad level: 1 = idle high, 0 = low (reset pulse) */
    uint8_t uart_dirty;    /* set when uart_baud changed and must be applied */
    uint8_t coding_valid;  /* fresh SET_LINE_CODING seen since probe entry */
    uint8_t coding_8n1;    /* last coding was 8N1 */
    uint8_t reserved;
    uint32_t coding_baud;  /* last host-requested baud */
    uint32_t uart_baud;    /* UART1 baud the firmware should run at */
    uint16_t idle_ms;      /* inactivity time while in pass-through */
} mode_sel_t;

void mode_sel_init(mode_sel_t *m);

/*
 * True only for the bootloader pass-through whitelist (8N1 assumed by
 * caller).  This is pass-through eligibility metadata, not the fixed probe
 * link rate.
 */
uint8_t mode_sel_baud_whitelisted(uint32_t baud);

/*
 * UART1 divisor calculation for the 16 MHz ATmega16U2.  The fixed probe link
 * rate BRIDGE_PROBE_BAUD is resolved from the build-time LINK_BAUD /
 * LINK_U2X / LINK_UBRR constants, independently of the bootloader whitelist.
 * Bootloader whitelist rates use their own divisors: 57600 uses U2X=0,
 * UBRR=16 (as the Arduino core does), the rest use U2X=1 with a rounded
 * divisor.  Returns 0 for any other rate (including 2 Mbaud).
 */
uint8_t mode_sel_baud_params(uint32_t baud, uint8_t *u2x, uint16_t *ubrr);

/* CDC line coding fields: stop_code = bCharFormat (0=1, 1=1.5, 2=2 stop),
 * parity = bParityType (0=none..4=space), data_bits = bDataBits. */
void mode_sel_on_line_coding(mode_sel_t *m, uint32_t baud, uint8_t stop_code,
                             uint8_t parity, uint8_t data_bits);

/*
 * CDC SET_CONTROL_LINE_STATE; dtr/rts are the logical bits (1 = asserted).
 * DTR release is not a pass-through exit condition: in pass-through it only
 * releases PD7 high; mode and baud stay until ineligible coding or timeout.
 */
void mode_sel_on_control_line(mode_sel_t *m, uint8_t dtr, uint8_t rts);

/* Any bulk or UART payload activity keeps pass-through alive. */
void mode_sel_activity(mode_sel_t *m);

/* Advance the pass-through idle timer by elapsed_ms milliseconds. */
void mode_sel_tick(mode_sel_t *m, uint16_t elapsed_ms);

#endif /* BRIDGE_MODE_SEL_H */
