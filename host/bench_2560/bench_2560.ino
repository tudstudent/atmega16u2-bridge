/*
 * bench_2560.ino - reference ATmega2560 peer for host/benchmark_bridge.py
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 ATmega16U2 bridge project contributors
 *
 * Flash this sketch to the Mega 2560 when running the B08/D06 benchmark
 * harness.  It talks to the fixed 1,000,000 baud 8N1 ATmega16U2 <-> 2560 link
 * over USART0 (RX0 = PE0/Arduino pin 0, TX0 = PE1/Arduino pin 1) and speaks
 * the line/binary protocol documented in host/benchmark_bridge.py.
 *
 * This is a benchmark test peer, not MSP430Prog application firmware.  It
 * replaces Arduino's Serial object with a small interrupt-driven USART0
 * driver so it can report its own RX ring overflow and USART framing/parity/
 * data-overrun counters.  The benchmark measures the 16U2 bridge link with
 * this reference sketch; it does not measure MSP430Prog application behaviour.
 *
 * Clock: Mega 2560 runs at 16 MHz.  U2X0=1, UBRR0=1:
 *   16,000,000 / (8 * (1 + 1)) = 1,000,000 baud exact, 8N1.
 * One byte time is 160 CPU cycles.  To keep full-duplex 1 Mbaud (100 kB/s
 * each way) within that budget, the RX/TX ISRs and payload loops are built
 * for speed rather than portability:
 *   - 256-byte RX and TX rings with 8-bit head/tail indices (single producer,
 *     single consumer; one-byte index stores are atomic on AVR, so the ISR
 *     and main loop do not disable interrupts per byte).
 *   - RX ISR only reads UCSR0A/UDR0, stores one byte and advances an 8-bit
 *     index; 32-bit error/overflow counters are updated only in its slow
 *     paths, and the 32-bit totals are updated by main.  TX ISR only moves
 *     one byte from the ring to UDR0 and advances its 8-bit tail; main counts
 *     queued TX bytes and derives "handed to UART" as queued minus ring
 *     occupancy for STATS, so the TX ISR carries no counters.
 *   - Main works on batches of up to 64 bytes (SINK/ECHO/DUPLEX),
 *     accumulates per-batch byte sums in 16-bit locals and updates the 32-bit
 *     sum once per batch.  Ring copies are split into contiguous segments at
 *     the 256-byte wrap so a local pointer never runs past the end of its
 *     ring.  SINK, ECHO and DUPLEX publish the RX tail as bytes are consumed
 *     (and ECHO/DUPLEX publish the TX head per byte) so the ISRs see ring
 *     space/bytes immediately.  millis() is polled only in the periodic
 *     no-progress watchdog path, never per payload byte.
 *   - Control/error counters are 32-bit so long runs cannot wrap 16-bit
 *     values; DONE/STATS fields remain decimal integer tokens with the same
 *     field count/order.
 *
 * Protocol (host -> device commands are ASCII lines ending in '\n'):
 *   PING <seq>            -> PONG <seq> <uptime_ms>
 *   RESET                 -> OK RESET
 *   STATS                 -> STATS <uptime_ms> <rx_total> <tx_total>
 *                            <rx_overflow> <rx_framing> <rx_parity>
 *                            <rx_data_overrun>
 *   SINK <n>              -> READY SINK <n>
 *                            host sends n raw bytes
 *                            -> DONE SINK <n> <got> <sum16> <elapsed_us>
 *                               <rx_overflow> <rx_framing> <rx_parity>
 *                               <rx_data_overrun>
 *   SOURCE <n> <seed>     -> READY SOURCE <n> <seed>
 *                            device sends n generated raw bytes
 *                            -> DONE SOURCE <n> <got> <sum16> <elapsed_us>
 *                               <ovf> <fe> <pe> <dor>
 *   ECHO <n>              -> READY ECHO <n>
 *                            device echoes n raw bytes (full duplex)
 *                            -> DONE ECHO <n> <got> <sum16> <elapsed_us>
 *                               <ovf> <fe> <pe> <dor>
 *   DUPLEX <n> <rx_seed> <tx_seed>
 *                         -> READY DUPLEX <n> <rx_seed> <tx_seed>
 *                            device simultaneously receives n bytes of
 *                            pattern(rx_seed) while independently generating/
 *                            sending n bytes of pattern(tx_seed) (full duplex,
 *                            no echo/clock lockstep)
 *                            -> DONE DUPLEX <n> <rx_got> <rx_sum16>
 *                               <tx_sent> <tx_sum16> <elapsed_us>
 *                               <ovf> <fe> <pe> <dor>
 *
 * Payload pattern: state = seed; for each byte state = (state + 97) & 0xFF.
 * sum16 folds the 32-bit byte sum to 16 bits (fold16 below).
 *
 * ECHO clock-drift note (B15): ECHO loops the 16U2 TX stream straight back
 * from the 2560 TX.  The 16U2 ceramic resonator runs ~0.15-0.17% faster than
 * the 2560 clock (16U2 TX ~100.145 kB/s vs 2560 TX ~100.000 kB/s as measured
 * by the 2560 micros), so after ~3 s the 2560's 255-byte RX and TX rings
 * saturate and ECHO loses bytes at 350k+ payloads (~70 B at 350k, ~149 B at
 * 400k, ~325 B at 500k).  That is a clock-lockstep limitation of loopback,
 * not 16U2 loss.  DUPLEX feeds the two directions from independent streams
 * (host pattern(rx_seed) -> 2560 RX, 2560 pattern(tx_seed) -> host TX) so
 * sustained >300 kB full-duplex transfers run without clock lockstep; ECHO
 * remains available for shorter loopback checks.
 *
 * Hardware note: this sketch uses a 256-byte RX ring and a 256-byte TX ring
 * in the Mega 2560's 8 KiB SRAM.  The rings are 256-byte aligned (so the ISR
 * Z pointer is hi8(buf):lo8(index)); the PlatformIO megaatmega2560 build
 * uses 1792 B of static RAM including alignment padding and Arduino core
 * state, leaving about 6.4 KiB for stack.  SINK/ECHO/DUPLEX stop after
 * 2000 ms without progress in a direction and report the short count; the
 * host treats any short count, checksum mismatch or non-zero error counter as
 * a failed measurement.
 * DONE/READY/STATS lines use AVR-libc vsnprintf.  TX flushes wait for the
 * ring to drain and for TXC0.  TXC0 is cleared only by writing one to it or
 * by executing a TX-complete interrupt (not by writing UDR0), so a burst
 * starting from idle first waits for any older frame to finish and then
 * clears TXC0 (write one) before queueing new data; no stale completion is
 * used.  Manual 18.6.3.
 */

