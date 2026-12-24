/*
 * avr_usb.c - ATmega16U2 USB device controller hardware layer.
 *
 * Part of the standalone ATmega16U2 USB bridge project, GPL-3.0-or-later.
 *
 * Register usage follows the ATmega8U2/16U2/32U2 datasheet (7799):
 *   20.5.3 / 8.10 PLL (16 MHz / 2 -> 8 MHz input, PLLP0 = PINDIV = 1)
 *   20.6  DPRAM allocation in ascending endpoint order (EP0 -> EP3)
 *   21.6  endpoint activation flow: UENUM, EPEN, UECFG0X, UECFG1X, CFGOK
 *   21.7  SET_ADDRESS: write UADD, send status IN ZLP, then set ADDEN
 *   21.12 control endpoint management (RXSTPI, RXOUTI, TXINI)
 *   21.13 OUT endpoints (RXOUTI/FIFOCON, UEBCLX, UEDATX)
 *   21.14 IN endpoints (TXINI/FIFOCON, UEDATX, UEBCLX)
 *   21.18 register descriptions
 *
 * Endpoint allocation (default board_profile.h Mega 2560 profile: 176 bytes
 * of USB DPRAM):
 *   EP0 control, 16 bytes x1    (UECFG0X=0x00, UECFG1X=0x12)
 *   EP1 interrupt IN, 16 bytes x1 (UECFG0X=0xC1, UECFG1X=0x12)
 *   EP2 bulk OUT, 64 bytes x1   (UECFG0X=0x80, UECFG1X=0x32)
 *   EP3 bulk IN, 64 bytes x1    (UECFG0X=0x81, UECFG1X=0x32)
 *   total 160 bytes, single bank everywhere.  UECFG1X is derived below from
 *   USB_CDC_*_MPS / USB_CDC_*_BANKS so it stays in sync with the DPRAM
 *   budget check in fw_config.h.
 */
#include <avr/io.h>
#include <util/delay.h>
#include <string.h>
#include "avr_usb.h"
#include "app.h"
#include "avr_uart.h"
#include "fw_config.h"

/*
 * UECFG1X encoding (manual Tables 21-3/21-4): EPSIZE bits 6:4
 * (0=8, 1=16, 2=32, 3=64 bytes), EPBK bits 3:2 (0=one bank, 1=two banks),
 * ALLOC bit 1.  fw_config.h rejects any endpoint size/bank combination
 * outside the supported values, and the DPRAM budget check accounts for the
 * bank multiplier.
 */
#define EP_CFG1_EPSIZE(mps) \
    (((mps) == 8u) ? 0x00u : \
     ((mps) == 16u) ? 0x10u : \
     ((mps) == 32u) ? 0x20u : 0x30u)
#define EP_CFG1_EPBK(banks) (((banks) == 2u) ? 0x04u : 0x00u)
#define EP_CFG1_VALUE(mps, banks) \
    ((uint8_t)(EP_CFG1_EPSIZE(mps) | EP_CFG1_EPBK(banks) | 0x02u))

_Static_assert(EP_CFG1_VALUE(16u, 1u) == 0x12u,
               "UECFG1X 16-byte single-bank encoding mismatch");
_Static_assert(EP_CFG1_VALUE(64u, 1u) == 0x32u,
               "UECFG1X 64-byte single-bank encoding mismatch");
_Static_assert((USB_CDC_EP0_MPS == 8u || USB_CDC_EP0_MPS == 16u ||
                USB_CDC_EP0_MPS == 32u || USB_CDC_EP0_MPS == 64u) &&
                   (USB_CDC_NOTIFY_MPS == 8u || USB_CDC_NOTIFY_MPS == 16u ||
                    USB_CDC_NOTIFY_MPS == 32u || USB_CDC_NOTIFY_MPS == 64u) &&
                   (USB_CDC_BULK_MPS == 8u || USB_CDC_BULK_MPS == 16u ||
                    USB_CDC_BULK_MPS == 32u || USB_CDC_BULK_MPS == 64u),
               "board profile endpoint packet sizes must be 8/16/32/64 bytes");
_Static_assert((USB_CDC_EP0_BANKS == 1u || USB_CDC_EP0_BANKS == 2u) &&
                   (USB_CDC_NOTIFY_BANKS == 1u || USB_CDC_NOTIFY_BANKS == 2u) &&
                   (USB_CDC_BULK_OUT_BANKS == 1u || USB_CDC_BULK_OUT_BANKS == 2u) &&
                   (USB_CDC_BULK_IN_BANKS == 1u || USB_CDC_BULK_IN_BANKS == 2u),
               "board profile endpoint bank counts must be 1 or 2");

/* UECFG0X values: EPTYPE bits 7:6, EPDIR bit 0. */
#define EP_CFG0_CONTROL 0x00u
#define EP_CFG0_INT_IN 0xC1u  /* interrupt (11), IN */
#define EP_CFG0_BULK_OUT 0x80u /* bulk (10), OUT */
#define EP_CFG0_BULK_IN 0x81u  /* bulk (10), IN */

#define EP_NOTIFY 1u
#define EP_BULK_OUT 2u
#define EP_BULK_IN 3u

/* Keep the rare/large endpoint service bodies out-of-line so the per-loop
 * poll entry paths stay small and only pay their register prologues when a
 * real endpoint event is serviced (B04). */
