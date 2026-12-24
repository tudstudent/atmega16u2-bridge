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
    CHECK_EQ(rd(d, 16), 0); /* C01: iSerialNumber = 0, no serial string */
    CHECK_EQ(rd(d, 17), 1);

    /* Default identity is the Arduino Mega 2560 (0x2341:0x0042); C07 keeps
     * bcdDevice 0x0100 for stock/Arduino compatibility. */
    CHECK_EQ(MSP430PROG_USB_VID, 0x2341);
    CHECK_EQ(MSP430PROG_USB_PID, 0x0042);
    CHECK_EQ(MSP430PROG_USB_BCD_DEVICE, 0x0100);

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

    /* String descriptors: LANGID + manufacturer + product only.  There is
     * no serial string (C01: iSerialNumber = 0). */
    {
        static const char *const names[3] = {
            "", "ATmega16U2", "ATmega16U2 USB Bridge"
        };
        uint8_t idx;

        CHECK_EQ(USB_DESC_STRING_COUNT, 3);
        for (idx = 0; idx < 3u; idx++) {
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
            CHECK(usb_desc_string(3, &slen) == NULL);
            CHECK_EQ(slen, 0);
            slen = 123;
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

    /* Single source of truth: fixed 1 Mbaud link with exact divisor. */
    CHECK_EQ(LINK_BAUD, 1000000UL);
    CHECK_EQ(LINK_U2X, 0);
    CHECK_EQ(LINK_UBRR, 0);
    CHECK_EQ(MSP430PROG_PROBE_BAUD, LINK_BAUD);

    /* Probe rate: exact 1 Mbaud with U2X=0, UBRR=0. */
    CHECK_EQ(mode_sel_baud_params(MSP430PROG_PROBE_BAUD, &u2x, &ubrr), 1);
    CHECK_EQ(u2x, LINK_U2X);
    CHECK_EQ(ubrr, LINK_UBRR);
    CHECK_EQ(u2x, 0);
    CHECK_EQ(ubrr, 0);
    CHECK_EQ(baud_actual(MSP430PROG_PROBE_BAUD), 1000000L);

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

    /* Not UART target rates; 2 Mbaud is never a physical link option. */
    CHECK_EQ(mode_sel_baud_params(460800UL, &u2x, &ubrr), 0);
    CHECK_EQ(mode_sel_baud_params(1200UL, &u2x, &ubrr), 0);
    CHECK_EQ(mode_sel_baud_params(0UL, &u2x, &ubrr), 0);
    CHECK_EQ(mode_sel_baud_params(500000UL, &u2x, &ubrr), 0);
    CHECK_EQ(mode_sel_baud_params(2000000UL, &u2x, &ubrr), 0);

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
    CHECK_EQ(mode_sel_baud_whitelisted(2000000UL), 0);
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

    /* 2 Mbaud is virtual metadata: no physical rate, no pass-through. */
    mode_sel_on_line_coding(&m, 2000000UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, MSP430PROG_PROBE_BAUD);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.uart_dirty, 0);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 0);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.dtr_out_high, 1);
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
     * coding therefore re-enters pass-through immediately.  T26: deasserting
     * DTR does not exit pass-through; it releases PD7 high and keeps the
     * selected 115200 baud.  Re-asserting DTR while still in pass-through
     * drives PD7 low again (a new reset edge) and restarts the idle timer.
     */
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.dtr_out_high, 0);
    m.uart_dirty = 0;
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.uart_dirty, 0);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 1);
    CHECK_EQ(m.dtr, 0);
    CHECK_EQ(m.idle_ms, 0);
    mode_sel_tick(&m, 4000);
    CHECK_EQ(m.idle_ms, 4000);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.uart_dirty, 0);
    CHECK_EQ(m.dtr_out_high, 0);
    CHECK_EQ(m.idle_ms, 0);
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.dtr_out_high, 1);
    /* Idle timeout still leaves pass-through and clears coding_valid. */
    mode_sel_tick(&m, 4999);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    mode_sel_tick(&m, 1);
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
    /* Fresh coding, then DTR edge: enters. DTR release keeps pass-through. */
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.coding_valid, 1);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.dtr_out_high, 0);
    m.uart_dirty = 0;
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 1);
    /* Ineligible coding leaves pass-through and clears coding_valid. */
    mode_sel_on_line_coding(&m, 460800UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 1);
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
    m.uart_dirty = 0;
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 1);
    /* Ineligible coding is the non-timeout exit and clears coding_valid. */
    mode_sel_on_line_coding(&m, 460800UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 0);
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
    /* T26/C10: DTR deassert after a 1200-baud touch releases PD7 high but
     * keeps pass-through at 115200; a following 115200 coding retunes with
     * no new reset pulse and no probe return. */
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.uart_dirty, 0);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 1);
    CHECK_EQ(m.idle_ms, 0);
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.uart_dirty, 0);
    CHECK_EQ(m.dtr_out_high, 1);
    /* DTR asserted again while still in pass-through: PD7 low again
     * (logical DTR mapping), still 115200 and no retune. */
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 115200UL);
    CHECK_EQ(m.uart_dirty, 0);
    CHECK_EQ(m.dtr_out_high, 0);
    CHECK_EQ(m.idle_ms, 0);
    mode_sel_on_line_coding(&m, 250000UL, 0, 0, 8);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 250000UL);
    CHECK_EQ(m.uart_dirty, 1);
    m.uart_dirty = 0;
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.uart_baud, 250000UL);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 1);
    /* Timeout still exits pass-through and clears coding_valid, so a later
     * DTR edge alone cannot re-enter pass-through. */
    mode_sel_tick(&m, 5000);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.uart_dirty, 1);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 0);
    m.uart_dirty = 0;
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, 1000000UL);
    CHECK_EQ(m.dtr_out_high, 1);
    CHECK_EQ(m.coding_valid, 0);
    mode_sel_on_control_line(&m, 0, 0);
    CHECK_EQ(m.mode, MODE_PROBE);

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
/* A16: sticky RX activity latch and timeout boundary                  */
/* ------------------------------------------------------------------ */

static void test_rx_activity_semantics(void)
{
    mode_sel_t m;
    mode_sel_t wrong;
    ring_t r;
    uint8_t storage[8];
    uint8_t sticky;
    uint8_t active;
    uint8_t seq8;
    uint8_t seen8;
    uint16_t i;

    /* Enter bootloader pass-through: 115200 8N1 + DTR. */
    mode_sel_init(&m);
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);

    /*
     * 256 and 512 bytes between polls: an 8-bit sequence counter returns to
     * its previously latched value and looks idle, while the sticky flag set
     * by the RX ISR is still observed by main's read-and-clear.
     */
    sticky = 0;
    seq8 = 0;
    seen8 = 0;
    for (i = 0; i < 256u; i++) {
        seq8 = (uint8_t)(seq8 + 1u);
        sticky = 1u;
    }
    CHECK_EQ(seq8, seen8); /* old equality check would miss this activity */
    active = sticky;
    sticky = 0;
    CHECK_EQ(active, 1);
    if (active != 0u) {
        mode_sel_activity(&m);
    }
    CHECK_EQ(m.idle_ms, 0);

    mode_sel_tick(&m, 4000);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    seq8 = 0;
    seen8 = 0;
    for (i = 0; i < 512u; i++) {
        seq8 = (uint8_t)(seq8 + 1u);
        sticky = 1u;
    }
    CHECK_EQ(seq8, seen8);
    active = sticky;
    sticky = 0;
    CHECK_EQ(active, 1);
    if (active != 0u) {
        mode_sel_activity(&m);
    }
    CHECK_EQ(m.idle_ms, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);

    /*
     * Timeout boundary: a byte arrives in the same 1 ms iteration that
     * reaches the 5 s limit.  Main consumes activity before mode_sel_tick(),
     * so pass-through survives; tick-first ordering would exit to probe.
     */
    mode_sel_tick(&m, 4999);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    sticky = 1u; /* byte arrived from the 2560 in this iteration */
    wrong = m;
    mode_sel_tick(&wrong, 1);
    CHECK_EQ(wrong.mode, MODE_PROBE); /* wrong order loses the byte */

    active = sticky;
    sticky = 0;
    CHECK_EQ(active, 1);
    if (active != 0u) {
        mode_sel_activity(&m);
    }
    mode_sel_tick(&m, 1);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.idle_ms, 1);
    CHECK_EQ(m.uart_baud, 115200UL);

    /* With no further activity the timeout still expires normally. */
    mode_sel_tick(&m, 4998);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.idle_ms, 4999);
    mode_sel_tick(&m, 1);
    CHECK_EQ(m.mode, MODE_PROBE);
    CHECK_EQ(m.uart_baud, MSP430PROG_PROBE_BAUD);

    /*
     * Overflow interaction: the RX ISR still sets the sticky activity flag
     * for a byte that ring_push() drops on overflow, so a full/overflowing
     * RX ring keeps pass-through alive at the timeout boundary.
     */
    mode_sel_on_line_coding(&m, 115200UL, 0, 0, 8);
    mode_sel_on_control_line(&m, 1, 0);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    ring_init(&r, storage, 8);
    for (i = 0; i < 7u; i++) {
        CHECK_EQ(ring_push(&r, (uint8_t)i), 1);
        sticky = 1u;
    }
    CHECK_EQ(ring_push(&r, 0xAAu), 0);
    sticky = 1u; /* dropped byte still marks RX activity */
    CHECK_EQ(ring_take_overflow(&r), 1);
    mode_sel_tick(&m, 4999);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    active = sticky;
    sticky = 0;
    CHECK_EQ(active, 1);
    if (active != 0u) {
        mode_sel_activity(&m);
    }
    mode_sel_tick(&m, 1);
    CHECK_EQ(m.mode, MODE_BOOTLOADER);
    CHECK_EQ(m.idle_ms, 1);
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
/* C02: configured-state gating for interface/endpoint/class requests  */
/* ------------------------------------------------------------------ */

static void test_configured_state_gating(void)
{
    usb_cdc_t u;
    uint8_t out[32];
    uint8_t s[8];
    uint8_t coding[7];
    int pk = 0;
    int ll = 0;
    int stalled = 0;
    int n;

    usb_cdc_init(&u);
    make_coding(coding, 115200UL, 0, 0, 8);

    /* Default/Address state: device-recipient standard requests work. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18, out,
                sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 18);
    n = ctrl_in(&u, 0x80, USB_REQ_GET_STATUS, 0, 0, 2, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 2);
    n = ctrl_in(&u, 0x80, USB_REQ_GET_CONFIGURATION, 0, 0, 1, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 1);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_ADDRESS, 0x2A, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.address, 0x2A);
    u.address_changed = 0;

    /* Interface/endpoint-addressed standard requests stall unconfigured. */
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 0, 2, out, sizeof(out),
                     &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x83, 2, out, sizeof(out),
                     &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x83, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 0, 0x83, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_INTERFACE, 0, 0, 1, out, sizeof(out),
                     &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x01, USB_REQ_SET_INTERFACE, 0, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);

    /* CDC class requests addressed to the interface stall unconfigured. */
    CHECK_EQ(ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out,
                     sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
    usb_cdc_setup(&u, s);
    CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
    setup_pkt(s, 0x21, CDC_REQ_SET_CONTROL_LINE_STATE, 3, 0, 0);
    usb_cdc_setup(&u, s);
    CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
    setup_pkt(s, 0x21, CDC_REQ_SEND_BREAK, 0, 0, 0);
    usb_cdc_setup(&u, s);
    CHECK_EQ(u.ep0_state, EP0_STATE_STALL);

    /* None of the rejected requests changed state. */
    CHECK_EQ(u.control_line_state, 0);
    CHECK_EQ(u.ep_halt[1], 0);
    CHECK_EQ(u.ep_halt[2], 0);
    CHECK_EQ(u.ep_halt[3], 0);
    CHECK_EQ(u.ep_toggle_reset[1], 0);
    CHECK_EQ(u.ep_toggle_reset[2], 0);
    CHECK_EQ(u.ep_toggle_reset[3], 0);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(memcmp(u.line_coding, "\x40\x42\x0F\x00\x00\x00\x08", 7), 0);

    /* Configured: the same requests are accepted. */
    configure_device(&u);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 0, 2, out, sizeof(out),
                     &pk, &ll, &stalled), 2);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x83, 2, out, sizeof(out),
                     &pk, &ll, &stalled), 2);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_INTERFACE, 0, 0, 1, out, sizeof(out),
                     &pk, &ll, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(ctrl_nodata(&u, 0x01, USB_REQ_SET_INTERFACE, 0, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x83, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[3], 1);
    CHECK_EQ(ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out,
                     sizeof(out), &pk, &ll, &stalled), 7);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(set_control_line(&u, 3), 1);

    /* SET_CONFIGURATION(0) returns to Address state: interface, endpoint
     * and class requests stall again while device requests still work. */
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 0, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.configured, 0);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 0, 2, out, sizeof(out),
                     &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x83, 2, out, sizeof(out),
                     &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x83, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_INTERFACE, 0, 0, 1, out, sizeof(out),
                     &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x01, USB_REQ_SET_INTERFACE, 0, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out,
                     sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(set_line_coding(&u, coding), -1);
    CHECK_EQ(set_control_line(&u, 3), -1);
    CHECK_EQ(u.ep_halt[3], 0); /* reset by SET_CONFIGURATION(0) */
    CHECK_EQ(u.control_line_state, 0);

    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18, out,
                sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 18);
    n = ctrl_in(&u, 0x80, USB_REQ_GET_CONFIGURATION, 0, 0, 1, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 1);
    CHECK_EQ(out[0], 0);
}

