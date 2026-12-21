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

/* PD7 = DTR/HWB output (through C7/RESET-EN to the 2560 RESET),
 * PD5 = TX LED (host -> 2560), PD4 = RX LED (2560 -> host); LEDs are
 * active low on the Mega 2560. */
#define PIN_DTR _BV(PD7)
#define PIN_LED_TX _BV(PD5)
#define PIN_LED_RX _BV(PD4)

static volatile uint16_t s_ms;
static uint16_t s_last_ms;
static uint16_t s_rx_led_until;
static uint16_t s_tx_led_until;
static uint8_t s_rx_seq_seen;
static uint8_t s_rx_overflow_seen;
static uint8_t s_last_mode;
static uint8_t s_flush_seq_seen;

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

static void gpio_init(void)
{
    /* DTR idle high (not asserted) so the first assertion produces the
     * falling edge that resets the 2560; both LEDs off (active low).
     * Set the output latch before enabling the drivers to avoid a low
     * glitch on PD7. */
    PORTD |= PIN_DTR | PIN_LED_TX | PIN_LED_RX;
    DDRD |= PIN_DTR | PIN_LED_TX | PIN_LED_RX;
}

static void timer_init(void)
{
    /* CTC mode, clk/64: 16 MHz / 64 = 250 kHz, 250 counts = 1 ms. */
    TCCR0A = (1u << WGM01);
    TCCR0B = (1u << CS01) | (1u << CS00);
    OCR0A = 249u;
    TCNT0 = 0;
    TIMSK0 = (1u << OCIE0A);
}

static void update_dtr_pin(void)
{
    if (g_usb.mode.dtr_out_high) {
        PORTD |= PIN_DTR;
    } else {
        PORTD &= (uint8_t)~PIN_DTR;
    }
}

static void flush_data_path(void)
{
    ring_flush(uart_rx_ring());
    ring_flush(uart_tx_ring());
    usb_cdc_data_reset(&g_usb);
    s_rx_overflow_seen = uart_rx_ring()->overflow;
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
    timer_init();

    usb_cdc_init(&g_usb);
    uart_init(g_usb.mode.uart_baud);
    g_usb.mode.uart_dirty = 0;

    s_last_ms = millis16();
    s_rx_seq_seen = 0;
    s_rx_overflow_seen = uart_rx_ring()->overflow;
    s_last_mode = g_usb.mode.mode;
    s_flush_seq_seen = g_usb.data_flush_seq;

    usb_hw_init();
    sei();

    for (;;) {
        uint16_t elapsed;
        uint8_t seq;
        uint8_t errs;
        uint8_t ov;

        now = millis16();
        elapsed = (uint16_t)(now - s_last_ms);
        s_last_ms = now;

        /* Bootloader pass-through idle timeout. */
        mode_sel_tick(&g_usb.mode, elapsed);

        /* Any byte received from the 2560 keeps pass-through alive and
         * pulses the RX LED. */
        seq = g_uart_rx_seq;
        if (seq != s_rx_seq_seen) {
            s_rx_seq_seen = seq;
            mode_sel_activity(&g_usb.mode);
            PORTD &= (uint8_t)~PIN_LED_RX;
            s_rx_led_until = (uint16_t)(now + 20u);
            if (s_rx_led_until == 0u) {
                s_rx_led_until = 1u;
            }
        }

        /* UART framing/parity/overrun latches from the RX ISR. */
        ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
            errs = (uint8_t)g_uart_rx_error_bits;
            g_uart_rx_error_bits &= (uint8_t)~errs;
        }
        if (errs != 0u) {
            usb_cdc_report_error(&g_usb, errs);
        }

        /* RX ring overflow: never silent.  Drop the corrupt backlog, reset
         * the bulk packetizer and report CDC SERIAL_STATE OverRun. */
        ov = uart_rx_ring()->overflow;
        if (ov != s_rx_overflow_seen) {
            s_rx_overflow_seen = ov;
            flush_data_path();
            usb_cdc_report_error(&g_usb, CDC_SERIAL_STATE_OVERRUN);
        }

        /* Apply probe <-> bootloader / baud changes and flush both rings. */
        if (g_usb.mode.uart_dirty) {
            g_usb.mode.uart_dirty = 0;
            (void)uart_set_baud(g_usb.mode.uart_baud);
            flush_data_path();
        } else if (g_usb.mode.mode != s_last_mode) {
            flush_data_path();
        }
        s_last_mode = g_usb.mode.mode;
        update_dtr_pin();

        usb_hw_poll(now);
        update_dtr_pin();

        /* USB bus reset / SET_CONFIGURATION: flush both directions. */
        if (g_usb.data_flush_seq != s_flush_seq_seen) {
            ring_flush(uart_rx_ring());
            ring_flush(uart_tx_ring());
            s_rx_overflow_seen = uart_rx_ring()->overflow;
            s_flush_seq_seen = g_usb.data_flush_seq;
        }

        if (uart_tx_poll()) {
            PORTD &= (uint8_t)~PIN_LED_TX;
            s_tx_led_until = (uint16_t)(now + 20u);
            if (s_tx_led_until == 0u) {
                s_tx_led_until = 1u;
            }
        }

        if (s_rx_led_until != 0u && (int16_t)(now - s_rx_led_until) >= 0) {
            PORTD |= PIN_LED_RX;
            s_rx_led_until = 0;
        }
        if (s_tx_led_until != 0u && (int16_t)(now - s_tx_led_until) >= 0) {
            PORTD |= PIN_LED_TX;
            s_tx_led_until = 0;
        }
    }
}