#define USB_NOINLINE __attribute__((noinline))

#if defined(__AVR__)
/* T30 bulk-copy assembly uses the fixed ATmega16U2 UEDATX data address. */
_Static_assert((uint16_t)_SFR_MEM_ADDR(UEDATX) == 0x00F1u,
               "bulk copy assembly depends on ATmega16U2 UEDATX address");
#endif

/* Bounded PLL lock wait: the poll bound matches the original spin wait
 * (several ms at 16 MHz) and is retried a small fixed number of times. */
#define USB_PLL_LOCK_POLLS 20000u
#define USB_PLL_LOCK_ATTEMPTS 3u

/* Bounded endpoint activation retry on CFGOK clear. */
#define EP_ALLOC_ATTEMPTS 2u

/* UDINT implemented flag bits (manual 21.18.2 p.210-211): UPRSMI, EORSMI,
 * WAKEUPI, EORSTI, SOFI, SUSPI.  Bits 7 and 1 are reserved and read zero;
 * all implemented flags are cleared by writing zero (writing one has no
 * effect). */
#define UDINT_FLAG_MASK 0x7Du

static uint8_t s_config_synced;
static uint8_t s_applied_cfg_gen;
static uint8_t s_hw_halt[4];
static uint8_t s_addr_pending;
static uint8_t s_addr_wait_ready;
static uint8_t s_ep_ready;  /* bit n: EPn activated with CFGOK set */
static uint8_t s_usb_ready; /* PLL locked, EP0 valid and controller runnable */
static uint8_t s_diag;      /* sticky USB_HW_DIAG_* fault bits */

static void ep_clear(uint8_t ep)
{
    s_ep_ready &= (uint8_t)~(1u << ep);
    UENUM = ep;
    /* Clearing EPEN disables and resets the endpoint state machine.  A
     * written-zero STALLRQ has no effect (manual 21.18.10 p.214): clear any
     * pending stall request explicitly with STALLRQC so a re-enabled endpoint
     * cannot remain stalled while firmware reports it unhalted (manual 21.11
     * p.201, 21.18.10 p.215). */
    UECONX = 0;
    UECONX = (1u << STALLRQC);
    UECFG1X = 0;  /* free the DPRAM allocation */
    UEINTX = 0;   /* clear all endpoint flags */
    UEIENX = 0;
}

static uint8_t ep_alloc(uint8_t ep, uint8_t cfg0, uint8_t cfg1)
{
    UENUM = ep;
    /* Clear any stale stall request while activating the endpoint. */
    UECONX = (1u << EPEN) | (1u << STALLRQC);
    UECFG0X = cfg0;
    UECFG1X = cfg1;
    return (UESTA0X & (1u << CFGOK)) ? 1u : 0u;
}

/*
 * Activate an endpoint and verify CFGOK (manual 21.6 p.198-199,
 * 21.18.13 p.217).  CFGOK is updated when ALLOC is set and cleared if the
 * controller cannot allocate the requested EPSIZE/EPBK.  Retry a bounded
 * number of times after freeing ALLOC, then disable/free the endpoint and
 * record a sticky diagnostic instead of silently leaving it nonfunctional.
 */
static uint8_t ep_alloc_checked(uint8_t ep, uint8_t cfg0, uint8_t cfg1)
{
    uint8_t attempt;

    for (attempt = 0; attempt < EP_ALLOC_ATTEMPTS; attempt++) {
        if (attempt != 0u) {
            ep_clear(ep);
        }
        if (ep_alloc(ep, cfg0, cfg1)) {
            s_ep_ready |= (uint8_t)(1u << ep);
            return 1u;
        }
    }
    /* Manual 21.18.13 p.217: with CFGOK clear the endpoint allocation is not
     * usable; free/disable it so it cannot look configured. */
    ep_clear(ep);
    s_ep_ready &= (uint8_t)~(1u << ep);
    s_diag |= (uint8_t)(USB_HW_DIAG_CFGOK_EP0 << ep);
    /* Report the allocation failure through SERIAL_STATE OverRun in the
     * same control/data poll instead of requiring a per-loop diag poll in
     * main (T29).  s_diag stays sticky for diagnostics/tests. */
    usb_cdc_report_error(&g_usb, CDC_SERIAL_STATE_OVERRUN);
    return 0u;
}

static void ep_fifo_reset(uint8_t ep)
{
    /* Manual 21.3 p.197-198 / 21.18.9 p.214: holding EPRSTx clears the Rx/Tx
     * banks, restores the internal pointers and resets UEINTX/UESTA0X/1X.
     * Endpoint configuration, enable state and data toggle are preserved. */
    UENUM = ep;
    UERST = (uint8_t)(1u << ep);
    UERST = 0;
}

void usb_hw_flush_data_endpoints(void)
{
    if (!s_usb_ready || !g_usb.configured) {
        return;
    }
    /* Discard a pending EP2 OUT packet (including one held for NAK
     * backpressure) and any armed EP3 IN packet. */
    ep_fifo_reset(EP_BULK_OUT);
    ep_fifo_reset(EP_BULK_IN);
}

