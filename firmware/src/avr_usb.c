/*
 * avr_usb.c - ATmega16U2 USB device controller hardware layer.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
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
 * Endpoint allocation (176 bytes of USB DPRAM):
 *   EP0 control, 16 bytes       (UECFG0X=0x00, UECFG1X=0x12)
 *   EP1 interrupt IN, 16 bytes  (UECFG0X=0xC1, UECFG1X=0x12)
 *   EP2 bulk OUT, 64 bytes      (UECFG0X=0x80, UECFG1X=0x32)
 *   EP3 bulk IN, 64 bytes       (UECFG0X=0x81, UECFG1X=0x32)
 *   total 160 bytes, single bank everywhere.
 */
#include <avr/io.h>
#include <util/delay.h>
#include <string.h>
#include "avr_usb.h"
#include "app.h"
#include "avr_uart.h"
#include "fw_config.h"

/* UECFG1X values: EPSIZE bits 6:4, ALLOC bit 1. */
#define EP_CFG1_16_SINGLE 0x12u /* EPSIZE=001 (16 bytes), single bank, ALLOC */
#define EP_CFG1_64_SINGLE 0x32u /* EPSIZE=011 (64 bytes), single bank, ALLOC */

/* UECFG0X values: EPTYPE bits 7:6, EPDIR bit 0. */
#define EP_CFG0_CONTROL 0x00u
#define EP_CFG0_INT_IN 0xC1u  /* interrupt (11), IN */
#define EP_CFG0_BULK_OUT 0x80u /* bulk (10), OUT */
#define EP_CFG0_BULK_IN 0x81u  /* bulk (10), IN */

#define EP_NOTIFY 1u
#define EP_BULK_OUT 2u
#define EP_BULK_IN 3u

static uint8_t s_config_synced;
static uint8_t s_applied_cfg_gen;
static uint8_t s_hw_halt[4];
static uint8_t s_addr_pending;
static uint8_t s_addr_wait_ready;

static void ep_clear(uint8_t ep)
{
    UENUM = ep;
    UECONX = 0;   /* disable, clear any stall request */
    UECFG1X = 0;  /* free the DPRAM allocation */
    UEINTX = 0;   /* clear all endpoint flags */
    UEIENX = 0;
}

static uint8_t ep_alloc(uint8_t ep, uint8_t cfg0, uint8_t cfg1)
{
    UENUM = ep;
    UECONX = (1u << EPEN);
    UECFG0X = cfg0;
    UECFG1X = cfg1;
    return (UESTA0X & (1u << CFGOK)) ? 1u : 0u;
}

static void ep_fifo_reset(uint8_t ep)
{
    UENUM = ep;
    UERST = (uint8_t)(1u << ep);
    UERST = 0;
}

static void ep0_setup_endpoint(void)
{
    ep_clear(0);
    (void)ep_alloc(0, EP_CFG0_CONTROL, EP_CFG1_16_SINGLE);
    /* Do not touch UEINTX after activation: the controller initialises the
     * control endpoint flags itself and a SETUP always re-initialises them. */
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
     * activation starts from a clean FIFO state. */
    (void)ep_alloc(EP_NOTIFY, EP_CFG0_INT_IN, EP_CFG1_16_SINGLE);
    (void)ep_alloc(EP_BULK_OUT, EP_CFG0_BULK_OUT, EP_CFG1_64_SINGLE);
    (void)ep_alloc(EP_BULK_IN, EP_CFG0_BULK_IN, EP_CFG1_64_SINGLE);
}

static void handle_bus_reset(void)
{
    usb_cdc_bus_reset(&g_usb);

    /* The controller disables non-control endpoints on a bus reset; free
     * their DPRAM reservations and re-arm EP0. */
    ep_clear(EP_BULK_IN);
    ep_clear(EP_BULK_OUT);
    ep_clear(EP_NOTIFY);
    ep0_setup_endpoint();

    memset(s_hw_halt, 0, sizeof(s_hw_halt));
    s_addr_wait_ready = 0;
    s_addr_pending = 0;
    s_config_synced = 0;
    UDADDR = 0;
}

static void service_ep0(void)
{
    uint8_t scratch[USB_CDC_EP0_MPS]; /* single packet scratch, keeps stack small */
    uint8_t flags;

    UENUM = 0;

    /* SET_ADDRESS: enable the new address once the status ZLP was consumed. */
    if (s_addr_wait_ready && (UEINTX & (1u << TXINI))) {
        UDADDR = (uint8_t)((s_addr_pending & 0x7Fu) | (1u << ADDEN));
        s_addr_wait_ready = 0;
    }

    if (UEINTX & (1u << RXSTPI)) {
        uint8_t i;

        for (i = 0; i < 8u; i++) {
            scratch[i] = UEDATX;
        }
        UEINTX &= (uint8_t)~(1u << RXSTPI);
        usb_cdc_setup(&g_usb, scratch);
        if (g_usb.ep0_state == EP0_STATE_STALL) {
            ep0_stall();
        }
    }

    if (g_usb.ep0_state == EP0_STATE_STALL) {
        return;
    }

    flags = UEINTX;
    if (flags & (1u << RXOUTI)) {
        uint8_t n = UEBCLX;
        uint8_t total = n;
        uint8_t i;

        if (n > (uint8_t)USB_CDC_EP0_MPS) {
            /* Drain anything beyond the packet size and pass the excess
             * length on so the protocol layer rejects the malformed packet. */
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
        UEINTX &= (uint8_t)~((1u << RXOUTI) | (1u << FIFOCON));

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
            UEINTX &= (uint8_t)~((1u << TXINI) | (1u << FIFOCON));
            if (g_usb.ep0_state == EP0_STATE_STALL) {
                ep0_stall();
            } else if (g_usb.address_changed) {
                /* The status ZLP of SET_ADDRESS has just been queued.  UADD
                 * is written now with ADDEN=0; ADDEN is set once TXINI
                 * returns after the host has taken the status packet. */
                g_usb.address_changed = 0;
                s_addr_pending = g_usb.address;
                s_addr_wait_ready = 1;
                UDADDR = (uint8_t)(s_addr_pending & 0x7Fu);
            }
        }
    }
}

