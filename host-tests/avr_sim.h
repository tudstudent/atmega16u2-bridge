/*
 * avr_sim.h - bounded host-side ATmega16U2 SFR/register model for tests.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * This is NOT a cycle-accurate or electrical simulation of the chip.  It is
 * a small register/FIFO model used with host-tests/stubs/avr/io.h to compile
 * the real firmware/src/avr_usb.c and avr_uart.c sources on the host and
 * exercise their register sequences and state transitions:
 *   - PLL lock/fail and EP0/EP1/EP2/EP3 CFGOK allocation checks/retries
 *   - UDINT write-zero-clear semantics with observed-flag-only clearing
 *   - SET_ADDRESS UADD/ADDEN sequencing and abort on a new SETUP
 *   - EP0/EP2 OVERFI detection/clear and ordering of UEINTX writes
 *   - halt/unhalt STALLRQ/STALLRQC/RSTDT and FIFO reset, service skipping
 *   - USART register programming, TX drain wait bound, interrupt-driven TX
 *     (UDRIE1/USART1_UDRE_vect trigger condition, data order, empty disable,
 *     TXC1 clear ordering, reconfiguration/flush), RX ISR
 *     error/activity/overflow latching, UCSR1A-before-UDR1 read order with
 *     error flags cleared by the UDR1 read
 *   - UENUM selection and UEINTX access counters for B04 poll-skip checks
 *   - B06/T19 deferred-ZLP grace and adaptive partial idle-gap timing by
 *     passing explicit (now_ms, now_tick) arguments to usb_hw_poll_data()
 *     (the model does not advance time on its own; the coherent ms/TCNT0
 *     retry rule is exercised through the portable usb_cdc_time_sample_ok()
 *     helper in test_usb_cdc, while main.c register sampling/disassembly
 *     and real compare-match interleaving remain main.c/bench evidence)
 *
 * Hardware timing, real transceiver/bus behavior, DPRAM allocation physics,
 * asynchronous ISR/main interleaving and main.c scheduling/register init
 * remain bench-only (E02/E03/E07/T24); see test_avr_hal.c and Makefile.
 *
 * Model limits when reading tests: register writes are applied on the next
 * register access or avr_sim_flush().  UEDATX and UDR1 are single read/write
 * lvalues in C, so the model classifies an access as a write when the byte
 * changed from the peeked read value (0xFF sentinel when no OUT/RX byte is
 * queued) and as a read otherwise.  Tests use non-0xFF payloads and assert
 * exact FIFO lengths/data, so a collision fails a check rather than passing
 * silently.  Read-only hardware status like real baud accuracy is not modeled.
 */
#ifndef BRIDGE_HOST_AVR_SIM_H
#define BRIDGE_HOST_AVR_SIM_H

#include <stdint.h>

#define AVR_SIM_EPS 4u
#define AVR_SIM_FIFO_MAX 128u
#define AVR_SIM_TX_MAX 64u
#define AVR_SIM_LOG_MAX 512u

typedef struct {
    /* UECONX: readable EPEN/STALLRQ, write-only STALLRQC/RSTDT.
     * ueconx_stall_req persists across EPEN=0 (manual 21.18.10 / 21.11)
     * and is cleared only by STALLRQC, avr_sim_bank_stall_sent() or
     * avr_sim_bank_new_setup(). */
    uint8_t ueconx_tmp;
    uint8_t ueconx_snap;
    uint32_t ueconx_seq;
    uint8_t ueconx_enabled;
    uint8_t ueconx_stall_req;
    uint16_t stallrq_count;
    uint16_t stallrqc_count;
    uint16_t rst_dt_count;

    /* UECFG0X/UECFG1X (plain registers, per endpoint). */
    uint8_t cfg0;
    uint8_t cfg1;

    /* UESTA0X: CFGOK computed from cfg1 ALLOC + failure injection; OVERFI
     * write-zero-clear. */
    uint8_t uesta0x_tmp;
    uint8_t uesta0x_snap;
    uint32_t uesta0x_seq;
    uint8_t overfi_pending;
    uint8_t cfgok_fail_reads; /* remaining allocation checks to fail */

    /* UEINTX: flags are cleared by writing zero; EP0 FIFOCON reads 0. */
    uint8_t ueintx_tmp;
    uint8_t ueintx_snap;
    uint8_t ueintx_flags;
    uint32_t ueintx_seq;
    uint16_t ueintx_clear_count;

    uint8_t ueienx;
    uint8_t uebclx;

    /* UEDATX FIFOs: reads pop out_data, writes append in_buf. */
    uint8_t out_data[AVR_SIM_FIFO_MAX];
    uint8_t out_len;
    uint8_t out_rd;
    uint8_t in_buf[AVR_SIM_FIFO_MAX];
    uint8_t in_len;
    uint8_t udatx_tmp;
    uint8_t udatx_snap;
    uint16_t udatx_write_count;
} avr_sim_bank_t;

typedef enum {
    AVR_SIM_EV_UECONX = 1,
    AVR_SIM_EV_UEINTX,
    AVR_SIM_EV_UERST,
    AVR_SIM_EV_UDINT,
    AVR_SIM_EV_UDR1_TX,
    AVR_SIM_EV_UCSR1A_WR,
    AVR_SIM_EV_UESTA0X,
    AVR_SIM_EV_UCSR1B_WR
} avr_sim_ev_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t a;
    uint8_t b;
} avr_sim_ev_t;

