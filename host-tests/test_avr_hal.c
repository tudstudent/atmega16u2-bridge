/*
 * test_avr_hal.c - bounded host simulation tests for the AVR HAL/main-facing
 * register layer (avr_usb.c and avr_uart.c).
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * These tests compile the real firmware avr_usb.c and avr_uart.c against the
 * small SFR/FIFO model in avr_sim.c and the stub headers under
 * host-tests/stubs/.  They check
 * register sequences, hardware-state transitions and bounded waits that the
 * portable tests cannot see; they do NOT model silicon timing/electrical
 * behavior and are not a substitute for bench validation.
 *
 * Covered here:
 *   - A11/A12: PLL lock failure/retry, CFGOK allocation failure/retry and
 *     fail-safe detach, endpoint service skipped after CFGOK failure.
 *   - A03/A06: SET_ADDRESS UADD written with ADDEN=0, ADDEN enabled only after
 *     the status ZLP completes; new SETUP abort does not enable stale address;
 *     EP0 UEINTX clears only RXSTPI/RXOUTI/TXINI and never FIFOCON.
 *   - A07: uart_apply() disables UDRIE1/TX, waits for TXC1 before
 *     reprogramming, bounded guard still reprograms; TX ISR clears TXC1 and
 *     sends bytes in order.
 *   - B01/T06/T28/B13: interrupt-driven TX: UDRIE1/USART1_UDRE_vect trigger
 *     model, kick enable / empty disable, data order, one byte per UDRE1
 *     event, TXC1 clear-before-UDR1 ordering with U2X1 preserved, sticky TX
 *     activity, flush, reconfiguration not emitting old-baud bytes, and
 *     portable-equivalent stale/spurious/TX-ring-wrap semantics (the target
 *     naked-asm ISR is verified by disassembly/cycle analysis).
 *   - A08: UDINT write-zero-clear clears only observed flags, preserves
 *     reserved bits as 0, re-reads a flag arriving during the clear, and
 *     handles SOFI/SUSPI without a bus reset.
 *   - A13: EP0/EP2 OVERFI rejected/cleared, diagnostic/OverRun reported,
 *     RXOUTI-before-FIFOCON clear order on EP2.
 *   - A04/A05/A14: halt/unhalt STALLRQ/STALLRQC/RSTDT ordering, FIFO reset and
 *     packetizer reset on halted EP3 clear, repeated CLEAR_FEATURE toggle
 *     reset, halted endpoints skipped by service_bulk, no silent byte loss;
 *     pending STALLRQ survives EPEN=0 and is cleared by STALLRQC on
 *     reconfigure/bus reset without host CLEAR_FEATURE.
 *   - A16/A01/B02: USART1 RX ISR read order (UCSR1A before UDR1, whose read
 *     clears the RX error flags), per-source and sticky error latching,
 *     sticky activity even on ring-overflow drop, full-ring head/tail/buffer
 *     preservation, saturating overflow count + ring_take_overflow recovery,
 *     and FIFO order across index wrap-around.
 *   - B03: direct bulk endpoint copy into/out of the rings across the
 *     wrap-around boundary in two contiguous segments, batched head/tail
 *     publication, exact byte order/full-ring copy, EP2 backpressure held
 *     until ring_free() allows the packet, ZLP/oversize recycle, EP3
 *     full/short/ZLP packetizer state and flag clear order.
 *   - B04: idle poll paths skip EP0 state-machine work and EP1/EP3 endpoint
 *     selection when no notification/data/ZLP is pending, avoid redundant
 *     halt synchronization, and still service active EP0/EP1/EP3 events.
 *
 * Remaining bench-only register paths (for E02/E03/E07/T24 and T23 docs):
 *   - main.c loop ordering/init: Timer0 init register order (A09), activity
 *     consumption before mode_sel_tick() (A16), flush-before-bulk ordering
 *     and pending bank discard within one main poll (A02/A10), LED timing and
 *     actual interrupt concurrency between the RX ISR and main loop.  (The
 *     coherent ms/TCNT0 straddle-retry rule used by main.c is covered by the
 *     portable usb_cdc_time_sample_ok() tests in test_usb_cdc.c plus
 *     main.c code/disassembly evidence; real Timer0 interrupt interleaving
 *     remains bench-only.)
 *   - real USB transceiver/bus reset/PLL lock timing, data toggle behavior,
 *     DPRAM bank allocation physics/CFGOK silicon behavior, OVERFI silicon
 *     behavior, USART baud accuracy and TXC1 timing on a scope.
 *   - host enumeration and OS driver behavior.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <avr/io.h> /* host stub: bit positions + SFR accessors */
#include <avr/interrupt.h> /* host stub: sei()/cli() model SREG.I */
#include "app.h"
#include "avr_sim.h"
#include "avr_uart.h"
#include "avr_usb.h"
#include "fw_config.h"
#include "mode_sel.h"
#include "ring.h"
#include "usb_cdc_proto.h"

usb_cdc_t g_usb;

extern void avr_sim_USART1_RX_vect(void);
extern void avr_sim_USART1_UDRE_vect(void);

static int g_checks;
static int g_fails;

#define CHECK(cond)                                                            \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_fails++;                                                         \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
        }                                                                      \
    } while (0)

#define CHECK_EQ(actual, expected)                                             \
    do {                                                                       \
        long long a_ = (long long)(actual);                                    \
        long long e_ = (long long)(expected);                                  \
        g_checks++;                                                            \
        if (a_ != e_) {                                                        \
            g_fails++;                                                         \
            printf("FAIL %s:%d: %s == %s (%lld != %lld)\n", __FILE__,          \
                   __LINE__, #actual, #expected, a_, e_);                      \
        }                                                                      \
    } while (0)

static void setup_pkt(uint8_t s[8], uint8_t bm, uint8_t req, uint16_t value,
                      uint16_t index, uint16_t length)
{
    s[0] = bm;
    s[1] = req;
    s[2] = (uint8_t)(value & 0xFFu);
    s[3] = (uint8_t)(value >> 8);
    s[4] = (uint8_t)(index & 0xFFu);
    s[5] = (uint8_t)(index >> 8);
    s[6] = (uint8_t)(length & 0xFFu);
    s[7] = (uint8_t)(length >> 8);
}

static int find_event(uint8_t kind, int a, int b, int start)
{
    int i;

    for (i = start; i < (int)avr_sim.log_count; i++) {
        if (avr_sim.log[i].kind == kind &&
            (a < 0 || (int)avr_sim.log[i].a == a) &&
            (b < 0 || (int)avr_sim.log[i].b == b)) {
            return i;
        }
    }
    return -1;
}

/* Boot firmware layers in main()'s order: CDC init, UART init, USB init. */
static void boot_usb(void)
{
    avr_sim_reset();
    usb_cdc_init(&g_usb);
    avr_sim.ucsr1a_txc1 = 1; /* let any prior s_tx_in_flight drain at once */
    uart_init(LINK_BAUD);
    avr_sim_flush();
    usb_hw_init();
    avr_sim_flush();
    sei(); /* main() enables global interrupts after usb_hw_init() */
    avr_sim.log_count = 0;
}

static void configure_g_usb_only(void)
{
    uint8_t s[8];
    uint8_t buf[16];
    uint8_t len = 0;

    usb_cdc_init(&g_usb);
    setup_pkt(s, 0x00, USB_REQ_SET_CONFIGURATION, 1, 0, 0);
    usb_cdc_setup(&g_usb, s);
    CHECK_EQ(usb_cdc_ep0_next_in(&g_usb, buf, &len), 1);
    CHECK_EQ(len, 0);
    CHECK_EQ(g_usb.configured, 1);
}

static void configure_and_sync(void)
{
    configure_g_usb_only();
    usb_hw_poll_control();
    avr_sim_flush();
    avr_sim.log_count = 0;
}

/* ------------------------------------------------------------------ */
/* A11/A12: PLL lock failure/retry, CFGOK EP0 failure/retry            */
/* ------------------------------------------------------------------ */

static void test_usb_init_pll_and_cfgok(void)
{
    uint16_t log_before;

    /* Normal bring-up: PLL locks, EP0 allocated with CFGOK, attached. */
    boot_usb();
    CHECK_EQ(usb_hw_diag(), 0);
    CHECK_EQ(avr_sim.udcon, 0); /* DETACH cleared: attached */
    CHECK_EQ(avr_sim.usbcon & (uint8_t)(1u << USBE),
              (uint8_t)(1u << USBE));
    CHECK_EQ(avr_sim.usbcon & (uint8_t)(1u << FRZCLK), 0);
    CHECK_EQ(avr_sim.udien, 0);
    CHECK_EQ(avr_sim.udint_pending, 0);
    CHECK_EQ(avr_sim.udaddr, 0);
    CHECK((avr_sim.pllcsr & (uint8_t)(1u << PLOCK)) != 0);
    CHECK_EQ(avr_sim.bank[0].cfg0, 0x00);
    CHECK_EQ(avr_sim.bank[0].cfg1, 0x12); /* EP0 16 bytes single bank */
    CHECK_EQ(avr_sim.bank[1].cfg1, 0);    /* non-control not synced yet */
    CHECK_EQ(avr_sim.bank[2].cfg1, 0);
    CHECK_EQ(avr_sim.bank[3].cfg1, 0);

    /* A12: PLL never locks -> bounded retries, fail-safe detach, no EP0. */
    avr_sim_reset();
    avr_sim.pll_lock_after_reads = 0;
    usb_cdc_init(&g_usb);
    avr_sim.ucsr1a_txc1 = 1;
    uart_init(LINK_BAUD);
    avr_sim_flush();
    usb_hw_init();
    avr_sim_flush();
    CHECK_EQ(usb_hw_diag(), USB_HW_DIAG_PLL_FAIL);
    CHECK((avr_sim.udcon & (uint8_t)(1u << DETACH)) != 0);
    CHECK_EQ(avr_sim.usbcon & (uint8_t)(1u << USBE), 0);
    CHECK((avr_sim.usbcon & (uint8_t)(1u << FRZCLK)) != 0);
    CHECK_EQ(avr_sim.pllcsr, 0);
    CHECK_EQ(avr_sim.delay_ms_calls, 2); /* delay between 3 attempts */
    CHECK_EQ(avr_sim.bank[0].cfg1, 0);
    log_before = avr_sim.log_count;
    usb_hw_poll_control();
    usb_hw_poll_data(0, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.log_count, log_before); /* detached: no reg access */
    CHECK_EQ(avr_sim.udcon & (uint8_t)(1u << DETACH),
             (uint8_t)(1u << DETACH));

    /* A11: persistent EP0 CFGOK failure -> retried, freed, detach+diag. */
    avr_sim_reset();
    avr_sim.bank[0].cfgok_fail_reads = 255;
    usb_cdc_init(&g_usb);
    avr_sim.ucsr1a_txc1 = 1;
    uart_init(LINK_BAUD);
    avr_sim_flush();
    usb_hw_init();
    avr_sim_flush();
    CHECK_EQ(usb_hw_diag(), USB_HW_DIAG_CFGOK_EP0);
    CHECK((avr_sim.udcon & (uint8_t)(1u << DETACH)) != 0);
    CHECK_EQ(avr_sim.usbcon & (uint8_t)(1u << USBE), 0);
    CHECK((avr_sim.usbcon & (uint8_t)(1u << FRZCLK)) != 0);
    CHECK_EQ(avr_sim.bank[0].cfg1, 0); /* freed, not left configured */
    CHECK(avr_sim.bank[0].cfgok_fail_reads < 255); /* checks happened */

    /* A11: first CFGOK check fails, retry succeeds, no diagnostic/detach. */
    avr_sim_reset();
    avr_sim.bank[0].cfgok_fail_reads = 1;
    usb_cdc_init(&g_usb);
    avr_sim.ucsr1a_txc1 = 1;
    uart_init(LINK_BAUD);
    avr_sim_flush();
    usb_hw_init();
    avr_sim_flush();
    CHECK_EQ(usb_hw_diag(), 0);
    CHECK_EQ(avr_sim.udcon, 0);
    CHECK_EQ(avr_sim.bank[0].cfg1, 0x12);
    CHECK_EQ(avr_sim.bank[0].cfgok_fail_reads, 0);
}

/* ------------------------------------------------------------------ */
/* A02/A10: USB flush helpers discard only the intended endpoint banks */
/* ------------------------------------------------------------------ */

static void test_usb_flush_helpers(void)
{
    uint8_t bank_data[3] = {0x71u, 0x72u, 0x73u};

    boot_usb();
    configure_and_sync();

    /* Full flush discards both EP2 OUT and EP3 IN pending banks via UERST. */
    avr_sim_bank_set_out(2, bank_data, 3);
    avr_sim.bank[2].uebclx = 3;
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim_bank_clear_in(3);
    avr_sim.log_count = 0;
    usb_hw_flush_data_endpoints();
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].ueintx_flags, 0);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    CHECK_EQ(avr_sim.bank[2].out_len, 0);
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK(find_event(AVR_SIM_EV_UERST, (int)(1u << 2), -1, 0) >= 0);
    CHECK(find_event(AVR_SIM_EV_UERST, (int)(1u << 3), -1, 0) >= 0);

    /* RX-only flush discards EP3 IN only; the EP2 OUT pending bank and its
     * backpressure/contents survive. */
    avr_sim_bank_set_out(2, bank_data, 3);
    avr_sim.bank[2].uebclx = 3;
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim.log_count = 0;
    usb_hw_flush_in_endpoint();
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags,
             (uint8_t)((1u << RXOUTI) | (1u << FIFOCON)));
    CHECK_EQ(avr_sim.bank[2].uebclx, 3);
    CHECK_EQ(avr_sim.bank[2].out_len, 3);
    CHECK_EQ(avr_sim.bank[2].out_rd, 0);
    CHECK_EQ(find_event(AVR_SIM_EV_UERST, (int)(1u << 2), -1, 0), -1);
    CHECK(find_event(AVR_SIM_EV_UERST, (int)(1u << 3), -1, 0) >= 0);

    /* Unconfigured/not-ready device: both helpers are no-ops. */
    boot_usb();
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim.log_count = 0;
    usb_hw_flush_data_endpoints();
    usb_hw_flush_in_endpoint();
    avr_sim_flush();
    CHECK_EQ(avr_sim.log_count, 0);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags,
             (uint8_t)((1u << RXOUTI) | (1u << FIFOCON)));
    CHECK_EQ(avr_sim.bank[3].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
}

