/*
 * profiles/msp430prog.h - legacy MSP430Prog USB string identity profile.
 *
 * Standalone ATmega16U2 bridge firmware, GPL-3.0-or-later.
 *
 * Force-included before src/board_profile.h by:
 *   make USB_PROFILE=msp430prog
 *
 * Build-time only (no runtime selection).  Defines the historical
 * manufacturer "MSP430Prog" and product "MSP430Prog USB Bridge" string
 * descriptors; every macro is #ifndef-guarded so -D/CPPFLAGS overrides and
 * any later profile macro definitions still take precedence.  The 10/21
 * character counts and UTF-16LE byte lists match the original identity.
 */
#ifndef MSP430PROG_PROFILES_MSP430PROG_H
#define MSP430PROG_PROFILES_MSP430PROG_H

#ifndef MSP430PROG_USB_MANUFACTURER_CHARS
#define MSP430PROG_USB_MANUFACTURER_CHARS 10u
#endif
#ifndef MSP430PROG_USB_MANUFACTURER_DESC
#define MSP430PROG_USB_MANUFACTURER_DESC \
    (uint8_t)(2u + 2u * (MSP430PROG_USB_MANUFACTURER_CHARS)), 0x03u, \
    0x4Du, 0x00u, 0x53u, 0x00u, 0x50u, 0x00u, 0x34u, 0x00u, \
    0x33u, 0x00u, 0x30u, 0x00u, 0x50u, 0x00u, 0x72u, 0x00u, \
    0x6Fu, 0x00u, 0x67u, 0x00u
#endif

#ifndef MSP430PROG_USB_PRODUCT_CHARS
#define MSP430PROG_USB_PRODUCT_CHARS 21u
#endif
#ifndef MSP430PROG_USB_PRODUCT_DESC
#define MSP430PROG_USB_PRODUCT_DESC \
    (uint8_t)(2u + 2u * (MSP430PROG_USB_PRODUCT_CHARS)), 0x03u, \
    0x4Du, 0x00u, 0x53u, 0x00u, 0x50u, 0x00u, 0x34u, 0x00u, \
    0x33u, 0x00u, 0x30u, 0x00u, 0x50u, 0x00u, 0x72u, 0x00u, \
    0x6Fu, 0x00u, 0x67u, 0x00u, 0x20u, 0x00u, 0x55u, 0x00u, \
    0x53u, 0x00u, 0x42u, 0x00u, 0x20u, 0x00u, 0x42u, 0x00u, \
    0x72u, 0x00u, 0x69u, 0x00u, 0x64u, 0x00u, 0x67u, 0x00u, \
    0x65u, 0x00u
#endif

#endif /* MSP430PROG_PROFILES_MSP430PROG_H */
