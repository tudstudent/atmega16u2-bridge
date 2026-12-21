/*
 * test_usb_cdc.c - native host tests for the ATmega16U2 bridge firmware.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 *
 * Exercises the portable sources compiled for the AVR: ring buffers, UART
 * baud table, mode selector, USB descriptors, standard control requests,
 * CDC ACM class requests, EP0 packetisation/ZLP rules, the bulk IN/OUT
 * packetizer and USB reset / reconfiguration behaviour.  No hardware or
 * USB analyzer is involved.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "descriptors.h"
#include "fw_config.h"
#include "mode_sel.h"
#include "ring.h"
#include "usb_cdc_proto.h"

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

static uint8_t rd(const uint8_t *p, uint16_t i)
{
    return USB_DESC_READ(p + i);
}

static uint16_t rd16(const uint8_t *p, uint16_t i)
{
    return (uint16_t)(rd(p, i) | ((uint16_t)rd(p, (uint16_t)(i + 1u)) << 8));
}

/* ------------------------------------------------------------------ */
/* Descriptors                                                         */
/* ------------------------------------------------------------------ */

static void test_descriptors(void)
{
    const uint8_t *d;
    const uint8_t *c;
    uint16_t dlen = 0;
    uint16_t clen = 0;
    uint16_t off;
    uint16_t seen_iface0 = 0;
    uint16_t seen_iface1 = 0;
    uint16_t seen_ep_notify = 0;
    uint16_t seen_ep_out = 0;
    uint16_t seen_ep_in = 0;
    uint16_t seen_func = 0;
    uint8_t acm_caps = 0;
    uint8_t union_ctrl = 0xFF;
    uint8_t union_sub = 0xFF;
    uint8_t call_iface = 0xFF;

    d = usb_desc_device(&dlen);
    CHECK(d != NULL);
    CHECK_EQ(dlen, 18);
    CHECK_EQ(dlen, USB_DESC_DEVICE_LEN);
    CHECK_EQ(rd(d, 0), 0x12);
    CHECK_EQ(rd(d, 1), 0x01);
    CHECK_EQ(rd16(d, 2), 0x0200);
    CHECK_EQ(rd(d, 4), 0x02); /* CDC */
    CHECK_EQ(rd(d, 5), 0x00);
    CHECK_EQ(rd(d, 6), 0x00);
    CHECK_EQ(rd(d, 7), USB_CDC_EP0_MPS);
    CHECK_EQ(rd16(d, 8), MSP430PROG_USB_VID);
    CHECK_EQ(rd16(d, 10), MSP430PROG_USB_PID);
    CHECK_EQ(rd16(d, 12), MSP430PROG_USB_BCD_DEVICE);
    CHECK_EQ(rd(d, 14), 1);
    CHECK_EQ(rd(d, 15), 2);
    CHECK_EQ(rd(d, 16), 3);
    CHECK_EQ(rd(d, 17), 1);

    /* Default identity is the Arduino Mega 2560 (0x2341:0x0042). */
    CHECK_EQ(MSP430PROG_USB_VID, 0x2341);
    CHECK_EQ(MSP430PROG_USB_PID, 0x0042);

    c = usb_desc_config(&clen);
    CHECK(c != NULL);
    CHECK_EQ(clen, 67);
    CHECK_EQ(clen, USB_DESC_CONFIG_LEN);
    CHECK_EQ(rd(c, 0), 0x09);
    CHECK_EQ(rd(c, 1), 0x02);
    CHECK_EQ(rd16(c, 2), 67);
    CHECK_EQ(rd(c, 4), 2);    /* bNumInterfaces */
    CHECK_EQ(rd(c, 5), 1);    /* bConfigurationValue */
    CHECK_EQ(rd(c, 6), 0);    /* iConfiguration */
    CHECK_EQ(rd(c, 7), 0x80); /* bus powered, no remote wakeup */
    CHECK_EQ(rd(c, 8), 100);  /* 200 mA */

    off = 0;
    while (off < clen) {
        uint8_t blen = rd(c, off);
        uint8_t btype = rd(c, (uint16_t)(off + 1u));
        CHECK(blen >= 2);
        CHECK((uint16_t)(off + blen) <= clen);
        if (blen < 2 || (uint16_t)(off + blen) > clen) {
            break;
        }
        if (btype == 0x04) { /* interface */
            uint8_t ifno = rd(c, (uint16_t)(off + 2u));
            CHECK_EQ(rd(c, (uint16_t)(off + 3u)), 0); /* alt 0 */
            if (ifno == 0) {
                seen_iface0 = 1;
                CHECK_EQ(blen, 9);
                CHECK_EQ(rd(c, (uint16_t)(off + 4u)), 1);    /* 1 endpoint */
                CHECK_EQ(rd(c, (uint16_t)(off + 5u)), 0x02); /* CDC control */
                CHECK_EQ(rd(c, (uint16_t)(off + 6u)), 0x02); /* ACM */
                CHECK_EQ(rd(c, (uint16_t)(off + 7u)), 0x01); /* AT commands */
                CHECK_EQ(rd(c, (uint16_t)(off + 8u)), 0);
            } else if (ifno == 1) {
                seen_iface1 = 1;
                CHECK_EQ(blen, 9);
                CHECK_EQ(rd(c, (uint16_t)(off + 4u)), 2);    /* 2 endpoints */
                CHECK_EQ(rd(c, (uint16_t)(off + 5u)), 0x0A); /* CDC data */
                CHECK_EQ(rd(c, (uint16_t)(off + 6u)), 0);
                CHECK_EQ(rd(c, (uint16_t)(off + 7u)), 0);
                CHECK_EQ(rd(c, (uint16_t)(off + 8u)), 0);
            } else {
                CHECK(0);
            }
        } else if (btype == 0x05) { /* endpoint */
            uint8_t addr = rd(c, (uint16_t)(off + 2u));
            uint8_t attr = rd(c, (uint16_t)(off + 3u));
            uint16_t mps = rd16(c, (uint16_t)(off + 4u));
            CHECK_EQ(blen, 7);
            if (addr == 0x81u) {
                seen_ep_notify = 1;
                CHECK_EQ(attr, 0x03); /* interrupt */
                CHECK_EQ(mps, 16);
                CHECK_EQ(rd(c, (uint16_t)(off + 6u)), 16); /* bInterval ms */
            } else if (addr == 0x02u) {
                seen_ep_out = 1;
                CHECK_EQ(attr, 0x02); /* bulk */
                CHECK_EQ(mps, 64);
            } else if (addr == 0x83u) {
                seen_ep_in = 1;
                CHECK_EQ(attr, 0x02); /* bulk */
                CHECK_EQ(mps, 64);
            } else {
                CHECK(0);
            }
        } else if (btype == 0x24u) { /* CDC functional */
            uint8_t subtype = rd(c, (uint16_t)(off + 2u));
            seen_func++;
            if (subtype == 0x00u) { /* header */
                CHECK_EQ(blen, 5);
                CHECK_EQ(rd16(c, (uint16_t)(off + 3u)), 0x0110);
            } else if (subtype == 0x01u) { /* call management */
                CHECK_EQ(blen, 5);
                CHECK_EQ(rd(c, (uint16_t)(off + 3u)), 0x00);
                call_iface = rd(c, (uint16_t)(off + 4u));
            } else if (subtype == 0x02u) { /* ACM */
                CHECK_EQ(blen, 4);
                acm_caps = rd(c, (uint16_t)(off + 3u));
            } else if (subtype == 0x06u) { /* union */
                CHECK_EQ(blen, 5);
                union_ctrl = rd(c, (uint16_t)(off + 3u));
                union_sub = rd(c, (uint16_t)(off + 4u));
            } else {
                CHECK(0);
            }
        } else {
            /* only config/interface/endpoint/CDC functional descriptors here */
            CHECK(off == 0 && btype == 0x02);
        }
        off = (uint16_t)(off + blen);
    }
    CHECK_EQ(off, 67);
    CHECK(seen_iface0 && seen_iface1);
    CHECK(seen_ep_notify && seen_ep_out && seen_ep_in);
    CHECK_EQ(seen_func, 4);
    CHECK_EQ(acm_caps, 0x02); /* line coding / control line state / serial state */
    CHECK_EQ(union_ctrl, 0);
    CHECK_EQ(union_sub, 1);
    CHECK_EQ(call_iface, 1);

    /* USB DPRAM budget: EP0 + EP1 + EP2 + EP3 <= 176 bytes. */
    CHECK((uint16_t)USB_CDC_EP0_MPS + USB_CDC_NOTIFY_MPS + 2u * USB_CDC_BULK_MPS <= 176u);
    CHECK_EQ(USB_CDC_NOTIFY_MPS, 16);
    CHECK_EQ(USB_CDC_BULK_MPS, 64);

    /* String descriptors. */
    {
        static const char *const names[4] = {
            "", "MSP430Prog", "MSP430Prog USB Bridge", "MSP430Prog-0001"
        };
        uint8_t idx;

        for (idx = 0; idx < 4u; idx++) {
            uint16_t slen = 0;
            const uint8_t *s = usb_desc_string(idx, &slen);
            CHECK(s != NULL);
            CHECK_EQ(rd(s, 1), 0x03);
            if (idx == 0u) {
                CHECK_EQ(slen, 4);
                CHECK_EQ(rd(s, 0), 4);
                CHECK_EQ(rd16(s, 2), 0x0409);
            } else {
                size_t n = strlen(names[idx]);
                uint16_t k;
                CHECK_EQ(slen, (uint16_t)(2u + 2u * n));
                CHECK_EQ(rd(s, 0), slen);
                for (k = 0; k < n; k++) {
                    CHECK_EQ(rd(s, (uint16_t)(2u + 2u * k)), (uint8_t)names[idx][k]);
                    CHECK_EQ(rd(s, (uint16_t)(3u + 2u * k)), 0);
                }
            }
        }
        {
            uint16_t slen = 123;
            CHECK(usb_desc_string(4, &slen) == NULL);
            CHECK_EQ(slen, 0);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Ring buffer                                                         */
/* ------------------------------------------------------------------ */

static void test_ring(void)
{
    uint8_t storage[128];
    ring_t r;
    uint8_t b;
    uint8_t i;

    ring_init(&r, storage, 8);
    CHECK_EQ(ring_count(&r), 0);
    CHECK_EQ(ring_free(&r), 7);
    for (i = 0; i < 7u; i++) {
        CHECK_EQ(ring_push(&r, (uint8_t)(0x10u + i)), 1);
    }
    CHECK_EQ(ring_count(&r), 7);
    CHECK_EQ(ring_free(&r), 0);
    CHECK_EQ(ring_push(&r, 0xEEu), 0);
    CHECK_EQ(r.overflow, 1);
    for (i = 0; i < 7u; i++) {
        CHECK_EQ(ring_pop(&r, &b), 1);
        CHECK_EQ(b, (uint8_t)(0x10u + i));
    }
    CHECK_EQ(ring_pop(&r, &b), 0);
    CHECK_EQ(ring_count(&r), 0);

    /* Wrap-around: head/tail indices cross the storage end. */
    for (i = 0; i < 5u; i++) {
        CHECK_EQ(ring_push(&r, i), 1);
    }
    for (i = 0; i < 5u; i++) {
        CHECK_EQ(ring_pop(&r, &b), 1);
        CHECK_EQ(b, i);
    }
    for (i = 0; i < 7u; i++) {
        CHECK_EQ(ring_push(&r, (uint8_t)(0xA0u + i)), 1);
    }
    CHECK(r.head < r.tail); /* wrapped */
    for (i = 0; i < 7u; i++) {
        CHECK_EQ(ring_pop(&r, &b), 1);
        CHECK_EQ(b, (uint8_t)(0xA0u + i));
    }

    /* Overflow counter saturates at 255. */
    for (i = 0; i < 7u; i++) {
        CHECK_EQ(ring_push(&r, i), 1);
    }
    for (i = 0; i < 255u; i++) {
        (void)ring_push(&r, 0x55u);
    }
    CHECK_EQ(r.overflow, 255);
    ring_clear_overflow(&r);
    CHECK_EQ(r.overflow, 0);
    ring_flush(&r);
    CHECK_EQ(ring_count(&r), 0);
    CHECK_EQ(ring_free(&r), 7);
    CHECK_EQ(ring_pop(&r, &b), 0);

    /* push_buf / pop_buf partial transfers. */
    {
        const uint8_t src[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        uint8_t dst[10] = {0};
        CHECK_EQ(ring_push_buf(&r, src, 10), 7);
        CHECK_EQ(r.overflow, 3);
        CHECK_EQ(ring_pop_buf(&r, dst, 4), 4);
        CHECK_EQ(memcmp(dst, src, 4), 0);
        CHECK_EQ(ring_push_buf(&r, src + 7, 3), 3);
        CHECK_EQ(ring_pop_buf(&r, dst, 10), 6);
        CHECK(dst[0] == 5 && dst[1] == 6 && dst[2] == 7 && dst[3] == 8 &&
              dst[4] == 9 && dst[5] == 10);
    }

    /* 128-byte storage (127 usable), interleaved producer/consumer. */
    {
        uint8_t ref[127];
        uint8_t rh = 0, rt = 0;
        uint8_t next_push = 0;
        uint8_t seed = 0x5Au;
        uint16_t k;

        ring_init(&r, storage, 128);
        CHECK_EQ(ring_free(&r), 127);
        for (k = 0; k < 1000u; k++) {
            seed = (uint8_t)(seed * 37u + 11u);
            if ((seed & 1u) && (uint8_t)(rh - rt) < 127u) {
                CHECK_EQ(ring_push(&r, next_push), 1);
                ref[rh] = next_push;
                rh = (uint8_t)((rh + 1u) & 127u);
                next_push++;
            } else if (rt != rh) {
                CHECK_EQ(ring_pop(&r, &b), 1);
                CHECK_EQ(b, ref[rt]);
                rt = (uint8_t)((rt + 1u) & 127u);
            }
            CHECK_EQ(ring_count(&r), (uint8_t)((uint8_t)(rh - rt) & 127u));
        }
        while (rt != rh) {
            CHECK_EQ(ring_pop(&r, &b), 1);
            CHECK_EQ(b, ref[rt]);
            rt = (uint8_t)((rt + 1u) & 127u);
        }
        CHECK_EQ(ring_count(&r), 0);
        CHECK_EQ(r.overflow, 0);
    }
}

/* ------------------------------------------------------------------ */
/* UART baud table                                                     */
/* ------------------------------------------------------------------ */

static long baud_actual(uint32_t baud)
{
    uint8_t u2x = 0;
    uint16_t ubrr = 0;
    long div;

    if (!mode_sel_baud_params(baud, &u2x, &ubrr)) {
        return -1;
    }
    div = u2x ? (8L * ((long)ubrr + 1L)) : (16L * ((long)ubrr + 1L));
    return (long)(MSP430PROG_F_CPU / (uint32_t)div);
}

static void test_baud_params(void)
{
    uint8_t u2x = 0xFF;
    uint16_t ubrr = 0xFFFF;

    /* Probe rate: exact 1 Mbaud with U2X=0, UBRR=0. */
    CHECK_EQ(mode_sel_baud_params(1000000UL, &u2x, &ubrr), 1);
    CHECK_EQ(u2x, 0);
    CHECK_EQ(ubrr, 0);
    CHECK_EQ(baud_actual(1000000UL), 1000000L);

    /* 57600 uses the Arduino core exception: U2X=0, UBRR=16. */
    CHECK_EQ(mode_sel_baud_params(57600UL, &u2x, &ubrr), 1);
    CHECK_EQ(u2x, 0);
    CHECK_EQ(ubrr, 16);
    CHECK_EQ(baud_actual(57600UL), 58823L);

    CHECK_EQ(mode_sel_baud_params(115200UL, &u2x, &ubrr), 1);
    CHECK_EQ(u2x, 1);
    CHECK_EQ(ubrr, 16);
    CHECK_EQ(baud_actual(115200UL), 117647L);

    CHECK_EQ(mode_sel_baud_params(230400UL, &u2x, &ubrr), 1);
    CHECK_EQ(u2x, 1);
    CHECK_EQ(ubrr, 8);
    CHECK_EQ(baud_actual(230400UL), 222222L);

    CHECK_EQ(mode_sel_baud_params(250000UL, &u2x, &ubrr), 1);
    CHECK_EQ(u2x, 1);
    CHECK_EQ(ubrr, 7);
    CHECK_EQ(baud_actual(250000UL), 250000L);

    CHECK_EQ(mode_sel_baud_params(9600UL, &u2x, &ubrr), 1);
    CHECK_EQ(u2x, 1);
    CHECK_EQ(ubrr, 207);

    CHECK_EQ(mode_sel_baud_params(19200UL, &u2x, &ubrr), 1);
    CHECK_EQ(u2x, 1);
    CHECK_EQ(ubrr, 103);

    CHECK_EQ(mode_sel_baud_params(38400UL, &u2x, &ubrr), 1);
    CHECK_EQ(u2x, 1);
    CHECK_EQ(ubrr, 51);

    /* Not UART target rates. */
    CHECK_EQ(mode_sel_baud_params(460800UL, &u2x, &ubrr), 0);
    CHECK_EQ(mode_sel_baud_params(1200UL, &u2x, &ubrr), 0);
    CHECK_EQ(mode_sel_baud_params(0UL, &u2x, &ubrr), 0);
    CHECK_EQ(mode_sel_baud_params(500000UL, &u2x, &ubrr), 0);

    /* Whitelist membership. */
    CHECK_EQ(mode_sel_baud_whitelisted(9600UL), 1);
    CHECK_EQ(mode_sel_baud_whitelisted(19200UL), 1);
    CHECK_EQ(mode_sel_baud_whitelisted(38400UL), 1);
    CHECK_EQ(mode_sel_baud_whitelisted(57600UL), 1);
    CHECK_EQ(mode_sel_baud_whitelisted(115200UL), 1);
    CHECK_EQ(mode_sel_baud_whitelisted(230400UL), 1);
    CHECK_EQ(mode_sel_baud_whitelisted(250000UL), 1);
    CHECK_EQ(mode_sel_baud_whitelisted(1200UL), 0);
    CHECK_EQ(mode_sel_baud_whitelisted(460800UL), 0);
    CHECK_EQ(mode_sel_baud_whitelisted(500000UL), 0);
    CHECK_EQ(mode_sel_baud_whitelisted(1000000UL), 0);
    CHECK_EQ(mode_sel_baud_whitelisted(0UL), 0);
}

/* ------------------------------------------------------------------ */
/* Mode selector (pure logic)                                          */
/* ------------------------------------------------------------------ */

static void test_mode_selector(void)
{
    mode_sel_t m;

    mode_sel_init(&m);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 0);
    m.uart_dirty = 0;

    /* DTR without a fresh coding: stays in probe mode, PD7 stays high. */
    mode_sel_on_control_line(&m, 1, 1);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.uart_dirty, 0);
    CHECK_EQ(m.uart_baud, 1000000UL);
    mode_sel_on_control_line(&m, 0, 0);

    /* OpenOCD: 460800 is virtual; DTR/RTS never leave probe mode. */
    mode_sel_on_line_coding(&m, 460800UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.uart_dirty, 0);
    mode_sel_on_control_line(&m, 1, 1);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.dtr_out_high, 1);
    mode_sel_on_control_line(&m, 0, 1);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.dtr_out_high, 1);
    mode_sel_tick(&m, 60000);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    mode_sel_on_control_line(&m, 0, 0);

    /* 115200 + DTR edge enters bootloader pass-through and pulses reset. */
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.coding_valid, 1);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.uart_dirty, 0);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 0);
    m.uart_dirty = 0;

    /* RTS alone is stored but has no effect. */
    mode_sel_on_control_line(&m, 1, 1);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.dtr_out_high, 0);
    CHECK_EQ(m.uart_dirty, 0);

    /* Activity extends the pass-through window. */
    mode_sel_tick(&m, 4000);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    mode_sel_activity(&m);
    CHECK_EQ(m.idle_ms, 0);
    mode_sel_tick(&m, 4999);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    mode_sel_tick(&m, 1);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 0);
    m.uart_dirty = 0;

    /*
     * DTR is still logically asserted after the timeout.  A fresh 115200
     * coding therefore re-enters pass-through immediately; deasserting DTR
     * exits again and clears coding_valid.
     */
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.dtr_out_high, 0);
    m.uart_dirty = 0;
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 0);
    m.uart_dirty = 0;
    /* Stale coding + DTR edge must not re-enter without a fresh coding. */
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.dtr_out_high, 1);
    mode_sel_on_control_line(&m, 0, 0);
    /* Fresh coding, then DTR edge: enters. */
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.coding_valid, 1);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.dtr_out_high, 0);
    m.uart_dirty = 0;
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.coding_valid, 0);
    m.uart_dirty = 0;

    /* Host order: DTR asserted first, line coding set afterwards. */
    mode_sel_on_control_line(&m, 1, 1);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.dtr_out_high, 1);
    mode_sel_on_line_coding(&m, 57600UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 57600UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 0);
    m.uart_dirty = 0;

    /* In pass-through, another whitelisted baud retunes without reset. */
    mode_sel_on_line_coding(&m, 38400UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 38400UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 0);
    m.uart_dirty = 0;
    mode_sel_on_line_coding(&m, 38400UL, 0, 0, 8);
    CHECK_EQ(m.uart_dirty, 0);

    /* Probe rates kick the bridge back to probe mode even with DTR held. */
    mode_sel_on_line_coding(&m, 460800UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 0);
    m.uart_dirty = 0;
    mode_sel_tick(&m, 10000);
    CHECK_EQ(m.mode, MODE_PROBE);

    /* While DTR is still held, a fresh whitelisted coding re-enters. */
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.dtr_out_high, 0);
    CHECK_EQ(m.uart_baud, 115200UL);
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    m.uart_dirty = 0;

    /* OpenOCD after an upload: stale 115200 + DTR edge must stay probe. */
    CHECK_EQ(m.coding_valid, 0);
    mode_sel_on_control_line(&m, 1, 1);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.dtr_out_high, 1);
    mode_sel_on_line_coding(&m, 460800UL, 0, 1, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.dtr_out_high, 1);
    mode_sel_on_control_line(&m, 0, 0);

    /* 1200-baud touch: maintenance entry at the 115200 bootloader rate. */
    mode_sel_on_line_coding(&m, 1200UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_dirty, 0);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 0);
    m.uart_dirty = 0;
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_dirty, 0);
    mode_sel_on_line_coding(&m, 250000UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 250000UL);
    CHECK_EQ(m.uart_dirty, 1);
    m.uart_dirty = 0;
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.dtr_out_high, 1);

    /* Non-8N1 framing is never eligible for pass-through. */
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 7); /* 7 data bits */
    CHECK_EQ(m.mode, MODE_PROBE);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.dtr_out_high, 1);
    mode_sel_on_control_line(&m, 0, 0);

    mode_sel_on_line_coding(&m, 115200UL, 0, 2, 8); /* even parity */
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    mode_sel_on_control_line(&m, 0, 0);

    mode_sel_on_line_coding(&m, 115200UL, 2, 0, 8); /* 2 stop bits */
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.dtr_out_high, 1);
    mode_sel_on_control_line(&m, 0, 0);

    /* 8N1 at the same baud now works because a fresh coding arrived. */
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
}

