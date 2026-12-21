/*
 * avr_uart.h - USART1 driver for the ATmega16U2 <-> ATmega2560 link.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 *
 * ATmega16U2 USART1 pins on the Mega 2560:
 *   PD2 / RXD1 <- 1k -> PE1 / TXD0 (ATmega2560 transmit)
 *   PD3 / TXD1 -> 1k -> PE0 / RXD0 (ATmega2560 receive)
 *
 * RX is interrupt driven into a single-producer ring; TX is drained from the
 * TX ring by the main loop whenever UDR1 is empty, so no TX interrupt is
 * needed.  Framing is always 8N1.
 */
#ifndef MSP430PROG_AVR_UART_H
#define MSP430PROG_AVR_UART_H

#include <stdint.h>
#include "ring.h"

void uart_init(uint32_t baud);
/* Reconfigure USART1 (also clears stale RX state); returns 1 on success. */
uint8_t uart_set_baud(uint32_t baud);

/* Move bytes from the TX ring to UDR1 while UDRE1 is set; returns 1 if any
 * byte was handed to the transmitter. */
uint8_t uart_tx_poll(void);

ring_t *uart_rx_ring(void); /* 2560 -> 16U2 -> PC (filled by USART1 RX ISR) */
ring_t *uart_tx_ring(void); /* PC -> 16U2 -> 2560 (drained by uart_tx_poll) */

/* Incremented by the RX ISR for every received byte (activity detection). */
extern volatile uint8_t g_uart_rx_seq;
/* Sticky CDC SERIAL_STATE error bits latched by the RX ISR; cleared by main. */
extern volatile uint8_t g_uart_rx_error_bits;

#endif /* MSP430PROG_AVR_UART_H */