/* ------------------------------------------------------------------ */
/* C04: control IN remaining length is 16-bit                          */
/* ------------------------------------------------------------------ */

static void test_control_in_length(void)
{
    usb_cdc_t u;
    uint8_t payload[300];
    uint8_t out[300];
    uint8_t buf[16];
    uint8_t len = 0;
    uint16_t got;
    uint16_t pk;
    uint16_t i;

    for (i = 0; i < (uint16_t)sizeof(payload); i++) {
        payload[i] = (uint8_t)((i * 7u) + 1u);
    }

    /* Synthetic 260-byte descriptor reply (>255): the remaining count must
     * not truncate to uint8_t; framing is 16 full packets plus a 4-byte tail
     * and the final byte must match the source. */
    usb_cdc_init(&u);
    u.in_flash = payload;
    u.in_is_ram = 0;
    u.in_zlp = 0;
    u.in_total = 260u;
    u.in_sent = 0;
    u.in_wlength = 260u;
    u.ep0_state = EP0_STATE_DATA_IN;
    got = 0;
    pk = 0;
    while (u.ep0_state == EP0_STATE_DATA_IN && pk < 32u) {
        CHECK_EQ(usb_cdc_ep0_next_in(&u, buf, &len), 1);
        if (len > (uint8_t)sizeof(buf)) {
            CHECK_EQ(len <= (uint8_t)sizeof(buf), 1);
            break;
        }
        if (pk < 16u) {
            CHECK_EQ(len, 16);
        }
        memcpy(out + got, buf, len);
        got = (uint16_t)(got + len);
        pk++;
    }
    CHECK_EQ(got, 260);
    CHECK_EQ(pk, 17);
    CHECK_EQ(len, 4);
    CHECK_EQ(u.ep0_state, EP0_STATE_STATUS_OUT);
    CHECK_EQ(memcmp(out, payload, 260), 0);

    /* 256-byte reply with wLength 300: 16 full packets then a terminating
     * ZLP (len 0) before the status stage. */
    u.in_zlp = 0;
    u.in_total = 256u;
    u.in_sent = 0;
    u.in_wlength = 300u;
    u.ep0_state = EP0_STATE_DATA_IN;
    got = 0;
    pk = 0;
    while (u.ep0_state == EP0_STATE_DATA_IN && pk < 32u) {
        CHECK_EQ(usb_cdc_ep0_next_in(&u, buf, &len), 1);
        if (len > (uint8_t)sizeof(buf)) {
            CHECK_EQ(len <= (uint8_t)sizeof(buf), 1);
            break;
        }
        memcpy(out + got, buf, len);
        got = (uint16_t)(got + len);
        pk++;
    }
    CHECK_EQ(got, 256);
    CHECK_EQ(pk, 17);
    CHECK_EQ(len, 0); /* terminating ZLP */
    CHECK_EQ(u.in_zlp, 0);
    CHECK_EQ(u.ep0_state, EP0_STATE_STATUS_OUT);
    CHECK_EQ(memcmp(out, payload, 256), 0);

    /* Same 256-byte reply with wLength 256 ends without a ZLP. */
    u.in_zlp = 0;
    u.in_total = 256u;
    u.in_sent = 0;
    u.in_wlength = 256u;
    u.ep0_state = EP0_STATE_DATA_IN;
    pk = 0;
    while (u.ep0_state == EP0_STATE_DATA_IN && pk < 32u) {
        CHECK_EQ(usb_cdc_ep0_next_in(&u, buf, &len), 1);
        CHECK_EQ(len, 16);
        pk++;
    }
    CHECK_EQ(pk, 16);
    CHECK_EQ(u.in_zlp, 0);
    CHECK_EQ(u.ep0_state, EP0_STATE_STATUS_OUT);
}

/* ------------------------------------------------------------------ */
/* Standard control requests                                           */
/* ------------------------------------------------------------------ */

static void test_standard_requests(void)
{
    usb_cdc_t u;
    uint8_t out[128];
    uint8_t s[8];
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
    /* dwDTERate is derived from the fixed link rate. */
    CHECK_EQ((uint32_t)u.line_coding[0] |
             ((uint32_t)u.line_coding[1] << 8) |
             ((uint32_t)u.line_coding[2] << 16) |
             ((uint32_t)u.line_coding[3] << 24), LINK_BAUD);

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

    /* C01: there is no serial string, so string index 3 must stall. */
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0303, 0x0409, 64, out,
                     (int)sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);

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
    setup_pkt(s, 0x00, USB_REQ_SET_ADDRESS, 0x002A, 0, 0);
    usb_cdc_setup(&u, s);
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

    /* GET_CONFIGURATION default 0; device request available unconfigured.
     * wLength 0 is a status-only read; wLength > 1 returns the short reply. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_CONFIGURATION, 0, 0, 1, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 1);
    CHECK_EQ(out[0], 0);
    n = ctrl_in(&u, 0x80, USB_REQ_GET_CONFIGURATION, 0, 0, 0, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 0);
    CHECK_EQ(pk, 0);
    n = ctrl_in(&u, 0x80, USB_REQ_GET_CONFIGURATION, 0, 0, 2, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 1);
    CHECK_EQ(pk, 1);
    CHECK_EQ(ll, 1);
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
        n = ctrl_in(&u, 0x80, USB_REQ_GET_CONFIGURATION, 0, 0, 0, out, sizeof(out), &pk, &ll, &stalled);
        CHECK_EQ(stalled, 0);
        CHECK_EQ(n, 0);
        n = ctrl_in(&u, 0x80, USB_REQ_GET_CONFIGURATION, 0, 0, 4, out, sizeof(out), &pk, &ll, &stalled);
        CHECK_EQ(stalled, 0);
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
    /* C03: min(reply, wLength) for GET_STATUS.  wLength 1 truncates to one
     * byte; wLength 0 is a valid status-only read; wLength 3 returns the
     * 2-byte reply as a short data stage. */
    memset(out, 0xAA, sizeof(out));
    n = ctrl_in(&u, 0x80, USB_REQ_GET_STATUS, 0, 0, 1, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 1);
    CHECK_EQ(pk, 1);
    CHECK_EQ(ll, 1);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 0xAA);
    n = ctrl_in(&u, 0x80, USB_REQ_GET_STATUS, 0, 0, 0, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 0);
    CHECK_EQ(pk, 0);
    n = ctrl_in(&u, 0x80, USB_REQ_GET_STATUS, 0, 0, 3, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 2);
    CHECK_EQ(pk, 1);
    CHECK_EQ(ll, 2);
    n = ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 0, 0, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 0);
    n = ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x83, 1, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 1);
    CHECK_EQ(out[0], 0);
    n = ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 0, 2, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 2);
    n = ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 1, 2, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 2);
    CHECK_EQ(ctrl_in(&u, 0x81, USB_REQ_GET_STATUS, 0, 2, 2, out, sizeof(out), &pk, &ll, &stalled), -1);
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
    n = ctrl_in(&u, 0x81, USB_REQ_GET_INTERFACE, 0, 0, 0, out, sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 0);
    n = ctrl_in(&u, 0x81, USB_REQ_GET_INTERFACE, 0, 0, 5, out, sizeof(out), &pk, &ll, &stalled);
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
    setup_pkt(s, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0200, 0, 255);
    usb_cdc_setup(&u, s);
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
    setup_pkt(s, 0x00, USB_REQ_SET_ADDRESS, 0x0033, 0, 0);
    usb_cdc_setup(&u, s);
    CHECK_EQ(u.address, 9);
    CHECK_EQ(u.address_pending, 0x33);
    CHECK_EQ(u.address_pending_valid, 1);
    CHECK_EQ(u.ep0_state, EP0_STATE_STATUS_IN);
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18, out,
                sizeof(out), &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 18);
    CHECK_EQ(u.address, 9); /* aborted SET_ADDRESS(0x33) was not applied */
    CHECK_EQ(u.address_changed, 0);
    CHECK_EQ(u.address_pending_valid, 0);

    /* A new SET_ADDRESS aborts the previous pending address value. */
    setup_pkt(s, 0x00, USB_REQ_SET_ADDRESS, 0x0012, 0, 0);
    usb_cdc_setup(&u, s);
    CHECK_EQ(u.address_pending, 0x12);
    CHECK_EQ(u.address_pending_valid, 1);
    setup_pkt(s, 0x00, USB_REQ_SET_ADDRESS, 0x0013, 0, 0);
    usb_cdc_setup(&u, s);
    CHECK_EQ(u.address_pending, 0x13);
    CHECK_EQ(u.address_pending_valid, 1);
    {
        uint8_t pkt[16];
        uint8_t len = 1;
        CHECK_EQ(usb_cdc_ep0_next_in(&u, pkt, &len), 1);
        CHECK_EQ(len, 0);
        CHECK_EQ(u.address, 0x13);
        CHECK_EQ(u.address_changed, 1);
        CHECK_EQ(u.address_pending_valid, 0);
    }

    /* A new SETUP also discards an unconsumed address_changed edge. */
    setup_pkt(s, 0x00, USB_REQ_SET_ADDRESS, 0x0044, 0, 0);
    usb_cdc_setup(&u, s);
    CHECK_EQ(u.address_changed, 0);
    {
        uint8_t pkt[16];
        uint8_t len = 1;
        CHECK_EQ(usb_cdc_ep0_next_in(&u, pkt, &len), 1);
        CHECK_EQ(len, 0);
        CHECK_EQ(u.address, 0x44);
        CHECK_EQ(u.address_changed, 1);
    }
    setup_pkt(s, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18);
    usb_cdc_setup(&u, s);
    CHECK_EQ(u.address_changed, 0);
    CHECK_EQ(u.address_pending_valid, 0);
    CHECK_EQ(u.ep0_state, EP0_STATE_DATA_IN);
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
    configure_device(&u);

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
    CHECK_EQ((uint32_t)out[0] | ((uint32_t)out[1] << 8) |
             ((uint32_t)out[2] << 16) | ((uint32_t)out[3] << 24), LINK_BAUD);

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

    /* wLength larger than the reply still returns the 7-byte short reply. */
    n = ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 64, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 7);
    CHECK_EQ(pk, 1);
    CHECK_EQ(ll, 7);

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
        /* C06 decision: 1.5 stop bits is accepted as virtual metadata for
         * every supported data width (no 5-bit-only cross-field rule). */
        for (i = 0; i < 5u; i++) {
            make_coding(coding, 9600UL, 1, 0, bits[i]);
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
    configure_device(&u);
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

    /* T26: DTR deassert keeps pass-through and 115200; PD7 goes high
     * (stock DTR polarity) until timeout or ineligible coding. */
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.coding_valid, 1);
    CHECK_EQ(u.mode.dtr, 0);
    CHECK_EQ(u.mode.idle_ms, 0);
    /* DTR reasserted while still in pass-through: PD7 low again. */
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    CHECK_EQ(u.mode.dtr_out_high, 0);
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    /* Ineligible coding exits to probe mode and clears coding_valid. */
    make_coding(coding, 460800UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.coding_valid, 0);

    /* 2 Mbaud host coding is virtual metadata only: never a physical link,
     * never a UART rate change and never bootloader pass-through. */
    usb_cdc_init(&u);
    configure_device(&u);
    u.mode.uart_dirty = 0;
    make_coding(coding, 2000000UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(memcmp(u.line_coding, coding, 7), 0);
    CHECK_EQ(u.mode.coding_baud, 2000000UL);
    CHECK_EQ(u.mode.coding_8n1, 1);
    CHECK_EQ(u.mode.coding_valid, 0);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, MSP430PROG_PROBE_BAUD);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.uart_dirty, 0);
    CHECK_EQ(u.mode.dtr_out_high, 1);

    /* GET_LINE_CODING returns exactly those seven metadata bytes. */
    n = ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 7);
    CHECK_EQ(memcmp(out, coding, 7), 0);

    /* DTR asserted first, then a fresh 2 Mbaud coding: still probe/virtual. */
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.uart_dirty, 0);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    /* A later DTR edge cannot arm pass-through from the 2 Mbaud coding. */
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(set_control_line(&u, 0), 1);

    /* Invalid SET_CONTROL_LINE_STATE fields stall.  C06 decision: reserved
     * wValue bits 15..2 must be zero and are rejected (stall) without
     * changing DTR/RTS state rather than silently ignored. */
    {
        uint8_t s[8];
        CHECK_EQ(u.control_line_state, 0);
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
        CHECK_EQ(u.control_line_state, 0);
        CHECK_EQ(u.mode.mode, MODE_PROBE);
        CHECK_EQ(u.mode.dtr_out_high, 1);
    }

    /* Unsupported / unadvertised CDC class requests stall. */
    {
        static const uint8_t reqs[] = {
            CDC_REQ_SEND_BREAK, 0x00u, 0x01u, 0x02u, 0x03u, 0x04u, 0x10u, 0x7Fu
        };
        uint8_t i;
        uint8_t s[8];
        for (i = 0; i < (uint8_t)sizeof(reqs); i++) {
            setup_pkt(s, 0x21, reqs[i], 0, 0, 0);
            usb_cdc_setup(&u, s);
            CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
        }
        setup_pkt(s, 0xA1, 0x01, 0, 0, 0);
        usb_cdc_setup(&u, s);
        CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
    }

    /* SERIAL_STATE notification (10 bytes): C05 initial DCD|DSR on
     * configuration, then latched error bits reported once each. */
    {
        uint8_t nbuf[10];
        usb_cdc_init(&u);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 0);
        configure_device(&u);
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
        CHECK_EQ(nbuf[8], 0x03); /* DCD | DSR; Break/Ring never set */
        CHECK_EQ(nbuf[9], 0x00);
        CHECK_EQ(u.notify_pending, 0);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 0);
        usb_cdc_report_error(&u, CDC_SERIAL_STATE_FRAMING | CDC_SERIAL_STATE_OVERRUN);
        CHECK_EQ(u.notify_pending, 1);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
        CHECK_EQ(nbuf[0], 0xA1);
        CHECK_EQ(nbuf[1], 0x20);
        CHECK_EQ(nbuf[6], 2);
        CHECK_EQ(nbuf[8], 0x53); /* DCD | DSR | Framing | OverRun */
        CHECK_EQ(nbuf[9], 0x00);
        CHECK_EQ((nbuf[8] & (CDC_SERIAL_STATE_BREAK | CDC_SERIAL_STATE_RING)), 0);
        CHECK_EQ(u.notify_pending, 0);
        usb_cdc_report_error(&u, CDC_SERIAL_STATE_PARITY);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
        CHECK_EQ(nbuf[8], 0x23); /* DCD | DSR | Parity */
        CHECK_EQ(nbuf[9], 0x00);
    }
}