/* ------------------------------------------------------------------ */
/* Protocol helpers                                                    */
/* ------------------------------------------------------------------ */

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

static void make_coding(uint8_t out[7], uint32_t baud, uint8_t stop,
                        uint8_t parity, uint8_t bits)
{
    out[0] = (uint8_t)(baud & 0xFFu);
    out[1] = (uint8_t)((baud >> 8) & 0xFFu);
    out[2] = (uint8_t)((baud >> 16) & 0xFFu);
    out[3] = (uint8_t)((baud >> 24) & 0xFFu);
    out[4] = stop;
    out[5] = parity;
    out[6] = bits;
}

/* Drain DATA_IN packets while the protocol is in DATA_IN. */
static int drain_in(usb_cdc_t *u, uint8_t *out, int max, int *packets,
                    int *last_len)
{
    uint8_t buf[16];
    uint8_t len = 0;
    int total = 0;
    int pk = 0;
    int ll = 0;

    while (u->ep0_state == EP0_STATE_DATA_IN && pk < 64) {
        if (!usb_cdc_ep0_next_in(u, buf, &len)) {
            return -1;
        }
        if (total + (int)len > max) {
            return -1;
        }
        memcpy(out + total, buf, len);
        total += (int)len;
        pk++;
        ll = (int)len;
    }
    if (packets) {
        *packets = pk;
    }
    if (last_len) {
        *last_len = ll;
    }
    return total;
}

