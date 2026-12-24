/*
 * descriptors.c - USB descriptors for the standalone ATmega16U2 bridge.
 *
 * Standalone ATmega16U2 bridge firmware, GPL-3.0-or-later.
 *
 * Original descriptor set written for this project; no third-party table was
 * copied.  USB 2.0 full-speed CDC ACM device:
 *   EP0  control            16 bytes
 *   EP1  interrupt IN (0x81) 16 bytes, 16 ms  (CDC SERIAL_STATE notification)
 *   EP2  bulk OUT (0x02)     64 bytes          (PC -> 2560 payload)
 *   EP3  bulk IN  (0x83)     64 bytes          (2560 -> PC payload)
 *
 * Identity/compatibility risks (intentional defaults from fw_config.h):
 *   - VID:PID defaults to 0x2341:0x0042 for Arduino Mega 2560 / IDE /
 *     avrdude compatibility.  0x2341 is Arduino's USB-IF vendor ID; custom
 *     products using it carry trademark/USB-IF and host-misidentification
 *     risk, so changing the shipping identity needs explicit user approval.
 *   - bcdDevice defaults to 0x0100, the same revision as the stock/historical
 *     16U2 identity.  Hosts may cache driver/port state across custom
 *     firmware updates; bumping it would distinguish custom firmware but
 *     changes the default identity expected by tests and Arduino tooling.
 *     It is kept at 0x0100 and can be overridden via
 *     -DMSP430PROG_USB_BCD_DEVICE=0x0101u (see board_profile.h).
 *   - Interface 0 protocol defaults to 0x01 ("AT commands (V.250)") for CDC
 *     ACM driver compatibility (MSP430PROG_USB_INTERFACE_PROTOCOL in
 *     board_profile.h).  Host modem services may send AT probes, which would
 *     be forwarded to the 2560 UART like normal payload and could disturb an
 *     application session.  Not changed here because driver matching may
 *     depend on it; T23 documents the trade-off.
 *
 * Serial number (C01): iSerialNumber = 0 and string index 3 is absent.  The
 * ATmega16U2 has no guaranteed-unique chip serial exposed to firmware, and
 * EEPROM provisioning is outside this firmware's scope.  The previous fixed
 * "MSP430Prog-0001" string made every board report the same identity, which
 * collides in multi-board setups and can make the host reuse a cached
 * port/driver association for the wrong board.  Returning no serial string
 * avoids a false unique identity.  Consequence: the OS cannot create a
 * stable per-board by-id name across USB ports; identify boards by physical
 * USB port path (or per-port udev rule) instead.
 *
 * VID/PID/bcdDevice and string identity come from board_profile.h (included
 * through fw_config.h).  Neutral default string descriptors are LANGID (0),
 * manufacturer "ATmega16U2" (1) and product "ATmega16U2 USB Bridge" (2);
 * build-time USB profiles (firmware/profiles/, e.g. USB_PROFILE=msp430prog
 * or USB_PROFILE=atmegaprog) or an alternate board profile override the
 * UTF-16LE byte lists and character counts together
 * (bLength = 2 + 2 * characters).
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
    0x00u,                    /* iSerialNumber = 0: no serial string (C01) */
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
    MSP430PROG_USB_INTERFACE_PROTOCOL, /* default 0x01 = AT commands (V.250) */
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

/* String descriptor 0: LANGID (default English United States). */
static const uint8_t PROGMEM desc_string_0[] = {
    0x04u, 0x03u,
    (uint8_t)(USB_DESC_LANGID & 0xFFu),
    (uint8_t)(USB_DESC_LANGID >> 8)
};

/* Default "ATmega16U2" (10 characters, 22 bytes), from board_profile.h. */
static const uint8_t PROGMEM desc_string_1[] = {
    MSP430PROG_USB_MANUFACTURER_DESC
};

/* Default "ATmega16U2 USB Bridge" (21 characters, 44 bytes). */
static const uint8_t PROGMEM desc_string_2[] = {
    MSP430PROG_USB_PRODUCT_DESC
};

/* No serial string: iSerialNumber = 0 (C01, see header comment). */

/*
 * Compile-time descriptor consistency checks (C18): the public length macros
 * must agree with the actual initializer sizes, the configuration descriptor
 * length must equal the sum of its sub-descriptors, string bLength fits one
 * byte, and each string descriptor byte list must match its character count.
 */
_Static_assert(USB_DESC_DEVICE_LEN == 18u,
               "device descriptor length macro must be 18");
_Static_assert(USB_DESC_CONFIG_LEN == 67u,
               "configuration descriptor length macro must be 67");
_Static_assert(USB_DESC_STRING_COUNT == 3u,
               "string descriptor count must be 3 (LANGID + manufacturer + product, no serial)");
_Static_assert(sizeof(desc_device) == USB_DESC_DEVICE_LEN,
               "device descriptor initializer length mismatch");
_Static_assert(sizeof(desc_config) == USB_DESC_CONFIG_LEN,
               "configuration descriptor initializer length mismatch");
_Static_assert(USB_DESC_CONFIG_LEN ==
                   (9u /* config */ + 9u /* interface 0 */ +
                    5u /* CDC header */ + 4u /* CDC ACM */ +
                    5u /* CDC union */ + 5u /* CDC call mgmt */ +
                    7u /* EP1 IN */ + 9u /* interface 1 */ +
                    7u /* EP2 OUT */ + 7u /* EP3 IN */),
               "configuration descriptor length must equal its sub-descriptor sum");
_Static_assert(sizeof(desc_string_0) == 4u,
               "LANGID string descriptor must be 4 bytes");
_Static_assert(sizeof(desc_string_1) ==
                   2u + 2u * MSP430PROG_USB_MANUFACTURER_CHARS,
               "manufacturer string descriptor bytes do not match its character count");
_Static_assert(sizeof(desc_string_2) ==
                   2u + 2u * MSP430PROG_USB_PRODUCT_CHARS,
               "product string descriptor bytes do not match its character count");
_Static_assert(sizeof(desc_string_1) <= 255u && sizeof(desc_string_2) <= 255u,
               "string descriptor bLength must fit one byte");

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
    default: *len = 0; return 0;
    }
    *len = USB_DESC_READ(p);
    return p;
}