void usb_hw_flush_in_endpoint(void)
{
    if (!s_usb_ready || !g_usb.configured) {
        return;
    }
    /* RX-only flush: drop an armed EP3 IN packet; EP2 OUT backpressure and
     * the CONFIGURED OUT bank are left untouched. */
    ep_fifo_reset(EP_BULK_IN);
}

static uint8_t ep0_setup_endpoint(void)
{
    ep_clear(0);
    if (!ep_alloc_checked(0, EP_CFG0_CONTROL,
                          EP_CFG1_VALUE(USB_CDC_EP0_MPS,
                                        USB_CDC_EP0_BANKS))) {
        return 0u;
    }
    /* Do not touch UEINTX after activation: the controller initialises the
     * control endpoint flags itself and a SETUP always re-initialises them. */
    return 1u;
}

static void usb_fail_safe_detach(void)
{
    /* Manual 20.9 p.194 power-off sequence: detach, disable the USB
     * interface, disable the PLL.  DETACH stays asserted and FRZCLK stays
     * set so an unclocked/nonfunctional controller never attaches. */
    UDCON = (1u << DETACH);
    USBCON = (1u << FRZCLK);
    PLLCSR = 0;
    s_usb_ready = 0;
}

static void ep0_stall(void)
{
    UENUM = 0;
    UECONX = (1u << EPEN) | (1u << STALLRQ);
}

static void sync_endpoints(void)
{
    if (s_config_synced && s_applied_cfg_gen == g_usb.config_generation) {
        return;
    }
    s_config_synced = 1;
    s_applied_cfg_gen = g_usb.config_generation;

    /* Free in descending order: clearing ALLOC slides higher endpoints down. */
    ep_clear(EP_BULK_IN);
    ep_clear(EP_BULK_OUT);
    ep_clear(EP_NOTIFY);
    memset(s_hw_halt, 0, sizeof(s_hw_halt));

    if (!g_usb.configured) {
        return;
    }

    /* Activate in ascending endpoint order so DPRAM is allocated predictably.
     * ep_clear() above already disabled and deallocated these endpoints, so
     * activation starts from a clean FIFO state.  Each allocation is checked
     * for CFGOK; a persistently failed endpoint is freed, flagged and then
     * skipped by sync_halts()/service_bulk(). */
    (void)ep_alloc_checked(EP_NOTIFY, EP_CFG0_INT_IN,
                           EP_CFG1_VALUE(USB_CDC_NOTIFY_MPS,
                                         USB_CDC_NOTIFY_BANKS));
    (void)ep_alloc_checked(EP_BULK_OUT, EP_CFG0_BULK_OUT,
                           EP_CFG1_VALUE(USB_CDC_BULK_MPS,
                                         USB_CDC_BULK_OUT_BANKS));
    (void)ep_alloc_checked(EP_BULK_IN, EP_CFG0_BULK_IN,
                           EP_CFG1_VALUE(USB_CDC_BULK_MPS,
                                         USB_CDC_BULK_IN_BANKS));
}

static void USB_NOINLINE handle_bus_reset(void)
{
    usb_cdc_bus_reset(&g_usb);

    /* The controller disables non-control endpoints on a bus reset; free
     * their DPRAM reservations and re-arm EP0. */
    ep_clear(EP_BULK_IN);
    ep_clear(EP_BULK_OUT);
    ep_clear(EP_NOTIFY);

    memset(s_hw_halt, 0, sizeof(s_hw_halt));
    s_addr_wait_ready = 0;
    s_addr_pending = 0;
    s_config_synced = 0;
    UDADDR = 0;

    if (!ep0_setup_endpoint()) {
        /* EP0 is mandatory for enumeration; never remain attached with an
         * unresponsive control endpoint. */
        usb_fail_safe_detach();
    }
}