/* ------------------------------------------------------------------ */
/* T26/A20: avrdude/Arduino DTR reset pulse keeps pass-through        */
/* ------------------------------------------------------------------ */

static void test_t26_avrdude_dtr_pulse(void)
{
    usb_cdc_t u;
    uint8_t coding[7];
    uint8_t seq;

    usb_cdc_init(&u);
    configure_device(&u);

    /* Standard avrdude -c wiring sequence: open/set 115200 8N1, assert DTR
     * for the reset pulse, then release DTR before the STK500v2 sync. */
    make_coding(coding, 115200UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.coding_valid, 1);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);

    /* Reset pulse assertion: falling PD7 edge, pass-through at 115200. */
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    CHECK_EQ(u.mode.uart_dirty, 1);
    CHECK_EQ(u.mode.dtr_out_high, 0);
    CHECK_EQ(u.mode.idle_ms, 0);
    u.mode.uart_dirty = 0; /* main loop applied uart_set_baud() */

    /* DTR release after the short pulse: stay in pass-through at 115200,
     * PD7 high (stock polarity), no mode/baud change and no data flush. */
    seq = u.data_flush_seq;
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    CHECK_EQ(u.mode.uart_dirty, 0);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.coding_valid, 1);
    CHECK_EQ(u.mode.dtr, 0);
    CHECK_EQ(u.mode.idle_ms, 0);
    CHECK_EQ(u.control_line_state, 0);
    CHECK_EQ(u.data_flush_seq, seq);

    /* avrdude/Arduino may toggle DTR again inside the same pass-through
     * session: PD7 follows logical DTR and the idle window restarts. */
    mode_sel_tick(&u.mode, 100);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.idle_ms, 100);
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    CHECK_EQ(u.mode.uart_dirty, 0);
    CHECK_EQ(u.mode.dtr_out_high, 0);
    CHECK_EQ(u.mode.idle_ms, 0);
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);

    /* STK500v2 activity keeps the session alive; idle timeout still exits. */
    usb_cdc_activity(&u);
    mode_sel_tick(&u.mode, 4999);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    mode_sel_tick(&u.mode, 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.uart_dirty, 1);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.coding_valid, 0);

    /* Stale coding + DTR edge after the exit stays in probe (OpenOCD). */
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    u.mode.uart_dirty = 0;

    /* Host order: pyserial/tty asserts DTR first, then sets 115200. */
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    CHECK_EQ(u.mode.dtr_out_high, 0);
    u.mode.uart_dirty = 0;
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.uart_baud, 115200UL);
    CHECK_EQ(u.mode.uart_dirty, 0);
    CHECK_EQ(u.mode.dtr_out_high, 1);

    /* Ineligible coding still exits to probe and clears coding_valid. */
    make_coding(coding, 460800UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.uart_dirty, 1);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.coding_valid, 0);
    u.mode.uart_dirty = 0;

    /* Non-8N1 also exits an active pass-through session. */
    make_coding(coding, 115200UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    u.mode.uart_dirty = 0;
    CHECK_EQ(set_control_line(&u, 0), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    make_coding(coding, 115200UL, 0, 2, 8); /* even parity */
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, 1000000UL);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.coding_valid, 0);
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
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_out_plan(&u, 127, 10), CDC_OUT_RECYCLE);

    configure_device(&u);

    /* Empty ring: nothing to send. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0, 0u, &len), CDC_IN_NONE);

    /*
     * B06/T19 partial idle-gap policy at the fixed 1 Mbaud probe rate:
     * 10 bit times = 10 us = 2.5 Timer0 ticks (4 us each), rounded up to
     * 3 ticks per byte; 3 idle byte times = 9 ticks = 36 us.  The packet
     * must not flush at 8 idle ticks but does flush at 9, far earlier than
     * the old 1 ms tick.
     */
    for (i = 0; i < 10u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x20u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_idle_ticks, 9);
    CHECK_EQ(u.in.partial_since_ms, 1000);
    CHECK_EQ(u.in.partial_since_tick, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 8u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 9u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 10);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 10);
    CHECK_EQ(buf[0], 0x20);
    CHECK_EQ(buf[9], 0x29);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1010, 0u, &len), CDC_IN_NONE);

    /* Exactly 64 bytes: full packet, then the ZLP is deferred for the grace
     * window and terminates the transfer only if the ring stays empty. */
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2000, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    CHECK_EQ(buf[0], 0);
    CHECK_EQ(buf[63], 63);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(u.in.zlp_waiting, 0);
    /* First empty observation starts the grace timer; no ZLP yet. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);
    CHECK_EQ(u.in.zlp_since_ms, 2000);
    CHECK_EQ(len, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2000, 249u, &len), CDC_IN_NONE);
    if (MSP430PROG_IN_ZLP_GRACE_MS > 1u) {
        CHECK_EQ(usb_cdc_in_plan(&u, &rx,
                                 (uint16_t)(2000 + MSP430PROG_IN_ZLP_GRACE_MS - 1u),
                                 0u, &len), CDC_IN_NONE);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx,
                             (uint16_t)(2000 + MSP430PROG_IN_ZLP_GRACE_MS),
                             0u, &len), CDC_IN_ZLP);
    CHECK_EQ(len, 0);
    usb_cdc_in_sent(&u, 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.zlp_waiting, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2001, 0u, &len), CDC_IN_NONE);

    /* 64 + 10 bytes: full packet, then the 10-byte tail is framed by the
     * partial idle rule and terminates the transfer as a short packet (no
     * ZLP, and no immediate 10-byte flush that would fragment a stream). */
    for (i = 0; i < 74u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, 8u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, 9u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 10);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 10);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, 9u, &len), CDC_IN_NONE);

    /* Two full packets followed by a short tail: 64, 64, then 4 (no ZLP). */
    for (i = 0; i < 127u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 4000, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    for (i = 0; i < 5u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x80u + i)), 1);
    }
    CHECK_EQ(ring_count(&rx), 68);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 4000, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 4000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 4000, 9u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 4);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 4000, 9u, &len), CDC_IN_NONE);

    /* 127 bytes (ring capacity): 64, then the remaining 63 flush after the
     * partial idle gap as a short packet. */
    for (i = 0; i < 127u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 5000, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 5000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 5000, 9u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 63);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 5000, 9u, &len), CDC_IN_NONE);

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

    /*
     * C15: 16-bit millisecond wrap-around while a partial packet waits.
     * Latch the partial timer at 0xFFFF (same millisecond: no flush), then
     * verify the flush actually fires at 0x0000 across the 0xFFFF->0x0000
     * wrap.  A non-wrapping comparison such as now >= since + flush would
     * miss this boundary.
     */
    CHECK_EQ(ring_push(&rx, 0x77u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(len, 0);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 0xFFFFu);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 1);
    CHECK_EQ(buf[0], 0x77u);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0005u, 0u, &len), CDC_IN_NONE);

    /* Multi-byte partial packet latched just before the wrap: elapsed 0 at
     * 0xFFFF must not flush, and all bytes flush together at 0x0000. */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    for (i = 0; i < 10u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0xA0u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(len, 0);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 0xFFFFu);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 10);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 10);
    CHECK_EQ(buf[0], 0xA0u);
    CHECK_EQ(buf[9], 0xA9u);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);

    /* Sweep latch points on both sides of the wrap: the flush must occur
     * exactly MSP430PROG_IN_FLUSH_MS later modulo 65536, never earlier. */
    for (i = 0; i < 32u; i++) {
        uint16_t latch = (uint16_t)(0xFFF0u + i);
        uint16_t flush_at =
            (uint16_t)(latch + (uint16_t)MSP430PROG_IN_FLUSH_MS);
        usb_cdc_data_reset(&u);
        ring_flush(&rx);
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x30u + i)), 1);
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, latch, 0u, &len), CDC_IN_NONE);
        CHECK_EQ(u.in.partial_waiting, 1);
        CHECK_EQ(u.in.partial_since_ms, latch);
        if (MSP430PROG_IN_FLUSH_MS > 1u) {
            CHECK_EQ(usb_cdc_in_plan(&u, &rx,
                                     (uint16_t)(flush_at - 1u), 0u, &len),
                     CDC_IN_NONE);
        }
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, flush_at, 0u, &len), CDC_IN_DATA);
        CHECK_EQ(len, 1);
        CHECK_EQ(ring_pop_buf(&rx, buf, len), 1);
        CHECK_EQ(buf[0], (uint8_t)(0x30u + i));
        usb_cdc_in_sent(&u, len);
        CHECK_EQ(u.in.zlp_due, 0);
    }

    /* Full packet/ZLP transition across the wrap: a 64-byte packet planned
     * at 0xFFFE arms zlp_due; the empty ring starts the deferred-ZLP grace
     * timer at 0xFFFF and the grace expiry is observed at 0x0000 across the
     * 0xFFFF->0x0000 wrap.  Fresh partial data after the ZLP starts a new
     * window at 0x0000 and flushes on the idle gap. */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x60u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFEu, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    CHECK_EQ(buf[0], 0x60u);
    CHECK_EQ(buf[63], 0x9Fu);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);
    CHECK_EQ(u.in.zlp_since_ms, 0xFFFFu);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 200u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 0u, &len), CDC_IN_ZLP);
    CHECK_EQ(len, 0);
    usb_cdc_in_sent(&u, 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.zlp_waiting, 0);
    for (i = 0; i < 5u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0xC0u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 0x0000u);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 8u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 9u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 5);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 5);
    CHECK_EQ(buf[0], 0xC0u);
    CHECK_EQ(buf[4], 0xC4u);
    usb_cdc_in_sent(&u, len);

    /* Partial wait promoted to a full packet before the flush timer: the
     * full packet goes out immediately (not as an early short packet) and
     * in_sent() clears partial_waiting before the deferred ZLP. */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    for (i = 0; i < 10u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x70u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x1234u, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 0x1234u);
    for (i = 0; i < 54u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x80u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x1234u, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    CHECK_EQ(buf[0], 0x70u);
    CHECK_EQ(buf[9], 0x79u);
    CHECK_EQ(buf[10], 0x80u);
    CHECK_EQ(buf[63], 0xB5u);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x1234u, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x1234u, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x1235u, 0u, &len), CDC_IN_ZLP);
    usb_cdc_in_sent(&u, 0);
    CHECK_EQ(u.in.zlp_due, 0);

    /* 63 bytes followed by no more data flush as a short packet on the idle gap. */
    usb_cdc_data_reset(&u);
    for (i = 0; i < 63u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 100, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 100, 9u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 63);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);

    /* 64 + deferred ZLP, then fresh data starts a new partial transfer. */
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 200, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 200, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 201, 0u, &len), CDC_IN_ZLP);
    usb_cdc_in_sent(&u, 0);
    for (i = 0; i < 3u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x30u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 300, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 300, 9u, &len), CDC_IN_DATA);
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
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, 10, 0u, &len), CDC_IN_DATA);
        (void)ring_pop_buf(&rx, buf, len);
        usb_cdc_in_sent(&u, len);
        CHECK_EQ(u.in.zlp_due, 1);
        /* Start the deferred-ZLP grace as well, then reset everything. */
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, 10, 0u, &len), CDC_IN_NONE);
        CHECK_EQ(u.in.zlp_waiting, 1);
        seq = u.data_flush_seq;
        usb_cdc_data_reset(&u);
        CHECK_EQ(u.in.zlp_due, 0);
        CHECK_EQ(u.in.zlp_waiting, 0);
        CHECK_EQ(u.in.zlp_since_ms, 0);
        CHECK_EQ(u.in.partial_waiting, 0);
        CHECK_EQ(u.in.partial_since_ms, 0);
        CHECK_EQ(u.in.partial_since_tick, 0);
        CHECK_EQ(u.in.partial_idle_ticks, 0);
        CHECK_EQ(u.in.partial_last_count, 0);
        CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
    }
}

