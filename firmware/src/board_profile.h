/*
 * board_profile.h - board-specific defaults for the standalone ATmega16U2
 * USB bridge firmware.
 *
 * Standalone ATmega16U2 bridge firmware, GPL-3.0-or-later.
 *
 * Default profile: Arduino Mega 2560 Rev3 (ATmega16U2 USB bridge) with a
 * neutral ATmega16U2 USB identity.  All values are fixed at build time;
 * there is no runtime board selection.
 * Every macro in this header is #ifndef-guarded so it can be overridden:
 *
 *   make EXTRA_CFLAGS="-DMSP430PROG_USB_BCD_DEVICE=0x0101u"
 *   make CPPFLAGS="-D..."
 *   make BOARD_PROFILE=path/to/my_board.h
 *   make USB_PROFILE=msp430prog      # firmware/profiles/msp430prog.h
 *   make USB_PROFILE=atmegaprog      # firmware/profiles/atmegaprog.h
 *
 * BOARD_PROFILE and USB_PROFILE are force-included by the firmware Makefile
 * before this file; values they define take precedence, and any macro they
 * omit falls back to the Mega 2560 defaults below.  fw_config.h includes this
 * header after the build flags are applied, so -D/CPPFLAGS/EXTRA_CFLAGS
 * overrides also win.
 *
 * Regulator note for alternate 16U2 boards: on a 5 V board (including the
 * Mega 2560) the ATmega16U2 internal 3.3 V USB regulator stays enabled
 * (REGCR.REGDIS = 0, its reset default; this firmware never touches REGCR).
 * Boards powered from an external 3.0-3.6 V supply with the regulator
 * bypassed must set REGCR.REGDIS = 1 (REGCR bit 0) at startup to avoid extra
 * power consumption; do not set REGDIS on 5 V boards.  That is a board
 * power-tree decision, not a runtime option of the default profile.
 */
#ifndef MSP430PROG_BOARD_PROFILE_H
#define MSP430PROG_BOARD_PROFILE_H

/*
 * MCU clock.  The Mega 2560 16U2 runs from the board's 16 MHz resonator
 * (fuses, not PLL).  Follow an explicit F_CPU from the build flags unless
 * MSP430PROG_F_CPU itself is overridden.
 */
#ifndef MSP430PROG_F_CPU
#ifdef F_CPU
#define MSP430PROG_F_CPU F_CPU
#else
#define MSP430PROG_F_CPU 16000000UL
#endif
#endif

/*
 * Board GPIO pins (default Mega 2560):
 *   PD7 = DTR/HWB output, through C7/RESET-EN to the ATmega2560 RESET pin
 *         (falling edge / low pulse resets the 2560 into its bootloader)
 *   PD5 = TX LED (host -> 2560), PD4 = RX LED (2560 -> host)
 * The LEDs are active low on the Mega 2560.  Pin masks are plain bit masks
 * (not _BV()) so this header also parses in host builds without <avr/io.h>;
 * main.c applies them to the selected port's DDR/PORT registers.
 */
#ifndef MSP430PROG_IO_DDR
#define MSP430PROG_IO_DDR DDRD
#endif
#ifndef MSP430PROG_IO_PORT
#define MSP430PROG_IO_PORT PORTD
#endif
#ifndef MSP430PROG_PIN_DTR
#define MSP430PROG_PIN_DTR 0x80u /* PD7 */
#endif
#ifndef MSP430PROG_PIN_LED_TX
#define MSP430PROG_PIN_LED_TX 0x20u /* PD5 */
#endif
#ifndef MSP430PROG_PIN_LED_RX
#define MSP430PROG_PIN_LED_RX 0x10u /* PD4 */
#endif

/*
 * Fixed internal UART1 link contract: USART1 on PD2 (RXD1) / PD3 (TXD1)
 * wired to the ATmega2560 USART0 (PE1/PE0), 8N1, fixed at build time.
 * Default: 1,000,000 baud exact at 16 MHz with U2X=0 and UBRR=0
 * (16 MHz / 16 / (UBRR + 1) = 1,000,000 baud).  Override all three together;
 * fw_config.h validates that they divide MSP430PROG_F_CPU exactly and do not
 * request 2 Mbaud.
 */
