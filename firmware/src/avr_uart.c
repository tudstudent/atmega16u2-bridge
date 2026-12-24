/*
 * avr_uart.c - USART1 driver for the ATmega16U2 <-> ATmega2560 link.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 *
 * RX is interrupt driven (USART1_RX_vect) into the RX ring (ISR producer,
 * main consumer); the RX ISR inlines a specialized producer-side push for
 * g_uart_rx_ring/s_rx_storage to avoid the out-of-line ring_push() call overhead.
 * TX is interrupt driven (USART1_UDRE_vect, also a naked hand-scheduled AVR
 * ISR): main pushes PC->2560 bytes into the TX ring and calls uart_tx_kick();
 * the TX ISR pops one byte per UDRE1 event into UDR1 and disables UDRIE1
 * when the ring is empty.  Both rings are single-producer/single-consumer
 * with volatile head/tail indices.
 */
#include <stddef.h>
#include <avr/io.h>
#include <avr/interrupt.h>
#include "avr_uart.h"
#include "fw_config.h"
#include "mode_sel.h"
#include "usb_cdc_proto.h"

static uint8_t s_rx_storage[MSP430PROG_RX_RING_SIZE];
static uint8_t s_tx_storage[MSP430PROG_TX_RING_SIZE];
ring_t g_uart_rx_ring;
ring_t g_uart_tx_ring;

/* Ring storage must match the configured sizes and fit ring_init()'s
 * uint8_t size argument (indices/mask are uint8_t). */
_Static_assert(sizeof(s_rx_storage) == MSP430PROG_RX_RING_SIZE,
               "RX ring storage size mismatch");
_Static_assert(sizeof(s_tx_storage) == MSP430PROG_TX_RING_SIZE,
               "TX ring storage size mismatch");
_Static_assert(MSP430PROG_RX_RING_SIZE <= 255u &&
                   MSP430PROG_TX_RING_SIZE <= 255u,
               "ring size must fit ring_init() uint8_t size argument");
#if defined(__AVR__)
/* The AVR RX/TX ISR inline asm addresses ring fields as s_*_ring+2..+5
 * (2-byte AVR data pointer); pin those offsets to the ring_t layout so a
 * struct change cannot silently make the assembly read/write the wrong
 * bytes. */
_Static_assert(offsetof(ring_t, buf) == 0u &&
                   offsetof(ring_t, head) == 2u &&
                   offsetof(ring_t, tail) == 3u &&
                   offsetof(ring_t, overflow) == 4u &&
                   offsetof(ring_t, mask) == 5u,
               "UART ISR assembly depends on ring_t layout offsets");
/* The ISR asm also uses these fixed ATmega16U2 SFR data addresses. */
_Static_assert((uint16_t)_SFR_MEM_ADDR(UCSR1A) == 0x00C8u &&
                   (uint16_t)_SFR_MEM_ADDR(UCSR1B) == 0x00C9u &&
                   (uint16_t)_SFR_MEM_ADDR(UDR1) == 0x00CEu,
               "UART ISR assembly depends on ATmega16U2 UCSR1A/B/UDR1 addresses");
#endif
/* Set by the TX ISR whenever it hands a byte to UDR1; cleared by uart_apply()
 * once the transmitter has drained (or the bounded wait timed out) and
 * forced a reconfiguration. */
static volatile uint8_t s_tx_in_flight;
/* 1 once uart_apply() has enabled the transmitter; guards the inline
 * uart_tx_kick() fast path and slow path from setting UDRIE1 while the USART
 * is disabled/reprogramming. */
uint8_t g_uart_tx_ready;

/*
 * Bounded TX drain for uart_apply().  At the slowest pass-through rate
 * (9600 baud) two pending 8N1 frames (shift register + UDR1) take ~2.1 ms;
 * this guard exceeds that by roughly 4x (~8.7 ms at 16 MHz with the -Os
 * loop), yet is finite so a failed transmitter cannot hang the main loop.
 * On timeout the caller forces reconfiguration.
 */
#define UART_TX_DRAIN_TIMEOUT 20000u

volatile uint8_t g_uart_rx_active;
volatile uint8_t g_uart_rx_error_bits;
volatile uint8_t g_uart_tx_active;

/* Short critical sections that must be atomic against the USART ISRs.
 * On AVR cli() masks global interrupts and writing SREG restores the saved
 * state; the host stub maps SREG/cli() to the simulated status byte. */