/* ------------------------------------------------------------------ */
/* B06/T19: deferred ZLP, adaptive idle-gap partial flush, bounds      */
/* ------------------------------------------------------------------ */

static void test_b06_deferred_zlp_and_adaptive_flush(void)
{
    usb_cdc_t u;
    uint8_t storage[128];
    ring_t rx;
    uint8_t buf[64];
    uint8_t len = 0;
    uint8_t i;
    uint16_t ms;
    uint8_t tick;
    uint16_t pushed;
    uint8_t full_packets;
    uint8_t short_packets;
    uint8_t short_len;
    uint8_t zlp_packets;
    uint16_t step;
    const uint8_t ticks_per_ms = (uint8_t)MSP430PROG_TIME_TICKS_PER_MS;

    ring_init(&rx, storage, 128);
    usb_cdc_init(&u);
    configure_device(&u);
    CHECK_EQ(ticks_per_ms, 250); /* 16 MHz / 64 / 1000 */

    /* Deferred ZLP: full packet arms zlp_due; an empty ring starts a bounded
     * grace instead of consuming the next IN transaction immediately. */
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x10u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 100, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(u.in.zlp_waiting, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 100, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);
    CHECK_EQ(u.in.zlp_since_ms, 100);
    CHECK_EQ(len, 0);
    /* Sub-ms ticks do not expire a millisecond grace. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 100, 249u, &len), CDC_IN_NONE);
    if (MSP430PROG_IN_ZLP_GRACE_MS > 1u) {
        CHECK_EQ(usb_cdc_in_plan(&u, &rx,
                                 (uint16_t)(100 + MSP430PROG_IN_ZLP_GRACE_MS - 1u),
                                 0u, &len), CDC_IN_NONE);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx,
                             (uint16_t)(100 + MSP430PROG_IN_ZLP_GRACE_MS),
                             0u, &len), CDC_IN_ZLP);
    CHECK_EQ(len, 0);
    usb_cdc_in_sent(&u, 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.zlp_waiting, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 101, 0u, &len), CDC_IN_NONE);

    /* Data arriving during grace that reaches 64 bytes sends a full packet
     * and keeps zlp_due set instead of emitting a wasted ZLP. */
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 200, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 200, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x80u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 200, 40u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(u.in.zlp_waiting, 0);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(u.in.zlp_waiting, 0);
    /* Still exact boundary: after grace the empty ring terminates with ZLP. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 202, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 203, 0u, &len), CDC_IN_ZLP);

    /* Data arriving during grace as a short burst is framed by the partial
     * idle rule: arriving bytes reset the idle timer, and the resulting short
     * packet terminates the transfer (clearing zlp_due) without a ZLP. */
    usb_cdc_in_sent(&u, 0);
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 204, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 204, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);
    for (i = 0; i < 10u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x30u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 204, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 0); /* data cancelled the ZLP wait */
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_idle_ticks, 9);
    CHECK_EQ(u.in.zlp_due, 1);
    for (i = 0; i < 5u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x40u + i)), 1);
    }
    /* New byte activity observed at tick 5 restarts the idle window. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 204, 5u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_last_count, 15);
    CHECK_EQ(u.in.partial_activity_tick, 5u);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 204, 13u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 204, 14u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 15);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 15);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 204, 14u, &len), CDC_IN_NONE);

    /* Adaptive idle gap scales with the active UART baud (bootloader
     * pass-through): 115200 -> ceil(2.5e6/115200)=22 ticks/byte, 3 bytes =
     * 66 ticks; 57600 -> 44 ticks/byte, 3 bytes = 132 ticks (still < 1 ms). */
    usb_cdc_init(&u);
    configure_device(&u);
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    u.mode.uart_baud = 115200UL;
    CHECK_EQ(ring_push(&rx, 0x5Au), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 300, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_idle_ticks, 66);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 300, 65u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 300, 66u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 1);
    usb_cdc_in_sent(&u, len);

    /* Worst-case bound with continuing activity: at 57600 baud bytes arrive
     * every 44 ticks, resetting the 132-tick idle gap, so the packet must
     * still flush at MSP430PROG_IN_FLUSH_MS (250 ticks = 1 ms). */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    u.mode.uart_baud = 57600UL;
    CHECK_EQ(ring_push(&rx, 0x61u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 400, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_idle_ticks, 132);
    for (i = 1; i < 6u; i++) {
        uint8_t at = (uint8_t)(i * 44u);
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x61u + i)), 1);
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, 400, at, &len), CDC_IN_NONE);
    }
    CHECK_EQ(ring_count(&rx), 6);
    /* Tick 220 was the last byte; one tick before the 1 ms window expires
     * both the idle gap (29 < 132) and the window (249 < 250) hold it back. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 400, 249u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx,
                             (uint16_t)(400 + MSP430PROG_IN_FLUSH_MS),
                             0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 6);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 6);
    CHECK_EQ(buf[0], 0x61u);
    CHECK_EQ(buf[5], 0x66u);
    usb_cdc_in_sent(&u, len);

    /* 16-bit ms wrap + sub-ms phase: partial started at 0xFFFF tick 240
     * flushes on the 9-tick idle gap across 0xFFFF->0x0000; a continuing
     * activity sample across the wrap still hits the 1 ms bound. */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    u.mode.uart_baud = MSP430PROG_PROBE_BAUD;
    CHECK_EQ(ring_push(&rx, 0xA1u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 240u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_since_ms, 0xFFFFu);
    CHECK_EQ(u.in.partial_since_tick, 240u);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 248u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 1);
    CHECK_EQ(buf[0], 0xA1u);
    usb_cdc_in_sent(&u, len);

    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    u.mode.uart_baud = 57600UL; /* idle gap 132 ticks, max 250 ticks */
    CHECK_EQ(ring_push(&rx, 0xB1u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 240u, &len), CDC_IN_NONE);
    CHECK_EQ(ring_push(&rx, 0xB2u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 200u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_last_count, 2);
    CHECK_EQ(u.in.partial_activity_ms, 0x0000u);
    CHECK_EQ(u.in.partial_activity_tick, 200u);
    /* 259 ticks since partial start (>=250), idle only 49 ticks. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 249u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 2);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 2);
    CHECK_EQ(buf[0], 0xB1u);
    CHECK_EQ(buf[1], 0xB2u);
    usb_cdc_in_sent(&u, len);

    /* T29 fast 16-bit timing equivalence checks: the compact (ms, tick)
     * comparison must preserve the old 32-bit elapsed_ticks semantics at
     * every edge (negative same-ms tick delta clamped to 0, dms >= 2 always
     * due, exact 1 ms/250-tick boundary with tick phase, and baud 0 falling
     * back to the probe rate). */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    u.mode.uart_baud = MSP430PROG_PROBE_BAUD;
    CHECK_EQ(ring_push(&rx, 0xD1u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 500, 200u, &len), CDC_IN_NONE);
    /* Bogus earlier tick in the same ms clamps elapsed to 0, never flushes. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 500, 100u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 500, 209u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);

    /* dms == 2 (with a tick value below since_tick) is at least 251 ticks,
     * above every 1 ms-capped threshold, so it flushes immediately. */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    CHECK_EQ(ring_push(&rx, 0xD2u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 500, 200u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 502, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);

    /* Exact 250-tick flush boundary with sub-ms phase: 9600 baud caps the
     * idle gap at 250 ticks, so at (501,199) elapsed=249 must hold while
     * (501,200) elapsed=250 flushes. */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    u.mode.uart_baud = 9600UL;
    CHECK_EQ(ring_push(&rx, 0xD3u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 500, 200u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_idle_ticks, 250);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 501, 199u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 501, 200u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);

    /* Baud 0 falls back to the probe rate: 9-tick idle gap. */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    u.mode.uart_baud = 0UL;
    CHECK_EQ(ring_push(&rx, 0xD4u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 600, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_idle_ticks, 9);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 600, 9u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);

    /* Continuous 1 Mbaud stream simulation: one UART byte every 2.5 Timer0
     * ticks (10 us) with the main loop polling every tick.  5 full packets
     * plus a 20-byte tail: no ZLP or short packet may appear inside the
     * stream; full 64-byte packets go out as soon as they form, the ZLP grace
     * is cancelled whenever the next byte arrives, and only the final tail
     * flushes as one short packet after the idle gap. */
    usb_cdc_init(&u);
    configure_device(&u);
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    ms = 0;
    tick = 0;
    pushed = 0;
    full_packets = 0;
    short_packets = 0;
    short_len = 0;
    zlp_packets = 0;
    for (step = 0; step < 1200u; step++) {
        if (pushed < 340u && ((step % 5u) == 0u || (step % 5u) == 2u)) {
            CHECK_EQ(ring_push(&rx, (uint8_t)pushed), 1);
            pushed++;
        }
        {
            cdc_in_action_t act = usb_cdc_in_plan(&u, &rx, ms, tick, &len);
            if (act == CDC_IN_DATA) {
                CHECK_EQ(ring_pop_buf(&rx, buf, len), len);
                if (len == 64u) {
                    if (short_packets == 0u) {
                        full_packets++;
                    }
                } else {
                    if (short_packets == 0u && pushed == 340u) {
                        short_packets++;
                        short_len = len;
                    } else {
                        /* A short packet before the stream stopped would be
                         * fragmentation; record it as extra short packets. */
                        short_packets++;
                    }
                }
                usb_cdc_in_sent(&u, len);
            } else if (act == CDC_IN_ZLP) {
                zlp_packets++;
                usb_cdc_in_sent(&u, 0);
            }
        }
        if (pushed == 340u && short_packets != 0u) {
            break;
        }
        tick++;
        if (tick >= ticks_per_ms) {
            tick = 0;
            ms++;
        }
    }
    CHECK_EQ(pushed, 340);
    CHECK_EQ(full_packets, 5);
    CHECK_EQ(short_packets, 1);
    CHECK_EQ(short_len, 20);
    CHECK_EQ(zlp_packets, 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(ring_count(&rx), 0);

    /* ZLP grace wrap with the exact 64-byte boundary: full packet at
     * 0xFFFF, empty grace starts at 0xFFFF, ZLP sent at 0x0000. */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0xC0u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);
    CHECK_EQ(u.in.zlp_since_ms, 0xFFFFu);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 249u, &len), CDC_IN_NONE);
    if (MSP430PROG_IN_ZLP_GRACE_MS == 1u) {
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 0u, &len), CDC_IN_ZLP);
        CHECK_EQ(len, 0);
    }
    usb_cdc_in_sent(&u, 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.zlp_waiting, 0);

    /*
     * T19-F1: coherent (ms, Timer0 tick) sampling.  A compare match can
     * reset TCNT0 to 0 in hardware and set OCF0A before the ISR increments
     * s_ms; masking interrupts around the read cannot prevent the split
     * because the pending ISR is delayed until the atomic block exits.  A
     * raw sample with OCF0A pending before/after the read (or with s_ms
     * changing across it) must be rejected and retried, never stored as
     * stale_ms + post-wrap tick.
     */
    CHECK_EQ(usb_cdc_time_sample_ok(1000u, 1000u, 0u, 0u), 1u);
    /* Match before the read: stale s_ms paired with post-wrap tick. */
    CHECK_EQ(usb_cdc_time_sample_ok(1000u, 1000u, 1u, 0u), 0u);
    /* Match during the read (tick read before or after the wrap). */
    CHECK_EQ(usb_cdc_time_sample_ok(1000u, 1000u, 0u, 1u), 0u);
    CHECK_EQ(usb_cdc_time_sample_ok(1000u, 1000u, 1u, 1u), 0u);
    /* Defensive: a millisecond change across the raw read is also rejected. */
    CHECK_EQ(usb_cdc_time_sample_ok(1000u, 1001u, 0u, 0u), 0u);
    CHECK_EQ(usb_cdc_time_sample_ok(0xFFFFu, 0x0000u, 0u, 0u), 0u);
    /* Coherent sample at either side of the 16-bit wrap is accepted. */
    CHECK_EQ(usb_cdc_time_sample_ok(0xFFFFu, 0xFFFFu, 0u, 0u), 1u);
    CHECK_EQ(usb_cdc_time_sample_ok(0x0000u, 0x0000u, 0u, 0u), 1u);

    /*
     * Discriminating consequence of accepting a straddled sample: the stale
     * timestamp (1000, 5) is ~1 ms older than the real post-wrap instant
     * (1001, 5).  An 8-tick-later follow-up at (1001, 13) is below the
     * 9-tick idle gap, but elapsed_ticks() would compute 258 ticks and flush
     * the partial packet early.  With the coherent stored pair (1001, 5)
     * the same follow-up stays below the idle gap and flushes at (1001, 14).
     */
    usb_cdc_init(&u);
    configure_device(&u);
    ring_init(&rx, storage, 128);
    CHECK_EQ(ring_push(&rx, 0x91u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000u, 5u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1001u, 13u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);

    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    CHECK_EQ(ring_push(&rx, 0x92u), 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1001u, 5u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1001u, 13u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1001u, 14u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 1);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 1);
    CHECK_EQ(buf[0], 0x92u);
    usb_cdc_in_sent(&u, len);

    /*
     * Same straddle at the full-packet/empty transition: a stale grace start
     * (1000) makes the next coherent sample (1001) satisfy the 1 ms grace
     * immediately, whereas the coherent start (1001) still defers the ZLP
     * until the millisecond advances.
     */
    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000u, 240u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000u, 0u, &len), CDC_IN_NONE); /* stale */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1001u, 20u, &len), CDC_IN_ZLP);
    usb_cdc_in_sent(&u, 0);

    usb_cdc_data_reset(&u);
    ring_flush(&rx);
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000u, 240u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    (void)ring_pop_buf(&rx, buf, len);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1001u, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1001u, 20u, &len), CDC_IN_NONE);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1002u, 0u, &len), CDC_IN_ZLP);
    usb_cdc_in_sent(&u, 0);
}