/* ------------------------------------------------------------------ */
/* A11: endpoint allocation failure/skip after configuration           */
/* ------------------------------------------------------------------ */

static void test_usb_configure_and_cfgok(void)
{
    uint8_t out_data[3] = {0x01u, 0x02u, 0x03u};

    boot_usb();
    configure_and_sync();
    CHECK_EQ(usb_hw_diag(), 0);
    CHECK_EQ(g_usb.configured, 1);
    CHECK_EQ(avr_sim.bank[0].cfg1, 0x12);
    CHECK_EQ(avr_sim.bank[1].cfg0, 0xC1); /* EP1 interrupt IN */
    CHECK_EQ(avr_sim.bank[1].cfg1, 0x12); /* 16 bytes single bank */
    CHECK_EQ(avr_sim.bank[2].cfg0, 0x80); /* EP2 bulk OUT */
    CHECK_EQ(avr_sim.bank[2].cfg1, 0x32); /* 64 bytes single bank */
    CHECK_EQ(avr_sim.bank[3].cfg0, 0x81); /* EP3 bulk IN */
    CHECK_EQ(avr_sim.bank[3].cfg1, 0x32); /* 64 bytes single bank */

    /* EP2/EP3 CFGOK failure: retried, freed, diagnostic set, service
     * skipped so no bank is touched even with pending flags. */
    boot_usb();
    configure_g_usb_only();
    avr_sim.bank[2].cfgok_fail_reads = 255;
    avr_sim.bank[3].cfgok_fail_reads = 255;
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(usb_hw_diag(),
             (uint8_t)(USB_HW_DIAG_CFGOK_EP2 | USB_HW_DIAG_CFGOK_EP3));
    /* T29: CFGOK allocation failures report SERIAL_STATE OverRun from the
     * HAL at the fault site (no per-loop main diagnostic polling). */
    CHECK_EQ(g_usb.notify_pending, 1);
    CHECK((g_usb.serial_state & CDC_SERIAL_STATE_OVERRUN) != 0);
    CHECK_EQ(avr_sim.bank[1].cfg1, 0x12);
    CHECK_EQ(avr_sim.bank[2].cfg1, 0);
    CHECK_EQ(avr_sim.bank[3].cfg1, 0);

    avr_sim_bank_set_out(2, out_data, 3);
    avr_sim.bank[2].uebclx = 3;
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim_bank_clear_in(3);
    avr_sim.log_count = 0;
    usb_hw_poll_data(1000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].out_rd, 0); /* EP2 not serviced */
    CHECK_EQ(avr_sim.bank[2].ueintx_flags,
             (uint8_t)((1u << RXOUTI) | (1u << FIFOCON)));
    CHECK_EQ(avr_sim.bank[3].in_len, 0); /* EP3 not serviced */
    CHECK_EQ(avr_sim.bank[3].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(find_event(AVR_SIM_EV_UEINTX, 2, -1, 0), -1);
    CHECK_EQ(find_event(AVR_SIM_EV_UEINTX, 3, -1, 0), -1);

    /* EP1 first-allocation failure retried successfully; other endpoints
     * allocate normally. */
    boot_usb();
    configure_g_usb_only();
    avr_sim.bank[1].cfgok_fail_reads = 1;
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(usb_hw_diag(), 0);
    CHECK_EQ(avr_sim.bank[1].cfg1, 0x12);
    CHECK_EQ(avr_sim.bank[2].cfg1, 0x32);
    CHECK_EQ(avr_sim.bank[3].cfg1, 0x32);
    CHECK_EQ(avr_sim.bank[1].cfgok_fail_reads, 0);
}

/* ------------------------------------------------------------------ */
/* A03/A06: SET_ADDRESS sequencing and abort on new SETUP             */
/* ------------------------------------------------------------------ */

static void test_usb_set_address_sequence(void)
{
    uint8_t setup[8];

    boot_usb();
    setup_pkt(setup, 0x00, USB_REQ_SET_ADDRESS, 0x2A, 0, 0);
    avr_sim_bank_set_out(0, setup, 8);
    avr_sim.bank[0].ueintx_flags =
        (uint8_t)((1u << RXSTPI) | (1u << TXINI));
    usb_hw_poll_control();
    avr_sim_flush();

    /* UADD is written early with ADDEN cleared; status ZLP is queued. */
    CHECK_EQ(g_usb.address, 0x2A);
    CHECK_EQ(g_usb.ep0_state, EP0_STATE_IDLE);
    CHECK_EQ(g_usb.address_changed, 0);
    CHECK_EQ(avr_sim.udaddr, 0x2A);
    CHECK_EQ(avr_sim.udaddr & (uint8_t)(1u << ADDEN), 0);
    CHECK_EQ(avr_sim.bank[0].ueintx_flags, 0);
    CHECK_EQ(avr_sim.bank[0].out_rd, 8);
    CHECK_EQ(avr_sim.bank[0].in_len, 0); /* status ZLP has no data */
    CHECK_EQ(g_usb.address_pending_valid, 0);

    /* Host consumes the status ZLP: TXINI returns and only ADDEN is set,
     * preserving the UADD value written at SETUP time. */
    avr_sim.bank[0].ueintx_flags = (uint8_t)(1u << TXINI);
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.udaddr, (uint8_t)(0x2A | (1u << ADDEN)));
    CHECK_EQ(avr_sim.udaddr & 0x7Fu, 0x2A);

    /* Abort path: a new SETUP before ADDEN is enabled must not apply the
     * aborted address, and subsequent data-in polls must not set ADDEN. */
    boot_usb();
    setup_pkt(setup, 0x00, USB_REQ_SET_ADDRESS, 0x33, 0, 0);
    avr_sim_bank_set_out(0, setup, 8);
    avr_sim.bank[0].ueintx_flags =
        (uint8_t)((1u << RXSTPI) | (1u << TXINI));
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.udaddr, 0x33);
    CHECK_EQ(g_usb.address, 0x33);

    setup_pkt(setup, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18);
    avr_sim_bank_set_out(0, setup, 8);
    avr_sim.bank[0].ueintx_flags = (uint8_t)(1u << RXSTPI);
    avr_sim_bank_clear_in(0);
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.udaddr, 0x33); /* ADDEN still 0 */
    CHECK_EQ(avr_sim.udaddr & (uint8_t)(1u << ADDEN), 0);
    CHECK_EQ(g_usb.ep0_state, EP0_STATE_DATA_IN);

    /* First data-in packet of the device descriptor is served normally. */
    avr_sim.bank[0].ueintx_flags = (uint8_t)(1u << TXINI);
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.udaddr, 0x33);
    CHECK_EQ(g_usb.ep0_state, EP0_STATE_DATA_IN);
    CHECK_EQ(avr_sim.bank[0].in_len, 16);
    CHECK_EQ(avr_sim.bank[0].in_buf[0], 0x12);
    CHECK_EQ(avr_sim.bank[0].in_buf[1], 0x01);
    CHECK_EQ(avr_sim.bank[0].in_buf[7], USB_CDC_EP0_MPS);

    avr_sim.bank[0].ueintx_flags = (uint8_t)(1u << TXINI);
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.udaddr, 0x33);
    CHECK_EQ(avr_sim.bank[0].in_len, 18);
    CHECK_EQ(g_usb.ep0_state, EP0_STATE_STATUS_OUT);

    /* EP0 UEINTX writes never target FIFOCON (manual 21.12). */
    {
        int i;
        for (i = 0; i < (int)avr_sim.log_count; i++) {
            if (avr_sim.log[i].kind == AVR_SIM_EV_UEINTX &&
                avr_sim.log[i].a == 0u) {
                CHECK_EQ(avr_sim.log[i].b &
                             (uint8_t)(1u << FIFOCON), 0);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* A08: UDINT observed-flag-only clear and new-flag race preservation  */
/* ------------------------------------------------------------------ */

static void test_usb_udint_race(void)
{
    uint8_t seq;

    boot_usb();
    seq = g_usb.data_flush_seq;
    avr_sim.udint_pending = (uint8_t)((1u << EORSTI) | (1u << SOFI));
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.udint_write_count, 1);
    CHECK_EQ(avr_sim.udint_writes[0],
             (uint8_t)(0x7Du & ~(unsigned)((1u << EORSTI) | (1u << SOFI))));
    CHECK_EQ((unsigned)avr_sim.udint_writes[0] & 0x82u, 0); /* reserved 0 */
    CHECK_EQ(avr_sim.udint_pending, 0);
    CHECK_EQ(g_usb.data_flush_seq, (uint8_t)(seq + 1u));
    CHECK_EQ(g_usb.address, 0);
    CHECK_EQ(avr_sim.udaddr, 0);

    /* A new EORSTI arriving during the clear must be re-read and handled
     * by the same poll loop, not lost by a snapshot/clear-all write. */
    boot_usb();
    seq = g_usb.data_flush_seq;
    avr_sim.udint_pending = (uint8_t)(1u << EORSTI);
    avr_sim.udint_inject_mask = (uint8_t)(1u << EORSTI);
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.udint_write_count, 2);
    CHECK_EQ(avr_sim.udint_writes[0],
             (uint8_t)(0x7Du & ~(unsigned)(1u << EORSTI)));
    CHECK_EQ(avr_sim.udint_writes[1],
             (uint8_t)(0x7Du & ~(unsigned)(1u << EORSTI)));
    CHECK_EQ(avr_sim.udint_pending, 0);
    CHECK_EQ(g_usb.data_flush_seq, (uint8_t)(seq + 2u)); /* two bus resets */

    /* SOFI/SUSPI are acknowledged (write zero to only those bits) but do
     * not trigger a bus reset or clear unobserved flags. */
    boot_usb();
    seq = g_usb.data_flush_seq;
    avr_sim.udint_pending = (uint8_t)((1u << SOFI) | (1u << SUSPI));
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.udint_write_count, 1);
    CHECK_EQ(avr_sim.udint_writes[0],
             (uint8_t)(0x7Du & ~(unsigned)((1u << SOFI) | (1u << SUSPI))));
    CHECK_EQ(avr_sim.udint_pending, 0);
    CHECK_EQ(g_usb.data_flush_seq, seq);
}