static void USB_NOINLINE service_ep0(void)
{
    uint8_t scratch[USB_CDC_EP0_MPS]; /* single packet scratch, keeps stack small */
    uint8_t flags;

    UENUM = 0;

    for (;;) {
        /* A new SETUP always aborts any earlier transfer (manual 21.11.1):
         * cancel pending SET_ADDRESS state before servicing anything else. */
        if (UEINTX & (1u << RXSTPI)) {
            uint8_t i;

            s_addr_wait_ready = 0;
            s_addr_pending = 0;

            for (i = 0; i < 8u; i++) {
                scratch[i] = UEDATX;
            }
            /* Control endpoint: acknowledge only RXSTPI; FIFOCON is
             * irrelevant and always reads 0 on EP0 (manual 21.12 p.202). */
            UEINTX &= (uint8_t)~(1u << RXSTPI);
            usb_cdc_setup(&g_usb, scratch);
            /* Manual 21.7 p.199-200: record UADD early with ADDEN cleared,
             * before the status ZLP is queued.  ADDEN is enabled separately
             * once the host has consumed the status stage. */
            if (g_usb.address_pending_valid) {
                s_addr_pending = (uint8_t)(g_usb.address_pending & 0x7Fu);
                UDADDR = s_addr_pending;
            }
            if (g_usb.ep0_state == EP0_STATE_STALL) {
                ep0_stall();
            }
            /* Optional A15 hardening: re-check for a SETUP that arrived
             * during the register clear before touching data/status flags. */
            if (UEINTX & (1u << RXSTPI)) {
                continue;
            }
        }

        if (g_usb.ep0_state == EP0_STATE_STALL) {
            return;
        }

        /* SET_ADDRESS: enable only ADDEN once the status ZLP was consumed
         * (TXINI returns when the bank is free again).  Preserve the UADD
         * value stored at SETUP time; never write UADD and ADDEN together. */
        if (s_addr_wait_ready && (UEINTX & (1u << TXINI))) {
            UDADDR = (uint8_t)(UDADDR | (1u << ADDEN));
            s_addr_wait_ready = 0;
            s_addr_pending = 0;
        }

        flags = UEINTX;
        if (flags & (1u << RXOUTI)) {
            uint8_t n;
            uint8_t total;
            uint8_t i;

            if (UESTA0X & (1u << OVERFI)) {
                /* Manual 21.16 p.207: an oversized OUT packet is ACKed with
                 * RXOUTI set and only the first bytes in the bank; OVERFI
                 * signals truncation.  Never deliver truncated control
                 * data: clear OVERFI (write zero, manual 21.18.13 p.217),
                 * acknowledge/clear the OUT bank (RXOUTI only, no FIFOCON
                 * on EP0), and stall the control transfer. */
                s_diag |= USB_HW_DIAG_OVERFI_EP0;
                usb_cdc_report_error(&g_usb, CDC_SERIAL_STATE_OVERRUN);
                UESTA0X &= (uint8_t)~(1u << OVERFI);
                UEINTX &= (uint8_t)~(1u << RXOUTI);
                usb_cdc_ep0_stall(&g_usb);
                ep0_stall();
                return;
            }

            n = UEBCLX;
            total = n;

            if (n > (uint8_t)USB_CDC_EP0_MPS) {
                /* Drain anything beyond the packet size and pass the excess
                 * length on so the protocol layer rejects the malformed
                 * packet. */
                uint8_t extra = (uint8_t)(n - (uint8_t)USB_CDC_EP0_MPS);
                for (i = 0; i < (uint8_t)USB_CDC_EP0_MPS; i++) {
                    scratch[i] = UEDATX;
                }
                for (i = 0; i < extra; i++) {
                    (void)UEDATX;
                }
            } else {
                for (i = 0; i < n; i++) {
                    scratch[i] = UEDATX;
                }
            }
            /* Control endpoint: clear only RXOUTI, never FIFOCON. */
            UEINTX &= (uint8_t)~(1u << RXOUTI);

            if (g_usb.ep0_state == EP0_STATE_DATA_OUT ||
                g_usb.ep0_state == EP0_STATE_STATUS_OUT) {
                usb_cdc_ep0_out(&g_usb, scratch, total);
                if (g_usb.ep0_state == EP0_STATE_STALL) {
                    ep0_stall();
                    return;
                }
            } else {
                /* Unexpected OUT data/status: protocol stall. */
                ep0_stall();
                return;
            }
        }

        flags = UEINTX;
        if ((flags & (1u << TXINI)) && g_usb.ep0_state != EP0_STATE_STALL) {
            uint8_t len = 0;

            if (usb_cdc_ep0_next_in(&g_usb, scratch, &len)) {
                uint8_t i;
                for (i = 0; i < len; i++) {
                    UEDATX = scratch[i];
                }
                /* Control endpoint: clear only TXINI, never FIFOCON. */
                UEINTX &= (uint8_t)~(1u << TXINI);
                if (g_usb.ep0_state == EP0_STATE_STALL) {
                    ep0_stall();
                } else if (g_usb.address_changed) {
                    /* The status ZLP of SET_ADDRESS has just been queued and
                     * UADD was stored at SETUP time with ADDEN=0.  Enable
                     * ADDEN only once TXINI returns after status completion;
                     * only arm it if the protocol address matches the stored
                     * pending value. */
                    g_usb.address_changed = 0;
                    if (s_addr_pending == (uint8_t)(g_usb.address & 0x7Fu)) {
                        s_addr_wait_ready = 1;
                    }
                }
            }
        }

        /* Optional A15 hardening: loop if a SETUP arrived late in this pass.
         * Residual risk: a RMW clear can still lose a flag set between its
         * read and write; polled single-context operation keeps that window
         * narrow. */
        if (UEINTX & (1u << RXSTPI)) {
            continue;
        }
        return;
    }
}

/*
 * T30: unrolled bulk segment copies.  The accepted T15 C loops cost
 * 10 cycles/byte (lds/sts 2+2 + subi/adiw/cpse/rjmp overhead per byte).  The
 * memory access floor for UEDATX is 4 cycles/byte (lds/sts or ld/st are
 * 2 cycles); copying 8 bytes per loop iteration amortises the loop control
 * to ~4.6 cycles/byte while keeping the exact byte order/volatile access
 * semantics.  Non-AVR builds (host HAL simulation) use the equivalent C
 * loop so the same state machine is exercised.
 */
#if defined(__AVR__)
#define BULK_OUT_COPY8 \
        "lds r20, 0x00F1\n\t" \
        "st Z+, r20\n\t" \
        "lds r20, 0x00F1\n\t" \
        "st Z+, r20\n\t" \
        "lds r20, 0x00F1\n\t" \
        "st Z+, r20\n\t" \
        "lds r20, 0x00F1\n\t" \
        "st Z+, r20\n\t" \
        "lds r20, 0x00F1\n\t" \
        "st Z+, r20\n\t" \
        "lds r20, 0x00F1\n\t" \
        "st Z+, r20\n\t" \
        "lds r20, 0x00F1\n\t" \
        "st Z+, r20\n\t" \
        "lds r20, 0x00F1\n\t" \
        "st Z+, r20\n\t"