/* ------------------------------------------------------------------ */
/* RX overflow recovery and RX-only flush                              */
/* ------------------------------------------------------------------ */

static void test_overflow_recovery(void)
{
    uint8_t storage[8];
    ring_t r;
    uint8_t i;
    uint16_t k;

    /* ring_take_overflow swaps out the pending count and clears it, so a
     * later drop is reported again rather than suppressed. */
    ring_init(&r, storage, 8);
    CHECK_EQ(ring_take_overflow(&r), 0);
    for (i = 0; i < 7u; i++) {
        CHECK_EQ(ring_push(&r, i), 1);
    }
    CHECK_EQ(ring_push(&r, 0xAAu), 0);
    CHECK_EQ(r.overflow, 1);
    CHECK_EQ(ring_take_overflow(&r), 1);
    CHECK_EQ(r.overflow, 0);
    CHECK_EQ(ring_take_overflow(&r), 0);
    CHECK_EQ(ring_push(&r, 0xBBu), 0);
    CHECK_EQ(ring_take_overflow(&r), 1);
    CHECK_EQ(r.overflow, 0);

    /* Saturation at 0xFF must stay detectable (the old != last-seen
     * comparison lost every drop once the counter stopped changing). */
    ring_init(&r, storage, 8);
    for (i = 0; i < 7u; i++) {
        CHECK_EQ(ring_push(&r, i), 1);
    }
    for (k = 0; k < 300u; k++) {
        CHECK_EQ(ring_push(&r, 0x55u), 0);
    }
    CHECK_EQ(r.overflow, 255);
    CHECK_EQ(ring_take_overflow(&r), 255);
    CHECK_EQ(r.overflow, 0);

    /* Repeated overflows after the saturation clear are all reported. */
    for (i = 0; i < 3u; i++) {
        CHECK_EQ(ring_push(&r, 0x66u), 0);
        CHECK_EQ(r.overflow, 1);
        CHECK_EQ(ring_take_overflow(&r), 1);
        CHECK_EQ(r.overflow, 0);
    }

    /* Saturate again after clearing and still detect a fresh drop. */
    for (k = 0; k < 300u; k++) {
        CHECK_EQ(ring_push(&r, 0x77u), 0);
    }
    CHECK_EQ(r.overflow, 255);
    CHECK_EQ(ring_take_overflow(&r), 255);
    CHECK_EQ(r.overflow, 0);
    CHECK_EQ(ring_push(&r, 0x88u), 0);
    CHECK_EQ(ring_take_overflow(&r), 1);
    CHECK_EQ(r.overflow, 0);

    /* Main's RX-overflow recovery path: take the overflow, flush only the
     * RX ring, reset the IN packetizer and report OverRun.  Accepted
     * PC->2560 bytes in the TX ring must survive every recovery round. */
    {
        usb_cdc_t u;
        uint8_t rx_storage[128];
        uint8_t tx_storage[128];
        uint8_t payload[40];
        uint8_t sink[64];
        uint8_t nbuf[10];
        uint8_t b;
        ring_t rx;
        ring_t tx;
        uint8_t len = 0;
        uint8_t round;

        usb_cdc_init(&u);
        configure_device(&u);
        ring_init(&rx, rx_storage, 128);
        ring_init(&tx, tx_storage, 128);
        for (i = 0; i < (uint8_t)sizeof(payload); i++) {
            payload[i] = (uint8_t)(0x40u + i);
            CHECK_EQ(ring_push(&tx, payload[i]), 1);
        }
        CHECK_EQ(ring_count(&tx), 40);
        CHECK_EQ(ring_free(&tx), 87);

        for (round = 0; round < 3u; round++) {
            uint16_t drops = (round == 1u) ? 1u : 300u;
            uint8_t expected = (round == 1u) ? 1u : 255u;
            uint8_t seq = u.data_flush_seq;

            /* Arm the IN packetizer (zlp_due) to prove it is reset. */
            for (i = 0; i < 64u; i++) {
                CHECK_EQ(ring_push(&rx, i), 1);
            }
            CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 0u, &len), CDC_IN_DATA);
            CHECK_EQ(len, 64);
            CHECK_EQ(ring_pop_buf(&rx, sink, len), 64);
            usb_cdc_in_sent(&u, len);
            CHECK_EQ(u.in.zlp_due, 1);
            /* Arm the deferred-ZLP grace too so the flush must clear it. */
            CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 0u, &len), CDC_IN_NONE);
            CHECK_EQ(u.in.zlp_waiting, 1);

            /* Fill RX, then overflow (saturate, single, saturate again). */
            for (i = 0; i < 127u; i++) {
                CHECK_EQ(ring_push(&rx, (uint8_t)(0x80u + i)), 1);
            }
            for (k = 0; k < drops; k++) {
                CHECK_EQ(ring_push(&rx, 0xFFu), 0);
            }
            CHECK_EQ(rx.overflow, expected);

            CHECK_EQ(ring_take_overflow(&rx), expected);
            CHECK_EQ(rx.overflow, 0);

            /* RX-only flush/reset equivalent to main's flush_rx_path(). */
            ring_flush(&rx);
            usb_cdc_data_reset(&u);
            CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
            usb_cdc_report_error(&u, CDC_SERIAL_STATE_OVERRUN);

            CHECK_EQ(rx.overflow, 0);
            CHECK_EQ(ring_count(&rx), 0);
            CHECK_EQ(u.in.zlp_due, 0);
            CHECK_EQ(u.in.zlp_waiting, 0);
            CHECK_EQ(u.in.zlp_since_ms, 0);
            CHECK_EQ(u.in.partial_waiting, 0);
            CHECK_EQ(u.in.partial_since_tick, 0);
            CHECK_EQ(u.in.partial_idle_ticks, 0);
            CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2000, 0u, &len), CDC_IN_NONE);
            CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
            CHECK((nbuf[8] & (uint8_t)CDC_SERIAL_STATE_OVERRUN) != 0);

            /* TX ring and its EP2 backpressure space are untouched. */
            CHECK_EQ(ring_count(&tx), 40);
            CHECK_EQ(ring_free(&tx), 87);
            CHECK_EQ(tx.overflow, 0);
        }

        /* The accepted PC->2560 payload is still intact and in order. */
        for (i = 0; i < (uint8_t)sizeof(payload); i++) {
            CHECK_EQ(ring_pop(&tx, &b), 1);
            CHECK_EQ(b, payload[i]);
        }
        CHECK_EQ(ring_count(&tx), 0);
    }

    /* RX overflow while a partial packet is waiting (not zlp_due) must also
     * reset partial_waiting/partial_since_ms and report OverRun, while the
     * TX ring keeps its accepted bytes and backpressure space. */
    {
        usb_cdc_t u;
        uint8_t rx_storage[128];
        uint8_t tx_storage[8];
        uint8_t nbuf[10];
        ring_t rx;
        ring_t tx;
        uint8_t len = 0;
        uint8_t b;
        static const uint8_t preserved[4] = {0x10u, 0x20u, 0x30u, 0x40u};

        usb_cdc_init(&u);
        configure_device(&u);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
        ring_init(&rx, rx_storage, 128);
        ring_init(&tx, tx_storage, 8); /* 7 usable bytes */
        for (i = 0; i < 4u; i++) {
            CHECK_EQ(ring_push(&tx, preserved[i]), 1);
        }
        for (i = 0; i < 3u; i++) {
            CHECK_EQ(ring_push(&rx, (uint8_t)(0x90u + i)), 1);
        }
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0xFFFFu, 0u, &len), CDC_IN_NONE);
        CHECK_EQ(u.in.partial_waiting, 1);
        CHECK_EQ(u.in.partial_since_ms, 0xFFFFu);

        /* Fill the remaining RX capacity, then saturate the drop counter. */
        for (i = 0; i < 124u; i++) {
            CHECK_EQ(ring_push(&rx, 0x55u), 1);
        }
        for (k = 0; k < 300u; k++) {
            CHECK_EQ(ring_push(&rx, 0x66u), 0);
        }
        CHECK_EQ(rx.overflow, 255);
        CHECK_EQ(ring_take_overflow(&rx), 255);
        CHECK_EQ(rx.overflow, 0);

        ring_flush(&rx);
        usb_cdc_data_reset(&u);
        usb_cdc_report_error(&u, CDC_SERIAL_STATE_OVERRUN);
        CHECK_EQ(u.in.partial_waiting, 0);
        CHECK_EQ(u.in.partial_since_ms, 0);
        CHECK_EQ(u.in.partial_since_tick, 0);
        CHECK_EQ(u.in.partial_activity_ms, 0);
        CHECK_EQ(u.in.partial_activity_tick, 0);
        CHECK_EQ(u.in.partial_idle_ticks, 0);
        CHECK_EQ(u.in.partial_last_count, 0);
        CHECK_EQ(u.in.zlp_due, 0);
        CHECK_EQ(u.in.zlp_waiting, 0);
        CHECK_EQ(u.in.zlp_since_ms, 0);
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, 0x0000u, 0u, &len), CDC_IN_NONE);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
        CHECK_EQ(nbuf[8], CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR |
                           CDC_SERIAL_STATE_OVERRUN);
        CHECK_EQ(ring_count(&tx), 4);
        CHECK_EQ(ring_free(&tx), 3);
        for (i = 0; i < 4u; i++) {
            CHECK_EQ(ring_pop(&tx, &b), 1);
            CHECK_EQ(b, preserved[i]);
        }
        CHECK_EQ(ring_count(&tx), 0);
    }

    /* C08: TX overflow defense-in-depth path.  Under the single-context
     * backpressure design usb_cdc_out_plan() prevents TX ring overflow, but
     * main still takes/clears the TX overflow counter atomically and reports
     * SERIAL_STATE OverRun without flushing accepted PC->2560 bytes. */
    {
        usb_cdc_t u;
        uint8_t tx_storage[8];
        uint8_t nbuf[10];
        uint8_t b;
        static const uint8_t accepted[3] = {0xA1u, 0xB2u, 0xC3u};
        ring_t tx;

        usb_cdc_init(&u);
        configure_device(&u);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
        CHECK_EQ(nbuf[8], CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
        ring_init(&tx, tx_storage, 8); /* 7 usable bytes */
        for (i = 0; i < 3u; i++) {
            CHECK_EQ(ring_push(&tx, accepted[i]), 1);
        }
        CHECK_EQ(ring_take_overflow(&tx), 0);
        CHECK_EQ(ring_push(&tx, 0x11u), 1);
        CHECK_EQ(ring_push(&tx, 0x12u), 1);
        CHECK_EQ(ring_push(&tx, 0x13u), 1);
        CHECK_EQ(ring_push(&tx, 0x14u), 1);
        CHECK_EQ(ring_push(&tx, 0x21u), 0);
        CHECK_EQ(ring_push(&tx, 0x22u), 0);
        CHECK_EQ(tx.overflow, 2);

        /* Main's take/clear + report sequence. */
        CHECK_EQ(ring_take_overflow(&tx), 2);
        CHECK_EQ(tx.overflow, 0);
        CHECK_EQ(ring_take_overflow(&tx), 0);
        usb_cdc_report_error(&u, CDC_SERIAL_STATE_OVERRUN);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
        CHECK_EQ(nbuf[8], CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR |
                           CDC_SERIAL_STATE_OVERRUN);
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 0);

        /* A drop after the clear is reported again. */
        CHECK_EQ(ring_push(&tx, 0x33u), 0);
        CHECK_EQ(ring_take_overflow(&tx), 1);
        CHECK_EQ(tx.overflow, 0);

        /* Accepted TX bytes were not flushed and remain in order. */
        CHECK_EQ(ring_count(&tx), 7);
        CHECK_EQ(ring_free(&tx), 0);
        for (i = 0; i < 3u; i++) {
            CHECK_EQ(ring_pop(&tx, &b), 1);
            CHECK_EQ(b, accepted[i]);
        }
        CHECK_EQ(ring_pop(&tx, &b), 1);
        CHECK_EQ(b, 0x11u);
        CHECK_EQ(ring_pop(&tx, &b), 1);
        CHECK_EQ(b, 0x12u);
        CHECK_EQ(ring_pop(&tx, &b), 1);
        CHECK_EQ(b, 0x13u);
        CHECK_EQ(ring_pop(&tx, &b), 1);
        CHECK_EQ(b, 0x14u);
        CHECK_EQ(ring_count(&tx), 0);

        /* Saturated TX overflow is still detected after clearing and never
         * flushes the accepted PC->2560 bytes. */
        for (i = 0; i < 7u; i++) {
            CHECK_EQ(ring_push(&tx, (uint8_t)(0x60u + i)), 1);
        }
        for (k = 0; k < 300u; k++) {
            CHECK_EQ(ring_push(&tx, 0xEEu), 0);
        }
        CHECK_EQ(tx.overflow, 255);
        CHECK_EQ(ring_take_overflow(&tx), 255);
        CHECK_EQ(tx.overflow, 0);
        CHECK_EQ(ring_push(&tx, 0xEFu), 0);
        CHECK_EQ(ring_take_overflow(&tx), 1);
        CHECK_EQ(tx.overflow, 0);
        CHECK_EQ(ring_count(&tx), 7);
        CHECK_EQ(ring_free(&tx), 0);
        for (i = 0; i < 7u; i++) {
            CHECK_EQ(ring_pop(&tx, &b), 1);
            CHECK_EQ(b, (uint8_t)(0x60u + i));
        }
        CHECK_EQ(ring_count(&tx), 0);
    }
}