/* ------------------------------------------------------------------ */
/* A13: EP0/EP2 OVERFI handling and UEINTX clear order                 */
/* ------------------------------------------------------------------ */

static void test_usb_overfi(void)
{
    uint8_t setup[8];
    uint8_t bad_coding[7] = {0x00u, 0x11u, 0x22u, 0x33u, 0u, 0u, 8u};
    uint8_t wire_out[10];
    int first_clear;
    int rxd_clear;
    int fifo_clear;
    uint8_t i;

    for (i = 0; i < (uint8_t)sizeof(wire_out); i++) {
        wire_out[i] = (uint8_t)(0x20u + i);
    }

    /* EP0 control OUT overflow: reject/stall, clear OVERFI/RXOUTI, never
     * apply the truncated SET_LINE_CODING payload. */
    boot_usb();
    configure_and_sync();
    setup_pkt(setup, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
    avr_sim_bank_set_out(0, setup, 8);
    avr_sim.bank[0].ueintx_flags = (uint8_t)(1u << RXSTPI);
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(g_usb.ep0_state, EP0_STATE_DATA_OUT);

    avr_sim_bank_set_out(0, bad_coding, 7);
    avr_sim.bank[0].uebclx = 7;
    avr_sim.bank[0].overfi_pending = 1;
    avr_sim.bank[0].ueintx_flags = (uint8_t)(1u << RXOUTI);
    avr_sim.log_count = 0;
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(usb_hw_diag(), USB_HW_DIAG_OVERFI_EP0);
    CHECK_EQ(g_usb.ep0_state, EP0_STATE_STALL);
    /* T29: the HAL reports OVERFI directly through SERIAL_STATE OverRun. */
    CHECK_EQ(g_usb.notify_pending, 1);
    CHECK((g_usb.serial_state & CDC_SERIAL_STATE_OVERRUN) != 0);
    CHECK_EQ(avr_sim.bank[0].overfi_pending, 0);
    CHECK_EQ(avr_sim.bank[0].ueintx_flags, 0);
    CHECK_EQ(g_usb.out_got, 0);
    CHECK_EQ(g_usb.out_len, 0);
    CHECK_EQ(g_usb.line_coding[0], 0x40);
    CHECK_EQ(g_usb.line_coding[1], 0x42);
    CHECK_EQ(g_usb.line_coding[2], 0x0F);
    CHECK_EQ(g_usb.mode.mode, MODE_PROBE);
    CHECK(avr_sim.bank[0].stallrq_count >= 1);
    CHECK_EQ(find_event(AVR_SIM_EV_UEINTX, 0,
                        (int)(1u << RXOUTI), 0) >= 0, 1);

    /* EP2 bulk OUT overflow: clear OVERFI, report OverRun, recycle all
     * bytes (none delivered to TX ring), RXOUTI before FIFOCON. */
    boot_usb();
    configure_and_sync();
    /* Configuration queued the initial DCD|DSR SERIAL_STATE notification;
     * consume it so the OVERFI error notification below is unambiguous. */
    {
        uint8_t nbuf[10];
        CHECK_EQ(usb_cdc_serial_state_notification(&g_usb, nbuf), 1);
    }
    CHECK_EQ(g_usb.notify_pending, 0);
    avr_sim_bank_set_out(2, wire_out, 10);
    avr_sim.bank[2].uebclx = 10;
    avr_sim.bank[2].overfi_pending = 1;
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    avr_sim.log_count = 0;
    usb_hw_poll_data(1000, 0u);
    avr_sim_flush();
    CHECK_EQ(usb_hw_diag(), USB_HW_DIAG_OVERFI_EP2);
    CHECK_EQ(avr_sim.bank[2].overfi_pending, 0);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags, 0);
    CHECK_EQ(avr_sim.bank[2].out_rd, 10); /* drained/recycled, not stored */
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(g_usb.notify_pending, 1);
    CHECK((g_usb.serial_state & CDC_SERIAL_STATE_OVERRUN) != 0);
    first_clear = find_event(AVR_SIM_EV_UEINTX, 2, -1, 0);
    CHECK(first_clear >= 0);
    rxd_clear = find_event(AVR_SIM_EV_UEINTX, 2,
                           (int)(1u << RXOUTI), 0);
    fifo_clear = find_event(AVR_SIM_EV_UEINTX, 2,
                            (int)(1u << FIFOCON), 0);
    CHECK(rxd_clear >= 0);
    CHECK(fifo_clear >= 0);
    CHECK(rxd_clear < fifo_clear); /* clear flag before FIFOCON */
}

/* ------------------------------------------------------------------ */
/* A04/A05/A14: halt/unhalt ordering, FIFO/packetizer reset, toggle    */
/* ------------------------------------------------------------------ */

static void test_usb_halts_and_toggle(void)
{
    uint8_t payload[5] = {0x41u, 0x42u, 0x43u, 0x44u, 0x45u};
    uint8_t tx_out[3] = {0x31u, 0x32u, 0x33u};
    uint8_t i;
    int idx_rstdt;
    int idx_uerst;
    int idx_txini;
    int idx_fifo;
    int base;
    int idx_stallrq;

    boot_usb();
    configure_and_sync();
    ring_flush(uart_rx_ring());
    ring_flush(uart_tx_ring());
    for (i = 0; i < (uint8_t)sizeof(payload); i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), payload[i]), 1);
    }
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim.log_count = 0;

    /* Arm the partial flush timer so an unskipped halted service_bulk()
     * would immediately emit the 5 queued bytes (strong skip check). */
    g_usb.in.partial_waiting = 1;
    g_usb.in.partial_since_ms = 0;

    /* Halt EP3: STALLRQ is requested and service_bulk skips the endpoint,
     * leaving its bank/ring untouched.  Direct field edits mimic the
     * protocol layer, which also sets halt_dirty (T29). */
    g_usb.ep_halt[3] = 1;
    g_usb.halt_dirty = 1;
    usb_hw_poll_data(1000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
    CHECK_EQ(ring_count(uart_rx_ring()), 5);
    idx_stallrq = find_event(AVR_SIM_EV_UECONX, 3, -1, 0);
    CHECK(idx_stallrq >= 0);
    if (idx_stallrq >= 0) {
        CHECK((avr_sim.log[idx_stallrq].b &
               (uint8_t)((1u << EPEN) | (1u << STALLRQ))) ==
              (uint8_t)((1u << EPEN) | (1u << STALLRQ)));
    }
    CHECK_EQ(find_event(AVR_SIM_EV_UEINTX, 3, -1, 0), -1);

    /* Arm every B06 packetizer timing field so the halt reset is proven to
     * clear deferred-ZLP and partial-timing state too. */
    g_usb.in.zlp_waiting = 1;
    g_usb.in.zlp_since_ms = 77u;
    g_usb.in.partial_since_tick = 3u;
    g_usb.in.partial_activity_ms = 77u;
    g_usb.in.partial_activity_tick = 4u;
    g_usb.in.partial_idle_ticks = 9u;
    g_usb.in.partial_last_count = 5u;

    /* CLEAR_FEATURE(HALT) on EP3: STALLRQC+RSTDT before FIFO reset and
     * before any servicing; FIFO reset discards the armed bank and resets
     * the IN packetizer without losing queued ring bytes. */
    avr_sim.log_count = 0;
    g_usb.ep_halt[3] = 0;
    g_usb.ep_toggle_reset[3] = 1;
    g_usb.halt_dirty = 1;
    usb_hw_poll_data(1000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].rst_dt_count, 1);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK_EQ(g_usb.in.partial_waiting, 0);
    CHECK_EQ(g_usb.in.zlp_due, 0);
    CHECK_EQ(g_usb.in.zlp_waiting, 0);
    CHECK_EQ(g_usb.in.zlp_since_ms, 0);
    CHECK_EQ(g_usb.in.partial_since_tick, 0);
    CHECK_EQ(g_usb.in.partial_activity_ms, 0);
    CHECK_EQ(g_usb.in.partial_activity_tick, 0);
    CHECK_EQ(g_usb.in.partial_idle_ticks, 0);
    CHECK_EQ(g_usb.in.partial_last_count, 0);
    CHECK_EQ(g_usb.ep_toggle_reset[3], 0);
    CHECK_EQ(ring_count(uart_rx_ring()), 5);
    idx_rstdt = find_event(AVR_SIM_EV_UECONX, 3, -1, 0);
    idx_uerst = find_event(AVR_SIM_EV_UERST, -1, -1, 0);
    CHECK(idx_rstdt >= 0);
    CHECK(idx_uerst >= 0);
    if (idx_rstdt >= 0) {
        CHECK((avr_sim.log[idx_rstdt].b &
               (uint8_t)((1u << EPEN) | (1u << STALLRQC) |
                         (1u << RSTDT))) ==
              (uint8_t)((1u << EPEN) | (1u << STALLRQC) |
                        (1u << RSTDT)));
    }
    if (idx_uerst >= 0) {
        CHECK_EQ(avr_sim.log[idx_uerst].a,
                 (uint8_t)(1u << 3));
    }
    CHECK(idx_rstdt < idx_uerst);

    /* Bank free again after FIFO reset: queued ring bytes are flushed only
     * after a fresh 1 ms partial window, in order, with no stale ZLP. */
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim_bank_clear_in(3);
    usb_hw_poll_data(1000, 0u);
    avr_sim_flush();
    CHECK_EQ(g_usb.in.partial_waiting, 1);
    CHECK_EQ(g_usb.in.partial_since_ms, 1000);
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK_EQ(ring_count(uart_rx_ring()), 5);
    base = (int)avr_sim.log_count;
    usb_hw_poll_data(1001, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 5);
    for (i = 0; i < (uint8_t)sizeof(payload); i++) {
        CHECK_EQ(avr_sim.bank[3].in_buf[i], payload[i]);
    }
    CHECK_EQ(ring_count(uart_rx_ring()), 0);
    CHECK_EQ(g_usb.in.zlp_due, 0);
    idx_txini = find_event(AVR_SIM_EV_UEINTX, 3,
                           (int)(1u << TXINI), base);
    idx_fifo = find_event(AVR_SIM_EV_UEINTX, 3,
                          (int)(1u << FIFOCON), base);
    CHECK(idx_txini >= 0);
    CHECK(idx_fifo >= 0);
    CHECK(idx_txini < idx_fifo); /* clear flag before FIFOCON */

    /* Repeated CLEAR_FEATURE(HALT) on an already unhalted endpoint still
     * issues RSTDT each time, without a FIFO reset. */
    g_usb.ep_toggle_reset[3] = 1;
    g_usb.halt_dirty = 1;
    usb_hw_poll_data(1002, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].rst_dt_count, 2);
    CHECK_EQ(g_usb.ep_toggle_reset[3], 0);
    g_usb.ep_toggle_reset[3] = 1;
    g_usb.halt_dirty = 1;
    usb_hw_poll_data(1003, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].rst_dt_count, 3);
    CHECK_EQ(g_usb.ep_toggle_reset[3], 0);

    /* Halted EP2 does not consume the OUT bank into the TX ring. */
    ring_flush(uart_tx_ring());
    avr_sim_bank_set_out(2, tx_out, 3);
    avr_sim.bank[2].uebclx = 3;
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    g_usb.ep_halt[2] = 1;
    g_usb.halt_dirty = 1;
    usb_hw_poll_data(1100, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].out_rd, 0);
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags,
             (uint8_t)((1u << RXOUTI) | (1u << FIFOCON)));
    CHECK_EQ(avr_sim.bank[2].stallrq_count >= 1, 1);

    /* Halted EP1 does not send the pending SERIAL_STATE notification. */
    g_usb.notify_pending = 1;
    g_usb.ep_halt[1] = 1;
    g_usb.halt_dirty = 1;
    avr_sim_bank_clear_in(1);
    avr_sim.bank[1].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    usb_hw_poll_data(1200, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[1].in_len, 0);
    CHECK_EQ(g_usb.notify_pending, 1);
    CHECK_EQ(avr_sim.bank[1].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
}