#define BULK_IN_COPY8 \
        "ld r20, Z+\n\t" \
        "sts 0x00F1, r20\n\t" \
        "ld r20, Z+\n\t" \
        "sts 0x00F1, r20\n\t" \
        "ld r20, Z+\n\t" \
        "sts 0x00F1, r20\n\t" \
        "ld r20, Z+\n\t" \
        "sts 0x00F1, r20\n\t" \
        "ld r20, Z+\n\t" \
        "sts 0x00F1, r20\n\t" \
        "ld r20, Z+\n\t" \
        "sts 0x00F1, r20\n\t" \
        "ld r20, Z+\n\t" \
        "sts 0x00F1, r20\n\t" \
        "ld r20, Z+\n\t" \
        "sts 0x00F1, r20\n\t"

/* Copy n (0..64) bytes from the EP2 OUT FIFO to contiguous ring storage. */
static inline __attribute__((always_inline)) void
bulk_copy_to_ring_segment(volatile uint8_t *dst, uint8_t n)
{
    __asm__ volatile(
        "1:\n\t"
        "cpi %[n], 8\n\t"
        "brcs 2f\n\t"
        BULK_OUT_COPY8
        "subi %[n], 8\n\t"
        "brne 1b\n\t"
        "2:\n\t"
        "tst %[n]\n\t"
        "breq 4f\n\t"
        "3:\n\t"
        "lds r20, 0x00F1\n\t"
        "st Z+, r20\n\t"
        "dec %[n]\n\t"
        "brne 3b\n\t"
        "4:\n\t"
        : [n] "+r"(n), [dst] "+z"(dst)
        :
        : "r20", "memory");
}

/* Copy n (0..64) bytes from contiguous ring storage to the EP3 IN FIFO. */
static inline __attribute__((always_inline)) void
bulk_copy_from_ring_segment(const volatile uint8_t *src, uint8_t n)
{
    __asm__ volatile(
        "1:\n\t"
        "cpi %[n], 8\n\t"
        "brcs 2f\n\t"
        BULK_IN_COPY8
        "subi %[n], 8\n\t"
        "brne 1b\n\t"
        "2:\n\t"
        "tst %[n]\n\t"
        "breq 4f\n\t"
        "3:\n\t"
        "ld r20, Z+\n\t"
        "sts 0x00F1, r20\n\t"
        "dec %[n]\n\t"
        "brne 3b\n\t"
        "4:\n\t"
        : [n] "+r"(n), [src] "+z"(src)
        :
        : "r20", "memory");
}
#else
static inline __attribute__((always_inline)) void
bulk_copy_to_ring_segment(volatile uint8_t *dst, uint8_t n)
{
    while (n != 0u) {
        *dst++ = UEDATX;
        n = (uint8_t)(n - 1u);
    }
}

static inline __attribute__((always_inline)) void
bulk_copy_from_ring_segment(const volatile uint8_t *src, uint8_t n)
{
    while (n != 0u) {
        UEDATX = *src++;
        n = (uint8_t)(n - 1u);
    }
}
#endif

/*
 * B03/T30: copy an accepted EP2 OUT packet (1..USB_CDC_BULK_MPS bytes) from
 * the endpoint FIFO directly into the TX ring in at most two contiguous
 * segments.  head/mask are the main-owned snapshot taken before
 * usb_cdc_out_plan() accepted the packet; the main-context path is the TX
 * ring's sole producer (the TX ISR only advances tail), so the space cannot
 * shrink while copying and no per-byte full check or overflow accounting is
 * needed.  Segments are copied against volatile storage and head is published
 * once after all bytes are written, preserving the SPSC ordering the TX ISR
 * relies on.
 */
static void bulk_ep2_to_tx_ring(ring_t *tx, uint8_t head, uint8_t mask,
                                uint8_t n)
{
    volatile uint8_t *buf = tx->buf;
    uint8_t first = (uint8_t)((uint8_t)(mask - head) + 1u);

    if (n > first) {
        bulk_copy_to_ring_segment(buf + head, first);
        bulk_copy_to_ring_segment(buf, (uint8_t)(n - first));
    } else {
        bulk_copy_to_ring_segment(buf + head, n);
    }
    tx->head = (uint8_t)((uint8_t)(head + n) & mask);
}

/*
 * B03/T30: copy a planned EP3 IN data packet (1..USB_CDC_BULK_MPS bytes) from
 * the RX ring directly to UEDATX in at most two contiguous segments.  tail and
 * mask are main-owned/constant snapshots taken with the avail count passed to
 * usb_cdc_in_plan_avail(); the RX ISR is the ring's sole producer and only
 * advances head, so bytes already present cannot be overwritten.  The ring
 * bytes and tail are accessed volatile/ordered so the ISR's head-before-data
 * publication is respected, and tail is published once after the copy.
 */