/* Complete a device-to-host control transfer (data stage + status stage). */
static int ctrl_in(usb_cdc_t *u, uint8_t bm, uint8_t req, uint16_t value,
                   uint16_t index, uint16_t wlength, uint8_t *out, int max,
                   int *packets, int *last_len, int *stalled)
{
    uint8_t s[8];
    uint8_t buf[16];
    uint8_t len = 0;
    uint8_t zero = 0;
    int total;

    setup_pkt(s, bm, req, value, index, wlength);
    usb_cdc_setup(u, s);
    if (packets) {
        *packets = 0;
    }
    if (last_len) {
        *last_len = 0;
    }
    *stalled = (u->ep0_state == EP0_STATE_STALL) ? 1 : 0;
    if (*stalled) {
        return -1;
    }
    total = drain_in(u, out, max, packets, last_len);
    if (total < 0) {
        *stalled = 1;
        return -1;
    }
    if (u->ep0_state == EP0_STATE_STATUS_IN) {
        if (!usb_cdc_ep0_next_in(u, buf, &len) || len != 0) {
            *stalled = 1;
            return -1;
        }
        if (u->ep0_state != EP0_STATE_IDLE) {
            *stalled = 1;
            return -1;
        }
    } else if (u->ep0_state == EP0_STATE_STATUS_OUT) {
        usb_cdc_ep0_out(u, &zero, 0);
        if (u->ep0_state != EP0_STATE_IDLE) {
            *stalled = 1;
            return -1;
        }
    } else if (u->ep0_state != EP0_STATE_IDLE) {
        *stalled = 1;
        return -1;
    }
    return total;
}