/* ------------------------------------------------------------------ */
/* A11/B03: bulk copy wrap/order/backpressure and packetizer semantics  */
/* ------------------------------------------------------------------ */

static void reset_bulk_test_rings(void)
{
    ring_t *tx = uart_tx_ring();
    ring_t *rx = uart_rx_ring();

    ring_init(tx, tx->buf, (uint8_t)(tx->mask + 1u));
    ring_init(rx, rx->buf, (uint8_t)(rx->mask + 1u));
    usb_cdc_in_reset(&g_usb);
}

static void test_usb_bulk_copy_wrap_and_backpressure(void)
{
    uint8_t payload[64];
    uint8_t oversize[65];
    uint8_t full_out[8] = {0x21u, 0x22u, 0x23u, 0x24u,
                           0x25u, 0x26u, 0x27u, 0x28u};
    uint8_t b = 0;
    uint8_t i;
    int idx_rxout;
    int idx_fifo;
    int idx_txini;

    boot_usb();
    configure_and_sync();

    /* EP2 OUT -> TX ring, wrapping across the storage end in two
     * contiguous segments.  Preload 10 unread bytes with head=100/tail=90
     * so a 64-byte packet splits 28 + 36 at index 127/0. */
    reset_bulk_test_rings();
    for (i = 0; i < 100u; i++) {
        CHECK_EQ(ring_push(uart_tx_ring(), (uint8_t)(0x10u + i)), 1);
    }
    for (i = 0; i < 90u; i++) {
        CHECK_EQ(ring_pop(uart_tx_ring(), &b), 1);
        CHECK_EQ(b, (uint8_t)(0x10u + i));
    }
    CHECK_EQ(uart_tx_ring()->head, 100);
    CHECK_EQ(uart_tx_ring()->tail, 90);
    CHECK_EQ(ring_count(uart_tx_ring()), 10);
    for (i = 0; i < 64u; i++) {
        payload[i] = (uint8_t)(0x01u + i);
    }
    avr_sim_bank_set_out(2, payload, 64);
    avr_sim.bank[2].uebclx = 64;
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    avr_sim.log_count = 0;
    usb_hw_poll_data(3000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].out_rd, 64);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags, 0);
    CHECK_EQ(uart_tx_ring()->head, 36);
    CHECK_EQ(uart_tx_ring()->tail, 90);
    CHECK_EQ(ring_count(uart_tx_ring()), 74);
    CHECK_EQ(uart_tx_ring()->overflow, 0);
    CHECK_EQ(ring_free(uart_tx_ring()), 53);
    idx_rxout = find_event(AVR_SIM_EV_UEINTX, 2,
                           (int)(1u << RXOUTI), 0);
    idx_fifo = find_event(AVR_SIM_EV_UEINTX, 2,
                          (int)(1u << FIFOCON), 0);
    CHECK(idx_rxout >= 0);
    CHECK(idx_fifo >= 0);
    CHECK(idx_rxout < idx_fifo);
    for (i = 0; i < 10u; i++) {
        CHECK_EQ(ring_pop(uart_tx_ring(), &b), 1);
        CHECK_EQ(b, (uint8_t)(0x10u + 90u + i));
    }
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_pop(uart_tx_ring(), &b), 1);
        CHECK_EQ(b, payload[i]);
    }
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(uart_tx_ring()->overflow, 0);

    /* EP2 backpressure: with the TX ring full the OUT bank stays occupied
     * and untouched; partially draining still holds until ring_free() >= n.
     * At exactly 8 free bytes the 8-byte packet is accepted at head=127,
     * wrapping 1 + 7 bytes and restoring the full 127-byte count. */
    reset_bulk_test_rings();
    for (i = 0; i < 127u; i++) {
        CHECK_EQ(ring_push(uart_tx_ring(), (uint8_t)(0x01u + i)), 1);
    }
    CHECK_EQ(uart_tx_ring()->head, 127);
    CHECK_EQ(uart_tx_ring()->tail, 0);
    CHECK_EQ(ring_free(uart_tx_ring()), 0);
    avr_sim_bank_set_out(2, full_out, 8);
    avr_sim.bank[2].uebclx = 8;
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    avr_sim.log_count = 0;
    usb_hw_poll_data(3100, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].out_rd, 0);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags,
             (uint8_t)((1u << RXOUTI) | (1u << FIFOCON)));
    CHECK_EQ(uart_tx_ring()->head, 127);
    CHECK_EQ(uart_tx_ring()->tail, 0);
    CHECK_EQ(ring_count(uart_tx_ring()), 127);
    CHECK_EQ(uart_tx_ring()->overflow, 0);
    CHECK_EQ(find_event(AVR_SIM_EV_UEINTX, 2, -1, 0), -1);

    for (i = 0; i < 4u; i++) {
        CHECK_EQ(ring_pop(uart_tx_ring(), &b), 1);
        CHECK_EQ(b, (uint8_t)(0x01u + i));
    }
    CHECK_EQ(ring_free(uart_tx_ring()), 4);
    usb_hw_poll_data(3101, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].out_rd, 0);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags,
             (uint8_t)((1u << RXOUTI) | (1u << FIFOCON)));
    CHECK_EQ(ring_count(uart_tx_ring()), 123);
    CHECK_EQ(uart_tx_ring()->overflow, 0);

    for (i = 4; i < 8u; i++) {
        CHECK_EQ(ring_pop(uart_tx_ring(), &b), 1);
        CHECK_EQ(b, (uint8_t)(0x01u + i));
    }
    CHECK_EQ(ring_free(uart_tx_ring()), 8);
    avr_sim.log_count = 0;
    usb_hw_poll_data(3102, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].out_rd, 8);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags, 0);
    CHECK_EQ(uart_tx_ring()->head, 7);
    CHECK_EQ(uart_tx_ring()->tail, 8);
    CHECK_EQ(ring_count(uart_tx_ring()), 127);
    CHECK_EQ(uart_tx_ring()->overflow, 0);
    idx_rxout = find_event(AVR_SIM_EV_UEINTX, 2,
                           (int)(1u << RXOUTI), 0);
    idx_fifo = find_event(AVR_SIM_EV_UEINTX, 2,
                          (int)(1u << FIFOCON), 0);
    CHECK(idx_rxout >= 0);
    CHECK(idx_fifo >= 0);
    CHECK(idx_rxout < idx_fifo);
    for (i = 8; i < 127u; i++) {
        CHECK_EQ(ring_pop(uart_tx_ring(), &b), 1);
        CHECK_EQ(b, (uint8_t)(0x01u + i));
    }
    for (i = 0; i < 8u; i++) {
        CHECK_EQ(ring_pop(uart_tx_ring(), &b), 1);
        CHECK_EQ(b, full_out[i]);
    }
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(uart_tx_ring()->head, 7);
    CHECK_EQ(uart_tx_ring()->tail, 7);
    CHECK_EQ(uart_tx_ring()->overflow, 0);

    /* EP2 ZLP and oversize OUT packet are recycled: bank drained/cleared,
     * nothing copied to the TX ring, overflow untouched. */
    reset_bulk_test_rings();
    avr_sim_bank_set_out(2, full_out, 0);
    avr_sim.bank[2].uebclx = 0;
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    usb_hw_poll_data(3200, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].out_rd, 0);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags, 0);
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(uart_tx_ring()->overflow, 0);

    for (i = 0; i < 65u; i++) {
        oversize[i] = (uint8_t)(0x40u + i);
    }
    avr_sim_bank_set_out(2, oversize, 65);
    avr_sim.bank[2].uebclx = 65;
    avr_sim.bank[2].ueintx_flags =
        (uint8_t)((1u << RXOUTI) | (1u << FIFOCON));
    usb_hw_poll_data(3201, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].out_rd, 65);
    CHECK_EQ(avr_sim.bank[2].ueintx_flags, 0);
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(uart_tx_ring()->overflow, 0);

    /* EP3 IN <- RX ring, wrapping across the storage end.  Preload 74
     * readable bytes with tail=90/head=36: 10 old bytes and 64 new bytes
     * split 28 + 36 at index 127/0.  The first full packet copies 38 + 26
     * bytes (10 old + 54 new), advances tail once to 26, leaves 10 bytes
     * and sets zlp_due for the full packet. */
    reset_bulk_test_rings();
    for (i = 0; i < 100u; i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), (uint8_t)(0x30u + i)), 1);
    }
    for (i = 0; i < 90u; i++) {
        CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
        CHECK_EQ(b, (uint8_t)(0x30u + i));
    }
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), (uint8_t)(0x01u + i)), 1);
    }
    CHECK_EQ(uart_rx_ring()->tail, 90);
    CHECK_EQ(uart_rx_ring()->head, 36);
    CHECK_EQ(ring_count(uart_rx_ring()), 74);
    CHECK_EQ(uart_rx_ring()->overflow, 0);
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim.log_count = 0;
    usb_hw_poll_data(4000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 64);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    CHECK_EQ(uart_rx_ring()->tail, 26);
    CHECK_EQ(uart_rx_ring()->head, 36);
    CHECK_EQ(ring_count(uart_rx_ring()), 10);
    CHECK_EQ(uart_rx_ring()->overflow, 0);
    CHECK_EQ(g_usb.in.partial_waiting, 0);
    CHECK_EQ(g_usb.in.zlp_due, 1);
    for (i = 0; i < 10u; i++) {
        CHECK_EQ(avr_sim.bank[3].in_buf[i],
                 (uint8_t)(0x30u + 90u + i));
    }
    for (i = 10; i < 64u; i++) {
        CHECK_EQ(avr_sim.bank[3].in_buf[i], (uint8_t)(0x01u + i - 10u));
    }
    idx_txini = find_event(AVR_SIM_EV_UEINTX, 3,
                           (int)(1u << TXINI), 0);
    idx_fifo = find_event(AVR_SIM_EV_UEINTX, 3,
                          (int)(1u << FIFOCON), 0);
    CHECK(idx_txini >= 0);
    CHECK(idx_fifo >= 0);
    CHECK(idx_txini < idx_fifo);

    /* Remaining 10 bytes: despite zlp_due they wait for the 9-tick partial
     * idle gap (3 byte times at 1 Mbaud, 4 us/Timer0 tick), not an immediate
     * short flush and not the old 1 ms tick.  The short packet then clears
     * zlp_due and empties the ring. */
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    usb_hw_poll_data(4000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
    CHECK_EQ(ring_count(uart_rx_ring()), 10);
    CHECK_EQ(g_usb.in.partial_waiting, 1);
    CHECK_EQ(g_usb.in.partial_idle_ticks, 9);
    CHECK_EQ(g_usb.in.partial_since_tick, 0);
    usb_hw_poll_data(4000, 8u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK_EQ(ring_count(uart_rx_ring()), 10);
    usb_hw_poll_data(4000, 9u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 10);
    for (i = 0; i < 10u; i++) {
        CHECK_EQ(avr_sim.bank[3].in_buf[i], (uint8_t)(55u + i));
    }
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    CHECK_EQ(uart_rx_ring()->tail, 36);
    CHECK_EQ(uart_rx_ring()->head, 36);
    CHECK_EQ(ring_count(uart_rx_ring()), 0);
    CHECK_EQ(g_usb.in.partial_waiting, 0);
    CHECK_EQ(g_usb.in.zlp_due, 0);

    /* EP3 ZLP path: a 64-byte data packet arms zlp_due; the first empty
     * observation starts the bounded grace without consuming the IN bank,
     * and the ZLP is armed only when the grace expires. */
    reset_bulk_test_rings();
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), (uint8_t)(0x80u + i)), 1);
    }
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    usb_hw_poll_data(4100, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 64);
    CHECK_EQ(ring_count(uart_rx_ring()), 0);
    CHECK_EQ(g_usb.in.zlp_due, 1);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    usb_hw_poll_data(4101, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK_EQ(avr_sim.bank[3].udatx_write_count, 0);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
    CHECK_EQ(g_usb.in.zlp_due, 1);
    CHECK_EQ(g_usb.in.zlp_waiting, 1);
    usb_hw_poll_data(4101, 249u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
    CHECK_EQ(g_usb.in.zlp_waiting, 1);
    usb_hw_poll_data(4102, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK_EQ(avr_sim.bank[3].udatx_write_count, 0);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    CHECK_EQ(g_usb.in.zlp_due, 0);
    CHECK_EQ(g_usb.in.zlp_waiting, 0);
    CHECK_EQ(g_usb.in.partial_waiting, 0);
}

/* B06/T19 at the HAL layer: data arriving during deferred-ZLP grace and a
 * full packet cancelling the pending ZLP without wasting an IN transaction. */
static void test_b06_hal_deferred_zlp_and_idle_flush(void)
{
    uint8_t i;
    uint32_t writes_before;

    boot_usb();
    configure_and_sync();
    g_usb.notify_pending = 0;

    /* Full packet then empty ring: grace defers the ZLP. */
    reset_bulk_test_rings();
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), (uint8_t)(0x10u + i)), 1);
    }
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    usb_hw_poll_data(6000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 64);
    CHECK_EQ(g_usb.in.zlp_due, 1);
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    usb_hw_poll_data(6000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
    CHECK_EQ(g_usb.in.zlp_waiting, 1);

    /* A 10-byte burst arrives during grace: ZLP wait is cancelled, idle gap
     * frames the short packet, and the transfer terminates without a ZLP. */
    for (i = 0; i < 10u; i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), (uint8_t)(0x30u + i)), 1);
    }
    usb_hw_poll_data(6000, 4u);
    avr_sim_flush();
    CHECK_EQ(g_usb.in.zlp_waiting, 0);
    CHECK_EQ(g_usb.in.partial_waiting, 1);
    CHECK_EQ(g_usb.in.zlp_due, 1);
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    usb_hw_poll_data(6000, 12u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    usb_hw_poll_data(6000, 13u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 10);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    CHECK_EQ(ring_count(uart_rx_ring()), 0);
    CHECK_EQ(g_usb.in.zlp_due, 0);
    CHECK_EQ(g_usb.in.partial_waiting, 0);

    /* A 64-byte packet arriving during grace continues the transfer: full
     * packet sent, zlp_due stays set, and no ZLP was emitted. */
    reset_bulk_test_rings();
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), (uint8_t)(0x40u + i)), 1);
    }
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    usb_hw_poll_data(6100, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 64);
    CHECK_EQ(g_usb.in.zlp_due, 1);
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    usb_hw_poll_data(6100, 1u);
    avr_sim_flush();
    CHECK_EQ(g_usb.in.zlp_waiting, 1);
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), (uint8_t)(0x80u + i)), 1);
    }
    usb_hw_poll_data(6100, 5u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 64);
    CHECK_EQ(avr_sim.bank[3].in_buf[0], 0x80u);
    CHECK_EQ(avr_sim.bank[3].in_buf[63], 0xBFu);
    CHECK_EQ(g_usb.in.zlp_waiting, 0);
    CHECK_EQ(g_usb.in.zlp_due, 1);

    /* Grace expires on the now-empty ring after the second full packet. */
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    writes_before = avr_sim.bank[3].udatx_write_count;
    usb_hw_poll_data(6101, 0u);
    avr_sim_flush();
    CHECK_EQ(g_usb.in.zlp_waiting, 1);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
    usb_hw_poll_data(6102, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 0);
    CHECK_EQ(avr_sim.bank[3].udatx_write_count, writes_before);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    CHECK_EQ(g_usb.in.zlp_due, 0);
    CHECK_EQ(g_usb.in.zlp_waiting, 0);
}