static void bulk_rx_ring_to_ep3(ring_t *rx, uint8_t tail, uint8_t mask,
                                uint8_t n)
{
    const volatile uint8_t *buf = rx->buf;
    uint8_t first = (uint8_t)((uint8_t)(mask - tail) + 1u);

    if (n > first) {
        bulk_copy_from_ring_segment(buf + tail, first);
        bulk_copy_from_ring_segment(buf, (uint8_t)(n - first));
    } else {
        bulk_copy_from_ring_segment(buf + tail, n);
    }
    rx->tail = (uint8_t)((uint8_t)(tail + n) & mask);
}

/*
 * EP3 IN (UART1 RX ring -> PC).  Caller has selected EP_BULK_IN via UENUM
 * and confirmed TXINI.  Kept out-of-line so the idle poll path does not pay
 * its register/stack overhead.
 */
static void USB_NOINLINE service_ep3_in_packet(ring_t *rx, uint16_t now_ms,
                                               uint8_t now_tick)
{
    uint8_t len = 0;
    uint8_t tail = rx->tail;
    uint8_t mask = rx->mask;
    uint8_t head = rx->head;
    uint8_t avail = (uint8_t)((uint8_t)(head - tail) & mask);
    cdc_in_action_t act =
        usb_cdc_in_plan_avail(&g_usb, avail, now_ms, now_tick, &len);

    if (act == CDC_IN_DATA) {
        bulk_rx_ring_to_ep3(rx, tail, mask, len);
        usb_cdc_in_sent(&g_usb, len);
        /* Manual 21.14.1.1 p.205: clear TXINI before FIFOCON. */
        UEINTX &= (uint8_t)~(1u << TXINI);
        UEINTX &= (uint8_t)~(1u << FIFOCON);
    } else if (act == CDC_IN_ZLP) {
        usb_cdc_in_sent(&g_usb, 0);
        /* Manual 21.14.1.1 p.205: clear TXINI before FIFOCON. */
        UEINTX &= (uint8_t)~(1u << TXINI);
        UEINTX &= (uint8_t)~(1u << FIFOCON);
    }
}

/*
 * EP2 OUT (PC -> UART1 TX ring).  Caller has selected EP_BULK_OUT via UENUM
 * and confirmed RXOUTI.  Kept out-of-line so the idle poll path does not pay
 * its register/stack overhead.
 */
static void USB_NOINLINE service_ep2_out_packet(ring_t *tx)
{
    uint8_t n = UEBCLX;
    uint8_t i;

    if (UESTA0X & (1u << OVERFI)) {
        /* Manual 21.16 p.207-208: an oversized OUT packet was ACKed
         * with RXOUTI set and truncated into the bank.  Clear OVERFI
         * (write zero, manual 21.18.13 p.217), discard the truncated
         * bytes instead of delivering them, free the bank (RXOUTI
         * before FIFOCON), and report SERIAL_STATE OverRun. */
        if (n > (uint8_t)USB_CDC_BULK_MPS) {
            n = (uint8_t)USB_CDC_BULK_MPS;
        }
        s_diag |= USB_HW_DIAG_OVERFI_EP2;
        UESTA0X &= (uint8_t)~(1u << OVERFI);
        usb_cdc_report_error(&g_usb, CDC_SERIAL_STATE_OVERRUN);
        for (i = 0; i < n; i++) {
            (void)UEDATX;
        }
        /* Manual 21.13.1.1 p.204: clear RXOUTI before FIFOCON. */
        UEINTX &= (uint8_t)~(1u << RXOUTI);
        UEINTX &= (uint8_t)~(1u << FIFOCON);
    } else {
        /* Snapshot the main-owned head/mask and the ISR-owned tail once.
         * The TX ISR only advances tail (freeing more space), so a free
         * value computed from this snapshot is a safe lower bound for
         * usb_cdc_out_plan() and the copy can publish head once. */
        uint8_t head = tx->head;
        uint8_t tail = tx->tail;
        uint8_t mask = tx->mask;
        uint8_t tx_free = (uint8_t)(mask - (uint8_t)((uint8_t)(head - tail) & mask));
        cdc_out_action_t act = usb_cdc_out_plan(&g_usb, tx_free, n);

        if (act == CDC_OUT_ACCEPT) {
            /* usb_cdc_out_plan() returns ACCEPT only when
             * ring_free(tx) >= n, and this main-context path is the
             * TX ring's only producer (no ISR pushes), so the whole
             * packet is copied and head is published once. */
            bulk_ep2_to_tx_ring(tx, head, mask, n);
            /* Manual 21.13.1.1 p.204: clear RXOUTI before FIFOCON. */
            UEINTX &= (uint8_t)~(1u << RXOUTI);
            UEINTX &= (uint8_t)~(1u << FIFOCON);
        } else if (act == CDC_OUT_RECYCLE) {
            for (i = 0; i < n; i++) {
                (void)UEDATX;
            }
            /* Manual 21.13.1.1 p.204: clear RXOUTI before FIFOCON. */
            UEINTX &= (uint8_t)~(1u << RXOUTI);
            UEINTX &= (uint8_t)~(1u << FIFOCON);
        }
        /* CDC_OUT_BACKPRESSURE: leave the bank occupied so the USB
         * controller NAKs further OUT packets until the UART drains. */
    }
}

/* EP1 notification IN (CDC SERIAL_STATE).  Caller has selected EP_NOTIFY
 * via UENUM and confirmed TXINI plus notify_pending. */