/* Complete a host-to-device request with no data stage. */
static int ctrl_nodata(usb_cdc_t *u, uint8_t bm, uint8_t req, uint16_t value,
                       uint16_t index, uint16_t wlength, int *stalled)
{
    uint8_t s[8];
    uint8_t buf[16];
    uint8_t len = 1;

    setup_pkt(s, bm, req, value, index, wlength);
    usb_cdc_setup(u, s);
    *stalled = (u->ep0_state == EP0_STATE_STALL) ? 1 : 0;
    if (*stalled) {
        return 0;
    }
    if (u->ep0_state != EP0_STATE_STATUS_IN) {
        *stalled = 1;
        return 0;
    }
    if (!usb_cdc_ep0_next_in(u, buf, &len) || len != 0 ||
        u->ep0_state != EP0_STATE_IDLE) {
        *stalled = 1;
        return 0;
    }
    return 1;
}

static int set_line_coding(usb_cdc_t *u, const uint8_t coding[7])
{
    uint8_t s[8];
    uint8_t buf[16];
    uint8_t len = 1;

    setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
    usb_cdc_setup(u, s);
    if (u->ep0_state != EP0_STATE_DATA_OUT) {
        return -1;
    }
    usb_cdc_ep0_out(u, coding, 7);
    if (u->ep0_state != EP0_STATE_STATUS_IN) {
        return -1;
    }
    if (!usb_cdc_ep0_next_in(u, buf, &len) || len != 0 ||
        u->ep0_state != EP0_STATE_IDLE) {
        return -1;
    }
    return 1;
}

static int set_control_line(usb_cdc_t *u, uint16_t value)
{
    int stalled = 0;
    int ok = ctrl_nodata(u, 0x21, CDC_REQ_SET_CONTROL_LINE_STATE, value, 0, 0,
                         &stalled);
    return (ok && !stalled) ? 1 : -1;
}

