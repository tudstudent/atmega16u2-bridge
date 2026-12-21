/*
 * descriptors.h - USB device, configuration and string descriptors.
 *
 * Part of MSP430Prog, GPL-3.0-or-later.
 */
#ifndef MSP430PROG_DESCRIPTORS_H
#define MSP430PROG_DESCRIPTORS_H

#include <stdint.h>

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

#define USB_DESC_DEVICE_LEN 18u
#define USB_DESC_CONFIG_LEN 67u
#define USB_DESC_STRING_COUNT 4u   /* index 0 = LANGID, 1..3 = strings */
#define USB_DESC_LANGID 0x0409u    /* English (United States) */

const uint8_t *usb_desc_device(uint16_t *len);
const uint8_t *usb_desc_config(uint16_t *len);
const uint8_t *usb_desc_string(uint8_t index, uint16_t *len);

#endif /* MSP430PROG_DESCRIPTORS_H */