static void USB_NOINLINE service_ep1_notify(void)
{
    uint8_t nbuf[10];

    if (usb_cdc_serial_state_notification(&g_usb, nbuf)) {
        uint8_t i;
        for (i = 0; i < 10u; i++) {
            UEDATX = nbuf[i];
        }
        /* Manual 21.14.1.1 p.205: clear TXINI before FIFOCON. */
        UEINTX &= (uint8_t)~(1u << TXINI);
        UEINTX &= (uint8_t)~(1u << FIFOCON);
    }
}

static void service_bulk(uint16_t now_ms, uint8_t now_tick)
{
    /* A halted endpoint is stalled in hardware (sync_halts() runs before
     * this function).  Skip it completely so firmware never loads packets
     * into a stalled endpoint or consumes OUT data the host may discard. */

    /* Bulk IN (EP3): UART1 RX ring -> PC.  Priority refill: service the
     * host-facing IN endpoint first so 2560->PC data is queued before the
     * PC->2560 OUT copy below.  An empty ring with no ZLP due cannot produce
     * an IN packet, so avoid selecting EP3 in that common case. */
    if ((s_ep_ready & (uint8_t)(1u << EP_BULK_IN)) &&
        !g_usb.ep_halt[EP_BULK_IN]) {
        ring_t *rx = uart_rx_ring();
        /* Non-empty iff head != tail for a valid SPSC ring. */
        if (g_usb.in.zlp_due != 0u || rx->head != rx->tail) {
            UENUM = EP_BULK_IN;
            if (UEINTX & (1u << TXINI)) {
                service_ep3_in_packet(rx, now_ms, now_tick);
            }
        }
    }

    /* Bulk OUT (EP2): PC -> UART1 TX ring.  The host may have filled the
     * OUT bank at any time, so EP2 must still be selected and polled. */
    if ((s_ep_ready & (uint8_t)(1u << EP_BULK_OUT)) &&
        !g_usb.ep_halt[EP_BULK_OUT]) {
        UENUM = EP_BULK_OUT;
        if (UEINTX & (1u << RXOUTI)) {
            service_ep2_out_packet(uart_tx_ring());
        }
    }

    /* Notification IN (EP1): CDC SERIAL_STATE.  Only select EP1 when a
     * notification is actually pending; test the common zero notify_pending
     * case first so idle loops skip the endpoint/halt loads (T29). */
    if (g_usb.notify_pending &&
        (s_ep_ready & (uint8_t)(1u << EP_NOTIFY)) &&
        !g_usb.ep_halt[EP_NOTIFY]) {
        UENUM = EP_NOTIFY;
        if (UEINTX & (1u << TXINI)) {
            service_ep1_notify();
        }
    }
}

static void USB_NOINLINE sync_halts(void)
{
    uint8_t ep;

    for (ep = 1; ep <= 3u; ep++) {
        uint8_t halt = g_usb.ep_halt[ep];
        uint8_t changed = (halt != s_hw_halt[ep]) ? 1u : 0u;
        uint8_t toggle_reset = g_usb.ep_toggle_reset[ep];
        uint8_t was_halted;

        if (!changed && !toggle_reset) {
            continue;
        }
        if (!(s_ep_ready & (uint8_t)(1u << ep))) {
            /* CFGOK allocation failed: endpoint is disabled/freed and its
             * sticky diagnostic bit is set; do not stall or service it. */
            g_usb.ep_toggle_reset[ep] = 0;
            continue;
        }
        UENUM = ep;

        if (halt) {
            /* SET_FEATURE(ENDPOINT_HALT): request STALL at the next request.
             * A later SET_FEATURE supersedes any queued toggle-reset request. */
            if (changed) {
                s_hw_halt[ep] = 1u;
                UECONX = (1u << EPEN) | (1u << STALLRQ);
            }
            g_usb.ep_toggle_reset[ep] = 0;
            continue;
        }

        was_halted = s_hw_halt[ep];
        s_hw_halt[ep] = 0;
        /* CLEAR_FEATURE(ENDPOINT_HALT): always clear a pending stall request
         * and reset the data toggle, even when the endpoint was already
         * unhalted, because the host resynchronises the toggle this way. */
        UECONX = (1u << EPEN) | (1u << STALLRQC) | (1u << RSTDT);
        g_usb.ep_toggle_reset[ep] = 0;

        if (changed && was_halted) {
            /* Manual 21.11 p.201: CLEAR_FEATURE of a stalled endpoint resets
             * the endpoint.  The FIFO reset discards an armed bank; for EP3
             * IN the packetizer already advanced when the bank was loaded, so
             * reset it too to avoid a stale ZLP/partial frame. */
            ep_fifo_reset(ep);
            if (ep == EP_BULK_IN) {
                usb_cdc_in_reset(&g_usb);
            }
        }
    }
    /* All pending halt/toggle state has now been applied. */
    g_usb.halt_dirty = 0;
}

static uint8_t pll_wait_lock(void)
{
    uint16_t i;

    for (i = 0; i < USB_PLL_LOCK_POLLS; i++) {
        if (PLLCSR & (1u << PLOCK)) {
            return 1u;
        }
    }
    return 0u;
}