static void configure_device(usb_cdc_t *u)
{
    int stalled = 0;
    CHECK_EQ(ctrl_nodata(u, 0x00, USB_REQ_SET_CONFIGURATION, 1, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u->configured, 1);
    CHECK_EQ(u->config_value, 1);
}

/* ------------------------------------------------------------------ */
/* Standard control requests                                           */
/* ------------------------------------------------------------------ */

static void test_standard_requests(void)
{
    usb_cdc_t u;
    uint8_t out[128];
    int pk = 0;
    int ll = 0;
    int stalled = 0;
    int n;

    usb_cdc_init(&u);
    CHECK_EQ(u.address, 0);
    CHECK_EQ(u.configured, 0);
    CHECK_EQ(u.config_value, 0);
    CHECK_EQ(u.ep0_state, EP0_STATE_IDLE);
    CHECK_EQ(u.line_coding[0], 0x40);
    CHECK_EQ(u.line_coding[1], 0x42);
    CHECK_EQ(u.line_coding[2], 0x0F);
    CHECK_EQ(u.line_coding[3], 0x00);
    CHECK_EQ(u.line_coding[4], 0);
    CHECK_EQ(u.line_coding[5], 0);
    CHECK_EQ(u.line_coding[6], 8);

    /* GET_DESCRIPTOR device, 18 bytes over 16-byte EP0: 16 + 2. */
    memset(out, 0, sizeof(out));
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 64, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 18);
    CHECK_EQ(pk, 2);
    CHECK_EQ(ll, 2);
    CHECK_EQ(out[0], 0x12);
    CHECK_EQ(out[1], 0x01);
    CHECK_EQ(out[7], USB_CDC_EP0_MPS);
    CHECK_EQ(out[8], 0x41);
    CHECK_EQ(out[9], 0x23);
    CHECK_EQ(out[10], 0x42);
    CHECK_EQ(out[11], 0x00);

    /* wLength shorter than the descriptor: truncated reply. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 8, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 8);
    CHECK_EQ(pk, 1);
    CHECK_EQ(ll, 8);
    CHECK_EQ(out[0], 0x12);

    /* wLength == 0: no data stage, only the status IN ZLP. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 0, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 0);
    CHECK_EQ(pk, 0);

    /* GET_DESCRIPTOR configuration: 67 bytes -> 16+16+16+16+3. */
    memset(out, 0, sizeof(out));
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0200, 0, 255, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 67);
    CHECK_EQ(pk, 5);
    CHECK_EQ(ll, 3);
    CHECK_EQ(out[0], 9);
    CHECK_EQ(out[1], 2);
    CHECK_EQ(out[2], 67);
    CHECK_EQ(out[4], 2);

    /* wLength exactly 64: four full packets, no ZLP (host asked 64). */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0200, 0, 64, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 64);
    CHECK_EQ(pk, 4);
    CHECK_EQ(ll, 16);

    /* wLength 80: reply 67 ends in a 3-byte short packet, no ZLP. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0200, 0, 80, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 67);
    CHECK_EQ(pk, 5);
    CHECK_EQ(ll, 3);

    /*
     * Serial string is 32 bytes = exactly 2 * EP0 MPS.  With wLength 64 a
     * terminating ZLP is required (16, 16, 0); with wLength 32 it is not
     * (16, 16) because the host already received all requested bytes.
     */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0303, 0x0409, 64, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 32);
    CHECK_EQ(pk, 3);
    CHECK_EQ(ll, 0); /* terminating ZLP */
    CHECK_EQ(out[0], 0x20);
    CHECK_EQ(out[1], 0x03);
    CHECK_EQ(out[2], 'M');
    CHECK_EQ(out[3], 0x00);

    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0303, 0x0409, 32, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 32);
    CHECK_EQ(pk, 2);
    CHECK_EQ(ll, 16);

    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0303, 0x0409, 100, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 32);
    CHECK_EQ(pk, 3);
    CHECK_EQ(ll, 0);

    /* Product string (44 bytes) and manufacturer string (22 bytes). */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0302, 0x0409, 255, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 44);
    CHECK_EQ(pk, 3);
    CHECK_EQ(ll, 12);

    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0301, 0x0409, 255, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 22);
    CHECK_EQ(pk, 2);
    CHECK_EQ(ll, 6);

    /* LANGID string 0 must use wIndex 0. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0300, 0, 64, out,
                (int)sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 4);
    CHECK_EQ(out[2], 0x09);
    CHECK_EQ(out[3], 0x04);

    /* Invalid GET_DESCRIPTOR variants stall. */
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0101, 0, 18, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0201, 0, 255, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0600, 0, 10, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0700, 0, 9, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0304, 0x0409, 64, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0301, 0, 64, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0300, 0x0409, 4, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 1, 18, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    /* A new SETUP recovers from a stall. */
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18, out, sizeof(out), &pk, &ll, &stalled), 18);
    CHECK_EQ(stalled, 0);

    /* SET_DESCRIPTOR / SYNCH_FRAME / vendor requests stall. */
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_SET_DESCRIPTOR, 0x0100, 0, 18, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_SYNCH_FRAME, 0, 0x81, 2, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0xC0, 0x01, 0, 0, 4, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x40, 0x01, 0, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);

    /* SET_ADDRESS: applied only when the status IN ZLP is generated. */
    setup_pkt(u.setup, 0x00, USB_REQ_SET_ADDRESS, 0x002A, 0, 0);
    usb_cdc_setup(&u, u.setup);
    CHECK_EQ(u.ep0_state, EP0_STATE_STATUS_IN);
    CHECK_EQ(u.address, 0);
    CHECK_EQ(u.address_changed, 0);
    {
        uint8_t len = 0xAA;
        uint8_t pkt[16];
        CHECK_EQ(usb_cdc_ep0_next_in(&u, pkt, &len), 1); /* status ZLP */
        CHECK_EQ(len, 0);
        CHECK_EQ(u.address, 0x2A);
        CHECK_EQ(u.address_changed, 1);
        CHECK_EQ(u.ep0_state, EP0_STATE_IDLE);
    }
    u.address_changed = 0;

    /* SET_ADDRESS validation. */
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_ADDRESS, 0x0080, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_ADDRESS, 0x0005, 1, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_ADDRESS, 0x0005, 0, 1, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x80, USB_REQ_SET_ADDRESS, 0x0005, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(u.address, 0x2A);
    CHECK_EQ(u.address_changed, 0);
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_ADDRESS, 0x0000, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.address, 0x00);
    u.address_changed = 0;

    /* GET_CONFIGURATION default 0. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_CONFIGURATION, 0, 0, 1, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 1);
    CHECK_EQ(out[0], 0);

    /* SET_CONFIGURATION(1). */
    {
        uint8_t gen = u.config_generation;
        uint8_t seq = u.data_flush_seq;
        CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 1, 0, 0, &stalled), 1);
        CHECK_EQ(stalled, 0);
        CHECK_EQ(u.configured, 1);
        CHECK_EQ(u.config_value, 1);
        CHECK_EQ(u.config_generation, (uint8_t)(gen + 1u));
        CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
        n = ctrl_in(&u, 0x80, USB_REQ_GET_CONFIGURATION, 0, 0, 1, out, sizeof(out), &pk, &ll, &stalled);
        CHECK_EQ(n, 1);
        CHECK_EQ(out[0], 1);
    }

    /* Invalid SET_CONFIGURATION values/fields. */
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 2, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 1, 1, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 1, 0, 1, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x80, USB_REQ_SET_CONFIGURATION, 1, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(u.configured, 1);
    CHECK_EQ(u.config_value, 1);

    /* SET_CONFIGURATION(0) deconfigures. */
    {
        uint8_t gen = u.config_generation;
        uint8_t seq = u.data_flush_seq;
        CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 0, 0, 0, &stalled), 1);
        CHECK_EQ(stalled, 0);
        CHECK_EQ(u.configured, 0);
        CHECK_EQ(u.config_value, 0);
        CHECK_EQ(u.config_generation, (uint8_t)(gen + 1u));
        CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
    }
    configure_device(&u);

    /* GET_STATUS device / interface / endpoint. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_STATUS, 0, 0, 2, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 2);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 0);
    n = ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 0, 2, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 2);
    n = ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 1, 2, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 2);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 2, 2, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_STATUS, 0, 0, 1, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_STATUS, 1, 0, 2, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_STATUS, 0, 1, 2, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x81, 2, out, sizeof(out), &pk, &ll, &stalled), 2);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x02, 2, out, sizeof(out), &pk, &ll, &stalled), 2);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x83, 2, out, sizeof(out), &pk, &ll, &stalled), 2);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x00, 2, out, sizeof(out), &pk, &ll, &stalled), 2);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x80, 2, out, sizeof(out), &pk, &ll, &stalled), 2);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x04, 2, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x84, 2, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x01, 2, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x83, USB_REQ_GET_STATUS, 0, 0x81, 2, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);

    /* SET_FEATURE / CLEAR_FEATURE endpoint halt. */
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x83, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[3], 1);
    n = ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x83, 2, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(n, 2);
    CHECK_EQ(out[0], 1);
    CHECK_EQ(out[1], 0);
    /* Halting one endpoint does not affect the others. */
    n = ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x02, 2, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 0, 0x83, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[3], 0);
    n = ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x83, 2, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x81, 0, &stalled), 1);
    CHECK_EQ(u.ep_halt[1], 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x02, 0, &stalled), 1);
    CHECK_EQ(u.ep_halt[2], 1);
    /* Invalid halt requests. */
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x00, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x80, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x04, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 1, 0x81, 0, &stalled), 0); /* not ENDPOINT_HALT */
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x81, 1, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_FEATURE, 1, 0, 0, &stalled), 0); /* remote wakeup not advertised */
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x01, USB_REQ_SET_FEATURE, 0, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    /* SET_CONFIGURATION clears halt state. */
    configure_device(&u);
    CHECK_EQ(u.ep_halt[1], 0);
    CHECK_EQ(u.ep_halt[2], 0);
    CHECK_EQ(u.ep_halt[3], 0);

    /* GET_INTERFACE / SET_INTERFACE. */
    n = ctrl_in(&u, 0x81, USB_REQ_GET_INTERFACE, 0, 0, 1, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 1);
    CHECK_EQ(out[0], 0);
    n = ctrl_in(&u, 0x81, USB_REQ_GET_INTERFACE, 0, 1, 1, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 1);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_INTERFACE, 0, 2, 1, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_INTERFACE, 1, 0, 1, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x01, USB_REQ_SET_INTERFACE, 0, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(ctrl_nodata(&u, 0x01, USB_REQ_SET_INTERFACE, 0, 1, 0, &stalled), 1);
    CHECK_EQ(ctrl_nodata(&u, 0x01, USB_REQ_SET_INTERFACE, 1, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x01, USB_REQ_SET_INTERFACE, 0, 2, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x01, USB_REQ_SET_INTERFACE, 0, 0, 1, &stalled), 0);
    CHECK_EQ(stalled, 1);

    /* A new SETUP aborts a control IN data stage in progress. */
    setup_pkt(u.setup, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0200, 0, 255);
    usb_cdc_setup(&u, u.setup);
    CHECK_EQ(u.ep0_state, EP0_STATE_DATA_IN);
    {
        uint8_t pkt[16];
        uint8_t len = 0;
        CHECK_EQ(usb_cdc_ep0_next_in(&u, pkt, &len), 1);
        CHECK_EQ(len, 16);
        CHECK_EQ(u.in_sent, 16);
        /* Issue SET_ADDRESS in the middle; the old transfer is discarded. */
        CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_ADDRESS, 9, 0, 0, &stalled), 1);
        CHECK_EQ(stalled, 0);
        CHECK_EQ(u.address, 9);
        CHECK_EQ(u.ep0_state, EP0_STATE_IDLE);
        CHECK_EQ(u.in_sent, 0);
        CHECK_EQ(u.in_total, 0);
        u.address_changed = 0;
    }

    /* A SET_ADDRESS whose status stage is aborted by a new SETUP must not
     * apply its address during the new transfer. */
    setup_pkt(u.setup, 0x00, USB_REQ_SET_ADDRESS, 0x0033, 0, 0);
    usb_cdc_setup(&u, u.setup);
    CHECK_EQ(u.address, 9);
    CHECK_EQ(u.ep0_state, EP0_STATE_STATUS_IN);
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18, out,
                sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 18);
    CHECK_EQ(u.address, 9); /* aborted SET_ADDRESS(0x33) was not applied */
    CHECK_EQ(u.address_changed, 0);
}