#ifndef LINK_BAUD
#define LINK_BAUD 1000000UL
#endif
#ifndef LINK_U2X
#define LINK_U2X 0
#endif
#ifndef LINK_UBRR
#define LINK_UBRR 0
#endif

/* Stock Arduino Mega 2560 bootloader rate and pass-through idle timeout. */
#ifndef MSP430PROG_BOOT_DEFAULT_BAUD
#define MSP430PROG_BOOT_DEFAULT_BAUD 115200UL
#endif
#ifndef MSP430PROG_BOOT_IDLE_TIMEOUT_MS
#define MSP430PROG_BOOT_IDLE_TIMEOUT_MS 5000u
#endif

/*
 * USB identity.
 *
 * The defaults intentionally keep the Arduino Mega 2560 USB IDs
 * (VID 0x2341, PID 0x0042) so the Arduino IDE, avrdude and existing Arduino
 * CDC drivers recognise the board and upload through it (including the stock
 * 115200 8N1 bootloader).  The string identity defaults are neutral
 * ("ATmega16U2" / "ATmega16U2 USB Bridge") so this standalone bridge does not
 * identify as MSP430Prog; legacy/project identities are available at build
 * time via firmware/profiles/ (USB_PROFILE=msp430prog / USB_PROFILE=atmegaprog).
 * This is a compatibility choice, not a claim of
 * USB-IF certification or Arduino endorsement: 0x2341 is Arduino's assigned
 * vendor ID, so using it on a product shipped as anything other than a
 * Mega 2560 compatible bridge carries trademark/USB-IF and host
 * misidentification risk and needs explicit owner/user approval.  Builds can
 * select another identity on the compiler command line, for example:
 *   -DMSP430PROG_USB_VID=0x1209u -DMSP430PROG_USB_PID=0x4301u
 * The host descriptor tests deliberately lock the default 0x2341:0x0042.
 *
 * bcdDevice stays 0x0100 to preserve the historical/stock 16U2 identity and
 * host compatibility.  The risk is that host driver caches and Arduino
 * tooling continue to treat this custom firmware exactly like the stock
 * USB-serial firmware, so a cached port/driver configuration may be reused
 * without noticing the difference.  Bumping bcdDevice for custom firmware
 * releases would make the revision distinguishable to host tools, but would
 * change the default identity expected by existing tests and Arduino
 * tooling, so it is NOT changed here; it remains overridable with, for
 * example, -DMSP430PROG_USB_BCD_DEVICE=0x0101u if the owner decides the
 * extra differentiation is worth the compatibility change.
 *
 * Interface protocol 0x01 ("AT commands (V.250)") in descriptors.c is also
 * kept for CDC ACM host/driver compatibility.  Some hosts (Linux
 * ModemManager, Windows modem enumerators) may probe a 0x01 interface with
 * AT commands; those bytes would be forwarded to the 2560 like ordinary
 * serial data and could disturb an application session.  Switching to
 * protocol 0x00/0x02 would avoid that probing but can change driver
 * matching, so the default is unchanged; T23 should document the trade-off.
 */
#ifndef MSP430PROG_USB_VID
#define MSP430PROG_USB_VID 0x2341u
#endif
#ifndef MSP430PROG_USB_PID
#define MSP430PROG_USB_PID 0x0042u
#endif
#ifndef MSP430PROG_USB_BCD_DEVICE
#define MSP430PROG_USB_BCD_DEVICE 0x0100u
#endif
#ifndef MSP430PROG_USB_INTERFACE_PROTOCOL
#define MSP430PROG_USB_INTERFACE_PROTOCOL 0x01u
#endif

/*
 * USB string identity (C01: there is no serial string, iSerialNumber = 0).
 *
 * String descriptor 0 carries the LANGID; string 1 is the manufacturer
 * ("ATmega16U2") and string 2 the product ("ATmega16U2 USB Bridge").
 * MSP430PROG_USB_*_DESC holds the complete UTF-16LE descriptor bytes
 * including the two-byte (bLength, bDescriptorType) header, and
 * MSP430PROG_USB_*_CHARS is the number of UTF-16 characters.  The defaults
 * are the neutral standalone ATmega16U2 bridge identity (the macro names are
 * kept for compatibility with existing build overrides).  Project profiles
 * under firmware/profiles/ (msp430prog.h, atmegaprog.h) override all four
 * macros at build time via USB_PROFILE=...; there is no runtime selection.
 * The character count must match the descriptor byte list (descriptors.c
 * static-asserts the total length, and the static descriptor test verifies
 * the default and profile text); bLength is one byte, so at most 126
 * characters (254 bytes) are allowed.  Override both values together in an
 * alternate board/profile header.
 */