static void test_usb_stallrq_reconfigure_and_bus_reset(void)
{
    uint8_t setup[8];
    int clear_stallrqc = 0;
    int alloc_stallrqc = 0;
    int i;

    /* A05/T11-F1: a halted endpoint has a pending STALLRQ in hardware.  If
     * the host reconfigures (or the bus resets) without CLEAR_FEATURE, the
     * firmware must explicitly write STALLRQC; merely clearing EPEN does
     * not clear STALLRQ (manual 21.18.10 p.214-215, 21.11 p.201). */
    boot_usb();
    configure_and_sync();
    g_usb.ep_halt[2] = 1;
    g_usb.ep_halt[3] = 1;
    g_usb.halt_dirty = 1;
    usb_hw_poll_data(1000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].ueconx_enabled, 1);
    CHECK_EQ(avr_sim.bank[3].ueconx_enabled, 1);
    CHECK_EQ(avr_sim.bank[2].ueconx_stall_req, 1);
    CHECK_EQ(avr_sim.bank[3].ueconx_stall_req, 1);

    /* Reconfigure with SET_CONFIGURATION(1) while the hardware stall
     * requests are still pending: sync_endpoints() clears and reallocates
     * each endpoint. */
    avr_sim.log_count = 0;
    setup_pkt(setup, 0x00, USB_REQ_SET_CONFIGURATION, 1, 0, 0);
    usb_cdc_setup(&g_usb, setup);
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(g_usb.configured, 1);
    CHECK_EQ(avr_sim.bank[2].ueconx_enabled, 1);
    CHECK_EQ(avr_sim.bank[3].ueconx_enabled, 1);
    CHECK_EQ(avr_sim.bank[2].ueconx_stall_req, 0);
    CHECK_EQ(avr_sim.bank[3].ueconx_stall_req, 0);

    /* Both ep_clear() (UECONX=STALLRQC with EPEN=0) and ep_alloc()
     * (UECONX=EPEN|STALLRQC) must issue STALLRQC, so removing either write
     * fails this test rather than being masked by the other. */
    for (i = 0; i < (int)avr_sim.log_count; i++) {
        if (avr_sim.log[i].kind == AVR_SIM_EV_UECONX &&
            avr_sim.log[i].a == 3u &&
            (avr_sim.log[i].b & (uint8_t)(1u << STALLRQC)) != 0u) {
            if ((avr_sim.log[i].b & (uint8_t)(1u << EPEN)) == 0u) {
                clear_stallrqc++;
            } else {
                alloc_stallrqc++;
            }
        }
    }
    CHECK(clear_stallrqc >= 1);
    CHECK(alloc_stallrqc >= 1);

    /* Halt again, then force a bus reset without CLEAR_FEATURE.
     * handle_bus_reset() calls ep_clear() on EP1..EP3 and does not
     * reallocate them until the host configures again, so a missing
     * STALLRQC in ep_clear() leaves a residual pending stall while the
     * endpoints are disabled. */
    g_usb.ep_halt[2] = 1;
    g_usb.ep_halt[3] = 1;
    g_usb.halt_dirty = 1;
    usb_hw_poll_data(1100, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[2].ueconx_stall_req, 1);
    CHECK_EQ(avr_sim.bank[3].ueconx_stall_req, 1);

    avr_sim.log_count = 0;
    avr_sim.udint_pending = (uint8_t)(1u << EORSTI);
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(g_usb.configured, 0);
    CHECK_EQ(avr_sim.bank[2].ueconx_enabled, 0);
    CHECK_EQ(avr_sim.bank[3].ueconx_enabled, 0);
    CHECK_EQ(avr_sim.bank[2].ueconx_stall_req, 0);
    CHECK_EQ(avr_sim.bank[3].ueconx_stall_req, 0);

    /* Re-enumerating after the reset must leave no residual stall request
     * on the freshly enabled endpoints. */
    setup_pkt(setup, 0x00, USB_REQ_SET_CONFIGURATION, 1, 0, 0);
    usb_cdc_setup(&g_usb, setup);
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[1].ueconx_enabled, 1);
    CHECK_EQ(avr_sim.bank[2].ueconx_enabled, 1);
    CHECK_EQ(avr_sim.bank[3].ueconx_enabled, 1);
    CHECK_EQ(avr_sim.bank[1].ueconx_stall_req, 0);
    CHECK_EQ(avr_sim.bank[2].ueconx_stall_req, 0);
    CHECK_EQ(avr_sim.bank[3].ueconx_stall_req, 0);
}

/* ------------------------------------------------------------------ */
/* A07/A16/A01: USART programming, TX drain wait, TX poll, RX ISR      */
/* ------------------------------------------------------------------ */

static void boot_uart(void)
{
    avr_sim_reset();
    uart_init(LINK_BAUD);
    avr_sim_flush();
    sei(); /* main() enables global interrupts before entering the loop */
}