static uint8_t uart_irq_save(void)
{
    uint8_t sreg = SREG;

    cli();
    return sreg;
}

static void uart_irq_restore(uint8_t sreg)
{
    SREG = sreg;
}

static void uart_apply(uint32_t baud)
{
    uint8_t u2x = 0;
    uint16_t ubrr = 0;
    uint8_t sreg;
    uint8_t in_flight;

    if (!mode_sel_baud_params(baud, &u2x, &ubrr)) {
        /* Should not happen; fall back to the exact probe rate. */
        (void)mode_sel_baud_params(MSP430PROG_PROBE_BAUD, &u2x, &ubrr);
    }

    /*
     * Disable RX/TX and all USART interrupts atomically.  This stops the
     * UDRE1 TX ISR before UDR1/UBRR are touched and guarantees no ISR can
     * hand a byte to UDR1 between the disable and the TXC1 drain wait below.
     * Capture and clear s_tx_in_flight in the same critical section.
     */
    sreg = uart_irq_save();
    g_uart_tx_ready = 0;
    UCSR1B = 0;                 /* disable RX/TX, RXCIE and UDRIE */
    in_flight = s_tx_in_flight;
    s_tx_in_flight = 0;
    uart_irq_restore(sreg);

    /*
     * Manual 18.5/18.6.5: clearing TXEN does not take effect until ongoing
     * and pending transmissions have completed.  Waiting for TXC1 keeps
     * UBRR/UCSR1C/U2X from being changed in the middle of a frame.  TXC1 is
     * cleared before every UDR1 write in the TX ISR, so it only reads 1 here
     * after the transmitter has really drained.
     */
    if (in_flight) {
        uint16_t guard = UART_TX_DRAIN_TIMEOUT;
        while (!(UCSR1A & (1u << TXC1)) && guard != 0u) {
            guard--;
        }
        /* On timeout continue with the forced reprogramming below; never
         * wait indefinitely for a stalled transmitter. */
    }

    UCSR1A = 0;
    UCSR1C = (1u << UCSZ11) | (1u << UCSZ10); /* asynchronous 8N1 */
    UBRR1 = ubrr;
    /* U2X1 must be written while the receiver/transmitter are disabled. */
    UCSR1A = u2x ? (uint8_t)(1u << U2X1) : 0u;
    (void)UDR1;                 /* drop any stale received byte */
    /* Leave UDRIE1 disabled: the caller flushes/queues data and then calls
     * uart_tx_kick(), so no old-baud byte can be emitted after a change. */
    UCSR1B = (1u << RXEN1) | (1u << TXEN1) | (1u << RXCIE1);
    g_uart_tx_ready = 1;
}

