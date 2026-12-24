/*
 * main.c - MSP430Prog ATmega16U2 USB bridge firmware.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 *
 *   PC USB  <->  ATmega16U2 CDC ACM  <->  USART1 (PD2/PD3, 1k)  <->
 *   ATmega2560 USART0 (PE0/PE1)
 *
 * Probe mode (default): UART1 runs at a fixed 1,000,000 8N1 (U2X=0, UBRR=0),
 * matching MSP430PROG_HOST_BAUD 1000000 in src/config.h.  Host line coding is
 * virtual.  DTR/RTS are ignored and PD7 (the 2560 DTR coupling capacitor
 * driver) stays high.
 *
 * Bootloader pass-through: see mode_sel.h / README.md.  On entry PD7 is
 * driven low, which C7 (100 nF) and the RESET-EN link couple into the
 * ATmega2560 RESET pin, starting the stock 115200 8N1 serial bootloader;
 * UART1 follows the host's requested baud until the session ends.
 */
#include <avr/io.h>
#include <avr/interrupt.h>
#include <avr/power.h>
#include <avr/wdt.h>
#include <util/atomic.h>
#include "app.h"
#include "avr_uart.h"
#include "avr_usb.h"
#include "fw_config.h"
#include "mode_sel.h"
#include "ring.h"
#include "usb_cdc_proto.h"

usb_cdc_t g_usb;

/* Board pins come from board_profile.h.  Default Mega 2560 profile:
 * PD7 = DTR/HWB output (through C7/RESET-EN to the 2560 RESET),
 * PD5 = TX LED (host -> 2560), PD4 = RX LED (2560 -> host); LEDs are
 * active low on the Mega 2560. */
#define PIN_DTR MSP430PROG_PIN_DTR
#define PIN_LED_TX MSP430PROG_PIN_LED_TX
#define PIN_LED_RX MSP430PROG_PIN_LED_RX
#define IO_PORT MSP430PROG_IO_PORT
#define IO_DDR MSP430PROG_IO_DDR

_Static_assert(MSP430PROG_PIN_DTR != 0u && MSP430PROG_PIN_LED_TX != 0u &&
                   MSP430PROG_PIN_LED_RX != 0u,
               "board profile pins must be non-zero bit masks");
_Static_assert((MSP430PROG_PIN_DTR & MSP430PROG_PIN_LED_TX) == 0u &&
                   (MSP430PROG_PIN_DTR & MSP430PROG_PIN_LED_RX) == 0u &&
                   (MSP430PROG_PIN_LED_TX & MSP430PROG_PIN_LED_RX) == 0u,
               "board profile DTR/LED pins must be distinct bits");
_Static_assert((MSP430PROG_PIN_DTR & (MSP430PROG_PIN_DTR - 1u)) == 0u &&
                   (MSP430PROG_PIN_LED_TX & (MSP430PROG_PIN_LED_TX - 1u)) == 0u &&
                   (MSP430PROG_PIN_LED_RX & (MSP430PROG_PIN_LED_RX - 1u)) == 0u,
               "board profile DTR/LED pins must each be a single bit");

static volatile uint16_t s_ms;
static uint16_t s_last_ms;
static uint16_t s_rx_led_until;
static uint16_t s_tx_led_until;
static uint8_t s_last_mode;
static uint8_t s_flush_seq_seen;
/* Last PD7 level driven by update_dtr_pin(); set to 1 after gpio_init(). */
static uint8_t s_dtr_pin_high;

ISR(TIMER0_COMPA_vect)
{
    s_ms++;
}

static uint16_t millis16(void)
{
    uint16_t v;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        v = s_ms;
    }
    return v;
}

/*
 * T30: the coherent (millisecond, Timer0 tick) sample and the sticky
 * ISR/consumer latch consumption are combined in one short atomic section
 * below.  Reading s_ms and TCNT0 separately can straddle a Timer0 compare
 * match: hardware resets TCNT0 to 0 and sets OCF0A immediately, while s_ms is
 * only incremented when TIMER0_COMPA_vect runs.  Masking interrupts around
 * the read does not prevent that split (the pending ISR is delayed until the
 * atomic block exits), so detect OCF0A before and after the read and retry
 * once the public ISR has advanced s_ms (interrupts are restored between
 * retries so the pending ISR can run).  The accepted pair is either wholly
 * before the compare match (old ms, old tick) or wholly after it (new ms,
 * small tick); it never stores stale_ms with a post-wrap tick.  The same
 * critical section snapshots/clears the RX activity, error and overflow
 * latches only when the sample is coherent, avoiding a second cli/SREG
 * save/restore and out-of-line ring accessor calls per loop.
 */