static void test_uart_apply_and_tx(void)
{
    uint16_t ubrr_before;
    uint8_t u2x_before;
    uint8_t b_before;
    uint8_t c_before;

    boot_uart();
    CHECK_EQ(ring_free(uart_rx_ring()), 127);
    CHECK_EQ(ring_free(uart_tx_ring()), 127);
    CHECK_EQ(g_uart_rx_active, 0);
    CHECK_EQ(g_uart_rx_error_bits, 0);
    CHECK_EQ(g_uart_tx_active, 0);
    CHECK_EQ(avr_sim.ubrr1, 0);
    CHECK_EQ(avr_sim.ucsr1c, (uint8_t)((1u << UCSZ11) | (1u << UCSZ10)));
    CHECK_EQ(avr_sim.ucsr1a_u2x, 0);
    CHECK_EQ(avr_sim.ucsr1b,
             (uint8_t)((1u << RXEN1) | (1u << TXEN1) | (1u << RXCIE1)));
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);

    /* Valid pass-through bauds reprogram; unsupported/2 Mbaud reject. */
    CHECK_EQ(uart_set_baud(115200UL), 1);
    avr_sim_flush();
    CHECK_EQ(avr_sim.ubrr1, 16);
    CHECK_EQ(avr_sim.ucsr1a_u2x, 1);
    CHECK_EQ(avr_sim.ucsr1c, (uint8_t)((1u << UCSZ11) | (1u << UCSZ10)));
    CHECK_EQ(avr_sim.ucsr1b,
             (uint8_t)((1u << RXEN1) | (1u << TXEN1) | (1u << RXCIE1)));
    ubrr_before = avr_sim.ubrr1;
    u2x_before = avr_sim.ucsr1a_u2x;
    b_before = avr_sim.ucsr1b;
    c_before = avr_sim.ucsr1c;
    CHECK_EQ(uart_set_baud(2000000UL), 0);
    avr_sim_flush();
    CHECK_EQ(avr_sim.ubrr1, ubrr_before);
    CHECK_EQ(avr_sim.ucsr1a_u2x, u2x_before);
    CHECK_EQ(avr_sim.ucsr1b, b_before);
    CHECK_EQ(avr_sim.ucsr1c, c_before);
    CHECK_EQ(uart_set_baud(460800UL), 0);
    avr_sim_flush();
    CHECK_EQ(avr_sim.ubrr1, ubrr_before);
    CHECK_EQ(avr_sim.ucsr1a_u2x, u2x_before);

    /* TXC1 wait before reprogramming: the TX ISR hands one byte to UDR1
     * (clearing TXC1), then release TXC1 after 5 status reads and verify the
     * drain wait consumed it before updating the register set. */
    boot_uart();
    uart_tx_flush();
    avr_sim.uart_rx_data = 0xFFu;
    avr_sim.uart_tx_len = 0;
    avr_sim.uart_tx_write_count = 0;
    avr_sim.uart_tx_ignored_writes = 0;
    CHECK_EQ(ring_push(uart_tx_ring(), 0x5Au), 1);
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 1);
    CHECK_EQ(avr_sim.uart_tx_bytes[0], 0x5A);
    CHECK_EQ(avr_sim.ucsr1a_txc1, 0); /* s_tx_in_flight = 1 */
    CHECK_EQ(avr_sim.ucsr1a_udre, 0);
    CHECK_EQ(g_uart_tx_active, 1);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);

    avr_sim.ucsr1a_accesses = 0;
    avr_sim.txc1_release_reads = 5;
    CHECK_EQ(uart_set_baud(115200UL), 1);
    avr_sim_flush();
    CHECK_EQ(avr_sim.txc1_release_reads, 0);
    CHECK(avr_sim.ucsr1a_accesses >= 5u);
    CHECK(avr_sim.ucsr1a_accesses < 20u);
    CHECK_EQ(avr_sim.ubrr1, 16);
    CHECK_EQ(avr_sim.ucsr1a_u2x, 1);
    CHECK_EQ(avr_sim.ucsr1b,
             (uint8_t)((1u << RXEN1) | (1u << TXEN1) | (1u << RXCIE1)));

    /* uart_apply cleared s_tx_in_flight: a second apply with TXC1 staying
     * clear must not spin the drain loop. */
    avr_sim.ucsr1a_accesses = 0;
    avr_sim.ucsr1a_txc1 = 0;
    avr_sim.txc1_release_reads = 0;
    CHECK_EQ(uart_set_baud(115200UL), 1);
    avr_sim_flush();
    CHECK(avr_sim.ucsr1a_accesses < 20u);

    /* Bounded timeout: TXC1 never sets -> wait is finite and still forces
     * the reprogramming instead of hanging the main loop. */
    boot_uart();
    uart_tx_flush();
    avr_sim.uart_rx_data = 0xFFu;
    avr_sim.uart_tx_len = 0;
    CHECK_EQ(ring_push(uart_tx_ring(), 0x6Bu), 1);
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 1);
    CHECK_EQ(avr_sim.ucsr1a_txc1, 0);
    avr_sim.ucsr1a_accesses = 0;
    avr_sim.txc1_release_reads = 0; /* never sets TXC1 */
    CHECK_EQ(uart_set_baud(115200UL), 1);
    avr_sim_flush();
    CHECK(avr_sim.ucsr1a_accesses >= 20000u);
    CHECK(avr_sim.ucsr1a_accesses <= 20100u);
    CHECK_EQ(avr_sim.ubrr1, 16);
    CHECK_EQ(avr_sim.ucsr1a_u2x, 1);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
    avr_sim.ucsr1a_accesses = 0;
    CHECK_EQ(uart_set_baud(115200UL), 1);
    avr_sim_flush();
    CHECK(avr_sim.ucsr1a_accesses < 20u);
}

/* B01: interrupt-driven TX enable/disable, order, TXC clear, activity. */
static void test_uart_tx_isr(void)
{
    int idx_a;
    int idx_tx;

    boot_uart();
    uart_tx_flush();
    avr_sim.uart_rx_data = 0xFFu;
    avr_sim.uart_tx_len = 0;
    avr_sim.uart_tx_write_count = 0;
    avr_sim.uart_tx_ignored_writes = 0;
    avr_sim.uart_tx_irq_count = 0;

    /* Empty ring: kick does not arm UDRIE1 and no TX interrupt is pending. */
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 0);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 0);
    CHECK_EQ(avr_sim.uart_tx_irq_count, 0);
    CHECK_EQ(avr_sim.uart_tx_len, 0);

    /* Program U2X=1 so TXC1 clear-before-write can be checked to preserve
     * U2X1 (manual 18.11.2). */
    CHECK_EQ(uart_set_baud(115200UL), 1);
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1a_u2x, 1);
    CHECK_EQ(avr_sim.ucsr1b,
             (uint8_t)((1u << RXEN1) | (1u << TXEN1) | (1u << RXCIE1)));

    CHECK_EQ(ring_push(uart_tx_ring(), 0x11u), 1);
    CHECK_EQ(ring_push(uart_tx_ring(), 0x22u), 1);
    CHECK_EQ(ring_push(uart_tx_ring(), 0x33u), 1);

    /* Bytes queued but no kick: UDRIE1 is off, so no hardware trigger. */
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 0);

    /* With global interrupts masked, kick arms UDRIE1 but the interrupt is
     * not taken; sei() makes the hardware condition pending. */
    cli();
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 0);
    sei();
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 1);

    /* First byte: TXC1 is written 1 (cleared) before the UDR1 write; U2X1
     * is preserved; one byte per UDRE1 event; ring still non-empty so
     * UDRIE1 stays enabled. */
    avr_sim.log_count = 0;
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 1);
    CHECK_EQ(avr_sim.uart_tx_bytes[0], 0x11);
    CHECK_EQ(avr_sim.ucsr1a_txc1, 0);
    CHECK_EQ(avr_sim.ucsr1a_udre, 0);
    CHECK_EQ(avr_sim.ucsr1a_u2x, 1);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    CHECK_EQ(ring_count(uart_tx_ring()), 2);
    CHECK_EQ(g_uart_tx_active, 1);
    CHECK_EQ(avr_sim.uart_tx_irq_count, 1);
    CHECK_EQ(avr_sim.uart_tx_ignored_writes, 0);
    idx_a = find_event(AVR_SIM_EV_UCSR1A_WR, -1, -1, 0);
    idx_tx = find_event(AVR_SIM_EV_UDR1_TX, 0x11, -1, 0);
    CHECK(idx_a >= 0);
    CHECK(idx_tx >= 0);
    CHECK(idx_a < idx_tx);
    if (idx_a >= 0) {
        CHECK_EQ(avr_sim.log[idx_a].a,
                 (uint8_t)((1u << U2X1) | (1u << TXC1)));
    }

    /* UDRE1 clear: writing UDR1 cleared it, so the ISR is not pending even
     * though UDRIE1 is set and bytes remain in the ring. */
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 0);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 0);
    CHECK_EQ(avr_sim.uart_tx_len, 1);
    CHECK_EQ(avr_sim.uart_tx_ignored_writes, 0);

    /* Main clears sticky activity; the next transmitted byte sets it again. */
    g_uart_tx_active = 0;

    /* Second byte: transmitter buffer empty again. */
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 1);
    avr_sim.log_count = 0;
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 2);
    CHECK_EQ(avr_sim.uart_tx_bytes[1], 0x22);
    CHECK_EQ(avr_sim.ucsr1a_txc1, 0);
    CHECK_EQ(ring_count(uart_tx_ring()), 1);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    CHECK_EQ(g_uart_tx_active, 1);
    idx_a = find_event(AVR_SIM_EV_UCSR1A_WR, -1, -1, 0);
    idx_tx = find_event(AVR_SIM_EV_UDR1_TX, 0x22, -1, 0);
    CHECK(idx_a >= 0 && idx_tx >= 0 && idx_a < idx_tx);

    /* Third/last byte: the same ISR invocation disables UDRIE1 once the
     * ring is empty, so no extra interrupt is pending. */
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 1);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 3);
    CHECK_EQ(avr_sim.uart_tx_bytes[2], 0x33);
    CHECK_EQ(avr_sim.ucsr1a_txc1, 0);
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
    CHECK_EQ(g_uart_tx_active, 1);
    CHECK_EQ(avr_sim.ucsr1a_udre, 0);
    avr_sim.ucsr1a_udre = 1; /* buffer ready again, but UDRIE1 is cleared */
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 0);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 0);
    CHECK_EQ(avr_sim.uart_tx_len, 3);

    /* Push-after-empty wake-up: the ISR disabled UDRIE1 on the empty ring;
     * main's kick re-enables it for the new byte. */
    CHECK_EQ(ring_push(uart_tx_ring(), 0x34u), 1);
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 1);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 4);
    CHECK_EQ(avr_sim.uart_tx_bytes[3], 0x34);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);

    /* Stale enable on an empty ring: the ISR must clear UDRIE1 without
     * writing UDR1 and without re-entering forever. */
    UCSR1B |= (uint8_t)(1u << UDRIE1);
    avr_sim_flush();
    avr_sim.ucsr1a_udre = 1;
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 1);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 4);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 0);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 0);
    CHECK_EQ(avr_sim.uart_tx_irq_count, 5);

    /* uart_tx_flush() atomically stops UDRIE1 and drops queued bytes. */
    CHECK_EQ(ring_push(uart_tx_ring(), 0x41u), 1);
    CHECK_EQ(ring_push(uart_tx_ring(), 0x42u), 1);
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    uart_tx_flush();
    avr_sim_flush();
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 0);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 0);
    CHECK_EQ(avr_sim.uart_tx_len, 4);

    /* A byte queued after the flush is the only one sent. */
    CHECK_EQ(ring_push(uart_tx_ring(), 0x55u), 1);
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 1);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 5);
    CHECK_EQ(avr_sim.uart_tx_bytes[4], 0x55);
    CHECK_EQ(avr_sim.uart_tx_ignored_writes, 0);
}

/* T29: uart_tx_kick() no-op fast path skips the cli/UCSR1B write when the
 * UDRIE1 bit already matches the ring state; the slow path still re-checks
 * under cli and fixes stale enables/disabled states. */
static void test_uart_tx_kick_fast_path(void)
{
    uint16_t writes;

    boot_uart();
    uart_tx_flush();
    avr_sim_flush();

    /* Empty ring + UDRIE1 disabled: no register write. */
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
    writes = avr_sim.ucsr1b_write_count;
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b_write_count, writes);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);

    /* Non-empty ring + UDRIE1 clear: slow path enables it once. */
    CHECK_EQ(ring_push(uart_tx_ring(), 0x11u), 1);
    writes = avr_sim.ucsr1b_write_count;
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b_write_count, (uint16_t)(writes + 1u));
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));

    /* Non-empty ring + UDRIE1 set: repeated kick is write-free, even with
     * global interrupts masked (the fast path needs no critical section). */
    writes = avr_sim.ucsr1b_write_count;
    cli();
    uart_tx_kick();
    sei();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b_write_count, writes);

    /* Stale UDRIE1 set with an empty ring: fast path detects the mismatch
     * and the slow path clears it with one UCSR1B write. */
    uart_tx_flush();
    avr_sim_flush();
    UCSR1B |= (uint8_t)(1u << UDRIE1);
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    writes = avr_sim.ucsr1b_write_count;
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
    CHECK_EQ(avr_sim.ucsr1b_write_count, (uint16_t)(writes + 1u));

    /* Empty/disabled stays a no-op again after the stale bit is cleared. */
    writes = avr_sim.ucsr1b_write_count;
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b_write_count, writes);
    uart_tx_flush();
}

/* T28/B13: portable TX ISR equivalent semantics: stale empty-ring disable
 * touches neither UCSR1A/TXC1 nor UDR1; a non-empty spurious UDRE1-clear
 * interrupt changes nothing; tail advancement wraps across the ring end and
 * the final byte disables UDRIE1. */
