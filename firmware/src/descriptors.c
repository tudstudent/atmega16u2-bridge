/*
 * descriptors.c - USB descriptors for the MSP430Prog ATmega16U2 bridge.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 *
 * Original descriptor set written for this project; no third-party table was
 * copied.  USB 2.0 full-speed CDC ACM device:
 *   EP0  control            16 bytes
 *   EP1  interrupt IN (0x81) 16 bytes, 16 ms  (CDC SERIAL_STATE notification)
 *   EP2  bulk OUT (0x02)     64 bytes          (PC -> 2560 payload)
 *   EP3  bulk IN  (0x83)     64 bytes          (2560 -> PC payload)
 *
 * VID/PID/bcdDevice come from fw_config.h.  To change the strings edit the
 * UTF-16LE tables at the end of this file (bLength = 2 + 2 * characters).
 */
#include "descriptors.h"
#include "fw_config.h"

static const uint8_t PROGMEM desc_device[USB_DESC_DEVICE_LEN] = {
    0x12u,                    /* bLength */
    0x01u,                    /* bDescriptorType = DEVICE */
    0x00u, 0x02u,             /* bcdUSB = 2.00 */
    0x02u,                    /* bDeviceClass = CDC */
    0x00u,                    /* bDeviceSubClass */
    0x00u,                    /* bDeviceProtocol */
    USB_CDC_EP0_MPS,          /* bMaxPacketSize0 */
    (uint8_t)(MSP430PROG_USB_VID & 0xFFu),
    (uint8_t)(MSP430PROG_USB_VID >> 8),
    (uint8_t)(MSP430PROG_USB_PID & 0xFFu),
    (uint8_t)(MSP430PROG_USB_PID >> 8),
    (uint8_t)(MSP430PROG_USB_BCD_DEVICE & 0xFFu),
    (uint8_t)(MSP430PROG_USB_BCD_DEVICE >> 8),
    0x01u,                    /* iManufacturer */
    0x02u,                    /* iProduct */
    0x03u,                    /* iSerialNumber */
    0x01u                     /* bNumConfigurations */
};

static const uint8_t PROGMEM desc_config[USB_DESC_CONFIG_LEN] = {
    /* Configuration descriptor (9) */
    0x09u, 0x02u,
    (uint8_t)(USB_DESC_CONFIG_LEN & 0xFFu), (uint8_t)(USB_DESC_CONFIG_LEN >> 8),
    0x02u,                    /* bNumInterfaces = 2 */
    0x01u,                    /* bConfigurationValue */
    0x00u,                    /* iConfiguration */
    0x80u,                    /* bmAttributes: bus powered, no remote wakeup */
    0x64u,                    /* bMaxPower = 200 mA */

    /* Interface 0: CDC communications, ACM (9) */
    0x09u, 0x04u,
    0x00u,                    /* bInterfaceNumber */
    0x00u,                    /* bAlternateSetting */
    0x01u,                    /* bNumEndpoints */
    0x02u,                    /* bInterfaceClass = CDC control */
    0x02u,                    /* bInterfaceSubClass = ACM */
    0x01u,                    /* bInterfaceProtocol = AT commands (V.250) */
    0x00u,                    /* iInterface */

    /* CDC header functional descriptor (5) */
    0x05u, 0x24u, 0x00u, 0x10u, 0x01u,   /* bcdCDC = 1.10 */

    /* CDC abstract control management functional descriptor (4) */
    0x04u, 0x24u, 0x02u, 0x02u,          /* D1: line coding, control line state, serial state */

    /* CDC union functional descriptor (5) */
    0x05u, 0x24u, 0x06u, 0x00u, 0x01u,   /* control interface 0, subordinate interface 1 */

    /* CDC call management functional descriptor (5) */
    0x05u, 0x24u, 0x01u, 0x00u, 0x01u,   /* no call management, data interface 1 */

    /* Endpoint 1 IN: interrupt, notification (7) */
    0x07u, 0x05u, 0x81u, 0x03u,
    (uint8_t)(USB_CDC_NOTIFY_MPS & 0xFFu), (uint8_t)(USB_CDC_NOTIFY_MPS >> 8),
    0x10u,                    /* bInterval = 16 ms */

    /* Interface 1: CDC data (9) */
    0x09u, 0x04u,
    0x01u,                    /* bInterfaceNumber */
    0x00u,                    /* bAlternateSetting */
    0x02u,                    /* bNumEndpoints */
    0x0Au,                    /* bInterfaceClass = CDC data */
    0x00u,                    /* bInterfaceSubClass */
    0x00u,                    /* bInterfaceProtocol */
    0x00u,                    /* iInterface */

    /* Endpoint 2 OUT: bulk (7) */
    0x07u, 0x05u, 0x02u, 0x02u,
    (uint8_t)(USB_CDC_BULK_MPS & 0xFFu), (uint8_t)(USB_CDC_BULK_MPS >> 8),
    0x00u,

    /* Endpoint 3 IN: bulk (7) */
    0x07u, 0x05u, 0x83u, 0x02u,
    (uint8_t)(USB_CDC_BULK_MPS & 0xFFu), (uint8_t)(USB_CDC_BULK_MPS >> 8),
    0x00u
};