#include <Arduino.h>
#include <avr/io.h>
#include <avr/interrupt.h>
#include <util/atomic.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

#pragma GCC optimize("O2")

#define RING_SIZE 256u
#define RING_MASK (RING_SIZE - 1u)
#define IO_TIMEOUT_MS 2000u
#define BATCH_BYTES 16u

/* The 256-byte rings are aligned so the ISRs can build the Z pointer as
 * hi8(buf):lo8(head) with one mov + one ldi (low byte of the base is 0). */
/* C linkage keeps the symbol names used by the naked ISR asm unmangled. */
extern "C" {
volatile uint8_t s_rx_buf[RING_SIZE] __attribute__((aligned(RING_SIZE)));
volatile uint8_t s_rx_head;
volatile uint8_t s_rx_tail;
volatile uint32_t s_rx_overflow;
volatile uint32_t s_rx_framing;
volatile uint32_t s_rx_parity;
volatile uint32_t s_rx_data_overrun;
uint32_t s_rx_total; /* updated by main only */

volatile uint8_t s_tx_buf[RING_SIZE] __attribute__((aligned(RING_SIZE)));
volatile uint8_t s_tx_head;
volatile uint8_t s_tx_tail;
uint32_t s_tx_queued; /* bytes pushed by main since RESET */
}

/* ATmega2560 USART0 memory-mapped register addresses used by the naked ISRs
 * are the literals 0xC0 (UCSR0A), 0xC1 (UCSR0B) and 0xC6 (UDR0), identical
 * to <avr/iom2560.h>. */

#define NOINLINE __attribute__((noinline))

/* Return a length that stops at the 256-byte ring boundary.  An index of 0
 * has 0 in an 8-bit 0-index distance, meaning "no boundary before len"
 * (len is at most 64 here, far below RING_SIZE). */
static inline uint8_t ring_seg_len(uint8_t idx, uint8_t len)
{
    uint8_t to_end = (uint8_t)(0u - idx);
    if (to_end != 0u && len > to_end) {
        return to_end;
    }
    return len;
}

static uint16_t fold16(uint32_t value)
{
    while (value >> 16) {
        value = (value & 0xFFFFu) + (value >> 16);
    }
    return (uint16_t)value;
}

static void snapshot_errors(uint32_t *ovf, uint32_t *fe, uint32_t *pe, uint32_t *dor)
{
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        *ovf = s_rx_overflow;
        *fe = s_rx_framing;
        *pe = s_rx_parity;
        *dor = s_rx_data_overrun;
    }
}