static void gpio_init(void)
{
    /* DTR idle high (not asserted) so the first assertion produces the
     * falling edge that resets the 2560; both LEDs off (active low).
     * Set the output latch before enabling the drivers to avoid a low
     * glitch on PD7. */
    IO_PORT |= PIN_DTR | PIN_LED_TX | PIN_LED_RX;
    IO_DDR |= PIN_DTR | PIN_LED_TX | PIN_LED_RX;
}

static void timer_init(void)
{
    /* CTC mode, clk/64: 16 MHz / 64 = 250 kHz, 250 counts = 1 ms.
     * MSP430PROG_TIME_TICKS_PER_MS comes from fw_config.h and ties OCR0A,
     * the prescaler and the sub-ms phase passed to the bulk-IN packetizer
     * together.  Keep the clock stopped while setting TOP/count, clear any
     * stale flags (TIFR0 is write-1-to-clear, manual 15.9.7 p.107) before
     * enabling the match interrupt, and start the clock last so the first
     * tick is a full 1 ms away instead of an immediate spurious OCF0A. */
    _Static_assert(MSP430PROG_TIMER0_PRESCALE == 64UL,
                   "Timer0 prescaler must match CS01|CS00 clk/64");
    TCCR0A = (1u << WGM01);
    TCCR0B = 0;
    OCR0A = (uint8_t)(MSP430PROG_TIME_TICKS_PER_MS - 1UL);
    TCNT0 = 0;
    TIFR0 = (uint8_t)((1u << OCF0A) | (1u << OCF0B) | (1u << TOV0));
    TIMSK0 = (1u << OCIE0A);
    TCCR0B = (1u << CS01) | (1u << CS00);
}

static void update_dtr_pin(void)
{
    /* T29: only touch PORTD when the PD7 level actually changes.  The
     * cached state starts high to match gpio_init()'s idle-high latch and
     * every mode path goes through mode_sel (probe/SET_CONFIG/bus reset set
     * dtr_out_high=1, pass-through entry asserts it low), so no edge is
     * lost or glitched. */
    if (g_usb.mode.dtr_out_high) {
        if (!s_dtr_pin_high) {
            s_dtr_pin_high = 1;
            IO_PORT |= PIN_DTR;
        }
    } else if (s_dtr_pin_high) {
        s_dtr_pin_high = 0;
        IO_PORT &= (uint8_t)~PIN_DTR;
    }
}

/*
 * Full mode/baud flush: drop both rings, reset the CDC packetizer and discard
 * pending EP2 OUT / EP3 IN endpoint banks so no pre-change byte can cross the
 * change.  reset_endpoints is false when the HAL has already freed or
 * reallocated all data endpoints for a bus reset/SET_CONFIGURATION.
 */
static void flush_data_path(uint8_t reset_endpoints)
{
    ring_flush(uart_rx_ring());
    /* Stop the TX UDRIE ISR before discarding queued PC->2560 bytes. */
    uart_tx_flush();
    usb_cdc_data_reset(&g_usb);
    if (!reset_endpoints) {
        usb_hw_flush_data_endpoints();
    }
    s_flush_seq_seen = g_usb.data_flush_seq;
}

/* RX overflow recovery: discard only the corrupt 2560->PC backlog, reset the
 * IN packetizer and discard a pending EP3 IN bank.  Already-ACKed PC->2560
 * bytes in the TX ring and the EP2 OUT backpressure state are preserved. */
static void flush_rx_path(uint8_t endpoints_fresh)
{
    ring_flush(uart_rx_ring());
    usb_cdc_data_reset(&g_usb);
    if (!endpoints_fresh) {
        usb_hw_flush_in_endpoint();
    }
    s_flush_seq_seen = g_usb.data_flush_seq;
}

