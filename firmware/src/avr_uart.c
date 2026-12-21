/*
 * avr_uart.c - USART1 driver for the ATmega16U2 <-> ATmega2560 link.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 */
#include <avr/io.h>
#include <avr/interrupt.h>
#include "avr_uart.h"
#include "fw_config.h"
#include "mode_sel.h"
#include "usb_cdc_proto.h"

static uint8_t s_rx_storage[MSP430PROG_RX_RING_SIZE];
static uint8_t s_tx_storage[MSP430PROG_TX_RING_SIZE];
static ring_t s_rx_ring;
static ring_t s_tx_ring;

volatile uint8_t g_uart_rx_seq;
volatile uint8_t g_uart_rx_error_bits;

ring_t *uart_rx_ring(void)
{
    return &s_rx_ring;
}

ring_t *uart_tx_ring(void)
{
    return &s_tx_ring;
}

static void uart_apply(uint32_t baud)
{
    uint8_t u2x = 0;
    uint16_t ubrr = 0;

    if (!mode_sel_baud_params(baud, &u2x, &ubrr)) {
        /* Should not happen; fall back to the exact probe rate. */
        (void)mode_sel_baud_params(MSP430PROG_PROBE_BAUD, &u2x, &ubrr);
    }

    UCSR1B = 0;                 /* disable RX/TX and the RX interrupt */
    UCSR1A = 0;
    UCSR1C = (1u << UCSZ11) | (1u << UCSZ10); /* asynchronous 8N1 */
    UBRR1 = ubrr;
    /* U2X1 must be written while the receiver/transmitter are disabled. */
    UCSR1A = u2x ? (uint8_t)(1u << U2X1) : 0u;
    (void)UDR1;                 /* drop any stale received byte */
    UCSR1B = (1u << RXEN1) | (1u << TXEN1) | (1u << RXCIE1);
}

void uart_init(uint32_t baud)
{
    ring_init(&s_rx_ring, s_rx_storage, (uint8_t)sizeof(s_rx_storage));
    ring_init(&s_tx_ring, s_tx_storage, (uint8_t)sizeof(s_tx_storage));
    g_uart_rx_seq = 0;
    g_uart_rx_error_bits = 0;
    uart_apply(baud);
}

uint8_t uart_set_baud(uint32_t baud)
{
    uint8_t u2x = 0;
    uint16_t ubrr = 0;

    if (!mode_sel_baud_params(baud, &u2x, &ubrr)) {
        return 0;
    }
    uart_apply(baud);
    return 1;
}

uint8_t uart_tx_poll(void)
{
    uint8_t sent = 0;
    uint8_t b;

    while ((UCSR1A & (1u << UDRE1)) && ring_pop(&s_tx_ring, &b)) {
        UDR1 = b;
        sent = 1;
    }
    return sent;
}

ISR(USART1_RX_vect)
{
    uint8_t status = UCSR1A;
    uint8_t data = UDR1;
    uint8_t errs = 0;

    if (status & (1u << FE1)) {
        errs |= CDC_SERIAL_STATE_FRAMING;
    }
    if (status & (1u << UPE1)) {
        errs |= CDC_SERIAL_STATE_PARITY;
    }
    if (status & (1u << DOR1)) {
        errs |= CDC_SERIAL_STATE_OVERRUN;
    }
    if (errs != 0u) {
        g_uart_rx_error_bits |= errs;
    }
    if (!ring_push(&s_rx_ring, data)) {
        /* Ring overflow: ring_push already counted the drop; the main loop
         * sees the overflow counter, flushes the backlog and reports the
         * CDC SERIAL_STATE OverRun bit.  Latch it here as well in case the
         * main loop is busy when the byte is dropped. */
        g_uart_rx_error_bits |= CDC_SERIAL_STATE_OVERRUN;
    }
    g_uart_rx_seq++;
}