static void snapshot_totals(uint32_t *rx, uint32_t *tx)
{
    uint8_t pending;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        pending = (uint8_t)(s_tx_head - s_tx_tail);
    }
    /* TX ISR advances s_tx_tail as each byte is written to UDR0, so the
     * bytes actually handed to the UART are queued minus ring occupancy. */
    *rx = s_rx_total;
    *tx = s_tx_queued - pending;
}

/* USART0 RX interrupt: capture error flags before reading UDR0.
 * Hand-written naked asm (save only r24/r25/r30/r31 + SREG on the normal
 * path) so the per-byte cost fits alongside the TX ISR at 1 Mbaud. */
ISR(USART0_RX_vect, ISR_NAKED)
{
    __asm__ __volatile__(
        "push r24" "\n\t"
        "push r25" "\n\t"
        "push r30" "\n\t"
        "push r31" "\n\t"
        "in r24, 0x3f" "\n\t"
        "push r24" "\n\t"
        "lds r24, 0xC0" "\n\t"
        "lds r25, 0xC6" "\n\t"
        "andi r24, 0x1C" "\n\t"
        "brne .Lrx_err" "\n\t"
        ".Lrx_ring:" "\n\t"
        "lds r30, s_rx_head" "\n\t"
        "mov r31, r30" "\n\t"
        "subi r31, 0xFF" "\n\t"
        "lds r24, s_rx_tail" "\n\t"
        "cp r31, r24" "\n\t"
        "breq .Lrx_ovf" "\n\t"
        "ldi r31, hi8(s_rx_buf)" "\n\t"
        "st Z, r25" "\n\t"
        "subi r30, 0xFF" "\n\t"
        "sts s_rx_head, r30" "\n\t"
        ".Lrx_done:" "\n\t"
        "pop r24" "\n\t"
        "out 0x3f, r24" "\n\t"
        "pop r31" "\n\t"
        "pop r30" "\n\t"
        "pop r25" "\n\t"
        "pop r24" "\n\t"
        "reti" "\n\t"
        ".Lrx_ovf:" "\n\t"
        "lds r24, s_rx_overflow" "\n\t"
        "lds r25, s_rx_overflow+1" "\n\t"
        "lds r30, s_rx_overflow+2" "\n\t"
        "lds r31, s_rx_overflow+3" "\n\t"
        "subi r24, 0xFF" "\n\t"
        "sbci r25, 0xFF" "\n\t"
        "sbci r30, 0xFF" "\n\t"
        "sbci r31, 0xFF" "\n\t"
        "sts s_rx_overflow, r24" "\n\t"
        "sts s_rx_overflow+1, r25" "\n\t"
        "sts s_rx_overflow+2, r30" "\n\t"
        "sts s_rx_overflow+3, r31" "\n\t"
        "rjmp .Lrx_done" "\n\t"
        ".Lrx_err:" "\n\t"
        "push r18" "\n\t"
        "push r19" "\n\t"
        "push r20" "\n\t"
        "push r21" "\n\t"
        "sbrs r24, 4" "\n\t"
        "rjmp .Lrx_fe_done" "\n\t"
        "lds r18, s_rx_framing" "\n\t"
        "lds r19, s_rx_framing+1" "\n\t"
        "lds r20, s_rx_framing+2" "\n\t"
        "lds r21, s_rx_framing+3" "\n\t"
        "subi r18, 0xFF" "\n\t"
        "sbci r19, 0xFF" "\n\t"
        "sbci r20, 0xFF" "\n\t"
        "sbci r21, 0xFF" "\n\t"
        "sts s_rx_framing, r18" "\n\t"
        "sts s_rx_framing+1, r19" "\n\t"
        "sts s_rx_framing+2, r20" "\n\t"
        "sts s_rx_framing+3, r21" "\n\t"
        ".Lrx_fe_done:" "\n\t"
        "sbrs r24, 3" "\n\t"
        "rjmp .Lrx_dor_done" "\n\t"
        "lds r18, s_rx_data_overrun" "\n\t"
        "lds r19, s_rx_data_overrun+1" "\n\t"
        "lds r20, s_rx_data_overrun+2" "\n\t"
        "lds r21, s_rx_data_overrun+3" "\n\t"
        "subi r18, 0xFF" "\n\t"
        "sbci r19, 0xFF" "\n\t"
        "sbci r20, 0xFF" "\n\t"
        "sbci r21, 0xFF" "\n\t"
        "sts s_rx_data_overrun, r18" "\n\t"
        "sts s_rx_data_overrun+1, r19" "\n\t"
        "sts s_rx_data_overrun+2, r20" "\n\t"
        "sts s_rx_data_overrun+3, r21" "\n\t"
        ".Lrx_dor_done:" "\n\t"
        "sbrs r24, 2" "\n\t"
        "rjmp .Lrx_pe_done" "\n\t"
        "lds r18, s_rx_parity" "\n\t"
        "lds r19, s_rx_parity+1" "\n\t"
        "lds r20, s_rx_parity+2" "\n\t"
        "lds r21, s_rx_parity+3" "\n\t"
        "subi r18, 0xFF" "\n\t"
        "sbci r19, 0xFF" "\n\t"
        "sbci r20, 0xFF" "\n\t"
        "sbci r21, 0xFF" "\n\t"
        "sts s_rx_parity, r18" "\n\t"
        "sts s_rx_parity+1, r19" "\n\t"
        "sts s_rx_parity+2, r20" "\n\t"
        "sts s_rx_parity+3, r21" "\n\t"
        ".Lrx_pe_done:" "\n\t"
        "pop r21" "\n\t"
        "pop r20" "\n\t"
        "pop r19" "\n\t"
        "pop r18" "\n\t"
        "rjmp .Lrx_ring" "\n\t"
    );
}