#ifndef MSP430PROG_USB_LANGID
#define MSP430PROG_USB_LANGID 0x0409u /* English (United States) */
#endif
#ifndef MSP430PROG_USB_MANUFACTURER_CHARS
#define MSP430PROG_USB_MANUFACTURER_CHARS 10u
#endif
#ifndef MSP430PROG_USB_MANUFACTURER_DESC
#define MSP430PROG_USB_MANUFACTURER_DESC \
    (uint8_t)(2u + 2u * (MSP430PROG_USB_MANUFACTURER_CHARS)), 0x03u, \
    0x41u, 0x00u, 0x54u, 0x00u, 0x6Du, 0x00u, 0x65u, 0x00u, \
    0x67u, 0x00u, 0x61u, 0x00u, 0x31u, 0x00u, 0x36u, 0x00u, \
    0x55u, 0x00u, 0x32u, 0x00u
#endif
#ifndef MSP430PROG_USB_PRODUCT_CHARS
#define MSP430PROG_USB_PRODUCT_CHARS 21u
#endif
#ifndef MSP430PROG_USB_PRODUCT_DESC
#define MSP430PROG_USB_PRODUCT_DESC \
    (uint8_t)(2u + 2u * (MSP430PROG_USB_PRODUCT_CHARS)), 0x03u, \
    0x41u, 0x00u, 0x54u, 0x00u, 0x6Du, 0x00u, 0x65u, 0x00u, \
    0x67u, 0x00u, 0x61u, 0x00u, 0x31u, 0x00u, 0x36u, 0x00u, \
    0x55u, 0x00u, 0x32u, 0x00u, 0x20u, 0x00u, 0x55u, 0x00u, \
    0x53u, 0x00u, 0x42u, 0x00u, 0x20u, 0x00u, 0x42u, 0x00u, \
    0x72u, 0x00u, 0x69u, 0x00u, 0x64u, 0x00u, 0x67u, 0x00u, \
    0x65u, 0x00u
#endif

/*
 * USB controller DPRAM and endpoint packet sizes/banks.
 *
 * The ATmega16U2 has 176 bytes of USB DPRAM.  Endpoint packet sizes
 * (wMaxPacketSize / EPSIZE) must be 8, 16, 32 or 64 bytes; bank counts
 * (EPBK) are 1 or 2.  Defaults keep the existing single-bank layout:
 *   EP0 control 16x1 + EP1 interrupt IN 16x1 + EP2 bulk OUT 64x1
 *   + EP3 bulk IN 64x1 = 160 of 176 bytes.
 * fw_config.h checks the budget with the bank multipliers applied, and
 * avr_usb.c derives UECFG1X (EPSIZE/EPBK/ALLOC) from these same macros.
 */
#ifndef MSP430PROG_USB_DPRAM_BYTES
#define MSP430PROG_USB_DPRAM_BYTES 176u
#endif
#ifndef USB_CDC_EP0_MPS
#define USB_CDC_EP0_MPS 16u
#endif
#ifndef USB_CDC_EP0_BANKS
#define USB_CDC_EP0_BANKS 1u
#endif
#ifndef USB_CDC_NOTIFY_MPS
#define USB_CDC_NOTIFY_MPS 16u
#endif
#ifndef USB_CDC_NOTIFY_BANKS
#define USB_CDC_NOTIFY_BANKS 1u
#endif
#ifndef USB_CDC_BULK_MPS
#define USB_CDC_BULK_MPS 64u
#endif
#ifndef USB_CDC_BULK_OUT_BANKS
#define USB_CDC_BULK_OUT_BANKS 1u
#endif
#ifndef USB_CDC_BULK_IN_BANKS
#define USB_CDC_BULK_IN_BANKS 1u
#endif

#endif /* MSP430PROG_BOARD_PROFILE_H */