int main(void)
{
    uint16_t now;

    wdt_disable();

    /* The Mega 2560 fuses select the 16 MHz resonator with CKDIV8 off; make
     * sure the prescaler is 1 even if a board was programmed differently. */
    clock_prescale_set(clock_div_1);

    gpio_init();
    s_dtr_pin_high = 1; /* matches gpio_init()'s idle-high PD7 latch */
    timer_init();

    usb_cdc_init(&g_usb);
    uart_init(g_usb.mode.uart_baud);
    g_usb.mode.uart_dirty = 0;

    s_last_ms = millis16();
    s_last_mode = g_usb.mode.mode;
    s_flush_seq_seen = g_usb.data_flush_seq;

    usb_hw_init();
    sei();

    for (;;) {
        uint16_t elapsed;
        uint8_t now_tick = 0u;
        uint8_t rx_active = 0u;
        uint8_t tx_active;
        uint8_t errs = 0u;
        uint8_t ov = 0u;
        uint8_t tx_ov = 0u;
        uint8_t endpoints_fresh;
        uint8_t full_flushed;
        uint8_t sample_ok;

        /* Coherent millisecond tick + sub-millisecond Timer0 phase and
         * sticky ISR/consumer latch consumption in one atomic section:
         * retries if a compare-match splits the s_ms/TCNT0 read, so a stored
         * timestamp can never pair the old ms with the post-wrap tick and
         * appear ~1 ms old (which would trigger an early partial flush or
         * ZLP grace expiry).  Latches are only consumed for an accepted
         * sample; a byte/drop arriving after the read-and-clear sets the
         * latch again for the next iteration, and any number of bytes between
         * polls (including exact 256/512-byte multiples) is still observed. */
        for (;;) {
            sample_ok = 0u;
            now = 0u;
            ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
                uint8_t ocf_before =
                    (TIFR0 & (1u << OCF0A)) ? 1u : 0u;
                uint8_t tick = (uint8_t)TCNT0;
                uint16_t ms = s_ms;
                uint8_t ocf_after =
                    (TIFR0 & (1u << OCF0A)) ? 1u : 0u;

                /* s_ms cannot change while interrupts are masked; pass it
                 * twice so the portable coherence predicate rejects any
                 * OCF0A straddle (and host tests exercise ms changes). */
                sample_ok = usb_cdc_time_sample_ok(ms, ms, ocf_before,
                                                   ocf_after);
                if (sample_ok != 0u) {
                    now = ms;
                    now_tick = tick;
                    rx_active = g_uart_rx_active;
                    g_uart_rx_active = 0;
                    errs = (uint8_t)g_uart_rx_error_bits;
                    /* Clear only observed error bits; the common zero case
                     * avoids the read-modify-write store in the critical
                     * section. */
                    if (errs != 0u) {
                        g_uart_rx_error_bits &= (uint8_t)~errs;
                    }
                    ov = ring_take_overflow(uart_rx_ring());
                    tx_ov = ring_take_overflow(uart_tx_ring());
                }
            }
            if (sample_ok != 0u) {
                break;
            }
        }
        elapsed = (uint16_t)(now - s_last_ms);
        s_last_ms = now;

        /* Any byte received from the 2560 keeps pass-through alive and
         * pulses the RX LED.  Process activity before mode_sel_tick() so a
         * byte arriving in the same iteration that reaches the idle timeout
         * still extends the pass-through window instead of losing to it. */
        if (rx_active != 0u) {
            mode_sel_activity(&g_usb.mode);
            IO_PORT &= (uint8_t)~PIN_LED_RX;
            s_rx_led_until = (uint16_t)(now + 20u);
            if (s_rx_led_until == 0u) {
                s_rx_led_until = 1u;
            }
        }

        /* Bootloader pass-through idle timeout.  Probe mode never ages, so
         * skip the call entirely in the common probe path. */
        if (g_usb.mode.mode == MODE_BOOTLOADER && elapsed != 0u) {
            mode_sel_tick(&g_usb.mode, elapsed);
        }

        /* UART framing/parity/overrun latches from the RX ISR. */
        if (errs != 0u) {
            usb_cdc_report_error(&g_usb, errs);
        }

        /* RX ring overflow: never silent.  The overflow counts were taken
         * atomically above so drops after saturation (or arriving around the
         * clear) are never lost and report CDC SERIAL_STATE OverRun.  The
         * ring/bank flush itself happens after the control phase but before
         * any bulk servicing in this poll cycle. */
        if (ov != 0u) {
            usb_cdc_report_error(&g_usb, CDC_SERIAL_STATE_OVERRUN);
        }
        /* TX ring overflow is structurally impossible while the TX ring's
         * only producer is the main-context EP2 copy and usb_cdc_out_plan()
         * accepts a packet only when ring_free(tx) >= packet length.  Poll
         * the counter anyway as defense-in-depth: take/clear it atomically
         * and report OverRun.  Do NOT flush the TX ring on this report;
         * accepted PC->2560 bytes and EP2 backpressure stay intact (A10). */
        if (tx_ov != 0u) {
            usb_cdc_report_error(&g_usb, CDC_SERIAL_STATE_OVERRUN);
        }

        /* Control phase: bus reset, EP0 requests and endpoint configuration
         * changes only.  No bulk data moves until the apply/flush below has
         * taken effect, so a mode/baud change cannot be raced by stale data
         * in the same poll cycle. */
        usb_hw_poll_control();

        /* USB HAL fault diagnostics are reported into SERIAL_STATE OverRun
         * by the HAL at the fault site (CFGOK failures, EP0/EP2 OVERFI), so
         * the main loop does not poll usb_hw_diag() every iteration (T29).
         * PLL failure leaves the device detached and is test/diag-only. */

        endpoints_fresh = 0;
        full_flushed = 0;

        /* USB bus reset / SET_CONFIGURATION: full both-ring flush.  The HAL
         * has already freed or reallocated the non-control endpoints, so
         * their banks are clean for the new configuration. */
        if (g_usb.data_flush_seq != s_flush_seq_seen) {
            ring_flush(uart_rx_ring());
            uart_tx_flush();
            s_flush_seq_seen = g_usb.data_flush_seq;
            endpoints_fresh = 1;
            full_flushed = 1;
        }

        /* Apply probe <-> bootloader / baud changes before bulk servicing or
         * the TX ISR can emit an old-baud byte.  uart_set_baud() leaves
         * UDRIE1 disabled and flush_data_path() drops the old TX ring. */
        if (g_usb.mode.uart_dirty) {
            g_usb.mode.uart_dirty = 0;
            (void)uart_set_baud(g_usb.mode.uart_baud);
            flush_data_path(endpoints_fresh);
            full_flushed = 1;
        } else if (g_usb.mode.mode != s_last_mode) {
            flush_data_path(endpoints_fresh);
            full_flushed = 1;
        }
        s_last_mode = g_usb.mode.mode;

        /* RX overflow recovery (unless a full flush above already covered
         * it): preserve the TX ring and EP2 OUT backpressure state. */
        if (ov != 0u && !full_flushed) {
            flush_rx_path(endpoints_fresh);
        }

        update_dtr_pin();

        /* Data phase: bulk endpoints and notifications run only against the
         * applied mode/baud and post-flush rings/packetizer state.  Only
         * the control/tick paths change dtr_out_high, so the single GPIO
         * update before this call already covers the data phase (no
         * duplicate update afterwards). */
        usb_hw_poll_data(now, now_tick);

        /* Arm/enable the TX UDRIE interrupt after the data phase queued any
         * new PC->2560 bytes (also re-arms a still-pending ring). */
        uart_tx_kick();

        /* Consume the TX ISR's sticky activity flag atomically; a byte
         * handed to UDR1 after this read-and-clear sets the flag again for
         * the next iteration, so bursts cannot be hidden by counter wrap. */
        ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
            tx_active = g_uart_tx_active;
            g_uart_tx_active = 0;
        }
        if (tx_active != 0u) {
            IO_PORT &= (uint8_t)~PIN_LED_TX;
            s_tx_led_until = (uint16_t)(now + 20u);
            if (s_tx_led_until == 0u) {
                s_tx_led_until = 1u;
            }
        }

        /* LED deadline checks only need to run when the ms tick advanced:
         * within one millisecond now and the deadlines are unchanged, so the
         * comparison result would be identical to the previous iteration.
         * This keeps the expiry point in the same first loop after the
         * deadline while skipping the two 16-bit compares in every same-ms
         * poll of a full-duplex stream. */
        if (elapsed != 0u) {
            if (s_rx_led_until != 0u &&
                (int16_t)(now - s_rx_led_until) >= 0) {
                IO_PORT |= PIN_LED_RX;
                s_rx_led_until = 0;
            }
            if (s_tx_led_until != 0u &&
                (int16_t)(now - s_tx_led_until) >= 0) {
                IO_PORT |= PIN_LED_TX;
                s_tx_led_until = 0;
            }
        }
    }
}