/* USART0 data-register-empty interrupt: feed UDR0 from the TX ring.
 * Naked asm using only r25/r30/r31 + SREG. */
ISR(USART0_UDRE_vect, ISR_NAKED)
{
    __asm__ __volatile__(
        "push r25" "\n\t"
        "push r30" "\n\t"
        "push r31" "\n\t"
        "in r25, 0x3f" "\n\t"
        "push r25" "\n\t"
        "lds r30, s_tx_tail" "\n\t"
        "lds r25, s_tx_head" "\n\t"
        "cp r30, r25" "\n\t"
        "breq .Ltx_empty" "\n\t"
        "ldi r31, hi8(s_tx_buf)" "\n\t"
        "ld r25, Z" "\n\t"
        "sts 0xC6, r25" "\n\t"
        "subi r30, 0xFF" "\n\t"
        "sts s_tx_tail, r30" "\n\t"
        ".Ltx_done:" "\n\t"
        "pop r25" "\n\t"
        "out 0x3f, r25" "\n\t"
        "pop r31" "\n\t"
        "pop r30" "\n\t"
        "pop r25" "\n\t"
        "reti" "\n\t"
        ".Ltx_empty:" "\n\t"
        "lds r25, 0xC1" "\n\t"
        "andi r25, 0xDF" "\n\t"
        "sts 0xC1, r25" "\n\t"
        "rjmp .Ltx_done" "\n\t"
    );
}

/* TXC0 is cleared by writing one (or by a TX-complete interrupt, which this
 * sketch does not enable); writing UDR0 does not clear it.  Waiting for the
 * older frame to finish before clearing prevents that completion from setting
 * TXC0 between the clear and the first byte of the new burst.  The very first
 * burst after uart_init() starts with the transmitter idle and TXC0=0, so it
 * must not wait for TXC0 to be set. */
static bool s_tx_burst_seen;

static NOINLINE void uart_guard_txc_idle(void)
{
    if (s_tx_burst_seen) {
        while ((UCSR0A & _BV(TXC0)) == 0u) {
        }
    }
    s_tx_burst_seen = true;
    UCSR0A |= (uint8_t)_BV(TXC0);
}

static NOINLINE void uart_write_buf(const uint8_t *data, uint8_t len)
{
    if (len == 0u) {
        return;
    }
    uint8_t head = s_tx_head;
    bool was_empty = (head == s_tx_tail);

    while (len != 0u) {
        uint8_t tail = s_tx_tail;
        uint8_t used = (uint8_t)(head - tail);
        uint8_t space = (uint8_t)(RING_MASK - used);
        if (space == 0u) {
            continue;
        }
        uint8_t chunk = len;
        if (chunk > space) {
            chunk = space;
        }
        uint8_t to_end = (uint8_t)(0u - head);
        if (to_end != 0u && chunk > to_end) {
            chunk = to_end;
        }
        if (was_empty) {
            /* Start of a burst from idle: wait for any older frame and
             * clear TXC0 so it cannot report an older transmission as this
             * burst's completion. */
            uart_guard_txc_idle();
            was_empty = false;
        }
        uint8_t idx = head;
        for (uint8_t i = 0; i < chunk; i++) {
            s_tx_buf[idx] = *data++;
            idx = (uint8_t)(idx + 1u);
        }
        head = (uint8_t)(head + chunk);
        s_tx_head = head;
        s_tx_queued += chunk;
        len = (uint8_t)(len - chunk);
        UCSR0B |= (uint8_t)_BV(UDRIE0);
    }
}

