/*
 * ring.h - single-producer/single-consumer byte ring buffer.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * The buffer holds SIZE - 1 bytes (one slot is reserved to tell full from
 * empty).  SIZE must be a power of two and <= 128 so that the head and tail
 * indices are single bytes and can be updated atomically on the AVR.
 * The producer alone writes head, the consumer alone writes tail; overflow
 * counts bytes the producer could not store.
 */
#ifndef BRIDGE_RING_H
#define BRIDGE_RING_H

#include <stdint.h>

typedef struct {
    uint8_t *buf;
    volatile uint8_t head;
    volatile uint8_t tail;
    volatile uint8_t overflow; /* saturating count of dropped bytes */
    uint8_t mask;              /* size - 1 */
} ring_t;

void ring_init(ring_t *r, uint8_t *storage, uint8_t size);
void ring_flush(ring_t *r);
/* Clear the pending drop count (test/portable API; firmware consumes it
 * atomically through ring_take_overflow()). */
void ring_clear_overflow(ring_t *r);
/* Return the pending overflow count and clear it in one consumer step.
 * Wrap in ATOMIC_BLOCK when the producer can run from an ISR. */
uint8_t ring_take_overflow(ring_t *r);

uint8_t ring_count(const ring_t *r);
uint8_t ring_free(const ring_t *r);

/*
 * Portable byte-copy API and reference push/pop operations.  The AVR hot
 * paths inline their SPSC ring operations for cycle cost (B02 RX ISR, B03
 * bulk copies), so these out-of-line helpers are not linked into the
 * firmware ELF (--gc-sections); they remain intentionally available for the
 * portable host tests and any non-cycle-critical caller.
 */
/* Push one byte.  Returns 1 on success, 0 if full (and counts the drop). */
uint8_t ring_push(ring_t *r, uint8_t b);
/* Pop one byte.  Returns 1 on success, 0 if empty. */
uint8_t ring_pop(ring_t *r, uint8_t *b);

/* Push up to len bytes; returns the number accepted. */
uint8_t ring_push_buf(ring_t *r, const uint8_t *src, uint8_t len);
/* Pop up to max bytes; returns the number copied. */
uint8_t ring_pop_buf(ring_t *r, uint8_t *dst, uint8_t max);

#endif /* BRIDGE_RING_H */
