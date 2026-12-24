/*
 * descriptors.h - USB device, configuration and string descriptors for the
 * standalone ATmega16U2 bridge.
 *
 * Standalone ATmega16U2 bridge firmware, GPL-3.0-or-later.
 */
#ifndef MSP430PROG_DESCRIPTORS_H
#define MSP430PROG_DESCRIPTORS_H

#include <stdint.h>
#include "board_profile.h"

#if defined(__AVR__)
#include <avr/pgmspace.h>
#define USB_DESC_PROGMEM PROGMEM
#define USB_DESC_READ(p) pgm_read_byte(p)
#else
#ifndef PROGMEM
#define PROGMEM
#endif
#define USB_DESC_PROGMEM
#define USB_DESC_READ(p) (*(const uint8_t *)(p))
#endif

#ifndef USB_DESC_DEVICE_LEN
#define USB_DESC_DEVICE_LEN 18u
#endif
#ifndef USB_DESC_CONFIG_LEN
#define USB_DESC_CONFIG_LEN 67u
#endif
/* index 0 = LANGID, 1..2 = manufacturer/product strings; there is no serial
 * string because the device descriptor sets iSerialNumber = 0 (C01: avoids
 * a constant per-board serial that collides across multiple boards; see
 * descriptors.c). */
#ifndef USB_DESC_STRING_COUNT
#define USB_DESC_STRING_COUNT 3u
#endif
/* Language ID is board identity configuration (board_profile.h). */
#ifndef USB_DESC_LANGID
#define USB_DESC_LANGID MSP430PROG_USB_LANGID
#endif

const uint8_t *usb_desc_device(uint16_t *len);
const uint8_t *usb_desc_config(uint16_t *len);
const uint8_t *usb_desc_string(uint8_t index, uint16_t *len);

#endif /* MSP430PROG_DESCRIPTORS_H */