static NOINLINE void uart_flush_tx(void)
{
    while (s_tx_head != s_tx_tail) {
        /* wait until the TX ISR has written every queued byte to UDR0 */
    }
    if (!s_tx_burst_seen) {
        return;
    }
    /* TXC0 is set once the final frame leaves the shift register and UDR0
     * holds no new data; it stays set until cleared by writing one or by a
     * TX-complete interrupt. */
    while ((UCSR0A & _BV(TXC0)) == 0u) {
        /* wait until the last frame has left the shift register */
    }
}

static NOINLINE void sendf(const char *fmt, ...)
{
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (len <= 0) {
        return;
    }
    if ((size_t)len >= sizeof(buf)) {
        len = (int)(sizeof(buf) - 1u);
    }
    uart_write_buf((const uint8_t *)buf, (uint8_t)len);
}

static void uart_init(void)
{
    UBRR0H = 0;
    UBRR0L = 1; /* U2X0=1, UBRR0=1 -> 1,000,000 baud at 16 MHz */
    UCSR0A = (uint8_t)(_BV(U2X0) | _BV(TXC0));
    UCSR0C = (uint8_t)(_BV(UCSZ01) | _BV(UCSZ00)); /* 8N1, asynchronous */
    UCSR0B = (uint8_t)(_BV(RXCIE0) | _BV(RXEN0) | _BV(TXEN0));
    s_tx_burst_seen = false;
}

static NOINLINE bool read_line(char *buf, size_t cap, uint32_t timeout_ms)
{
    size_t len = 0;
    uint32_t last = millis();
    uint16_t consumed = 0;
    bool progress = false;
    uint8_t tail = s_rx_tail;

    for (;;) {
        uint8_t head = s_rx_head;
        if (tail != head) {
            uint8_t c = s_rx_buf[tail];
            tail = (uint8_t)(tail + 1u);
            s_rx_tail = tail;
            consumed++;
            progress = true;
            if (c == '\r') {
                continue;
            }
            if (c == '\n') {
                s_rx_total += consumed;
                buf[len] = '\0';
                return true;
            }
            if (len + 1u < cap) {
                buf[len++] = (char)c;
            }
        } else {
            uint32_t now = millis();
            if (progress) {
                last = now;
                progress = false;
            } else if ((uint32_t)(now - last) > timeout_ms) {
                s_rx_total += consumed;
                return false;
            }
        }
    }
}

static NOINLINE void handle_ping(unsigned long seq)
{
    sendf("PONG %lu %lu\n", seq, (unsigned long)millis());
}

static NOINLINE void handle_reset(void)
{
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        s_rx_overflow = 0;
        s_rx_framing = 0;
        s_rx_parity = 0;
        s_rx_data_overrun = 0;
        s_rx_total = 0;
        s_tx_queued = 0;
    }
    sendf("OK RESET\n");
}

static NOINLINE void handle_stats(void)
{
    uint32_t ovf, fe, pe, dor;
    uint32_t rx_total, tx_total;
    snapshot_errors(&ovf, &fe, &pe, &dor);
    snapshot_totals(&rx_total, &tx_total);
    sendf("STATS %lu %lu %lu %lu %lu %lu %lu\n",
          (unsigned long)millis(), (unsigned long)rx_total, (unsigned long)tx_total,
          (unsigned long)ovf, (unsigned long)fe, (unsigned long)pe, (unsigned long)dor);
}