/* ------------------------------------------------------------------ */
/* CDC class requests                                                  */
/* ------------------------------------------------------------------ */

static void test_cdc_requests(void)
{
    usb_cdc_t u;
    uint8_t out[64];
    uint8_t coding[7];
    int pk = 0;
    int ll = 0;
    int stalled = 0;
    int n;

    usb_cdc_init(&u);

    /* GET_LINE_CODING default: 1,000,000 8N1 as seven wire bytes. */
    memset(out, 0, sizeof(out));
    n = ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 7);
    CHECK_EQ(pk, 1);
    CHECK_EQ(ll, 7);
    CHECK_EQ(out[0], 0x40);
    CHECK_EQ(out[1], 0x42);
    CHECK_EQ(out[2], 0x0F);
    CHECK_EQ(out[3], 0x00);
    CHECK_EQ(out[4], 0);
    CHECK_EQ(out[5], 0);
    CHECK_EQ(out[6], 8);

    /* wLength shorter than 7 truncates the reply. */
    n = ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 4, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 4);
    CHECK_EQ(pk, 1);

    /* wLength 0: only the status IN ZLP. */
    n = ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 0, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 0);
    CHECK_EQ(pk, 0);

    /* GET_LINE_CODING validation. */
    CHECK_EQ(ctrl_in(&u, 0x21, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 1, 7, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 1, 0, 7, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0xA2, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out, sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);

    /* SET_LINE_CODING 115200 8N1 stores the wire bytes and arms pass-through. */
    make_coding(coding, 115200UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
    CHECK_EQ(u.mode.coding_valid, 1);
    CHECK_EQ(u.mode.coding_baud, 115200UL);
    CHECK_EQ(u.mode.coding_8n1, 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE); /* DTR still deasserted */
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    n = ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(n, 7);
    CHECK_EQ(memcmp(out, coding, 7), 0);

    /* Zero baud is accepted and harmless (virtual line coding). */
    make_coding(coding, 0UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.coding_baud, 0UL);
    CHECK_EQ(u.mode.coding_valid, 0); /* non-whitelisted coding resets probe entry */

    /* All allowed framing field values are accepted. */
    {
        static const uint8_t stops[3] = {0, 1, 2};
        static const uint8_t parities[5] = {0, 2, 4, 1, 3};
        static const uint8_t bits[5] = {5, 6, 7, 8, 16};
        uint8_t i;
        for (i = 0; i < 5u; i++) {
            make_coding(coding, 9600UL, stops[i % 3u], parities[i], bits[i]);
            CHECK_EQ(set_line_coding(&u, coding), 1);
            CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
        }
    }

    /* Invalid line coding payloads stall and do not change stored coding. */
    make_coding(coding, 115200UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    {
        uint8_t bad[7];
        memcpy(bad, coding, 7);
        bad[4] = 3; /* invalid stop bits */
        CHECK_EQ(set_line_coding(&u, bad), -1);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
        bad[4] = 0;
        bad[5] = 5; /* invalid parity */
        CHECK_EQ(set_line_coding(&u, bad), -1);
        CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
        bad[5] = 0;
        bad[6] = 9; /* invalid data bits */
        CHECK_EQ(set_line_coding(&u, bad), -1);
        CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
        bad[6] = 0;
        CHECK_EQ(set_line_coding(&u, bad), -1);
        CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
        bad[6] = 4;
        CHECK_EQ(set_line_coding(&u, bad), -1);
        CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
    }

    /* SET_LINE_CODING setup validation: length, direction, interface, value. */
    {
        uint8_t s[8];
        setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 6);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 8);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        setup_pkt(s, 0xA1, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        setup_pkt(s, 0x20, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 1, 7);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 1, 0, 7);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
    }

    /* SET_LINE_CODING data stage errors. */
    {
        uint8_t s[8];
        uint8_t partial[7] = {0};

        /* Zero-length data stage (OUT ZLP). */
        setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_DATA_OUT);
        usb_cdc_ep0_out(&u, partial, 0);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);

        /* Short packet (5 of 7 bytes). */
        setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
        usb_cdc_setup(&u, s);
        usb_cdc_ep0_out(&u, partial, 5);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);

        /* Oversized data stage (8 bytes). */
        setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
        usb_cdc_setup(&u, s);
        usb_cdc_ep0_out(&u, partial, 8);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);

        /* New SETUP while waiting for the data stage aborts it. */
        setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_DATA_OUT);
        CHECK_EQ(ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out,
                         sizeof(out), &pk, &ll, &stalled), 7);
        CHECK_EQ(stalled, 0);
        CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);

        /* Unexpected OUT during a control read status stage stalls. */
        setup_pkt(s, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18);
        usb_cdc_setup(&u, s);
        {
            uint8_t pkt[16];
            uint8_t len = 0;
            CHECK_EQ(usb_cdc_ep0_next_in(&u, pkt, &len), 1);
            CHECK_EQ(len, 16);
            CHECK_EQ(usb_cdc_ep0_next_in(&u, pkt, &len), 1);
            CHECK_EQ(len, 2);
        }
        CHECK_EQ(u.ep0_state, EP0_STATE_STATUS_OUT);
        partial[0] = 0x55;
        usb_cdc_ep0_out(&u, partial, 1);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
    }

    /* SET_CONTROL_LINE_STATE at probe coding: stored only, no reset pulse. */
    usb_cdc_init(&u);
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.control_line_state, 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(set_control_line(&u, 2), 1); /* RTS only */
    CHECK_EQ(u.control_line_state, 2);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(set_control_line(&u, 3), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);

    /* 115200 coding + DTR assertion enters bootloader pass-through. */
    CHECK_EQ(set_control_line(&u, 0), 1); /* DTR deasserted before coding */
    make_coding(coding, 115200UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.coding_valid, 1);
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    CHECK_EQ(u.mode.uart_dirty, 1);
    CHECK_EQ(u.mode.dtr_out_high, 0);
    CHECK_EQ(u.control_line_state, 1);

    /* DTR deassert returns to probe mode. */
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);

    /* Invalid SET_CONTROL_LINE_STATE fields stall. */
    {
        uint8_t s[8];
        setup_pkt(s, 0x21, CDC_REQ_SET_CONTROL_LINE_STATE, 4, 0, 0);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        setup_pkt(s, 0x21, CDC_REQ_SET_CONTROL_LINE_STATE, 0x100, 0, 0);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        setup_pkt(s, 0x21, CDC_REQ_SET_CONTROL_LINE_STATE, 1, 0, 1);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        setup_pkt(s, 0xA1, CDC_REQ_SET_CONTROL_LINE_STATE, 1, 0, 0);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        setup_pkt(s, 0x21, CDC_REQ_SET_CONTROL_LINE_STATE, 1, 1, 0);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        CHECK_EQ(u.mode.mode, MODE_PROBE);
        CHECK_EQ(u.mode.dtr_out_high, 1);
    }

    /* Unsupported / unadvertised CDC class requests stall. */
    {
        static const uint8_t reqs[] = {
            CDC_REQ_SEND_BREAK, 0x00u, 0x01u, 0x02u, 0x03u, 0x04u, 0x10u, 0x7Fu
        };
        uint8_t i;
        for (i = 0; i < (uint8_t)sizeof(reqs); i++) {
            uint8_t s[8];
            setup_pkt(s, 0x21, reqs[i], 0, 0, 0);
            usb_cdc_setup(&u, s);
            CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        }
        setup_pkt(u.setup, 0xA1, 0x01, 0, 0, 0);
        usb_cdc_setup(&u, u.setup);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
    }

    /* SERIAL_STATE notification (10 bytes) reflects latched error bits. */
    {
        uint8_t nbuf[10];
        usb_cdc_init(&u);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 0);
        usb_cdc_report_error(&u, CDC_SERIAL_STATE_FRAMING | CDC_SERIAL_STATE_OVERRUN);
        CHECK_EQ(u.notify_pending, 1);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
        CHECK_EQ(nbuf[0], 0xA1);
        CHECK_EQ(nbuf[1], 0x20);
        CHECK_EQ(nbuf[2], 0);
        CHECK_EQ(nbuf[3], 0);
        CHECK_EQ(nbuf[4], 0);
        CHECK_EQ(nbuf[5], 0);
        CHECK_EQ(nbuf[6], 2);
        CHECK_EQ(nbuf[7], 0);
        CHECK_EQ(nbuf[8], 0x53); /* DCD | DSR | Framing | OverRun */
        CHECK_EQ(nbuf[9], 0x00);
        CHECK_EQ(u.notify_pending, 0);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 0);
        usb_cdc_report_error(&u, CDC_SERIAL_STATE_PARITY);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
        CHECK_EQ(nbuf[8], 0x23); /* DCD | DSR | Parity */
        CHECK_EQ(nbuf[9], 0x00);
    }
}