/* ------------------------------------------------------------------ */
/* A02: portable packetizer flush reset semantics                      */
/* ------------------------------------------------------------------ */

static void test_flush_packetizer_reset(void)
{
    usb_cdc_t u;
    uint8_t storage[128];
    ring_t rx;
    uint8_t buf[64];
    uint8_t len = 0;
    uint8_t i;
    uint8_t seq;

    ring_init(&rx, storage, 128);
    usb_cdc_init(&u);
    configure_device(&u);

    /* A full packet arms zlp_due.  Flushing must clear it so an empty ring
     * never emits a stale ZLP and fresh data starts clean framing. */
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);
    seq = u.data_flush_seq;
    usb_cdc_data_reset(&u);
    CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.zlp_waiting, 0);
    CHECK_EQ(u.in.zlp_since_ms, 0);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.partial_since_tick, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(len, 0);

    /* New short data waits a full flush window from the reset, not from an
     * earlier packet/partial timer. */
    for (i = 0; i < 5u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x30u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 2000);
    if (MSP430PROG_IN_FLUSH_MS > 1u) {
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, (uint16_t)(2000 + MSP430PROG_IN_FLUSH_MS - 1u), 0u, &len), CDC_IN_NONE);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, (uint16_t)(2000 + MSP430PROG_IN_FLUSH_MS), 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 5);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 5);
    CHECK_EQ(buf[0], 0x30);
    CHECK_EQ(buf[4], 0x34);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);

    /* Flushing while a partial packet waits clears partial_waiting/since so
     * remaining post-flush ring bytes start a fresh timer. */
    for (i = 0; i < 3u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x50u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 3000);
    usb_cdc_data_reset(&u);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.partial_since_ms, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3001, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 3001);
    if (MSP430PROG_IN_FLUSH_MS > 1u) {
        CHECK_EQ(usb_cdc_in_plan(&u, &rx, (uint16_t)(3001 + MSP430PROG_IN_FLUSH_MS - 1u), 0u, &len), CDC_IN_NONE);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, (uint16_t)(3001 + MSP430PROG_IN_FLUSH_MS), 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 3);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 3);
    CHECK_EQ(buf[0], 0x50);
    CHECK_EQ(buf[2], 0x52);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);
}

/* ------------------------------------------------------------------ */
/* A17: SET_CONFIGURATION resets bridge/probe/notification state       */
/* ------------------------------------------------------------------ */

static void test_configuration_reset(void)
{
    usb_cdc_t u;
    uint8_t coding[7];
    uint8_t out[16];
    int pk = 0;
    int ll = 0;
    int stalled = 0;
    int n;
    uint8_t seq;
    uint8_t gen;

    usb_cdc_init(&u);
    configure_device(&u);
    u.mode.uart_dirty = 0;

    /* Keep an address while entering pass-through with a pending error
     * notification and halted EP2. */
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_ADDRESS, 0x15, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    u.address_changed = 0;
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x02, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[2], 1);
    make_coding(coding, 115200UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(set_control_line(&u, 3), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.dtr_out_high, 0);
    CHECK_EQ(u.mode.dtr, 1);
    CHECK_EQ(u.mode.rts, 1);
    CHECK_EQ(u.control_line_state, 3);
    CHECK_EQ(u.mode.coding_valid, 1);
    usb_cdc_report_error(&u, CDC_SERIAL_STATE_OVERRUN | CDC_SERIAL_STATE_FRAMING);
    CHECK_EQ(u.notify_pending, 1);

    /* SET_CONFIGURATION(0) deconfigures: probes/high PD7, defaults coding,
     * clears logical lines, notifications/error latches, halts, packetizer. */
    seq = u.data_flush_seq;
    gen = u.config_generation;
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 0, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.configured, 0);
    CHECK_EQ(u.config_value, 0);
    CHECK_EQ(u.config_generation, (uint8_t)(gen + 1u));
    CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.dtr, 0);
    CHECK_EQ(u.mode.rts, 0);
    CHECK_EQ(u.mode.coding_valid, 0);
    CHECK_EQ(u.mode.coding_baud, MSP430PROG_PROBE_BAUD);
    CHECK_EQ(u.mode.coding_8n1, 1);
    CHECK_EQ(u.mode.uart_baud, MSP430PROG_PROBE_BAUD);
    CHECK_EQ(u.mode.uart_dirty, 1);
    CHECK_EQ(u.control_line_state, 0);
    CHECK_EQ(u.notify_pending, 0);
    CHECK_EQ(u.serial_state, CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
    CHECK_EQ(u.ep_halt[0], 0);
    CHECK_EQ(u.ep_halt[1], 0);
    CHECK_EQ(u.ep_halt[2], 0);
    CHECK_EQ(u.ep_halt[3], 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.address, 0x15); /* USB address is preserved */
    CHECK_EQ(u.address_changed, 0);
    {
        uint8_t nbuf[10];
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 0);
    }

    /* Stored line coding is back to the default; GET_LINE_CODING stalls
     * while deconfigured (C02), then returns the default once configured. */
    CHECK_EQ(u.line_coding[0], 0x40);
    CHECK_EQ(u.line_coding[1], 0x42);
    CHECK_EQ(u.line_coding[2], 0x0F);
    CHECK_EQ(u.line_coding[3], 0x00);
    CHECK_EQ(u.line_coding[4], 0);
    CHECK_EQ(u.line_coding[5], 0);
    CHECK_EQ(u.line_coding[6], 8);
    CHECK_EQ(ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out,
                     sizeof(out), &pk, &ll, &stalled), -1);
    CHECK_EQ(stalled, 1);
    configure_device(&u);
    memset(out, 0, sizeof(out));
    n = ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 7);
    CHECK_EQ(out[0], 0x40);
    CHECK_EQ(out[1], 0x42);
    CHECK_EQ(out[2], 0x0F);
    CHECK_EQ(out[3], 0x00);
    CHECK_EQ(out[6], 8);

    /* Re-setting configuration 1 while already configured also resets the
     * bridge state (host may re-issue SET_CONFIGURATION) and queues a fresh
     * initial DCD|DSR SERIAL_STATE notification (C05). */
    configure_device(&u);
    u.mode.uart_dirty = 0;
    make_coding(coding, 57600UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(set_control_line(&u, 1), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.dtr_out_high, 0);
    usb_cdc_report_error(&u, CDC_SERIAL_STATE_PARITY);
    seq = u.data_flush_seq;
    gen = u.config_generation;
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 1, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.configured, 1);
    CHECK_EQ(u.config_value, 1);
    CHECK_EQ(u.config_generation, (uint8_t)(gen + 1u));
    CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.dtr, 0);
    CHECK_EQ(u.mode.rts, 0);
    CHECK_EQ(u.mode.coding_valid, 0);
    CHECK_EQ(u.mode.coding_baud, MSP430PROG_PROBE_BAUD);
    CHECK_EQ(u.mode.uart_baud, MSP430PROG_PROBE_BAUD);
    CHECK_EQ(u.mode.uart_dirty, 1);
    CHECK_EQ(u.control_line_state, 0);
    CHECK_EQ(u.notify_pending, 1);
    CHECK_EQ(u.serial_state, CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
    CHECK_EQ(u.line_coding[0], 0x40);
    CHECK_EQ(u.line_coding[3], 0x00);
    {
        uint8_t nbuf[10];
        CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
        CHECK_EQ(nbuf[8], CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
        CHECK_EQ(u.notify_pending, 0);
    }

    /* Configuration change 0 -> 1: deconfiguration clears pass-through and
     * pending notifications; unconfigured CDC requests stall (C02) and cannot
     * arm pass-through; reconfiguration cancels any stale error latch and
     * queues a fresh initial DCD|DSR notification (C05). */
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 0, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    u.mode.uart_dirty = 0;
    make_coding(coding, 250000UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), -1);
    CHECK_EQ(set_control_line(&u, 3), -1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.control_line_state, 0);
    CHECK_EQ(u.mode.coding_valid, 0);
    CHECK_EQ(u.serial_state, CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
    usb_cdc_report_error(&u, CDC_SERIAL_STATE_OVERRUN);
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 1, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.configured, 1);
    CHECK_EQ(u.config_value, 1);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.coding_valid, 0);
    CHECK_EQ(u.mode.uart_baud, MSP430PROG_PROBE_BAUD);
    CHECK_EQ(u.mode.uart_dirty, 1);
    CHECK_EQ(u.notify_pending, 1);
    CHECK_EQ(u.serial_state, CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);

    /* Invalid SET_CONFIGURATION requests still stall without changing state. */
    gen = u.config_generation;
    seq = u.data_flush_seq;
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 2, 0, 0, &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(u.config_generation, gen);
    CHECK_EQ(u.data_flush_seq, seq);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_dirty, 1);
}

/* ------------------------------------------------------------------ */
/* A14: halt feature state and per-request toggle reset flags          */
/* ------------------------------------------------------------------ */