static NOINLINE void handle_sink(unsigned long n)
{
    sendf("READY SINK %lu\n", n);
    uint32_t target = (uint32_t)n;
    uint32_t got = 0;
    uint32_t sum = 0;
    uint32_t t0 = 0;
    uint32_t last = millis();
    bool first = true;
    bool progress = false;
    bool timed_out = false;
    uint8_t wait_spins = 0;
    uint8_t last_avail = 0;
    uint8_t rx_tail = s_rx_tail;

    while (got < target) {
        uint32_t remaining = target - got;
        uint8_t threshold = (remaining >= BATCH_BYTES) ? (uint8_t)BATCH_BYTES : (uint8_t)remaining;
        uint8_t avail;
        for (;;) {
            avail = (uint8_t)(s_rx_head - rx_tail);
            if (avail >= threshold) {
                break;
            }
            if (++wait_spins == 0u) {
                uint32_t now = millis();
                if (progress || avail != last_avail) {
                    last = now;
                    progress = false;
                    last_avail = avail;
                } else if ((uint32_t)(now - last) > IO_TIMEOUT_MS) {
                    timed_out = true;
                    break;
                }
            }
        }
        if (timed_out && avail == 0u) {
            break;
        }
        uint8_t len = avail;
        if (len > 64u) {
            len = 64u;
        }
        if ((uint32_t)len > remaining) {
            len = (uint8_t)remaining;
        }
        if (first) {
            t0 = micros();
            first = false;
        }
        uint16_t batch_sum = 0;
        uint8_t r = rx_tail;
        uint8_t left = len;
        while (left != 0u) {
            uint8_t seg = ring_seg_len(r, left);
            volatile uint8_t *rp = &s_rx_buf[r];
            for (uint8_t i = 0; i < seg; i++) {
                uint8_t c = *rp++;
                r = (uint8_t)(r + 1u);
                s_rx_tail = r;
                batch_sum += c;
            }
            left = (uint8_t)(left - seg);
        }
        rx_tail = r;
        got += len;
        sum += batch_sum;
        progress = true;
        wait_spins = 0;
        if (timed_out) {
            break;
        }
    }
    if (got != 0u) {
        s_rx_total += got;
    }
    uint32_t t1 = (got != 0u) ? micros() : t0;
    uint32_t ovf, fe, pe, dor;
    snapshot_errors(&ovf, &fe, &pe, &dor);
    sendf("DONE SINK %lu %lu %u %lu %lu %lu %lu %lu\n",
          n, (unsigned long)got, (unsigned)fold16(sum), (unsigned long)(t1 - t0),
          (unsigned long)ovf, (unsigned long)fe, (unsigned long)pe, (unsigned long)dor);
}

static NOINLINE void handle_source(unsigned long n, unsigned long seed)
{
    sendf("READY SOURCE %lu %lu\n", n, seed);
    uart_flush_tx();
    uint32_t target = (uint32_t)n;
    uint32_t sent = 0;
    uint32_t sum = 0;
    uint8_t state = (uint8_t)seed;
    uint8_t buf[64];
    uint32_t t0 = micros();

    while (sent < target) {
        uint32_t remaining = target - sent;
        uint8_t len = (remaining > sizeof(buf)) ? (uint8_t)sizeof(buf) : (uint8_t)remaining;
        uint16_t batch_sum = 0;
        for (uint8_t i = 0; i < len; i++) {
            state = (uint8_t)(state + 97u);
            buf[i] = state;
            batch_sum += state;
        }
        sum += batch_sum;
        uart_write_buf(buf, len);
        sent += len;
    }
    uart_flush_tx();
    uint32_t t1 = micros();
    uint32_t ovf, fe, pe, dor;
    snapshot_errors(&ovf, &fe, &pe, &dor);
    sendf("DONE SOURCE %lu %lu %u %lu %lu %lu %lu %lu\n",
          n, (unsigned long)sent, (unsigned)fold16(sum), (unsigned long)(t1 - t0),
          (unsigned long)ovf, (unsigned long)fe, (unsigned long)pe, (unsigned long)dor);
}