/* ------------------------------------------------------------------ */
/* Bulk packetizer / ZLP behaviour                                     */
/* ------------------------------------------------------------------ */

static void test_bulk_path(void)
{
    usb_cdc_t u;
    uint8_t storage[128];
    ring_t rx;
    uint8_t buf[64];
    uint8_t i;
    uint8_t len = 0;

    ring_init(&rx, storage, 128);
    usb_cdc_init(&u);

    /* Not configured: nothing is planned or accepted. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_out_plan(&u, 127, 10), CDC_OUT_RECYCLE);

    configure_device(&u);

    /* Empty ring: nothing to send. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0, &len), CDC_IN_NONE);

    /* Partial packet waits for the flush timer, then flushes as a short packet. */
    for (i = 0; i < 10u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x20u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, &len), CDC_IN_NONE);
    if (MSP430PROG_IN_FLUSH_MS > 1u) {
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, (uint16_t)(1000 + MSP430PROG_IN_FLUSH_MS - 1u), &len), CDC_IN_NONE);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, (uint16_t)(1000 + MSP430PROG_IN_FLUSH_MS), &len), CDC_IN_DATA);
    CHECK_EQ(len, 10);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 10);
    CHECK_EQ(buf[0], 0x20);
    CHECK_EQ(buf[9], 0x29);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1010, &len), CDC_IN_NONE);

    /* Exactly 64 bytes: full packet, then a ZLP terminates the transfer. */
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2000, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    CHECK_EQ(buf[0], 0);
    CHECK_EQ(buf[63], 63);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2000, &len), CDC_IN_ZLP);
    CHECK_EQ(len, 0);
    usb_cdc_in_sent(&u, 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2000, &len), CDC_IN_NONE);

    /* 64 + 10 bytes: full packet, then the short packet terminates; no ZLP. */
    for (i = 0; i < 74u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, &len), CDC_IN_DATA);
    CHECK_EQ(len, 10); /* immediate: zlp_due forces the short packet out */
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 10);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, &len), CDC_IN_NONE);

    /* Two full packets followed by a short tail: 64, 64, then 4 (no ZLP). */
    for (i = 0; i < 127u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 4000, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    for (i = 0; i < 5u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x80u + i)), 1);
    }
    CHECK_EQ(ring_count(&rx), 68);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 4000, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 4000, &len), CDC_IN_DATA);
    CHECK_EQ(len, 4);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 4000, &len), CDC_IN_NONE);

    /* 127 bytes (ring capacity): 64, 63 (full packet then short timeout). */
    for (i = 0; i < 127u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 5000, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    /* 63 bytes remain; zlp_due is set so they flush immediately. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 5000, &len), CDC_IN_DATA);
    CHECK_EQ(len, 63);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 5000, &len), CDC_IN_NONE);

    /* Ring full: the 128th byte is dropped and counted, never silent. */
    ring_flush(&rx);
    ring_clear_overflow(&rx);
    usb_cdc_data_reset(&u);
    for (i = 0; i < 127u; i++) {
        CHECK_EQ(ring_push(&rx, 0x11u), 1);
    }
    CHECK_EQ(ring_push(&rx, 0x22u), 0);
    CHECK_EQ(rx.overflow, 1);
    ring_flush(&rx);
    CHECK_EQ(ring_count(&rx), 0);
    usb_cdc_data_reset(&u);

    /* 16-bit millisecond wrap-around while a partial packet waits. */
    CHECK_EQ(ring_push(&rx, 0x77u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFF0u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFF1u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0005u, &len), CDC_IN_NONE);

    /* 63 bytes followed by no more data flushes as a short packet on timer. */
    usb_cdc_data_reset(&u);
    for (i = 0; i < 63u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 100, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, (uint16_t)(100 + MSP430PROG_IN_FLUSH_MS), &len), CDC_IN_DATA);
    CHECK_EQ(len, 63);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);

    /* 64 + ZLP, then fresh data starts a new partial transfer. */
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 200, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 200, &len), CDC_IN_ZLP);
    usb_cdc_in_sent(&u, 0);
    for (i = 0; i < 3u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x30u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 300, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, (uint16_t)(300 + MSP430PROG_IN_FLUSH_MS), &len), CDC_IN_DATA);
    CHECK_EQ(len, 3);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);

    /* Bulk OUT plan: ZLP / oversize recycle, backpressure, accept. */
    CHECK_EQ(usb_cdc_out_plan(&u, 127, 0), CDC_OUT_RECYCLE);
    CHECK_EQ(usb_cdc_out_plan(&u, 127, 65), CDC_OUT_RECYCLE);
    CHECK_EQ(usb_cdc_out_plan(&u, 127, 255), CDC_OUT_RECYCLE);
    CHECK_EQ(usb_cdc_out_plan(&u, 63, 64), CDC_OUT_BACKPRESSURE);
    CHECK_EQ(usb_cdc_out_plan(&u, 0, 1), CDC_OUT_BACKPRESSURE);
    CHECK_EQ(usb_cdc_out_plan(&u, 64, 64), CDC_OUT_ACCEPT);
    CHECK_EQ(usb_cdc_out_plan(&u, 127, 1), CDC_OUT_ACCEPT);

    /* Bulk OUT activity keeps bootloader pass-through alive. */
    {
        uint8_t coding[7];
        usb_cdc_init(&u);
        configure_device(&u);
        make_coding(coding, 115200UL, 0, 0, 8);
        CHECK_EQ(set_line_coding(&u, coding), 1);
        CHECK_EQ(set_control_line(&u, 1), 1);
        CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
        mode_sel_tick(&u.mode, 4000);
        CHECK_EQ(u.mode.idle_ms, 4000);
        /* Backpressure and recycled packets do not count as activity. */
        CHECK_EQ(usb_cdc_out_plan(&u, 0, 10), CDC_OUT_BACKPRESSURE);
        CHECK_EQ(u.mode.idle_ms, 4000);
        CHECK_EQ(usb_cdc_out_plan(&u, 127, 0), CDC_OUT_RECYCLE);
        CHECK_EQ(u.mode.idle_ms, 4000);
        CHECK_EQ(usb_cdc_out_plan(&u, 127, 10), CDC_OUT_ACCEPT);
        CHECK_EQ(u.mode.idle_ms, 0);
        /* Inbound data from the 2560 also counts. */
        mode_sel_tick(&u.mode, 3000);
        usb_cdc_activity(&u);
        CHECK_EQ(u.mode.idle_ms, 0);
        CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    }

    /* data_reset clears packetizer state and advances the flush sequence. */
    {
        uint8_t seq;
        usb_cdc_init(&u);
        configure_device(&u);
        ring_init(&rx, storage, 128);
        for (i = 0; i < 64u; i++) {
            CHECK_EQ(ring_push(&rx, i), 1);
        }
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, 10, &len), CDC_IN_DATA);
        (void)ring_pop_buf(&rx, buf, len);
        usb_cdc_in_sent(&u, len);
        CHECK_EQ(u.in.zlp_due, 1);
        seq = u.data_flush_seq;
        usb_cdc_data_reset(&u);
        CHECK_EQ(u.in.zlp_due, 0);
        CHECK_EQ(u.in.partial_waiting, 0);
        CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
    }
}

