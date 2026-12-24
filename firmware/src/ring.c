/*
 * ring.c - single-producer/single-consumer byte ring buffer.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 */
#include "ring.h"

void ring_init(ring_t *r, uint8_t *storage, uint8_t size)
{
    r->buf = storage;
    r->head = 0;
    r->tail = 0;
    r->overflow = 0;
    r->mask = (uint8_t)(size - 1u);
}

void ring_flush(ring_t *r)
{
    /* Consumer drops everything; the producer-owned head is left alone. */
    r->tail = r->head;
}

void ring_clear_overflow(ring_t *r)
{
    r->overflow = 0;
}

uint8_t ring_take_overflow(ring_t *r)
{
    uint8_t overflow = r->overflow;

    r->overflow = 0;
    return overflow;
}

uint8_t ring_count(const ring_t *r)
{
    return (uint8_t)((uint8_t)(r->head - r->tail) & r->mask);
}

uint8_t ring_free(const ring_t *r)
{
    return (uint8_t)(r->mask - ring_count(r));
}

/* Portable/test reference operations: see the ring.h note; the firmware
 * hot paths inline their SPSC ring access so --gc-sections omits these. */
uint8_t ring_push(ring_t *r, uint8_t b)
{
    uint8_t next = (uint8_t)((uint8_t)(r->head + 1u) & r->mask);

    if (next == r->tail) {
        if (r->overflow != 0xFFu) {
            r->overflow++;
        }
        return 0;
    }
    r->buf[r->head] = b;
    r->head = next;
    return 1;
}

uint8_t ring_pop(ring_t *r, uint8_t *b)
{
    if (r->head == r->tail) {
        return 0;
    }
    *b = r->buf[r->tail];
    r->tail = (uint8_t)((uint8_t)(r->tail + 1u) & r->mask);
    return 1;
}

uint8_t ring_push_buf(ring_t *r, const uint8_t *src, uint8_t len)
{
    uint8_t n = 0;
    uint8_t stored = 0;

    while (n < len) {
        /* Keep calling ring_push for the tail so every dropped byte is
         * counted in r->overflow; the return value is the stored count. */
        if (ring_push(r, src[n])) {
            stored++;
        }
        n++;
    }
    return stored;
}

uint8_t ring_pop_buf(ring_t *r, uint8_t *dst, uint8_t max)
{
    uint8_t n = 0;

    while (n < max) {
        if (!ring_pop(r, &dst[n])) {
            break;
        }
        n++;
    }
    return n;
}