static NOINLINE void handle_echo(unsigned long n)
{
    sendf("READY ECHO %lu\n", n);
    uint32_t target = (uint32_t)n;
    uint32_t got = 0;
    uint32_t sum = 0;
    uint32_t t0 = 0;
    uint32_t last = millis();
    bool first = true;
    bool progress = false;
    bool timed_out = false;
    uint8_t wait_spins = 0;
    uint8_t last_avail = 0;
    uint8_t rx_tail = s_rx_tail;
    uint8_t tx_head = s_tx_head;

    while (got < target) {
        uint32_t remaining = target - got;
        uint8_t threshold = (remaining >= BATCH_BYTES) ? (uint8_t)BATCH_BYTES : (uint8_t)remaining;
        uint8_t avail;
        for (;;) {
            avail = (uint8_t)(s_rx_head - rx_tail);
            if (avail >= threshold) {
                break;
            }
            if (++wait_spins == 0u) {
                uint32_t now = millis();
                if (progress || avail != last_avail) {
                    last = now;
                    progress = false;
                    last_avail = avail;
                } else if ((uint32_t)(now - last) > IO_TIMEOUT_MS) {
                    timed_out = true;
                    break;
                }
            }
        }
        if (timed_out && avail == 0u) {
            break;
        }
        uint8_t tx_tail;
        uint8_t tx_free;
        for (;;) {
            tx_tail = s_tx_tail;
            tx_free = (uint8_t)(RING_MASK - (uint8_t)(tx_head - tx_tail));
            if (tx_free != 0u) {
                break;
            }
            if (timed_out) {
                break;
            }
            if (++wait_spins == 0u) {
                uint32_t now = millis();
                if (progress) {
                    last = now;
                    progress = false;
                } else if ((uint32_t)(now - last) > IO_TIMEOUT_MS) {
                    timed_out = true;
                    break;
                }
            }
        }
        if (timed_out && tx_free == 0u) {
            break;
        }
        uint8_t len = avail;
        if (len > tx_free) {
            len = tx_free;
        }
        if (len > 64u) {
            len = 64u;
        }
        if ((uint32_t)len > remaining) {
            len = (uint8_t)remaining;
        }
        if (first) {
            t0 = micros();
            first = false;
        }
        if (tx_head == tx_tail) {
            /* Starting a burst from an idle TX ring: wait for any older frame
             * and clear stale TXC0 before publishing new bytes. */
            uart_guard_txc_idle();
        }
        uint16_t batch_sum = 0;
        /* Direct ring-to-ring copy in contiguous segments (never past either
         * 256-byte ring's end): publish both indices per byte so the RX ISR
         * sees freed space and the TX ISR can start immediately. */
        uint8_t r = rx_tail;
        uint8_t h = tx_head;
        uint8_t left = len;
        while (left != 0u) {
            uint8_t seg = ring_seg_len(r, left);
            seg = ring_seg_len(h, seg);
            volatile uint8_t *rp = &s_rx_buf[r];
            volatile uint8_t *tp = &s_tx_buf[h];
            for (uint8_t i = 0; i < seg; i++) {
                uint8_t c = *rp++;
                *tp++ = c;
                r = (uint8_t)(r + 1u);
                h = (uint8_t)(h + 1u);
                s_rx_tail = r;
                s_tx_head = h;
                batch_sum += c;
            }
            left = (uint8_t)(left - seg);
        }
        rx_tail = r;
        tx_head = h;
        UCSR0B |= (uint8_t)_BV(UDRIE0);
        got += len;
        sum += batch_sum;
        progress = true;
        wait_spins = 0;
        if (timed_out) {
            break;
        }
    }
    if (got != 0u) {
        s_rx_total += got;
        s_tx_queued += got;
    }
    uart_flush_tx();
    uint32_t t1 = (got != 0u) ? micros() : t0;
    uint32_t ovf, fe, pe, dor;
    snapshot_errors(&ovf, &fe, &pe, &dor);
    sendf("DONE ECHO %lu %lu %u %lu %lu %lu %lu %lu\n",
          n, (unsigned long)got, (unsigned)fold16(sum), (unsigned long)(t1 - t0),
          (unsigned long)ovf, (unsigned long)fe, (unsigned long)pe, (unsigned long)dor);
}