typedef struct {
    /* Global USB registers. */
    uint8_t uenum;
    uint32_t uenum_selects;  /* UENUM accesses (all firmware uses are writes) */
    uint32_t ueintx_accesses; /* UEINTX reads/writes, for poll-skip checks */
    uint8_t uerst;
    uint8_t uerst_seen;
    uint32_t uerst_seq;
    uint8_t udaddr;
    uint8_t udcon;
    uint8_t usbcon;
    uint8_t udien;

    /* PLLCSR: lock after pll_lock_after_reads accesses with PLLE set;
     * 0 = never locks. */
    uint8_t pllcsr;
    uint32_t pll_lock_after_reads;
    uint32_t pll_reads_while_enabled;
    uint16_t delay_ms_calls;

    /* UDINT: pending flags and write-zero-clear latch. */
    uint8_t udint_pending;
    uint8_t udint_tmp;
    uint8_t udint_snap;
    uint32_t udint_seq;
    uint8_t udint_inject_mask; /* OR-in on next write: race simulation */
    uint8_t udint_writes[16];
    uint8_t udint_write_count;

    avr_sim_bank_t bank[AVR_SIM_EPS];

    /* Pending UEDATX access state (single shared register across EPs). */
    uint8_t udatx_active_bank;
    uint32_t udatx_seq;

    /* Simulated AVR status register: only bit 7 (global interrupt I) is
     * modeled, for cli()/sei()/SREG critical sections and ISR gating. */
    uint8_t sreg;

    /* USART1 registers/model. */
    uint8_t ucsr1a_u2x;
    uint8_t ucsr1a_txc1;
    uint8_t ucsr1a_udre;
    uint8_t ucsr1a_rx_status; /* FE1/UPE1/DOR1; cleared on UDR1 RX read */
    uint8_t ucsr1a_tmp;
    uint8_t ucsr1a_snap;
    uint32_t ucsr1a_seq;
    uint8_t txc1_release_reads; /* countdown of UCSR1A accesses -> set TXC1 */
    uint32_t ucsr1a_accesses;
    /* Monotonic UCSR1A/UDR1 access order to verify the RX ISR reads UCSR1A
     * before UDR1 (reading UDR1 clears the RX error flags on hardware). */
    uint32_t uart_access_count;
    uint32_t ucsr1a_access_order;
    uint32_t udr1_access_order;
    uint8_t ucsr1b;
    uint8_t ucsr1b_tmp;
    uint8_t ucsr1b_snap;
    uint32_t ucsr1b_seq;
    uint16_t ucsr1b_write_count;
    uint8_t ucsr1c;
    uint16_t ubrr1;
    uint8_t uart_rx_data;
    uint8_t udr1_tmp;
    uint8_t udr1_snap;
    uint32_t udr1_seq;
    uint32_t uart_rx_reads;
    uint8_t uart_tx_bytes[AVR_SIM_TX_MAX];
    uint8_t uart_tx_len;
    uint32_t uart_tx_write_count;
    uint32_t uart_tx_ignored_writes; /* UDR1 writes while UDRE1 was clear */
    uint32_t uart_tx_irq_count;      /* USART1_UDRE_vect invocations */

    /* Chronological event log for ordering checks. */
    uint32_t seq_counter;
    uint16_t log_count;
    avr_sim_ev_t log[AVR_SIM_LOG_MAX];
} avr_sim_t;

extern avr_sim_t avr_sim;

void avr_sim_reset(void);
void avr_sim_flush(void);
void avr_sim_bank_set_out(uint8_t ep, const uint8_t *data, uint8_t len);
void avr_sim_bank_clear_in(uint8_t ep);
/* Explicit protocol events that clear a pending STALLRQ in hardware. */
void avr_sim_bank_stall_sent(uint8_t ep);
void avr_sim_bank_new_setup(uint8_t ep);
void avr_sim_delay_ms(uint16_t ms);

/* USART1 UDRE TX interrupt trigger model: pending when UDRIE1 is set,
 * UDRE1 is set and the simulated global interrupt flag I is set.  The test
 * steps transmitter readiness via avr_sim.ucsr1a_udre and calls
 * avr_sim_uart_tx_irq_run() to dispatch avr_sim_USART1_UDRE_vect() once
 * (returns 1 if the interrupt condition was met). */
uint8_t avr_sim_uart_tx_irq_pending(void);
uint8_t avr_sim_uart_tx_irq_run(void);

/* SFR accessors used by the stub avr/io.h and util/delay.h. */
volatile uint8_t *avr_sim_uenum(void);
volatile uint8_t *avr_sim_uerst(void);
volatile uint8_t *avr_sim_ueconx(void);
volatile uint8_t *avr_sim_uecfg0x(void);
volatile uint8_t *avr_sim_uecfg1x(void);
volatile uint8_t *avr_sim_uesta0x(void);
volatile uint8_t *avr_sim_ueintx(void);
volatile uint8_t *avr_sim_ueienx(void);
volatile uint8_t *avr_sim_uebclx(void);
volatile uint8_t *avr_sim_uedatx(void);
volatile uint8_t *avr_sim_udaddr(void);
volatile uint8_t *avr_sim_udcon(void);
volatile uint8_t *avr_sim_usbcon(void);
volatile uint8_t *avr_sim_udien(void);
volatile uint8_t *avr_sim_udint(void);
volatile uint8_t *avr_sim_pllcsr(void);
volatile uint8_t *avr_sim_ucsr1a(void);
volatile uint8_t *avr_sim_ucsr1b(void);
volatile uint8_t *avr_sim_ucsr1c(void);
volatile uint16_t *avr_sim_ubrr1(void);
volatile uint8_t *avr_sim_udr1(void);

#endif /* BRIDGE_HOST_AVR_SIM_H */