static void test_uart_tx_isr_spurious_and_wrap(void)
{
    uint8_t b = 0;
    uint8_t i;
    uint32_t access_before;
    uint16_t log_before;

    boot_uart();
    uart_tx_flush();
    avr_sim.uart_rx_data = 0xFFu;
    avr_sim.uart_tx_len = 0;
    avr_sim.uart_tx_write_count = 0;
    avr_sim.uart_tx_ignored_writes = 0;
    avr_sim.uart_tx_irq_count = 0;

    /* Empty ring with a stale UDRIE1 enable: ISR clears UDRIE1 without
     * reading/writing UCSR1A, clearing TXC1 or writing UDR1. */
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    UCSR1B |= (uint8_t)(1u << UDRIE1);
    avr_sim_flush();
    access_before = avr_sim.ucsr1a_accesses;
    log_before = avr_sim.log_count;
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 1);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
    CHECK_EQ(avr_sim.uart_tx_len, 0);
    CHECK_EQ(avr_sim.ucsr1a_accesses, access_before);
    CHECK_EQ(avr_sim.ucsr1a_txc1, 1);
    CHECK_EQ(find_event(AVR_SIM_EV_UCSR1A_WR, -1, -1, (int)log_before), -1);
    CHECK_EQ(find_event(AVR_SIM_EV_UDR1_TX, -1, -1, (int)log_before), -1);

    /* Non-empty ring but UDRE1 clear (spurious/direct invocation): the ISR
     * leaves the queued byte and UDRIE1 unchanged and writes no register. */
    CHECK_EQ(ring_push(uart_tx_ring(), 0x77u), 1);
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    avr_sim.ucsr1a_udre = 0;
    avr_sim.ucsr1a_txc1 = 1;
    access_before = avr_sim.ucsr1a_accesses;
    log_before = avr_sim.log_count;
    avr_sim_USART1_UDRE_vect();
    avr_sim_flush();
    CHECK_EQ(ring_count(uart_tx_ring()), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 0);
    CHECK_EQ(avr_sim.uart_tx_ignored_writes, 0);
    CHECK_EQ(avr_sim.ucsr1a_txc1, 1);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    CHECK(avr_sim.ucsr1a_accesses > access_before); /* UDRE1 was read */
    CHECK_EQ(find_event(AVR_SIM_EV_UCSR1A_WR, -1, -1, (int)log_before), -1);
    CHECK_EQ(find_event(AVR_SIM_EV_UDR1_TX, -1, -1, (int)log_before), -1);

    /* Tail advance across the 128-byte index boundary: push/pop 120 leaves
     * head=tail=120, then 20 pushes wrap head to 12.  The TX ISR must pop
     * all 20 bytes in order, wrap tail 120..127..0..11, and disable UDRIE1
     * only on the final byte. */
    ring_init(uart_tx_ring(), uart_tx_ring()->buf,
              (uint8_t)(uart_tx_ring()->mask + 1u));
    uart_tx_flush();
    for (i = 0; i < 120u; i++) {
        CHECK_EQ(ring_push(uart_tx_ring(), (uint8_t)(i + 1u)), 1);
        CHECK_EQ(ring_pop(uart_tx_ring(), &b), 1);
        CHECK_EQ(b, (uint8_t)(i + 1u));
    }
    CHECK_EQ(uart_tx_ring()->head, 120);
    CHECK_EQ(uart_tx_ring()->tail, 120);
    for (i = 0; i < 20u; i++) {
        CHECK_EQ(ring_push(uart_tx_ring(), (uint8_t)(0x40u + i)), 1);
    }
    CHECK_EQ(uart_tx_ring()->head, 12);
    CHECK_EQ(uart_tx_ring()->tail, 120);
    CHECK_EQ(ring_count(uart_tx_ring()), 20);
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    avr_sim.uart_tx_len = 0;
    for (i = 0; i < 20u; i++) {
        avr_sim.ucsr1a_udre = 1;
        avr_sim.ucsr1a_txc1 = 1;
        CHECK_EQ(avr_sim_uart_tx_irq_pending(), 1);
        CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
        CHECK_EQ(avr_sim.uart_tx_len, (uint8_t)(i + 1u));
        CHECK_EQ(avr_sim.uart_tx_bytes[i], (uint8_t)(0x40u + i));
        CHECK_EQ(avr_sim.ucsr1a_udre, 0);
        CHECK_EQ(avr_sim.ucsr1a_txc1, 0);
        CHECK_EQ(uart_tx_ring()->tail,
                 (uint8_t)((120u + i + 1u) & 127u));
        if (i < 19u) {
            CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
                     (uint8_t)(1u << UDRIE1));
        } else {
            CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
        }
    }
    CHECK_EQ(uart_tx_ring()->tail, 12);
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(avr_sim.uart_tx_ignored_writes, 0);
}

/* B01/T06: reconfiguration disables the TX ISR, drains the in-flight frame
 * and does not emit queued old-baud bytes. */
static void test_uart_tx_reconfig_flush(void)
{
    uint16_t i;
    int idx_first_b;

    boot_uart();
    uart_tx_flush();
    avr_sim.uart_rx_data = 0xFFu;
    avr_sim.uart_tx_len = 0;
    avr_sim.uart_tx_write_count = 0;
    avr_sim.uart_tx_ignored_writes = 0;
    CHECK_EQ(ring_push(uart_tx_ring(), 0x61u), 1);
    CHECK_EQ(ring_push(uart_tx_ring(), 0x62u), 1);
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 1);
    CHECK_EQ(avr_sim.uart_tx_bytes[0], 0x61);
    CHECK_EQ(ring_count(uart_tx_ring()), 1);
    CHECK_EQ(avr_sim.ucsr1a_txc1, 0);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));

    /* Baud switch with one byte already in flight and one still queued at
     * the old baud.  UDRIE1 must be cleared before the drain wait; the
     * in-flight byte drains via TXC1 before UBRR/U2X are rewritten. */
    avr_sim.ucsr1a_accesses = 0;
    avr_sim.txc1_release_reads = 5;
    avr_sim.log_count = 0;
    CHECK_EQ(uart_set_baud(115200UL), 1);
    avr_sim_flush();
    CHECK_EQ(avr_sim.txc1_release_reads, 0);
    CHECK(avr_sim.ucsr1a_accesses >= 5u);
    CHECK(avr_sim.ucsr1a_accesses < 20u);
    CHECK_EQ(avr_sim.ubrr1, 16);
    CHECK_EQ(avr_sim.ucsr1a_u2x, 1);
    CHECK_EQ(avr_sim.ucsr1b,
             (uint8_t)((1u << RXEN1) | (1u << TXEN1) | (1u << RXCIE1)));
    CHECK_EQ(ring_count(uart_tx_ring()), 1); /* old-baud byte still queued */

    /* uart_apply() disabled UDRIE1 (UCSR1B=0) before reprogramming and
     * never re-enabled it on the new-baud UCSR1B write. */
    idx_first_b = find_event(AVR_SIM_EV_UCSR1B_WR, 0, -1, 0);
    CHECK(idx_first_b >= 0);
    for (i = 0; i < (uint16_t)avr_sim.log_count; i++) {
        if (avr_sim.log[i].kind == AVR_SIM_EV_UCSR1B_WR) {
            CHECK_EQ(avr_sim.log[i].a & (uint8_t)(1u << UDRIE1), 0);
        }
    }

    /* The queued old-baud byte must not be emitted at the new baud: UDRIE1
     * is off, so even with UDRE1 set there is no TX interrupt. */
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 0);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 0);
    CHECK_EQ(avr_sim.uart_tx_len, 1);

    /* Flush drops the old queued byte and keeps the TX ISR off. */
    uart_tx_flush();
    avr_sim_flush();
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);

    /* A new byte at the new baud is kicked and transmitted normally. */
    CHECK_EQ(ring_push(uart_tx_ring(), 0x63u), 1);
    uart_tx_kick();
    avr_sim_flush();
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1),
             (uint8_t)(1u << UDRIE1));
    avr_sim.ucsr1a_udre = 1;
    avr_sim.ucsr1a_txc1 = 1;
    CHECK_EQ(avr_sim_uart_tx_irq_pending(), 1);
    CHECK_EQ(avr_sim_uart_tx_irq_run(), 1);
    CHECK_EQ(avr_sim.uart_tx_len, 2);
    CHECK_EQ(avr_sim.uart_tx_bytes[1], 0x63);
    CHECK_EQ(ring_count(uart_tx_ring()), 0);
    CHECK_EQ(avr_sim.ucsr1b & (uint8_t)(1u << UDRIE1), 0);
    CHECK_EQ(avr_sim.uart_tx_ignored_writes, 0);
}

static void rx_isr_deliver(uint8_t data, uint8_t status)
{
    avr_sim.ucsr1a_rx_status = status;
    avr_sim.uart_rx_data = data;
    avr_sim_USART1_RX_vect();
    avr_sim_flush();
}

static void test_uart_rx_isr(void)
{
    uint8_t b = 0;
    uint8_t i;
    uint32_t ucsr_order;
    uint32_t udr_order;

    boot_uart();
    ring_flush(uart_rx_ring());
    g_uart_rx_active = 0;
    g_uart_rx_error_bits = 0;
    ucsr_order = avr_sim.ucsr1a_access_order;
    udr_order = avr_sim.udr1_access_order;
    rx_isr_deliver(0x5Au,
                   (uint8_t)((1u << FE1) | (1u << UPE1) | (1u << DOR1)));
    /* B02 ordering: UCSR1A is read before UDR1, and the UDR1 read clears the
     * modeled RX error flags. */
    CHECK(avr_sim.ucsr1a_access_order > ucsr_order);
    CHECK_EQ(avr_sim.udr1_access_order, avr_sim.ucsr1a_access_order + 1u);
    CHECK(avr_sim.udr1_access_order > udr_order);
    CHECK_EQ(avr_sim.ucsr1a_rx_status, 0);
    CHECK_EQ(ring_count(uart_rx_ring()), 1);
    CHECK_EQ(g_uart_rx_active, 1);
    CHECK_EQ(g_uart_rx_error_bits,
             (uint8_t)(CDC_SERIAL_STATE_FRAMING |
                       CDC_SERIAL_STATE_PARITY |
                       CDC_SERIAL_STATE_OVERRUN));
    CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
    CHECK_EQ(b, 0x5A);

    /* Clean byte: activity set, no error bits. */
    g_uart_rx_active = 0;
    g_uart_rx_error_bits = 0;
    rx_isr_deliver(0x33u, 0);
    CHECK_EQ(ring_count(uart_rx_ring()), 1);
    CHECK_EQ(g_uart_rx_active, 1);
    CHECK_EQ(g_uart_rx_error_bits, 0);
    CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
    CHECK_EQ(b, 0x33);

    /* Individual error sources map correctly and OR into the sticky latch
     * without clearing errors latched earlier. */
    ring_flush(uart_rx_ring());
    g_uart_rx_active = 0;
    g_uart_rx_error_bits = 0;
    rx_isr_deliver(0x41u, (uint8_t)(1u << FE1));
    CHECK_EQ(g_uart_rx_error_bits, (uint8_t)CDC_SERIAL_STATE_FRAMING);
    g_uart_rx_error_bits = (uint8_t)CDC_SERIAL_STATE_OVERRUN;
    rx_isr_deliver(0x42u, (uint8_t)(1u << UPE1));
    CHECK_EQ(g_uart_rx_error_bits,
             (uint8_t)(CDC_SERIAL_STATE_OVERRUN |
                       CDC_SERIAL_STATE_PARITY));
    g_uart_rx_error_bits = 0;
    rx_isr_deliver(0x43u, (uint8_t)(1u << DOR1));
    CHECK_EQ(g_uart_rx_error_bits, (uint8_t)CDC_SERIAL_STATE_OVERRUN);
    CHECK_EQ(ring_count(uart_rx_ring()), 3);
    CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
    CHECK_EQ(b, 0x41);
    CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
    CHECK_EQ(b, 0x42);
    CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
    CHECK_EQ(b, 0x43);

    /* Ring full: dropped byte still sets sticky activity and latches the
     * OverRun error while the stored 127 bytes remain intact. */
    ring_flush(uart_rx_ring());
    for (i = 0; i < 127u; i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), (uint8_t)(0x80u + i)), 1);
    }
    g_uart_rx_active = 0;
    g_uart_rx_error_bits = 0;
    rx_isr_deliver(0x44u, 0);
    CHECK_EQ(ring_count(uart_rx_ring()), 127);
    CHECK_EQ(ring_push(uart_rx_ring(), 0x99u), 0);
    CHECK_EQ(uart_rx_ring()->overflow, 2);
    CHECK_EQ(g_uart_rx_active, 1);
    CHECK_EQ(g_uart_rx_error_bits, (uint8_t)CDC_SERIAL_STATE_OVERRUN);
    CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
    CHECK_EQ(b, 0x80);
}