/* ------------------------------------------------------------------ */
/* Bus reset / configuration reset                                     */
/* ------------------------------------------------------------------ */

static void test_reset_behaviour(void)
{
    usb_cdc_t u;
    uint8_t coding[7];
    uint8_t out[64];
    int pk = 0;
    int ll = 0;
    int stalled = 0;
    int n;
    uint8_t gen;
    uint8_t seq;

    usb_cdc_init(&u);
    configure_device(&u);
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_ADDRESS, 7, 0, 0, &stalled), 1);
    u.address_changed = 0;
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x83, 0, &stalled), 1);
    make_coding(coding, 115200UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.dtr_out_high, 0);
    CHECK_EQ(u.ep_halt[3], 1);
    usb_cdc_report_error(&u, CDC_SERIAL_STATE_OVERRUN);

    /* USB bus reset. */
    seq = u.data_flush_seq;
    usb_cdc_bus_reset(&u);
    CHECK_EQ(u.address, 0);
    CHECK_EQ(u.address_changed, 0);
    CHECK_EQ(u.configured, 0);
    CHECK_EQ(u.config_value, 0);
    CHECK_EQ(u.config_generation, 0); /* default state again */
    CHECK_EQ(u.ep_halt[0], 0);
    CHECK_EQ(u.ep_halt[1], 0);
    CHECK_EQ(u.ep_halt[2], 0);
    CHECK_EQ(u.ep_halt[3], 0);
    CHECK_EQ(u.control_line_state, 0);
    CHECK_EQ(u.line_coding[0], 0x40);
    CHECK_EQ(u.line_coding[1], 0x42);
    CHECK_EQ(u.line_coding[2], 0x0F);
    CHECK_EQ(u.line_coding[6], 8);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.coding_valid, 0);
    CHECK_EQ(u.mode.dtr, 0);
    CHECK_EQ(u.mode.uart_dirty, 1);
    CHECK_EQ(u.ep0_state, EP0_STATE_IDLE);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.notify_pending, 0);
    CHECK_EQ(u.serial_state, CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
    CHECK(u.data_flush_seq != seq);

    /* Device enumerates again after a bus reset. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 18);
    configure_device(&u);

    /* SET_CONFIGURATION(0) resets the data path and halts but keeps coding. */
    make_coding(coding, 57600UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x02, 0, &stalled), 1);
    seq = u.data_flush_seq;
    gen = u.config_generation;
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 0, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.configured, 0);
    CHECK_EQ(u.config_generation, (uint8_t)(gen + 1u));
    CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
    CHECK_EQ(u.ep_halt[2], 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
    CHECK_EQ(u.mode.coding_baud, 57600UL);
    CHECK_EQ(u.mode.mode, MODE_PROBE);

    /* Reconfiguring flushes again and makes bulk endpoints usable. */
    seq = u.data_flush_seq;
    configure_device(&u);
    CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));

    /* Suspend/resume flags are tracked without touching the data path. */
    usb_cdc_suspend(&u, 1);
    CHECK_EQ(u.suspended, 1);
    usb_cdc_suspend(&u, 0);
    CHECK_EQ(u.suspended, 0);
}

int main(void)
{
    test_descriptors();
    test_ring();
    test_baud_params();
    test_mode_selector();
    test_standard_requests();
    test_cdc_requests();
    test_bulk_path();
    test_reset_behaviour();

    printf("ATmega16U2 host tests: %d checks, %d failures\n", g_checks, g_fails);
    return (g_fails == 0) ? 0 : 1;
}