void uart_init(uint32_t baud)
{
    g_uart_tx_ready = 0;
    s_tx_in_flight = 0;
    g_uart_tx_active = 0;
    ring_init(&g_uart_rx_ring, s_rx_storage, (uint8_t)sizeof(s_rx_storage));
    ring_init(&g_uart_tx_ring, s_tx_storage, (uint8_t)sizeof(s_tx_storage));
    g_uart_rx_active = 0;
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

void uart_tx_kick_slow(void)
{
    uint8_t ctrl;
    uint8_t bit = (uint8_t)(1u << UDRIE1);
    uint8_t sreg;

    /* Slow path: re-read UCSR1B and re-evaluate both states under cli so a
     * push+enable can never race the TX ISR's empty-ring clear or re-enable a
     * stale interrupt (the inline fast path in avr_uart.h already returned
     * when the observed UDRIE1 state matched the ring/ready state). */
    sreg = uart_irq_save();
    ctrl = UCSR1B;
    if (g_uart_tx_ready && g_uart_tx_ring.head != g_uart_tx_ring.tail) {
        if ((ctrl & bit) == 0u) {
            UCSR1B = (uint8_t)(ctrl | bit);
        }
    } else if ((ctrl & bit) != 0u) {
        UCSR1B = (uint8_t)(ctrl & (uint8_t)~bit);
    }
    uart_irq_restore(sreg);
}

void uart_tx_flush(void)
{
    uint8_t sreg = uart_irq_save();

    /* Stop the TX ISR before dropping queued bytes so the ISR consumer and
     * this flush cannot race on the ring's tail index. */
    if ((UCSR1B & (uint8_t)(1u << UDRIE1)) != 0u) {
        UCSR1B &= (uint8_t)~(1u << UDRIE1);
    }
    ring_flush(&g_uart_tx_ring);
    uart_irq_restore(sreg);
}

/*
 * TX ISR (T28/B13).
 *
 * The old C TX ISR compiled to ~92 cycles/byte: a full call-clobbered
 * prologue/epilogue saving r1/r0/SREG/r18/r19/r20/r24/r25/r30/r31 plus a
 * runtime ring-mask load and status/flag stores.  Together with the 58-cycle
 * RX ISR that consumed ~150 of the 160 cycles/byte available at 1 Mbaud and
 * starved the main loop under full-duplex traffic.
 *
 * AVR target path: hand-scheduled naked ISR that preserves SREG and only the
 * three registers it actually clobbers (r24/r30/r31); r0/r1 are never
 * touched.  Hot path (non-empty ring, UDRE1 set, more bytes remain):
 *   9 prologue + 33 body + 13 epilogue = 55 cycles inside the vector, plus
 *   7 cycles hardware interrupt response + vector JMP = 62 cycles/byte.
 * The last-byte path duplicates the send sequence so the hot path pays no
 * flag bookkeeping to reach the UDRIE1 disable; empty/spurious paths are
 * likewise outside the hot fall-through.  This leaves ~40 cycles/byte-period
 * for main/USB after the 58-cycle RX ISR (58 + 62 = 120 of 160 = 75%),
 * versus only ~10 cycles/byte before.
 *
 * Ordering/semantics (same as the portable C path below):
 *   - Empty ring (head == tail) disables UDRIE1 without touching UCSR1A/
 *     UDR1, so a stale enable or spurious interrupt cannot storm or clear
 *     TXC1 (which uart_apply() uses to detect transmitter drain).
 *   - A non-empty ring with UDRE1 clear leaves the ring and UDRIE1 alone
 *     (the interrupt condition is not met; no progress is possible).
 *   - Otherwise: clear TXC1 before writing UDR1 while preserving U2X1
 *     (manual 18.6.3/18.11.2 and T06); advance/mask the tail with the
 *     compile-time ring mask; write one byte to UDR1; set s_tx_in_flight=1
 *     and sticky g_uart_tx_active=1; if the pop emptied the ring, disable
 *     UDRIE1 (manual 18.6.3) so it cannot re-enter on an empty ring.
 *   - The tail index is published before UDR1 is written (both inside the
 *     ISR with interrupts disabled; main cannot observe an intermediate
 *     state, so the byte is read before any producer can reuse its slot) and
 *     after the status/UCSR1A write; the next byte waits for the next UDRE1
 *     event because writing UDR1 clears UDRE1 in hardware.
 */
#if defined(__AVR__)
#if MSP430PROG_TX_RING_SIZE == 128u
#define TX_ISR_RING_MASK_STR "127"
#elif MSP430PROG_TX_RING_SIZE == 64u
#define TX_ISR_RING_MASK_STR "63"
#elif MSP430PROG_TX_RING_SIZE == 32u
#define TX_ISR_RING_MASK_STR "31"
#elif MSP430PROG_TX_RING_SIZE == 16u
#define TX_ISR_RING_MASK_STR "15"
#elif MSP430PROG_TX_RING_SIZE == 8u
#define TX_ISR_RING_MASK_STR "7"
#elif MSP430PROG_TX_RING_SIZE == 4u
#define TX_ISR_RING_MASK_STR "3"
#elif MSP430PROG_TX_RING_SIZE == 2u
#define TX_ISR_RING_MASK_STR "1"
#else
#error "unsupported MSP430PROG_TX_RING_SIZE for TX ISR mask"
#endif

ISR(USART1_UDRE_vect, ISR_NAKED)
{
    __asm__(
        /* Save SREG in the already-saved r24 slot, then r24/r30/r31. */
        "push r24\n\t"
        "in   r24, 0x3f\n\t"          /* SREG */
        "push r24\n\t"                /* saved SREG */
        "push r30\n\t"
        "push r31\n\t"
        /* Empty ring: disable UDRIE1 and return (stale/spurious safe). */
        "lds  r30, g_uart_tx_ring+3\n\t"   /* tail */
        "lds  r31, g_uart_tx_ring+2\n\t"   /* head */
        "cp   r30, r31\n\t"
        "breq .Ltx_disable\n\t"
        /* Non-empty: only proceed when hardware UDRE1 is set. */
        "lds  r24, 0x00C8\n\t"        /* UCSR1A */
        "sbrs r24, 5\n\t"             /* UDRE1 set? */
        "rjmp .Ltx_exit\n\t"
        /* Clear TXC1 before UDR1, preserving U2X1 (manual 18.6.3/18.11.2). */
        "andi r24, 0x02\n\t"          /* keep U2X1 only */
        "ori  r24, 0x40\n\t"          /* write one to TXC1 to clear it */
        "sts  0x00C8, r24\n\t"        /* UCSR1A */
        /* Advance and mask the tail with the compile-time ring mask. */
        "mov  r24, r30\n\t"
        "subi r24, 0xFF\n\t"          /* tail + 1 */
        "andi r24, " TX_ISR_RING_MASK_STR "\n\t"
        "cp   r24, r31\n\t"
        "breq .Ltx_last\n\t"
        /* Hot path: byte at old tail via Z = s_tx_storage + tail. */
        "ldi  r31, 0\n\t"
        "subi r30, lo8(-(s_tx_storage))\n\t"
        "sbci r31, hi8(-(s_tx_storage))\n\t"
        "sts  g_uart_tx_ring+3, r24\n\t"   /* publish new tail */
        "ld   r24, Z\n\t"             /* byte from ring storage */
        "sts  0x00CE, r24\n\t"        /* UDR1 */
        "ldi  r24, 1\n\t"
        "sts  s_tx_in_flight, r24\n\t"
        "sts  g_uart_tx_active, r24\n\t"
        ".Ltx_exit:\n\t"
        "pop  r31\n\t"
        "pop  r30\n\t"
        "pop  r24\n\t"                /* saved SREG */
        "out  0x3f, r24\n\t"
        "pop  r24\n\t"                /* original r24 */
        "reti\n\t"
        /* Last queued byte: send it, then disable UDRIE1 before returning. */
        ".Ltx_last:\n\t"
        "ldi  r31, 0\n\t"
        "subi r30, lo8(-(s_tx_storage))\n\t"
        "sbci r31, hi8(-(s_tx_storage))\n\t"
        "sts  g_uart_tx_ring+3, r24\n\t"   /* publish new (now equal) tail */
        "ld   r24, Z\n\t"             /* byte from ring storage */
        "sts  0x00CE, r24\n\t"        /* UDR1 */
        "ldi  r24, 1\n\t"
        "sts  s_tx_in_flight, r24\n\t"
        "sts  g_uart_tx_active, r24\n\t"
        /* Cold empty/last path: clear UDRIE1 with read-modify-write. */
        ".Ltx_disable:\n\t"
        "lds  r24, 0x00C9\n\t"        /* UCSR1B */
        "andi r24, 0xDF\n\t"          /* clear UDRIE1 (bit 5) */
        "sts  0x00C9, r24\n\t"        /* UCSR1B */
        "rjmp .Ltx_exit\n\t"
    );
}
#else
ISR(USART1_UDRE_vect)
{
    /* Portable equivalent of the target ISR above (host HAL simulation). */
    uint8_t head = g_uart_tx_ring.head;
    uint8_t tail = g_uart_tx_ring.tail;

    if (head == tail) {
        /* Empty ring: disable UDRIE1 without touching UCSR1A/UDR1. */
        UCSR1B &= (uint8_t)~(1u << UDRIE1);
        return;
    }

    {
        uint8_t status = UCSR1A;

        if ((status & (1u << UDRE1)) != 0u) {
            uint8_t b = g_uart_tx_ring.buf[tail];

            tail = (uint8_t)((uint8_t)(tail + 1u) & g_uart_tx_ring.mask);
            /* Manual 18.6.3/18.11.2 and T06: clear TXC1 before each write
             * to UDR1 when it is used to detect transmitter completion.
             * Keep U2X1 and write zero to the other flag/control bits. */
            UCSR1A = (uint8_t)((status & (1u << U2X1)) | (1u << TXC1));
            g_uart_tx_ring.tail = tail;
            UDR1 = b;
            s_tx_in_flight = 1u;
            /* Sticky, wrap-proof TX activity latch cleared atomically by
             * main. */
            g_uart_tx_active = 1u;
            /* Manual 18.6.3: with UDRIE1 set the interrupt re-enters after
             * return while UDRE1 is set, so disable UDRIE1 as soon as the
             * ring is empty.  This also prevents a stale enable from
             * spinning on an empty ring. */
            if (tail == head) {
                UCSR1B &= (uint8_t)~(1u << UDRIE1);
            }
        }
    }
}
#endif

/*
 * RX ISR (B02).
 *
 * The old out-of-line ring_push() call made avr-gcc save 12 call-clobbered
 * registers and cost ~132-145 cycles per byte at 1 Mbaud (10,000 bytes/s
 * = 160 cycles/byte budget at 16 MHz).  The producer side of the RX SPSC
 * ring is specialized here instead: the ISR is the only writer of head, the
 * ring was initialised as MSP430PROG_RX_RING_SIZE bytes so the mask is the
 * compile-time constant size - 1, and s_rx_storage is accessed directly.
 *
 * AVR target path: hand-scheduled naked ISR that preserves SREG and only the
 * four registers it actually clobbers (r24/r25/r30/r31); r0/r1 are never
 * touched, avoiding the standard ISR r0/r1/SREG prologue and the extra saved
 * register pair.  Hot-path cost (successful byte, no UART error):
 *   11 prologue + 25 body + 15 epilogue = 51 cycles inside the vector, plus
 *   7 cycles hardware interrupt response + vector JMP = 58 cycles/byte.
 * Error/full-drop cold paths sit after the RETI, so a clean byte only pays
 * one not-taken branch for each.
 *
 * Ordering/semantics:
 *   - UCSR1A is read before UDR1 (reading UDR1 clears FE1/UPE1/DOR1).
 *   - data is stored in s_rx_storage before the new head is published.
 *   - head/tail/overflow are single-byte volatile accesses (atomic on AVR);
 *     the ISR writes only head/overflow, main writes only tail and takes
 *     overflow inside cli().
 *   - full: saturating overflow++ (same as ring_push), no head/tail/buffer
 *     change, and OverRun latched; activity is still set for every byte.
 *   - errors: FE1/UPE1/DOR1 mapped to CDC framing/parity/overrun bits and
 *     ORed into g_uart_rx_error_bits.
 *
 * Host simulation builds the equivalent portable C path below so the HAL
 * tests exercise the same specialized-ring state machine (avr_sim cannot
 * execute AVR machine code); the target path is verified by disassembly and
 * the cycle accounting above.
 */
#if defined(__AVR__)
#if MSP430PROG_RX_RING_SIZE == 128u
#define RX_ISR_RING_MASK_STR "127"
#elif MSP430PROG_RX_RING_SIZE == 64u
#define RX_ISR_RING_MASK_STR "63"
#elif MSP430PROG_RX_RING_SIZE == 32u
#define RX_ISR_RING_MASK_STR "31"
#elif MSP430PROG_RX_RING_SIZE == 16u
#define RX_ISR_RING_MASK_STR "15"
#elif MSP430PROG_RX_RING_SIZE == 8u
#define RX_ISR_RING_MASK_STR "7"
#elif MSP430PROG_RX_RING_SIZE == 4u
#define RX_ISR_RING_MASK_STR "3"
#elif MSP430PROG_RX_RING_SIZE == 2u
#define RX_ISR_RING_MASK_STR "1"
#else
#error "unsupported MSP430PROG_RX_RING_SIZE for RX ISR mask"
#endif

ISR(USART1_RX_vect, ISR_NAKED)
{
    __asm__(
        /* Save SREG in the already-saved r24 slot, then r24/r25/r30/r31. */
        "push r24\n\t"
        "in   r24, 0x3f\n\t"          /* SREG */
        "push r24\n\t"                /* saved SREG */
        "push r25\n\t"
        "push r30\n\t"
        "push r31\n\t"
        /* UCSR1A must be read before UDR1 (reading UDR1 clears the flags). */
        "lds  r24, 0x00C8\n\t"        /* UCSR1A */
        "lds  r25, 0x00CE\n\t"        /* UDR1 */
        "andi r24, 0x1C\n\t"          /* FE1|UPE1|DOR1 */
        "brne .Lrx_error\n\t"
        ".Lrx_push:\n\t"
        "lds  r30, g_uart_rx_ring+2\n\t"   /* head */
        "lds  r31, g_uart_rx_ring+3\n\t"   /* tail */
        "mov  r24, r30\n\t"
        "subi r24, 0xFF\n\t"          /* head + 1 */
        "andi r24, " RX_ISR_RING_MASK_STR "\n\t" /* next */
        "cp   r24, r31\n\t"
        "breq .Lrx_full\n\t"
        /* Not full: store data at s_rx_storage[head] before publishing head. */
        "ldi  r31, 0\n\t"
        "subi r30, lo8(-(s_rx_storage))\n\t"
        "sbci r31, hi8(-(s_rx_storage))\n\t"
        "st   Z, r25\n\t"
        "sts  g_uart_rx_ring+2, r24\n\t"   /* new head */
        ".Lrx_activity:\n\t"
        "ldi  r24, 1\n\t"
        "sts  g_uart_rx_active, r24\n\t"
        "pop  r31\n\t"
        "pop  r30\n\t"
        "pop  r25\n\t"
        "pop  r24\n\t"                /* saved SREG */
        "out  0x3f, r24\n\t"
        "pop  r24\n\t"                /* original r24 */
        "reti\n\t"
        /* Cold error path: map status bits to CDC SERIAL_STATE bits. */
        ".Lrx_error:\n\t"
        "ldi  r30, 0\n\t"
        "sbrc r24, 4\n\t"             /* FE1 -> framing */
        "ori  r30, 0x10\n\t"
        "sbrc r24, 2\n\t"             /* UPE1 -> parity */
        "ori  r30, 0x20\n\t"
        "sbrc r24, 3\n\t"             /* DOR1 -> overrun */
        "ori  r30, 0x40\n\t"
        "lds  r24, g_uart_rx_error_bits\n\t"
        "or   r24, r30\n\t"
        "sts  g_uart_rx_error_bits, r24\n\t"
        "rjmp .Lrx_push\n\t"
        /* Cold full path: head/tail/buffer untouched, count drop, latch OverRun. */
        ".Lrx_full:\n\t"
        "lds  r24, g_uart_rx_ring+4\n\t"   /* overflow */
        "cpi  r24, 0xFF\n\t"
        "breq .Lrx_full_sat\n\t"
        "subi r24, 0xFF\n\t"          /* saturating increment */
        "sts  g_uart_rx_ring+4, r24\n\t"
        ".Lrx_full_sat:\n\t"
        "lds  r24, g_uart_rx_error_bits\n\t"
        "ori  r24, 0x40\n\t"
        "sts  g_uart_rx_error_bits, r24\n\t"
        "rjmp .Lrx_activity\n\t"
    );
}
#else
ISR(USART1_RX_vect)
{
    /* Portable equivalent of the target ISR above.  Read UCSR1A before UDR1
     * (reading UDR1 clears the receive flags). */
    uint8_t status = UCSR1A;
    uint8_t data = UDR1;
    uint8_t head;
    uint8_t next;

    if ((status & (uint8_t)((1u << FE1) | (1u << UPE1) | (1u << DOR1))) != 0u) {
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
        g_uart_rx_error_bits |= errs;
    }

    head = g_uart_rx_ring.head;
    next = (uint8_t)((uint8_t)(head + 1u) &
                     (uint8_t)(MSP430PROG_RX_RING_SIZE - 1u));
    if (next == g_uart_rx_ring.tail) {
        /* Full: saturate the drop counter like ring_push(). */
        if (g_uart_rx_ring.overflow != 0xFFu) {
            g_uart_rx_ring.overflow++;
        }
        g_uart_rx_error_bits |= CDC_SERIAL_STATE_OVERRUN;
    } else {
        /* Publish the byte before advancing head; volatile head/tail are the
         * SPSC ordering barriers against main. */
        ((volatile uint8_t *)s_rx_storage)[head] = data;
        g_uart_rx_ring.head = next;
    }
    /* Sticky activity latch: set for every received byte (including a byte
     * dropped on ring overflow) and cleared atomically by main after it
     * consumes the flag.  Unlike an 8-bit sequence number this cannot wrap
     * and hide activity after 256 bytes between polls. */
    g_uart_rx_active = 1u;
}
#endif