static NOINLINE void handle_duplex_independent(unsigned long n, unsigned long rx_seed, unsigned long tx_seed)
{
    sendf("READY DUPLEX %lu %lu %lu\n", n, rx_seed, tx_seed);
    uart_flush_tx();

    uint32_t target = (uint32_t)n;
    uint32_t rx_got = 0;
    uint32_t rx_sum = 0;
    uint32_t tx_sent = 0;
    uint32_t tx_sum = 0;
    uint8_t tx_state = (uint8_t)tx_seed;
    uint32_t t0 = 0;
    bool first = true;

    /* Independent per-direction no-progress watchdogs (2000 ms each). */
    uint32_t now_ms = millis();
    uint32_t rx_last = now_ms;
    uint32_t tx_last = now_ms;
    bool rx_progress = false;
    bool tx_progress = false;
    bool rx_timed_out = false;
    bool tx_timed_out = false;
    uint8_t wait_spins = 0;

    uint8_t rx_tail = s_rx_tail;
    uint8_t tx_head = s_tx_head;

    while ((rx_got < target && !rx_timed_out) || (tx_sent < target && !tx_timed_out)) {
        bool rx_did = false;
        bool tx_did = false;

        /* Receive side: drain whatever the RX ISR has queued, up to 64 bytes
         * per pass, publishing the tail per byte for prompt ring space. */
        if (rx_got < target && !rx_timed_out) {
            uint8_t avail = (uint8_t)(s_rx_head - rx_tail);
            if (avail != 0u) {
                uint32_t remaining = target - rx_got;
                uint8_t len = avail;
                if (len > 64u) {
                    len = 64u;
                }
                if ((uint32_t)len > remaining) {
                    len = (uint8_t)remaining;
                }
                if (first) {
                    t0 = micros();
                    first = false;
                }
                uint16_t batch_sum = 0;
                uint8_t r = rx_tail;
                uint8_t left = len;
                while (left != 0u) {
                    uint8_t seg = ring_seg_len(r, left);
                    volatile uint8_t *rp = &s_rx_buf[r];
                    for (uint8_t i = 0; i < seg; i++) {
                        uint8_t c = *rp++;
                        r = (uint8_t)(r + 1u);
                        s_rx_tail = r;
                        batch_sum += c;
                    }
                    left = (uint8_t)(left - seg);
                }
                rx_tail = r;
                rx_got += len;
                rx_sum += batch_sum;
                rx_did = true;
            }
        }

        /* Transmit side: generate pattern(tx_seed) into whatever TX-ring space
         * is free, up to 64 bytes per pass, publishing the head per byte. */
        if (tx_sent < target && !tx_timed_out) {
            uint8_t tx_tail = s_tx_tail;
            uint8_t tx_free = (uint8_t)(RING_MASK - (uint8_t)(tx_head - tx_tail));
            if (tx_free != 0u) {
                uint32_t remaining = target - tx_sent;
                uint8_t len = tx_free;
                if (len > 64u) {
                    len = 64u;
                }
                if ((uint32_t)len > remaining) {
                    len = (uint8_t)remaining;
                }
                if (first) {
                    t0 = micros();
                    first = false;
                }
                if (tx_head == tx_tail) {
                    /* Starting a burst from an idle TX ring: wait for any
                     * older frame and clear stale TXC0 before publishing. */
                    uart_guard_txc_idle();
                }
                uint16_t batch_sum = 0;
                uint8_t h = tx_head;
                uint8_t left = len;
                while (left != 0u) {
                    uint8_t seg = ring_seg_len(h, left);
                    volatile uint8_t *tp = &s_tx_buf[h];
                    for (uint8_t i = 0; i < seg; i++) {
                        tx_state = (uint8_t)(tx_state + 97u);
                        *tp++ = tx_state;
                        batch_sum += tx_state;
                        h = (uint8_t)(h + 1u);
                        s_tx_head = h;
                    }
                    left = (uint8_t)(left - seg);
                }
                tx_head = h;
                tx_sent += len;
                tx_sum += batch_sum;
                UCSR0B |= (uint8_t)_BV(UDRIE0);
                tx_did = true;
            }
        }

        if (rx_did) {
            rx_progress = true;
        }
        if (tx_did) {
            tx_progress = true;
        }
        if (++wait_spins == 0u) {
            uint32_t now = millis();
            if (rx_got < target && !rx_timed_out) {
                if (rx_progress) {
                    rx_progress = false;
                    rx_last = now;
                } else if ((uint32_t)(now - rx_last) > IO_TIMEOUT_MS) {
                    rx_timed_out = true;
                }
            }
            if (tx_sent < target && !tx_timed_out) {
                if (tx_progress) {
                    tx_progress = false;
                    tx_last = now;
                } else if ((uint32_t)(now - tx_last) > IO_TIMEOUT_MS) {
                    tx_timed_out = true;
                }
            }
        }
    }
    if (rx_got != 0u) {
        s_rx_total += rx_got;
    }
    if (tx_sent != 0u) {
        s_tx_queued += tx_sent;
    }
    uart_flush_tx();
    uint32_t t1 = (!first) ? micros() : t0;
    uint32_t ovf, fe, pe, dor;
    snapshot_errors(&ovf, &fe, &pe, &dor);
    sendf("DONE DUPLEX %lu %lu %u %lu %u %lu %lu %lu %lu %lu\n",
          n, (unsigned long)rx_got, (unsigned)fold16(rx_sum),
          (unsigned long)tx_sent, (unsigned)fold16(tx_sum),
          (unsigned long)(t1 - t0),
          (unsigned long)ovf, (unsigned long)fe, (unsigned long)pe, (unsigned long)dor);
}

void setup(void)
{
    uart_init();
    sei();
}

void loop(void)
{
    char line[64];
    if (!read_line(line, sizeof(line), 10u)) {
        return;
    }

    char cmd[16];
    unsigned long a = 0;
    unsigned long b = 0;
    unsigned long c = 0;
    int fields = sscanf(line, "%15s %lu %lu %lu", cmd, &a, &b, &c);
    if (fields < 1) {
        sendf("ERR UNKNOWN\n");
        return;
    }

    if (strcmp(cmd, "PING") == 0 && fields >= 2) {
        handle_ping(a);
    } else if (strcmp(cmd, "RESET") == 0) {
        handle_reset();
    } else if (strcmp(cmd, "STATS") == 0) {
        handle_stats();
    } else if (strcmp(cmd, "SINK") == 0 && fields >= 2) {
        handle_sink(a);
    } else if (strcmp(cmd, "SOURCE") == 0 && fields >= 3) {
        handle_source(a, b);
    } else if (strcmp(cmd, "ECHO") == 0 && fields >= 2) {
        handle_echo(a);
    } else if (strcmp(cmd, "DUPLEX") == 0 && fields >= 4) {
        handle_duplex_independent(a, b, c);
    } else {
        sendf("ERR UNKNOWN %s\n", line);
    }
}