static void test_halt_toggle_requests(void)
{
    usb_cdc_t u;
    uint8_t out[16];
    int pk = 0;
    int ll = 0;
    int stalled = 0;
    int n;

    usb_cdc_init(&u);
    CHECK_EQ(u.ep_halt[1], 0);
    CHECK_EQ(u.ep_halt[2], 0);
    CHECK_EQ(u.ep_halt[3], 0);
    CHECK_EQ(u.ep_toggle_reset[1], 0);
    CHECK_EQ(u.ep_toggle_reset[2], 0);
    CHECK_EQ(u.ep_toggle_reset[3], 0);
    configure_device(&u);

    /* CLEAR_FEATURE on an already-unhalted endpoint still requests RSTDT
     * (host may resynchronise the data toggle without a preceding halt). */
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 0, 0x83, 0,
                         &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[3], 0);
    CHECK_EQ(u.ep_toggle_reset[3], 1);
    CHECK_EQ(u.ep_toggle_reset[2], 0);
    CHECK_EQ(u.ep_toggle_reset[1], 0);
    CHECK_EQ(u.halt_dirty, 1); /* T29: HAL halt sync requested */

    /* Simulate the HAL consuming the request; a repeated CLEAR_FEATURE must
     * raise it again while GET_STATUS still reports unhalted. */
    u.ep_toggle_reset[3] = 0;
    u.halt_dirty = 0;
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 0, 0x83, 0,
                         &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[3], 0);
    CHECK_EQ(u.ep_toggle_reset[3], 1);
    CHECK_EQ(u.halt_dirty, 1);
    n = ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x83, 2, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 2);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[1], 0);

    /* SET_FEATURE sets halt without a toggle-reset request. */
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x83, 0,
                         &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[3], 1);
    CHECK_EQ(u.ep_toggle_reset[3], 0);
    n = ctrl_in(&u, 0x82, USB_REQ_GET_STATUS, 0, 0x83, 2, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 2);
    CHECK_EQ(out[0], 1);
    CHECK_EQ(out[1], 0);

    /* Repeated SET_FEATURE keeps halt and does not queue RSTDT. */
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x83, 0,
                         &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[3], 1);
    CHECK_EQ(u.ep_toggle_reset[3], 0);

    /* Clearing a halted endpoint clears the halt and requests toggle reset. */
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 0, 0x83, 0,
                         &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[3], 0);
    CHECK_EQ(u.ep_toggle_reset[3], 1);

    /* A following SET_FEATURE before the HAL poll supersedes the pending
     * toggle reset: the endpoint must stay halted. */
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x83, 0,
                         &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.ep_halt[3], 1);
    CHECK_EQ(u.ep_toggle_reset[3], 0);

    /* Each supported endpoint has its own flag. */
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 0, 0x02, 0,
                         &stalled), 1);
    CHECK_EQ(u.ep_halt[2], 0);
    CHECK_EQ(u.ep_toggle_reset[2], 1);
    CHECK_EQ(u.ep_toggle_reset[1], 0);
    CHECK_EQ(u.ep_toggle_reset[3], 0);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 0, 0x81, 0,
                         &stalled), 1);
    CHECK_EQ(u.ep_halt[1], 0);
    CHECK_EQ(u.ep_toggle_reset[1], 1);
    CHECK_EQ(u.ep_toggle_reset[2], 1);

    /* Invalid CLEAR_FEATURE requests stall and leave all flags unchanged. */
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 1, 0x02, 0,
                         &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 0, 0x04, 0,
                         &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_CLEAR_FEATURE, 0, 0x02, 1,
                         &stalled), 0);
    CHECK_EQ(stalled, 1);
    CHECK_EQ(u.ep_toggle_reset[1], 1);
    CHECK_EQ(u.ep_toggle_reset[2], 1);
    CHECK_EQ(u.ep_toggle_reset[3], 0);

    /* SET_CONFIGURATION clears pending toggle-reset requests as well as halt
     * state; bus reset clears them through full state reset. */
    configure_device(&u);
    CHECK_EQ(u.ep_halt[1], 0);
    CHECK_EQ(u.ep_halt[2], 0);
    CHECK_EQ(u.ep_halt[3], 0);
    CHECK_EQ(u.ep_toggle_reset[1], 0);
    CHECK_EQ(u.ep_toggle_reset[2], 0);
    CHECK_EQ(u.ep_toggle_reset[3], 0);
    CHECK_EQ(u.halt_dirty, 0); /* configure path resets/reallocates EPs */

    u.ep_toggle_reset[3] = 1;
    u.halt_dirty = 1;
    usb_cdc_bus_reset(&u);
    CHECK_EQ(u.halt_dirty, 0);
    CHECK_EQ(u.ep_toggle_reset[1], 0);
    CHECK_EQ(u.ep_toggle_reset[2], 0);
    CHECK_EQ(u.ep_toggle_reset[3], 0);
}

/* ------------------------------------------------------------------ */
/* A04: IN packetizer reset without flushing queued ring bytes        */
/* ------------------------------------------------------------------ */

static void test_in_reset_without_flush(void)
{
    usb_cdc_t u;
    uint8_t storage[128];
    uint8_t buf[64];
    ring_t rx;
    uint8_t len = 0;
    uint8_t seq;
    uint8_t i;

    ring_init(&rx, storage, 128);
    usb_cdc_init(&u);
    configure_device(&u);

    /* Arm a full 64-byte packet (zlp_due set), then queue fresh ring data
     * that must survive a halt FIFO/packetizer reset. */
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(len, 64);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    /* Start the deferred-ZLP grace as well so the halt reset clears it. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.zlp_waiting, 1);

    for (i = 0; i < 5u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x40u + i)), 1);
    }
    seq = u.data_flush_seq;
    usb_cdc_in_reset(&u);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.zlp_waiting, 0);
    CHECK_EQ(u.in.zlp_since_ms, 0);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.partial_since_ms, 0);
    CHECK_EQ(u.in.partial_since_tick, 0);
    CHECK_EQ(u.in.partial_activity_ms, 0);
    CHECK_EQ(u.in.partial_activity_tick, 0);
    CHECK_EQ(u.in.partial_idle_ticks, 0);
    CHECK_EQ(u.in.partial_last_count, 0);
    /* No ring flush has been requested and queued bytes are intact. */
    CHECK_EQ(u.data_flush_seq, seq);
    CHECK_EQ(ring_count(&rx), 5);

    /* Queued bytes start a fresh partial window after the reset; the stale
     * zlp_due does not force an immediate short/ZLP packet. */
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 1500, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(len, 0);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 1500);
    CHECK_EQ(u.in.partial_idle_ticks, 9);
    CHECK_EQ(u.in.partial_last_count, 5);
    if (MSP430PROG_IN_FLUSH_MS > 1u) {
        CHECK_EQ(usb_cdc_in_plan(&u, &rx,
                                 (uint16_t)(1500 + MSP430PROG_IN_FLUSH_MS - 1u), 0u,
                                 &len), CDC_IN_NONE);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx,
                             (uint16_t)(1500 + MSP430PROG_IN_FLUSH_MS), 0u, &len),
             CDC_IN_DATA);
    CHECK_EQ(len, 5);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 5);
    CHECK_EQ(buf[0], 0x40);
    CHECK_EQ(buf[4], 0x44);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);

    /* A pending partial-wait state resets without touching the ring or flush
     * sequence, so the next poll starts a fresh partial timer. */
    for (i = 0; i < 3u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)(0x50u + i)), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2000, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 2000);
    seq = u.data_flush_seq;
    usb_cdc_in_reset(&u);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.partial_since_ms, 0);
    CHECK_EQ(u.data_flush_seq, seq);
    CHECK_EQ(ring_count(&rx), 3);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 2001, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(u.in.partial_waiting, 1);
    CHECK_EQ(u.in.partial_since_ms, 2001);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx,
                             (uint16_t)(2001 + MSP430PROG_IN_FLUSH_MS), 0u, &len),
             CDC_IN_DATA);
    CHECK_EQ(len, 3);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 3);
    CHECK_EQ(buf[0], 0x50);
    CHECK_EQ(buf[2], 0x52);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 0);

    /* Empty-ring reset after zlp_due: no stale ZLP even with no partial
     * data waiting. */
    usb_cdc_data_reset(&u);
    for (i = 0; i < 64u; i++) {
        CHECK_EQ(ring_push(&rx, (uint8_t)i), 1);
    }
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3000, 0u, &len), CDC_IN_DATA);
    CHECK_EQ(ring_pop_buf(&rx, buf, len), 64);
    usb_cdc_in_sent(&u, len);
    CHECK_EQ(u.in.zlp_due, 1);
    seq = u.data_flush_seq;
    usb_cdc_in_reset(&u);
    CHECK_EQ(u.data_flush_seq, seq);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(usb_cdc_in_plan(&u, &rx, 3001, 0u, &len), CDC_IN_NONE);
    CHECK_EQ(len, 0);
}

/* ------------------------------------------------------------------ */
/* T30: plan_avail equivalence and fast 8-bit timing boundaries       */
/* ------------------------------------------------------------------ */

static uint32_t ref_elapsed_ticks(uint16_t now_ms, uint8_t now_tick,
                                  uint16_t since_ms, uint8_t since_tick)
{
    uint32_t dms = (uint16_t)(now_ms - since_ms);
    int32_t ticks = (int32_t)(dms * (uint32_t)MSP430PROG_TIME_TICKS_PER_MS) +
                    (int32_t)now_tick - (int32_t)since_tick;

    return (ticks > 0) ? (uint32_t)ticks : 0u;
}