/* String descriptor 0: LANGID English (United States). */
static const uint8_t PROGMEM desc_string_0[] = {
    0x04u, 0x03u, 0x09u, 0x04u
};

/* "MSP430Prog" (10 characters, 22 bytes). */
static const uint8_t PROGMEM desc_string_1[] = {
    0x16u, 0x03u, 0x4Du, 0x00u, 0x53u, 0x00u, 0x50u, 0x00u, 0x34u, 0x00u,
    0x33u, 0x00u, 0x30u, 0x00u, 0x50u, 0x00u, 0x72u, 0x00u, 0x6Fu, 0x00u,
    0x67u, 0x00u
};

/* "MSP430Prog USB Bridge" (21 characters, 44 bytes). */
static const uint8_t PROGMEM desc_string_2[] = {
    0x2Cu, 0x03u, 0x4Du, 0x00u, 0x53u, 0x00u, 0x50u, 0x00u, 0x34u, 0x00u,
    0x33u, 0x00u, 0x30u, 0x00u, 0x50u, 0x00u, 0x72u, 0x00u, 0x6Fu, 0x00u,
    0x67u, 0x00u, 0x20u, 0x00u, 0x55u, 0x00u, 0x53u, 0x00u, 0x42u, 0x00u,
    0x20u, 0x00u, 0x42u, 0x00u, 0x72u, 0x00u, 0x69u, 0x00u, 0x64u, 0x00u,
    0x67u, 0x00u, 0x65u, 0x00u
};

/* "MSP430Prog-0001" (15 characters, 32 bytes = 2 * EP0 MPS). */
static const uint8_t PROGMEM desc_string_3[] = {
    0x20u, 0x03u, 0x4Du, 0x00u, 0x53u, 0x00u, 0x50u, 0x00u, 0x34u, 0x00u,
    0x33u, 0x00u, 0x30u, 0x00u, 0x50u, 0x00u, 0x72u, 0x00u, 0x6Fu, 0x00u,
    0x67u, 0x00u, 0x2Du, 0x00u, 0x30u, 0x00u, 0x30u, 0x00u, 0x30u, 0x00u,
    0x31u, 0x00u
};

const uint8_t *usb_desc_device(uint16_t *len)
{
    *len = USB_DESC_DEVICE_LEN;
    return desc_device;
}

const uint8_t *usb_desc_config(uint16_t *len)
{
    *len = USB_DESC_CONFIG_LEN;
    return desc_config;
}

const uint8_t *usb_desc_string(uint8_t index, uint16_t *len)
{
    const uint8_t *p;

    switch (index) {
    case 0: p = desc_string_0; break;
    case 1: p = desc_string_1; break;
    case 2: p = desc_string_2; break;
    case 3: p = desc_string_3; break;
    default: *len = 0; return 0;
    }
    *len = USB_DESC_READ(p);
    return p;
}