/* B02: optimized RX ring push full/overflow saturation, error+full combined,
 * ring_take_overflow compatibility and FIFO order across index wraps. */
static void test_uart_rx_isr_full_and_fifo(void)
{
    uint8_t b = 0;
    uint8_t head_full;
    uint8_t tail_full;
    uint16_t i;
    uint8_t expected[400];
    uint16_t exp_head = 0;
    uint16_t exp_tail = 0;

    boot_uart();
    ring_flush(uart_rx_ring());
    g_uart_rx_active = 0;
    g_uart_rx_error_bits = 0;
    for (i = 0; i < 127u; i++) {
        rx_isr_deliver((uint8_t)(i + 1u), 0);
    }
    CHECK_EQ(ring_count(uart_rx_ring()), 127);
    CHECK_EQ(ring_free(uart_rx_ring()), 0);
    CHECK_EQ(uart_rx_ring()->overflow, 0);
    CHECK_EQ(g_uart_rx_error_bits, 0);

    head_full = uart_rx_ring()->head;
    tail_full = uart_rx_ring()->tail;
    g_uart_rx_active = 0;
    /* Full drop with all UART error flags set: byte dropped, head/tail and
     * stored bytes intact, overflow counted, errors+OverRun latched, activity
     * still set. */
    rx_isr_deliver(0x55u,
                   (uint8_t)((1u << FE1) | (1u << UPE1) | (1u << DOR1)));
    CHECK_EQ(ring_count(uart_rx_ring()), 127);
    CHECK_EQ(uart_rx_ring()->head, head_full);
    CHECK_EQ(uart_rx_ring()->tail, tail_full);
    CHECK_EQ(uart_rx_ring()->overflow, 1);
    CHECK_EQ(g_uart_rx_active, 1);
    CHECK_EQ(g_uart_rx_error_bits,
             (uint8_t)(CDC_SERIAL_STATE_FRAMING |
                       CDC_SERIAL_STATE_PARITY |
                       CDC_SERIAL_STATE_OVERRUN));

    /* Repeated full-ring drops saturate the drop counter at 0xFF without
     * wrapping to zero or touching head/tail/content. */
    for (i = 0; i < 300u; i++) {
        rx_isr_deliver(0x66u, 0);
    }
    CHECK_EQ(uart_rx_ring()->overflow, 0xFF);
    CHECK_EQ(ring_count(uart_rx_ring()), 127);
    CHECK_EQ(uart_rx_ring()->head, head_full);
    CHECK_EQ(uart_rx_ring()->tail, tail_full);
    CHECK_EQ(g_uart_rx_active, 1);
    CHECK_EQ(g_uart_rx_error_bits,
             (uint8_t)(CDC_SERIAL_STATE_FRAMING |
                       CDC_SERIAL_STATE_PARITY |
                       CDC_SERIAL_STATE_OVERRUN));

    /* ring_take_overflow compatibility: take clears the saturated count and
     * the next drop counts from zero again (A01 recovery contract). */
    CHECK_EQ(ring_take_overflow(uart_rx_ring()), 0xFF);
    CHECK_EQ(uart_rx_ring()->overflow, 0);
    CHECK_EQ(ring_take_overflow(uart_rx_ring()), 0);
    g_uart_rx_active = 0;
    g_uart_rx_error_bits = 0;
    rx_isr_deliver(0x77u, (uint8_t)(1u << DOR1));
    CHECK_EQ(uart_rx_ring()->overflow, 1);
    CHECK_EQ(ring_count(uart_rx_ring()), 127);
    CHECK_EQ(g_uart_rx_active, 1);
    CHECK_EQ(g_uart_rx_error_bits, (uint8_t)CDC_SERIAL_STATE_OVERRUN);
    CHECK_EQ(ring_take_overflow(uart_rx_ring()), 1);
    CHECK_EQ(uart_rx_ring()->overflow, 0);

    /* The dropped bytes never entered the FIFO; the original 127 bytes pop
     * in exact order. */
    for (i = 0; i < 127u; i++) {
        CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
        CHECK_EQ(b, (uint8_t)(i + 1u));
    }
    CHECK_EQ(ring_pop(uart_rx_ring(), &b), 0);
    CHECK_EQ(ring_count(uart_rx_ring()), 0);
    CHECK_EQ(ring_free(uart_rx_ring()), 127);

    /* Long FIFO/wrap-order run through the ISR with consumer pops, crossing
     * the 128-byte index boundary repeatedly (values 1..254 avoid the 0xFF
     * UDR1 sentinel used by the register model). */
    boot_uart();
    ring_flush(uart_rx_ring());
    g_uart_rx_active = 0;
    g_uart_rx_error_bits = 0;
    for (i = 0; i < 400u; i++) {
        uint8_t val = (uint8_t)((i % 254u) + 1u);

        if (ring_count(uart_rx_ring()) == 127u) {
            CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
            CHECK_EQ(b, expected[exp_head++]);
        }
        rx_isr_deliver(val, 0);
        expected[exp_tail++] = val;
    }
    CHECK_EQ(exp_tail, 400u);
    CHECK_EQ(exp_head, 273u); /* pre-push pops after the first 127 fill it */
    CHECK_EQ(ring_count(uart_rx_ring()),
             (uint8_t)(exp_tail - exp_head));
    CHECK_EQ(ring_take_overflow(uart_rx_ring()), 0);
    while (exp_head < exp_tail) {
        CHECK_EQ(ring_pop(uart_rx_ring(), &b), 1);
        CHECK_EQ(b, expected[exp_head++]);
    }
    CHECK_EQ(ring_count(uart_rx_ring()), 0);
    CHECK_EQ(g_uart_rx_error_bits, 0);
    CHECK_EQ(g_uart_rx_active, 1);
    CHECK_EQ(uart_rx_ring()->head, (uint8_t)(400u & 127u));
    CHECK_EQ(uart_rx_ring()->tail, (uint8_t)(400u & 127u));
}

/* B04: idle poll paths avoid EP0 state-machine work, EP3/EP1 selection when
 * no data/notification is pending, and redundant halt synchronization. */
static void test_b04_poll_skip_paths(void)
{
    uint8_t rx_payload[64];
    uint8_t i;

    boot_usb();
    configure_and_sync();
    ring_flush(uart_tx_ring());
    ring_flush(uart_rx_ring());
    usb_cdc_in_reset(&g_usb);
    g_usb.notify_pending = 0;
    for (i = 0; i < (uint8_t)sizeof(rx_payload); i++) {
        rx_payload[i] = (uint8_t)(0x20u + i);
    }

    /* Idle data poll: EP1 has a free bank but no pending notification, EP3
     * has a free bank but the RX ring is empty and no ZLP is due, and no
     * halt/toggle sync is needed.  Only EP2 needs a UENUM selection. */
    avr_sim.bank[1].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim.bank[2].ueintx_flags = 0;
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim.log_count = 0;
    avr_sim.uenum_selects = 0;
    usb_hw_poll_data(5000, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.uenum_selects, 1);
    CHECK_EQ(find_event(AVR_SIM_EV_UEINTX, 1, -1, 0), -1);
    CHECK_EQ(find_event(AVR_SIM_EV_UEINTX, 3, -1, 0), -1);
    CHECK_EQ(find_event(AVR_SIM_EV_UECONX, -1, -1, 0), -1);
    CHECK_EQ(avr_sim.bank[1].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
    CHECK_EQ(avr_sim.bank[3].ueintx_flags,
             (uint8_t)((1u << TXINI) | (1u << FIFOCON)));
    CHECK_EQ(avr_sim.bank[1].in_len, 0);
    CHECK_EQ(avr_sim.bank[3].in_len, 0);

    /* A pending notification makes EP1 get selected and sent. */
    g_usb.notify_pending = 1;
    usb_hw_poll_data(5001, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[1].ueintx_flags, 0);
    CHECK_EQ(avr_sim.bank[1].in_len, 10);
    CHECK_EQ(g_usb.notify_pending, 0);

    /* Queued RX data makes EP3 get selected and refilled first. */
    for (i = 0; i < (uint8_t)sizeof(rx_payload); i++) {
        CHECK_EQ(ring_push(uart_rx_ring(), rx_payload[i]), 1);
    }
    g_usb.in.partial_waiting = 1;
    g_usb.in.partial_since_ms = 0;
    avr_sim_bank_clear_in(3);
    avr_sim.bank[3].ueintx_flags =
        (uint8_t)((1u << TXINI) | (1u << FIFOCON));
    avr_sim.log_count = 0;
    usb_hw_poll_data(5002, 0u);
    avr_sim_flush();
    CHECK_EQ(avr_sim.bank[3].in_len, 64);
    CHECK_EQ(avr_sim.bank[3].in_buf[0], rx_payload[0]);
    CHECK_EQ(avr_sim.bank[3].in_buf[63], rx_payload[63]);
    CHECK_EQ(avr_sim.bank[3].ueintx_flags, 0);
    CHECK_EQ(ring_count(uart_rx_ring()), 0);

    /* Idle control poll: EP0 has its IN bank free (TXINI) but is in the
     * idle state, so the fast path performs one UEINTX read and skips the
     * full service_ep0() state machine. */
    avr_sim_bank_new_setup(0);
    avr_sim.bank[0].ueintx_flags = (uint8_t)(1u << TXINI);
    avr_sim.uenum_selects = 0;
    avr_sim.ueintx_accesses = 0;
    usb_hw_poll_control();
    avr_sim_flush();
    CHECK_EQ(avr_sim.uenum_selects, 1);
    CHECK_EQ(avr_sim.ueintx_accesses, 1);
    CHECK_EQ(g_usb.ep0_state, EP0_STATE_IDLE);

    /* A pending control IN transfer is still serviced through the fast path:
     * arm DATA_IN + TXINI and expect the device descriptor packet. */
    {
        uint8_t setup[8];
        setup_pkt(setup, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18);
        avr_sim_bank_set_out(0, setup, 8);
        avr_sim.bank[0].ueintx_flags = (uint8_t)(1u << RXSTPI);
        avr_sim_bank_clear_in(0);
        usb_hw_poll_control();
        avr_sim_flush();
        CHECK_EQ(g_usb.ep0_state, EP0_STATE_DATA_IN);
        CHECK_EQ(avr_sim.bank[0].in_len, 0);
        avr_sim.bank[0].ueintx_flags = (uint8_t)(1u << TXINI);
        avr_sim_bank_clear_in(0);
        usb_hw_poll_control();
        avr_sim_flush();
        CHECK_EQ(avr_sim.bank[0].in_len, 16);
        CHECK_EQ(avr_sim.bank[0].in_buf[0], 0x12);
        CHECK_EQ(avr_sim.bank[0].in_buf[1], 0x01);
        CHECK_EQ(g_usb.ep0_state, EP0_STATE_DATA_IN);
    }
}

int main(void)
{
    test_usb_init_pll_and_cfgok();
    test_usb_flush_helpers();
    test_usb_configure_and_cfgok();
    test_usb_set_address_sequence();
    test_usb_udint_race();
    test_usb_overfi();
    test_usb_halts_and_toggle();
    test_usb_bulk_copy_wrap_and_backpressure();
    test_b06_hal_deferred_zlp_and_idle_flush();
    test_usb_stallrq_reconfigure_and_bus_reset();
    test_uart_apply_and_tx();
    test_uart_tx_isr();
    test_uart_tx_kick_fast_path();
    test_uart_tx_isr_spurious_and_wrap();
    test_uart_tx_reconfig_flush();
    test_uart_rx_isr();
    test_uart_rx_isr_full_and_fifo();
    test_b04_poll_skip_paths();

    printf("ATmega16U2 AVR HAL simulation tests: %d checks, %d failures\n",
           g_checks, g_fails);
    return (g_fails == 0) ? 0 : 1;
}