static uint8_t pll_enable_and_lock(void)
{
    uint8_t attempt;

    for (attempt = 0; attempt < USB_PLL_LOCK_ATTEMPTS; attempt++) {
        /* 16 MHz resonator / 2 = 8 MHz PLL input; PLL x6 = 48 MHz USB clock.
         * Manual 8.11.6 p.40: program the prescaler before enabling PLL.
         * Clearing PLLE also clears PLOCK so each retry sees a fresh lock. */
        PLLCSR = 0;
        PLLCSR = (1u << PLLP0);
        PLLCSR |= (1u << PLLE);
        if (pll_wait_lock()) {
            return 1u;
        }
        PLLCSR = 0;
        if ((uint8_t)(attempt + 1u) < (uint8_t)USB_PLL_LOCK_ATTEMPTS) {
            _delay_ms(1);
        }
    }
    return 0u;
}

void usb_hw_init(void)
{
    s_diag = 0;
    s_ep_ready = 0;
    s_usb_ready = 0;

    /* Keep the device detached while the controller and EP0 are configured. */
    UDCON = (1u << DETACH);

    /* Manual 20.9 p.194 power-on order: configure/enable PLL, wait for a
     * verified lock, then enable the USB controller, configure EP0 and
     * attach.  The wait is bounded and retried; without PLOCK the USB clock
     * is never unfrozen and the device stays detached with a diagnostic. */
    if (!pll_enable_and_lock()) {
        s_diag |= USB_HW_DIAG_PLL_FAIL;
        usb_fail_safe_detach();
        return;
    }
    _delay_ms(1);

    USBCON = (1u << USBE) | (1u << FRZCLK);
    USBCON &= (uint8_t)~(1u << FRZCLK);

    UDIEN = 0;   /* polled: no USB interrupts */
    UDINT = 0;   /* clear pending flags */
    UDADDR = 0;
    UEIENX = 0;

    if (!ep0_setup_endpoint()) {
        /* Without a CFGOK-valid EP0 the device cannot enumerate. */
        usb_fail_safe_detach();
        return;
    }

    s_config_synced = 0;
    s_applied_cfg_gen = 0;
    s_addr_wait_ready = 0;
    s_addr_pending = 0;
    memset(s_hw_halt, 0, sizeof(s_hw_halt));

    /* Attach: clear DETACH, RSTCPU=0 (bus reset handled in firmware), RMWKUP=0. */
    UDCON = 0;
    s_usb_ready = 1;
}

void usb_hw_poll_control(void)
{
    uint8_t ud;

    if (!s_usb_ready) {
        return;
    }

    for (;;) {
        ud = (uint8_t)(UDINT & UDINT_FLAG_MASK);
        if (ud == 0u) {
            break;
        }
        /*
         * Manual 21.18.2 p.210-211: flags are cleared by writing zero.
         * Clear only the flags observed in this pass: observed bits are
         * written zero, unobserved flag bits are written one (no effect) so
         * an EORSTI arriving between the read and the write is preserved,
         * and reserved bits 7 and 1 are written zero.  Suspend/resume
         * flags are acknowledged but otherwise ignored (bus-powered board,
         * no sleep).
         */
        UDINT = (uint8_t)(~ud & UDINT_FLAG_MASK);
        if (ud & (1u << EORSTI)) {
            handle_bus_reset();
            if (!s_usb_ready) {
                /* EP0 CFGOK failure detached the device: stop touching the
                 * disabled/frozen controller. */
                return;
            }
        }
        /* Re-read in the loop so a flag set during the clear or during
         * handle_bus_reset() is caught in this poll instead of being lost. */
    }

    /*
     * Cheap EP0 poll before entering the full control state machine: select
     * EP0 once and inspect UEINTX.  service_ep0() only has work when a
     * SETUP/OUT bank event is pending, or when a data/status IN packet can
     * be supplied (including enabling SET_ADDRESS ADDEN after status TXINI)
     * or an unexpected SETUP must be acknowledged.  In the idle case this
     * avoids the state machine's register/stack prologue and repeated flag
     * reads while preserving the same handling for every active case.
     */
    UENUM = 0;
    {
        uint8_t ep0_flags = UEINTX;

        if ((ep0_flags & (uint8_t)((1u << RXSTPI) | (1u << RXOUTI))) != 0u ||
            ((ep0_flags & (1u << TXINI)) != 0u &&
             ((g_usb.ep0_state == EP0_STATE_DATA_IN) ||
              (g_usb.ep0_state == EP0_STATE_STATUS_IN) ||
              (s_addr_wait_ready != 0u)))) {
            service_ep0();
        }
    }
    sync_endpoints();
}

void usb_hw_poll_data(uint16_t now_ms, uint8_t now_tick)
{
    if (!s_usb_ready) {
        return;
    }
    if (g_usb.configured) {
        /* Apply halt/unhalt changes first so service_bulk() never touches a
         * stalled endpoint and sees the post-clear FIFO state.  T29: the
         * protocol layer sets halt_dirty only on SET/CLEAR_FEATURE endpoint
         * requests, so the idle/full-duplex loop pays one flag test instead
         * of comparing all halt/toggle fields every iteration. */
        if (g_usb.halt_dirty) {
            sync_halts();
        }
        service_bulk(now_ms, now_tick);
    }
}

uint8_t usb_hw_diag(void)
{
    return s_diag;
}
