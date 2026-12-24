/*
 * avr_uart.h - USART1 driver for the ATmega16U2 <-> ATmega2560 link.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * ATmega16U2 USART1 pins on the Mega 2560:
 *   PD2 / RXD1 <- 1k -> PE1 / TXD0 (ATmega2560 transmit)
 *   PD3 / TXD1 -> 1k -> PE0 / RXD0 (ATmega2560 receive)
 *
 * RX is interrupt driven (USART1_RX_vect) into the RX ring.  TX is also
 * interrupt driven (USART1_UDRE_vect): main is the TX ring's single producer
 * and calls uart_tx_kick() after queueing bytes; the ISR is the single
 * consumer, writes one byte per UDRE1 event to UDR1 and disables UDRIE1 when
 * the ring is empty.  Framing is always 8N1.
 */
#ifndef BRIDGE_AVR_UART_H
#define BRIDGE_AVR_UART_H

#include <stdint.h>
#include <avr/io.h>
#include "ring.h"

/*
 * T30: the two SPSC rings are exposed directly (same objects as before) so
 * inline accessors in the main/USB hot paths avoid an out-of-line call per
 * ring access.  The RX/TX ISR assembly keeps addressing the same layout and
 * storage symbols.
 */
extern ring_t g_uart_rx_ring; /* 2560 -> 16U2 -> PC (filled by RX ISR) */
extern ring_t g_uart_tx_ring; /* PC -> 16U2 -> 2560 (main producer, TX ISR) */
/* 1 once uart_apply() has enabled the transmitter; guards the TX kick. */
extern uint8_t g_uart_tx_ready;

static inline ring_t *uart_rx_ring(void)
{
    return &g_uart_rx_ring;
}

static inline ring_t *uart_tx_ring(void)
{
    return &g_uart_tx_ring;
}

void uart_init(uint32_t baud);
/* Reconfigure USART1 after disabling the TX interrupt and draining any
 * in-flight TX frame (bounded wait), also clears stale RX state; leaves
 * UDRIE1 disabled until the caller flushes/kicks; returns 1 on success. */
uint8_t uart_set_baud(uint32_t baud);

/*
 * Enable the USART1 UDRIE interrupt when the TX ring has bytes and the
 * transmitter is ready (or clear it when the ring is empty).  Safe to call
 * every main-loop iteration after queueing bytes.
 *
 * T30: the common no-op fast path is inline in this header (same checks and
 * race reasoning as the previous out-of-line function): during full-duplex
 * streaming UDRIE1 is already set with bytes queued, and when idle UDRIE1 is
 * clear with an empty ring, so no SREG/cli critical section or UCSR1B write
 * is needed.  Any mismatch calls the out-of-line slow path, which re-reads
 * UCSR1B and re-evaluates both states under cli.
 */
void uart_tx_kick_slow(void);

static inline void uart_tx_kick(void)
{
    uint8_t ctrl = UCSR1B;
    uint8_t bit = (uint8_t)(1u << UDRIE1);

    if (g_uart_tx_ready && g_uart_tx_ring.head != g_uart_tx_ring.tail) {
        if ((ctrl & bit) != 0u) {
            return;
        }
    } else if ((ctrl & bit) == 0u) {
        return;
    }
    uart_tx_kick_slow();
}

/* Atomically stop the TX UDRIE interrupt and discard queued TX ring bytes. */
void uart_tx_flush(void);

/* Sticky TX activity flag: the TX ISR sets it to 1 for every byte handed to
 * UDR1.  Main reads and clears it atomically to pulse the TX LED for 20 ms
 * per observed activity; it cannot wrap or hide a burst between polls. */
extern volatile uint8_t g_uart_tx_active;
/* Sticky RX activity flag: the RX ISR sets it to 1 for every received byte
 * (even when the byte is dropped on ring overflow).  Main reads and clears
 * it atomically before mode_sel_tick(), so activity cannot be lost to
 * counter wrap or to the same-iteration idle timeout. */
extern volatile uint8_t g_uart_rx_active;
/* Sticky CDC SERIAL_STATE error bits latched by the RX ISR; cleared by main. */
extern volatile uint8_t g_uart_rx_error_bits;

#endif /* BRIDGE_AVR_UART_H */