static void test_t30_in_plan_avail_and_timing(void)
{
    usb_cdc_t u1;
    usb_cdc_t u2;
    ring_t r1;
    ring_t r2;
    uint8_t b1[128];
    uint8_t b2[128];
    uint8_t i;
    uint8_t avail;
    uint8_t len1 = 0xAAu;
    uint8_t len2 = 0x55u;
    uint8_t zlp;
    uint8_t idx;
    static const uint16_t ms_cases[][2] = {
        {0u, 0u}, {1u, 1u}, {0xFFFFu, 0xFFFFu}, {0xFFFFu, 0u},
        {0u, 0xFFFFu}, {0x1234u, 0x1234u}, {0x1234u, 0x1233u},
        {0x1233u, 0x1234u}, {0u, 1u}, {1u, 0u}, {0xFFFFu, 0xFFFEu},
        {0x8000u, 0x7FFFu}
    };
    static const uint16_t idle_thresholds[] = {1u, 9u, 249u, 250u};

    /* Public wrapper and snapshot helper must produce identical actions,
     * lengths and packetizer state for every ring fill level and zlp_due. */
    for (zlp = 0u; zlp < 2u; zlp++) {
        for (avail = 0u; avail <= 64u; avail++) {
            usb_cdc_init(&u1);
            usb_cdc_init(&u2);
            u1.configured = 1u;
            u2.configured = 1u;
            u1.in.zlp_due = zlp;
            u2.in.zlp_due = zlp;
            ring_init(&r1, b1, (uint8_t)sizeof(b1));
            ring_init(&r2, b2, (uint8_t)sizeof(b2));
            for (i = 0u; i < avail; i++) {
                (void)ring_push(&r1, (uint8_t)(i + 0x20u));
                (void)ring_push(&r2, (uint8_t)(i + 0x20u));
            }
            len1 = 0xAAu;
            len2 = 0x55u;
            CHECK_EQ(usb_cdc_in_plan(&u1, &r1, 1234u, 17u, &len1),
                     usb_cdc_in_plan_avail(&u2, avail, 1234u, 17u, &len2));
            CHECK_EQ(len1, len2);
            CHECK_EQ(memcmp(&u1, &u2, sizeof(u1)), 0);
            CHECK_EQ(ring_count(&r1), avail);
            CHECK_EQ(ring_count(&r2), avail);
        }
    }

    /* Idle-gap threshold: isolate the partial-activity comparison by making
     * the partial_since timestamp equal to now (flush threshold not due).
     * The fast 8-bit path must match the reference 32-bit calculation for
     * every ms wrap and tick-boundary combination. */
    for (idx = 0u; idx < (uint8_t)(sizeof(idle_thresholds) /
                                   sizeof(idle_thresholds[0]));
         idx++) {
        uint16_t th = idle_thresholds[idx];
        static const uint8_t tick_cases[] = {0u, 1u, 8u, 9u, 10u, 248u, 249u};
        uint8_t ti;
        uint8_t tj;
        uint8_t mc;

        for (mc = 0u; mc < (uint8_t)(sizeof(ms_cases) / sizeof(ms_cases[0]));
             mc++) {
            for (ti = 0u; ti < (uint8_t)(sizeof(tick_cases));
                 ti++) {
                for (tj = 0u; tj < (uint8_t)(sizeof(tick_cases));
                     tj++) {
                    uint8_t expect;
                    cdc_in_action_t act;

                    usb_cdc_init(&u1);
                    u1.configured = 1u;
                    ring_init(&r1, b1, (uint8_t)sizeof(b1));
                    (void)ring_push(&r1, 1u);
                    (void)ring_push(&r1, 2u);
                    (void)ring_push(&r1, 3u);
                    u1.in.partial_waiting = 1u;
                    u1.in.partial_last_count = 3u;
                    u1.in.partial_idle_ticks = th;
                    u1.in.partial_since_ms = ms_cases[mc][0];
                    u1.in.partial_since_tick = tick_cases[ti];
                    u1.in.partial_activity_ms = ms_cases[mc][1];
                    u1.in.partial_activity_tick = tick_cases[tj];
                    len1 = 0u;
                    act = usb_cdc_in_plan(&u1, &r1, ms_cases[mc][0],
                                          tick_cases[ti], &len1);
                    expect =
                        (ref_elapsed_ticks(ms_cases[mc][0], tick_cases[ti],
                                           ms_cases[mc][1], tick_cases[tj]) >=
                         th)
                            ? 1u
                            : 0u;
                    CHECK_EQ(act, expect ? CDC_IN_DATA : CDC_IN_NONE);
                    CHECK_EQ(len1, expect ? 3u : 0u);
                }
            }
        }
    }

    /* Flush upper bound (MSP430PROG_IN_FLUSH_MS): isolate the partial_since
     * comparison by making activity equal to now (idle threshold not due). */
    {
        uint32_t flush_ticks =
            (uint32_t)MSP430PROG_IN_FLUSH_MS *
            (uint32_t)MSP430PROG_TIME_TICKS_PER_MS;
        static const uint8_t tick_cases[] = {0u, 1u, 249u};
        uint8_t ti;
        uint8_t tj;
        uint8_t mc;

        for (mc = 0u; mc < (uint8_t)(sizeof(ms_cases) / sizeof(ms_cases[0]));
             mc++) {
            for (ti = 0u; ti < (uint8_t)(sizeof(tick_cases)); ti++) {
                for (tj = 0u; tj < (uint8_t)(sizeof(tick_cases)); tj++) {
                    uint8_t expect;
                    cdc_in_action_t act;

                    usb_cdc_init(&u1);
                    u1.configured = 1u;
                    ring_init(&r1, b1, (uint8_t)sizeof(b1));
                    (void)ring_push(&r1, 1u);
                    (void)ring_push(&r1, 2u);
                    (void)ring_push(&r1, 3u);
                    u1.in.partial_waiting = 1u;
                    u1.in.partial_last_count = 3u;
                    u1.in.partial_idle_ticks = 9u;
                    u1.in.partial_activity_ms = ms_cases[mc][0];
                    u1.in.partial_activity_tick = tick_cases[ti];
                    u1.in.partial_since_ms = ms_cases[mc][1];
                    u1.in.partial_since_tick = tick_cases[tj];
                    len1 = 0u;
                    act = usb_cdc_in_plan(&u1, &r1, ms_cases[mc][0],
                                          tick_cases[ti], &len1);
                    expect =
                        (ref_elapsed_ticks(ms_cases[mc][0], tick_cases[ti],
                                           ms_cases[mc][1], tick_cases[tj]) >=
                         flush_ticks)
                            ? 1u
                            : 0u;
                    CHECK_EQ(act, expect ? CDC_IN_DATA : CDC_IN_NONE);
                    CHECK_EQ(len1, expect ? 3u : 0u);
                }
            }
        }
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
    /* Dirty the B06 packetizer timing state to prove bus reset clears it. */
    u.in.zlp_due = 1;
    u.in.zlp_waiting = 1;
    u.in.zlp_since_ms = 0x1234u;
    u.in.partial_waiting = 1;
    u.in.partial_since_ms = 0x4567u;
    u.in.partial_since_tick = 9u;
    u.in.partial_activity_ms = 0x89ABu;
    u.in.partial_activity_tick = 17u;
    u.in.partial_idle_ticks = 9u;
    u.in.partial_last_count = 5u;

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
    CHECK_EQ(u.in.zlp_waiting, 0);
    CHECK_EQ(u.in.zlp_since_ms, 0);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.partial_since_ms, 0);
    CHECK_EQ(u.in.partial_since_tick, 0);
    CHECK_EQ(u.in.partial_activity_ms, 0);
    CHECK_EQ(u.in.partial_activity_tick, 0);
    CHECK_EQ(u.in.partial_idle_ticks, 0);
    CHECK_EQ(u.in.partial_last_count, 0);
    CHECK_EQ(u.notify_pending, 0);
    CHECK_EQ(u.serial_state, CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
    CHECK(u.data_flush_seq != seq);

    /* Device enumerates again after a bus reset. */
    n = ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18, out, sizeof(out),
                &pk, &ll, &stalled);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(n, 18);
    configure_device(&u);

    /* SET_CONFIGURATION(0) resets the data path, halts and bridge/CDC state
     * to probe defaults (A17): pass-through ends, PD7 returns high, coding
     * and pending notifications are cleared. */
    make_coding(coding, 57600UL, 0, 0, 8);
    CHECK_EQ(set_line_coding(&u, coding), 1);
    CHECK_EQ(set_control_line(&u, 3), 1);
    CHECK_EQ(u.mode.mode, MODE_BOOTLOADER);
    CHECK_EQ(u.mode.dtr_out_high, 0);
    CHECK_EQ(ctrl_nodata(&u, 0x02, USB_REQ_SET_FEATURE, 0, 0x02, 0, &stalled), 1);
    usb_cdc_report_error(&u, CDC_SERIAL_STATE_PARITY);
    CHECK_EQ(u.notify_pending, 1);
    /* Dirty the B06 packetizer timing state to prove SET_CONFIGURATION
     * clears it through usb_cdc_data_reset(). */
    u.in.zlp_due = 1;
    u.in.zlp_waiting = 1;
    u.in.zlp_since_ms = 77u;
    u.in.partial_waiting = 1;
    u.in.partial_since_ms = 88u;
    u.in.partial_since_tick = 4u;
    u.in.partial_activity_ms = 99u;
    u.in.partial_activity_tick = 5u;
    u.in.partial_idle_ticks = 9u;
    u.in.partial_last_count = 6u;
    seq = u.data_flush_seq;
    gen = u.config_generation;
    CHECK_EQ(ctrl_nodata(&u, 0x00, USB_REQ_SET_CONFIGURATION, 0, 0, 0, &stalled), 1);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(u.configured, 0);
    CHECK_EQ(u.config_generation, (uint8_t)(gen + 1u));
    CHECK_EQ(u.data_flush_seq, (uint8_t)(seq + 1u));
    CHECK_EQ(u.ep_halt[2], 0);
    CHECK_EQ(u.in.zlp_due, 0);
    CHECK_EQ(u.in.zlp_waiting, 0);
    CHECK_EQ(u.in.zlp_since_ms, 0);
    CHECK_EQ(u.in.partial_waiting, 0);
    CHECK_EQ(u.in.partial_since_ms, 0);
    CHECK_EQ(u.in.partial_since_tick, 0);
    CHECK_EQ(u.in.partial_activity_ms, 0);
    CHECK_EQ(u.in.partial_activity_tick, 0);
    CHECK_EQ(u.in.partial_idle_ticks, 0);
    CHECK_EQ(u.in.partial_last_count, 0);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.dtr_out_high, 1);
    CHECK_EQ(u.mode.dtr, 0);
    CHECK_EQ(u.mode.rts, 0);
    CHECK_EQ(u.mode.coding_valid, 0);
    CHECK_EQ(u.mode.coding_baud, MSP430PROG_PROBE_BAUD);
    CHECK_EQ(u.mode.coding_8n1, 1);
    CHECK_EQ(u.mode.uart_baud, MSP430PROG_PROBE_BAUD);
    CHECK_EQ(u.mode.uart_dirty, 1);
    CHECK_EQ(u.control_line_state, 0);
    CHECK_EQ(u.notify_pending, 0);
    CHECK_EQ(u.serial_state, CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
    CHECK_EQ(u.line_coding[0], 0x40);
    CHECK_EQ(u.line_coding[1], 0x42);
    CHECK_EQ(u.line_coding[2], 0x0F);
    CHECK_EQ(u.line_coding[3], 0x00);
    CHECK_EQ(u.line_coding[4], 0);
    CHECK_EQ(u.line_coding[5], 0);
    CHECK_EQ(u.line_coding[6], 8);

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

/* ------------------------------------------------------------------ */
/* A13: control OUT overflow stall and endpoint error reporting        */
/* ------------------------------------------------------------------ */

static void test_control_stall_and_overrun_reporting(void)
{
    usb_cdc_t u;
    uint8_t s[8];
    uint8_t coding[7];
    uint8_t out[64];
    uint8_t nbuf[10];
    int stalled = 0;

    usb_cdc_init(&u);
    configure_device(&u);

    /* An overflow-aborted control OUT data stage stalls the transfer and
     * discards partial data without touching line coding or mode state. */
    make_coding(coding, 57600UL, 0, 0, 8);
    setup_pkt(s, 0x21, CDC_REQ_SET_LINE_CODING, 0, 0, 7);
    usb_cdc_setup(&u, s);
    CHECK_EQ(u.ep0_state, EP0_STATE_DATA_OUT);
    usb_cdc_ep0_out(&u, coding, 4);
    CHECK_EQ(u.out_got, 4);
    usb_cdc_ep0_stall(&u);
    CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
    CHECK_EQ(u.out_got, 0);
    CHECK_EQ(u.out_len, 0);
    CHECK_EQ(u.out_is_line_coding, 0);
    /* Further OUT data cannot complete or revive the stalled transfer. */
    usb_cdc_ep0_out(&u, coding + 4, 3);
    CHECK_EQ(u.ep0_state, EP0_STATE_STALL);
    CHECK_EQ(u.line_coding[0], 0x40);
    CHECK_EQ(u.line_coding[1], 0x42);
    CHECK_EQ(u.line_coding[2], 0x0F);
    CHECK_EQ(u.mode.mode, MODE_PROBE);
    CHECK_EQ(u.mode.uart_baud, LINK_BAUD);

    /* A new SETUP starts cleanly after the stalled transfer. */
    CHECK_EQ(ctrl_in(&u, 0x80, USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18, out,
                     (int)sizeof(out), NULL, NULL, &stalled), 18);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(ctrl_in(&u, 0xA1, CDC_REQ_GET_LINE_CODING, 0, 0, 7, out,
                     (int)sizeof(out), NULL, NULL, &stalled), 7);
    CHECK_EQ(stalled, 0);
    CHECK_EQ(out[0], 0x40);
    CHECK_EQ(out[1], 0x42);
    CHECK_EQ(out[2], 0x0F);
    CHECK_EQ(out[6], 8);

    /* Configuration queued the initial DCD|DSR notification (C05); consume
     * it before checking error reporting. */
    CHECK_EQ(u.notify_pending, 1);
    CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
    CHECK_EQ(nbuf[8], CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR);
    CHECK_EQ(nbuf[9], 0);
    CHECK_EQ(u.notify_pending, 0);

    /* The EP2 overflow path reports OverRun once through SERIAL_STATE and
     * keeps the permanent DCD/DSR bits. */
    CHECK_EQ(u.notify_pending, 0);
    usb_cdc_report_error(&u, CDC_SERIAL_STATE_OVERRUN);
    CHECK_EQ(u.notify_pending, 1);
    CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 1);
    CHECK_EQ(nbuf[0], 0xA1);
    CHECK_EQ(nbuf[1], CDC_NOTIF_SERIAL_STATE);
    CHECK_EQ(nbuf[8], CDC_SERIAL_STATE_DCD | CDC_SERIAL_STATE_DSR |
                       CDC_SERIAL_STATE_OVERRUN);
    CHECK_EQ(nbuf[9], 0);
    CHECK_EQ(u.notify_pending, 0);
    CHECK_EQ(u.serial_state & CDC_SERIAL_STATE_OVERRUN, 0);
    CHECK_EQ(usb_cdc_serial_state_notification(&u, nbuf), 0);
}

int main(void)
{
    test_descriptors();
    test_ring();
    test_baud_params();
    test_mode_selector();
    test_rx_activity_semantics();
    test_standard_requests();
    test_control_in_length();
    test_configured_state_gating();
    test_cdc_requests();
    test_t26_avrdude_dtr_pulse();
    test_bulk_path();
    test_b06_deferred_zlp_and_adaptive_flush();
    test_t30_in_plan_avail_and_timing();
    test_overflow_recovery();
    test_flush_packetizer_reset();
    test_configuration_reset();
    test_halt_toggle_requests();
    test_in_reset_without_flush();
    test_reset_behaviour();
    test_control_stall_and_overrun_reporting();

    printf("ATmega16U2 host tests: %d checks, %d failures\n", g_checks, g_fails);
    return (g_fails == 0) ? 0 : 1;
}