static void service_bulk(uint16_t now_ms)
{
    ring_t *tx = uart_tx_ring();
    ring_t *rx = uart_rx_ring();

    /* Bulk OUT (EP2): PC -> UART1 TX ring. */
    UENUM = EP_BULK_OUT;
    if (UEINTX & (1u << RXOUTI)) {
        uint8_t n = UEBCLX;
        cdc_out_action_t act = usb_cdc_out_plan(&g_usb, ring_free(tx), n);
        uint8_t i;

        if (act == CDC_OUT_ACCEPT) {
            for (i = 0; i < n; i++) {
                uint8_t b = UEDATX;
                (void)ring_push(tx, b);
            }
            UEINTX &= (uint8_t)~((1u << RXOUTI) | (1u << FIFOCON));
        } else if (act == CDC_OUT_RECYCLE) {
            for (i = 0; i < n; i++) {
                (void)UEDATX;
            }
            UEINTX &= (uint8_t)~((1u << RXOUTI) | (1u << FIFOCON));
        }
        /* CDC_OUT_BACKPRESSURE: leave the bank occupied so the USB
         * controller NAKs further OUT packets until the UART drains. */
    }

    /* Bulk IN (EP3): UART1 RX ring -> PC. */
    UENUM = EP_BULK_IN;
    if (UEINTX & (1u << TXINI)) {
        uint8_t len = 0;
        cdc_in_action_t act = usb_cdc_in_plan(&g_usb, rx, now_ms, &len);

        if (act == CDC_IN_DATA) {
            uint8_t i;
            for (i = 0; i < len; i++) {
                uint8_t b;
                (void)ring_pop(rx, &b);
                UEDATX = b;
            }
            usb_cdc_in_sent(&g_usb, len);
            UEINTX &= (uint8_t)~((1u << TXINI) | (1u << FIFOCON));
        } else if (act == CDC_IN_ZLP) {
            usb_cdc_in_sent(&g_usb, 0);
            UEINTX &= (uint8_t)~((1u << TXINI) | (1u << FIFOCON));
        }
    }

    /* Notification IN (EP1): CDC SERIAL_STATE. */
    UENUM = EP_NOTIFY;
    if ((UEINTX & (1u << TXINI)) && g_usb.notify_pending) {
        uint8_t nbuf[10];
        if (usb_cdc_serial_state_notification(&g_usb, nbuf)) {
            uint8_t i;
            for (i = 0; i < 10u; i++) {
                UEDATX = nbuf[i];
            }
            UEINTX &= (uint8_t)~((1u << TXINI) | (1u << FIFOCON));
        }
    }
}

static void sync_halts(void)
{
    uint8_t ep;

    for (ep = 1; ep <= 3u; ep++) {
        if (g_usb.ep_halt[ep] != s_hw_halt[ep]) {
            s_hw_halt[ep] = g_usb.ep_halt[ep];
            UENUM = ep;
            if (s_hw_halt[ep]) {
                UECONX = (1u << EPEN) | (1u << STALLRQ);
            } else {
                /* CLEAR_FEATURE(ENDPOINT_HALT): clear stall and reset toggle. */
                UECONX = (1u << EPEN) | (1u << STALLRQC) | (1u << RSTDT);
                ep_fifo_reset(ep);
            }
        }
    }
}

void usb_hw_init(void)
{
    /* Keep the device detached while the controller and EP0 are configured. */
    UDCON = (1u << DETACH);
    USBCON = (1u << USBE) | (1u << FRZCLK);

    /* 16 MHz resonator / 2 = 8 MHz PLL input; PLL x6 = 48 MHz USB clock. */
    PLLCSR = (1u << PLLP0);
    PLLCSR |= (1u << PLLE);
    for (uint16_t i = 0; i < 20000u; i++) {
        if (PLLCSR & (1u << PLOCK)) {
            break;
        }
    }
    _delay_ms(1);

    USBCON &= (uint8_t)~(1u << FRZCLK);

    UDIEN = 0;   /* polled: no USB interrupts */
    UDINT = 0;   /* clear pending flags */
    UDADDR = 0;
    UEIENX = 0;

    ep0_setup_endpoint();

    s_config_synced = 0;
    s_applied_cfg_gen = 0;
    s_addr_wait_ready = 0;
    s_addr_pending = 0;
    memset(s_hw_halt, 0, sizeof(s_hw_halt));

    /* Attach: clear DETACH, RSTCPU=0 (bus reset handled in firmware), RMWKUP=0. */
    UDCON = 0;
}

void usb_hw_poll(uint16_t now_ms)
{
    uint8_t ud = UDINT;

    if (ud != 0u) {
        /* Writing zero clears the interrupt flags; they are all handled or
         * ignored (suspend is not acted on: bus-powered board, no sleep). */
        UDINT = 0;
        if (ud & (1u << EORSTI)) {
            handle_bus_reset();
        }
    }

    service_ep0();
    sync_endpoints();

    if (g_usb.configured) {
        service_bulk(now_ms);
        sync_halts();
    }
}
