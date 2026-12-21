# MSP430Prog ATmega16U2 USB bridge firmware

Original GPL-3.0-or-later firmware for the ATmega16U2 on an Arduino Mega 2560
(Rev3). It replaces the stock Arduino USB-to-serial bridge with a selectable
bridge that

* talks the modern TI MSP-FET V2 serial/HAL protocol to MSP430Prog on the
  ATmega2560 over a **fixed, exact 1,000,000 baud 8N1** internal UART link
  (probe mode, default), and
* switches to **bootloader pass-through** so the ATmega2560 stays flashable
  from the Arduino IDE / `avrdude` through the same COM port.

Status: **host-tested; hardware validation pending.** The portable protocol,
mode-selector and ring-buffer code passes native host tests, and the AVR
image compiles for `-mmcu=atmega16u2` with avr-gcc 7.3 (see
[Building and testing](#8-building-and-testing)). The AVR register layer and
the USB/UART behaviour on a real Mega 2560 have not yet been exercised on a
bench; use [docs/hardware/atmega16u2_reflash.md](docs/hardware/atmega16u2_reflash.md)
for the bench procedure.

---

## 1. Why reflash the 16U2, and what it can and cannot do

On the Mega 2560 the USB-B connector is wired to an ATmega16U2 (IC4) that the
stock firmware turns into a USB CDC-ACM serial port bridged to the
ATmega2560's USART0. The stock bridge forwards at whatever line coding the PC
requests. That has two consequences for MSP430Prog:

* on a stock board the 2560 and the 16U2 both quantise a nominal host rate
  (460800 becomes 500 kbaud on both), and the USB side is at the mercy of the
  host's requested baud and latency;
* there is no place in the stock bridge to define a deterministic mode
  switch or to make the internal link independent of the PC's line coding.

The custom firmware keeps the Arduino Mega 2560 USB identity and CDC ACM
interface so existing host drivers, the Arduino IDE and `avrdude` keep
working, but:

* **Probe mode (default):** the 16U2's USART1 runs at a fixed 1,000,000 8N1
  (`U2X=0, UBRR=0`; 16 MHz / 16 = 1,000,000 exactly). Host CDC line coding is
  accepted and stored as virtual metadata, like the Bus Pirate's virtual CDC
  line coding. OpenOCD `ti_fet` can request 460800 (or any other rate); it is
  harmless and never changes the UART link. DTR/RTS are ignored and the 2560
  is never reset from probe mode.
* **Bootloader pass-through:** a fresh 8N1 line coding at a whitelisted baud
  combined with logical DTR assertion switches USART1 to that baud and drives
  the 16U2's PD7/DTR output low, which C7 (100 nF) and the RESET-EN link
  couple into the ATmega2560 RESET pin. The 2560 starts its stock 115200 8N1
  serial bootloader and the IDE/`avrdude` uploads through the same COM port.
  The session ends on DTR deassert, an ineligible line coding, or 5 s of
  inactivity.

### What the ATmega16U2 can and cannot do

| Capability | Status |
| --- | --- |
| USB 2.0 full-speed **device** (CDC ACM) | Yes; the only USB role the ATmega16U2 has |
| USB host / OTG for a target MSP430 USB BSL | **No.** No OTG/host controller, no VBUS management, 512 B SRAM |
| Replace the PC-host USB BSL tool or the MAX3421E host extension | **No.** Those workstreams remain responsible for MSP430 USB BSL; this bridge only replaces the serial transport between PC and 2560 |
| Alternate vendor-specific USB personalities (AVRISP, DFU, ...) | No; one fixed CDC ACM function. "Mode" here selects the UART/bootloader behaviour behind the same COM port |
| Fixed internal UART at 1 Mbaud independent of host line coding | Yes (probe mode) |
| Flash the 2560 through the stock bootloader | Yes (bootloader pass-through) |
| Update its own firmware | Through the 6-pin ICSP header, or DFU if the stock 4 KiB DFU bootloader is preserved |
| USB suspend current compliance / low-power sleep | Not implemented; USB clock stays running and suspend flags are ignored (the board is USB/bus powered) |

The Bus Pirate v4 design (`C:\Users\jschl\dev\Bus_Pirate\Bootloaders\v4\`,
`C:\Users\jschl\dev\Bus_Pirate\Firmware\core_usb\`, `docs/core/usb.md`,
`docs/dev/avrisp-design-notes.md`) was used as a design reference only. None
of its code was copied: it is PIC24 C with a different register model and
CC-BY-3.0 headers. Ideas taken from it are listed in
[section 11](#11-design-references-and-licensing).

---

## 2. Hardware facts verified against primary sources

The following were checked directly against the Atmel/Microchip
**ATmega8U2/16U2/32U2 datasheet 7799D-AVR-11/10** (`doc7799.pdf`) and the
**Arduino MEGA 2560 Rev3 schematic** (`Arduino_MEGA_2560-Rev3.sch`, EAGLE
6.1.0, 2012-03-25, published by Arduino as
`arduino-mega2560_R3-schematic.pdf`). The schematic PDF was parsed and
rendered to read the nets; the datasheet pages are cited below.

| Fact | Source |
| --- | --- |
| ATmega16U2: 16 KiB flash, 512 B SRAM, 512 B EEPROM, 32-pin package, 22 I/O | Datasheet features, section 7 |
| USB 2.0 full-speed **device** only; 48 MHz USB clock from internal PLL (8 MHz input x6, input prescaler /2 for a 16 MHz source: `PLLCSR.PINDIV/PLLP0` bit 2 = 1), `PLLE` bit 1, `PLOCK` bit 0 | Datasheet 8.10, 8.11.6 (p.36-40), 20.1-20.2 (p.185) |
| 176 bytes of USB DPRAM; EP0 8..64 bytes, EP1/EP2 up to 64 bytes single bank, EP3/EP4 up to 64 bytes with optional ping-pong; endpoints 1..4 are unidirectional (`EPDIR`), DPRAM is allocated in ascending endpoint order | Datasheet 20.1, 20.6 (p.192-193), 21.1, 21.6, 21.18.10-21.18.12 |
| USART1: `TXD1` = PD3 (pin 9), `RXD1` = PD2 (pin 8); PD7 (pin 13) = `CTS/HWB/AIN6/T0/INT7`, also the HWB hardware-boot pin | Datasheet Table 12-9/12-10 (p.79-80), pinout |
| HWB: with the HWBE fuse enabled (extended fuse bit 3 = 0; default 0xF4 has it programmed), PD7/HWB is sampled during reset; low forces the boot-loader reset vector | Datasheet 23.6.3, Table 23-5 (p.231), Table 25-3 (p.247) |
| USB bus reset disables all endpoints, keeps EP0 configured and clears EP0 data toggle; `UDINT.EORSTI` signals end of reset | Datasheet 21.4 (p.198), 21.18.2 |
| SET_ADDRESS: write the address, send the zero-length IN status packet, then set `UDADDR.ADDEN` | Datasheet 21.7 (p.199) |
| 16 MHz clock source on the Mega 2560 16U2 is a **ceramic resonator** Y2 `CSTCE16M0V53-R0`, not a quartz crystal, with C14/C15 22 pF and R1 1 M across XTAL1/XTAL2 | Mega 2560 Rev3 schematic (IC4/Y2) |
| USB D+/D- go through 22 R series resistors (R2A/R2B in RN2) to IC4 pins 29/30; USB VBUS passes F1 (500 mA polyfuse); UCAP has C10 1 uF to ground, UVCC has C9 100 nF | Mega 2560 Rev3 schematic (IC4, X2, F1, C9, C10, RN2) |
| ICSP1 (6-pin, 2x3, near USB): 1 MISO2 (PB3, pin 17), 2 +5V, 3 SCK2 (PB1, pin 15), 4 MOSI2 (PB2, pin 16), 5 RESET2 (RESET, pin 24), 6 GND | Mega 2560 Rev3 schematic (ICSP1, IC4) |
| 16U2 UART to the 2560: PD2/RXD1 (pin 8) <- 1 k (RN4A) <- PE1/TXD0 (2560 pin 3); PD3/TXD1 (pin 9) -> 1 k (RN4B) -> PE0/RXD0 (2560 pin 2) | Mega 2560 Rev3 schematic (IC4 pins 8/9, RN4A/RN4B, IC3 pins 2/3, nets M8TXD/M8RXD) |
| Auto-reset path: PD7 (pin 13) = net DTR -> **C7 100 nF** -> net RESET -> **RESET-EN** solder jumper -> 2560 RESET; PD7 also has RN3D 1 k to GND. The 2560 RESET net has a 10 k pull-up (RN5B) and clamp diode D2 to +5V | Mega 2560 Rev3 schematic (IC4 pin 13, C7, RESET-EN, RN3D, RN5B, D2) |
| PD6/RTS (pin 12) is not connected to the 2560 | Mega 2560 Rev3 schematic (IC4 pin 12 unconnected) |
| PD5 (pin 11) = TX LED (TXL), PD4 (pin 10) = RX LED (RXL); LEDs are wired +5V -> 1 k (RN4C/RN4D) -> LED -> pin, so **active low** | Mega 2560 Rev3 schematic (TX/RX LEDs, RN4C/RN4D) |
| The 2560 Arduino core `Serial.begin(1000000)` sets `U2X0=1` and `UBRR0=1` (`(F_CPU/4/baud - 1)/2 = 1`), giving 16 MHz / (8 x 2) = **1,000,000 baud exactly (0% error)** | `framework-arduino-avr/cores/arduino/HardwareSerial.cpp`, `HardwareSerial0.cpp` |
| Stock Arduino 16U2 firmware drives its DTR/reset pin **low when the host asserts DTR** (control line state bit 0 = 1) and high when deasserted | `ArduinoCore-avr/firmwares/atmegaxxu2/arduino-usbserial/Arduino-usbserial.c` (`EVENT_CDC_Device_ControLineStateChanged`) |
| Arduino IDE recognises the Mega 2560 upload port by VID:PID `0x2341:0x0042` among others | `ArduinoCore-avr/boards.txt`, `mega.*` entries |
| Stock 16U2 DFU bootloader enumerates as `03EB:2FEF` ("ATmega16U2 DFU"); `dfu-programmer` target is `atmega16u2`; the Mega 2560 R3 stock image is `Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex` (application at 0x0000, 4 KiB DFU bootloader at 0x3000) | Arduino DFU documentation, `dfu-programmer` target map, Arduino IDE 1.8.x `firmwares/atmegaxxu2/` Intel HEX (record `:0400000300003000C9`), community lsusb logs. Vendor/community sources, not in datasheet 7799 |

### HWB / DFU entry note

The schematic pulls PD7/HWB low through RN3D (1 k) and couples PD7 through
C7 to the 2560 RESET. The datasheet says HWB is sampled during reset when
HWBE is enabled. The Arduino DFU procedure (briefly short the 16U2 RESET pin
to GND, i.e. ICSP1 pin 5 to pin 6) works because the pin is tri-stated during
reset and RN3D holds HWB low. Power-on behaviour (normal application start
rather than DFU) is vendor/community-documented; the datasheet excerpt read
for this work does not spell out a power-on-reset exception. This firmware
drives PD7 high as soon as it starts (probe idle) so HWB is high for any
later warm reset caused by the 2560 reset pulse, watchdog, etc. For bench
validation, treat "short RESET to GND enters DFU" as the documented Arduino
procedure and verify it on the actual board before relying on DFU recovery.

---

## 3. Architecture

```
                PC (Windows / Linux / macOS)
                       |
                       |  USB 2.0 full speed, CDC ACM (12 Mbit/s)
                       |  VID 0x2341 PID 0x0042 (default), COM port
                       v
   +---------------------------------------------------------------+
   |  ATmega16U2 (IC4, 16 MHz resonator, 16 KiB flash, 512 B SRAM)  |
   |                                                               |
   |   avr_usb.c  -- polled USB device controller (EP0/1/2/3)      |
   |        |            ^                                         |
   |        v            |                                         |
   |   usb_cdc_proto.c (portable: standard + CDC requests, EP0     |
   |        |            packetiser, bulk IN/OUT rules)             |
   |        |  mode_sel.c (portable mode rules)   ring.c (portable)  |
   |        v            v                         v                |
   |   avr_uart.c: USART1, 8N1, fixed 1 Mbaud in probe mode,       |
   |               RX interrupt ring, polled TX, error flags       |
   |   PD7/DTR output --(falling edge on pass-through entry)--> C7  |
   +----------------------|----------------------|------------------+
                          | PD3/TXD1 -> 1k RN4B  | PD2/RXD1 <- 1k RN4A
                          | -> PE0/RXD0          | <- PE1/TXD0
                          v                      |
   +---------------------------------------------------------------+
   |  ATmega2560 (IC3, 16 MHz)                                     |
   |  Serial (USART0): MSP430Prog firmware at 1,000,000 8N1, or    |
   |  stock Arduino Mega 2560 serial bootloader at 115200 8N1      |
   |  when bootloader pass-through has pulsed RESET                 |
   +---------------------------------------------------------------+
```

Files:

```
atmega16u2/
  firmware/
    Makefile                 all / size / clean / flash-isp / flash-dfu / host-tests
    tools/check_size.py      flash (<= 12288 B app region) and RAM (<= 400 B static) guard
    src/
      fw_config.h            VID/PID, endpoint sizes, ring sizes, baud/timing constants
      descriptors.c/.h       device, configuration, string descriptors (PROGMEM on AVR)
      usb_cdc_proto.c/.h     portable USB/CDC control + data state machine (no AVR regs)
      mode_sel.c/.h          portable probe / bootloader pass-through selector + baud table
      ring.c/.h              portable SPSC byte ring with overflow counter
      avr_usb.c/.h           ATmega16U2 USB controller hardware layer (polled)
      avr_uart.c/.h          USART1 driver (RX ISR ring, polled TX, baud switching)
      main.c                 init, 1 ms Timer0 tick, main bridge loop, LEDs, mode switching
  host-tests/
    Makefile                 make / make check / make static / make clean
    test_usb_cdc.c           native tests (4229 checks) for all portable modules
    test_descriptors_static.py  static C-initializer descriptor layout check
  docs/hardware/atmega16u2_reflash.md   bench flashing and validation procedure
```

### Portable logic vs AVR hardware layer

`usb_cdc_proto.c`, `mode_sel.c`, `ring.c` and `descriptors.c` contain no AVR
register accesses and compile unchanged with host gcc. The AVR layer
(`avr_usb.c`, `avr_uart.c`, `main.c`) feeds them SETUP/OUT packets and asks
for the next IN packet. The control endpoint is **packet driven**:
`usb_cdc_setup()` parses a request and sets `ep0_state`;
`usb_cdc_ep0_next_in()` returns the next IN packet (including terminating
ZLPs) and advances the transfer; `usb_cdc_ep0_out()` consumes data/status
stages. Side effects are recorded in the `usb_cdc_t` state (address,
`configured`/`config_generation`, `ep_halt[]`, `data_flush_seq`,
`mode.uart_baud`/`uart_dirty`/`dtr_out_high`), which the AVR layer applies to
the hardware. The host tests drive the exact same functions directly.

The USB controller is **polled**; no USB interrupts are enabled (`UDIEN=0`,
`UEIENX=0`). All `UENUM`/endpoint accesses happen in the main loop, so there
is no register-selection race with the USART1 RX interrupt (the only ISR
besides the 1 ms Timer0 tick). Timer0 ISR increments a 16-bit millisecond
counter; USART1 RX ISR pushes into the RX ring and latches error flags.

---

## 4. USB descriptors

Defaults are in `firmware/src/fw_config.h` (override with `-D`):

| Descriptor field | Value |
| --- | --- |
| bcdUSB | 0x0200 |
| bDeviceClass/SubClass/Protocol | 0x02 / 0x00 / 0x00 (CDC) |
| bMaxPacketSize0 | 16 (matches `USB_CDC_EP0_MPS`) |
| idVendor / idProduct | **0x2341 / 0x0042** (Arduino Mega 2560 identity) |
| bcdDevice | 0x0100 (default, `MSP430PROG_USB_BCD_DEVICE`) |
| Strings | 1 "MSP430Prog", 2 "MSP430Prog USB Bridge", 3 "MSP430Prog-0001"; LANGID 0x0409 |
| Configuration | 67 bytes, 2 interfaces, value 1, bus powered (`bmAttributes=0x80`), `bMaxPower=100` (200 mA claim) |
| Interface 0 | CDC communications, class 0x02, subclass 0x02 (ACM), protocol 0x01; header (bcdCDC 1.10), ACM (`bmCapabilities=0x02`: line coding / control line state / serial state), union (0 -> 1), call management (cap 0, data interface 1) |
| Endpoint 0x81 | interrupt IN, 16 bytes, interval 16 ms (CDC `SERIAL_STATE` notifications only) |
| Interface 1 | CDC data, class 0x0A, 2 endpoints |
| Endpoint 0x02 | bulk OUT, 64 bytes (PC -> 2560 payload) |
| Endpoint 0x83 | bulk IN, 64 bytes (2560 -> PC payload) |

The endpoint numbering differs from the stock Arduino 16U2 image (which
uses EP2 interrupt, EP4 bulk OUT, EP3 bulk IN); CDC ACM hosts bind by class
and the descriptors, so no host configuration depends on the stock numbers.
Keeping VID/PID 0x2341:0x0042 lets the Arduino IDE list the board as an
Arduino Mega 2560 and lets `avrdude`/Arduino upload tooling match the port
automatically; Windows still binds `usbser.sys`. The product string changes
to "MSP430Prog USB Bridge" so the modified bridge is identifiable in Device
Manager / `lsusb`.

To customise: `-DMSP430PROG_USB_VID=0x....u -DMSP430PROG_USB_PID=0x....u`
(and `MSP430PROG_USB_BCD_DEVICE`), or edit the UTF-16LE tables at the end of
`firmware/src/descriptors.c` (bLength = 2 + 2 x characters). If you change
VID/PID, the Arduino IDE will no longer auto-detect the board unless you add
the IDs to `boards.txt`; keep 0x2341:0x0042 for normal operation.

### Standard requests implemented

* `GET_DESCRIPTOR` device (index 0, wIndex 0), configuration (index 0,
  wIndex 0), string (indices 0..3; index 0 needs wIndex 0, others need
  wIndex 0x0409). Truncates to `wLength`; adds a terminating ZLP only when
  the reply length is a multiple of the 16-byte EP0 packet size **and**
  shorter than `wLength`. Device qualifier, other-speed configuration, BOS,
  interface/endpoint descriptors, `SET_DESCRIPTOR` and unknown types stall.
* `SET_ADDRESS` (0..127, wIndex 0, wLength 0). The address is applied only
  after the zero-length IN status packet has been consumed: UADD is written
  when the status ZLP is queued, `ADDEN` is set when the controller signals
  the IN bank is free again.
* `GET_CONFIGURATION` (1 byte), `SET_CONFIGURATION` (0 or 1, wIndex 0,
  wLength 0; other values stall). `SET_CONFIGURATION(0)` disables the
  non-control endpoints and flushes the data path; `SET_CONFIGURATION(1)`
  allocates EP1/EP2/EP3 in DPRAM; every valid `SET_CONFIGURATION` clears halt
  state, resets the packetiser and asks the main loop to flush both rings.
* `GET_STATUS`: device (2 bytes 0x0000: bus powered, no remote wakeup),
  interface 0/1 (0x0000), endpoint (halt bit for 0x81/0x02/0x83; 0x00/0x80
  accepted as EP0 and always return 0). `wLength` must be 2, `wValue` 0.
  Unknown endpoints/interfaces and wrong directions stall.
* `SET_FEATURE` / `CLEAR_FEATURE`: endpoint recipient, feature 0
  (`ENDPOINT_HALT`) on 0x81, 0x02 or 0x83 only. Device remote wakeup is not
  advertised and stalls; EP0 and invalid endpoints stall. Clearing halt resets
  the data toggle and FIFO.
* `GET_INTERFACE` / `SET_INTERFACE`: interfaces 0 and 1, alternate setting 0
  only.
* Everything else (vendor requests, `SYNCH_FRAME`, unknown requests) stalls.
  A new SETUP always aborts any transfer in progress and clears a protocol
  stall.

### CDC ACM class requests

All class requests must target the control interface (`wIndex == 0`) with
the exact `bmRequestType` listed; class requests to the data interface or
wrong recipients/directions stall.

| Request | bmRequestType | Validation | Behaviour |
| --- | --- | --- | --- |
| `SET_LINE_CODING` 0x20 | 0x21 | `wValue==0`, `wIndex==0`, `wLength==7`; 7-byte OUT data stage | Validates fields, stores the 7 wire bytes, feeds the mode selector; status IN ZLP. Invalid payload/short/oversize/zero OUT data stalls and leaves the stored coding unchanged |
| `GET_LINE_CODING` 0x21 | 0xA1 | `wValue==0`, `wIndex==0` | Returns `min(7, wLength)` bytes of the stored wire coding |
| `SET_CONTROL_LINE_STATE` 0x22 | 0x21 | `wIndex==0`, `wLength==0`, `wValue & ~3 == 0` | Stores bit 0 = DTR, bit 1 = RTS and feeds the mode selector |
| `SEND_BREAK` 0x23 | - | not advertised (`bmCapabilities=0x02`) | stalls |
| Encapsulated commands, comm features, unknown | - | - | stall |

### Line coding semantics

Line coding is kept as the **seven wire bytes** of CDC PSTN 1.2 Table 17:
`dwDTERate` little-endian (4 bytes), `bCharFormat` (0 = 1 stop, 1 = 1.5,
2 = 2), `bParityType` (0 none, 1 odd, 2 even, 3 mark, 4 space), `bDataBits`
(5, 6, 7, 8 or 16). No native struct or enum is ever copied from the wire.
Validation: stop <= 2, parity <= 4, data bits in {5, 6, 7, 8, 16}; any
32-bit baud value including 0 is accepted and stored (it is virtual metadata
and never divides anything).

Default coding (power-up / bus reset): **1,000,000 baud, 8N1**, wire bytes
`40 42 0F 00 00 00 08`. That is intentionally the actual probe link rate, so
a host that never sends `SET_LINE_CODING` still sees a truthful value and
cannot enter pass-through by DTR alone. Normal hosts (Arduino IDE, `avrdude`,
OpenOCD, pyserial) set line coding explicitly when opening the port.

In **probe mode** the coding is virtual: USART1 stays at 1,000,000 8N1.
In **bootloader pass-through** the UART runs 8N1 at the selected baud (see
the table below). Non-8N1 framing is accepted and stored but never selects
pass-through.

USART1 divisor table (16 MHz, `mode_sel_baud_params()`):

| Line coding baud | Mode | U2X | UBRR | Actual baud | Error |
| --- | --- | --- | --- | --- | --- |
| 9600 | pass-through | 1 | 207 | 9615 | +0.16% |
| 19200 | pass-through | 1 | 103 | 19231 | +0.16% |
| 38400 | pass-through | 1 | 51 | 38462 | +0.16% |
| 57600 | pass-through | 0 | 16 | 58824 | +0.39% |
| 115200 | pass-through | 1 | 16 | 117647 | +2.12% |
| 230400 | pass-through | 1 | 8 | 222222 | -3.55% (marginal; not used by stock bootloaders) |
| 250000 | pass-through | 1 | 7 | 250000 | 0% |
| 1200 | 1200-baud touch: UART 115200 + reset | 1 | 16 | 117647 | +2.12% |
| 460800, 500000, 1000000, any other | probe (virtual) | 0 | 0 | 1,000,000 | 0% |

115200 at +2.12% is the same divisor the Arduino core and stock 16U2 use at
16 MHz and works with the Mega 2560 bootloader in practice (hardware
validation pending for this firmware).

---

## 5. Mode selector rules

State: `mode` (PROBE or BOOTLOADER), `uart_baud` (actual USART1 rate),
`dtr` (last logical DTR from `SET_CONTROL_LINE_STATE`), `dtr_out_high` (PD7
pad level: 1 = idle high, 0 = low), `coding_valid`, `idle_ms`.

**Electrical polarity:** logical DTR *asserted* means
`SET_CONTROL_LINE_STATE` bit 0 = 1 (the USB CDC / modem meaning). The firmware
maps asserted DTR to **PD7 low**, matching the stock Arduino 16U2 firmware
and RS-232 DTR semantics. PD7 low is a falling edge from the previous idle
high; C7 couples it into the 2560 RESET, producing the auto-reset pulse.
Deasserting DTR drives PD7 high again; the positive edge is clamped by D2
and does not reset the 2560. In probe mode PD7 is always driven high, so
DTR/RTS activity never resets the 2560.

Rules, in order:

1. **Default / power-up / USB bus reset:** probe mode, USART1 = 1,000,000
   8N1, PD7 high, `coding_valid = 0`, logical DTR = 0. Bus reset also resets
   address, configuration, line coding and control line state. The data
   path is flushed on every bus reset, reconfiguration and mode/baud switch.

2. **`SET_LINE_CODING`** (any validated 7-byte coding):
   * Store the coding; `coding_valid = 1`.
   * If framing is not 8N1, or baud is neither whitelisted
     {9600, 19200, 38400, 57600, 115200, 230400, 250000} nor 1200:
     **enter probe mode** (UART 1 Mbaud, PD7 high, `coding_valid = 0`).
     This is how OpenOCD's 460800 and any probe rate take/keep the bridge in
     probe mode.
   * If the coding is eligible and the bridge is already in pass-through:
     retune USART1 to the target baud (1200 -> 115200), reset the idle timer,
     do **not** pulse PD7 again.
   * If the coding is eligible, the bridge is in probe mode and **DTR is already
     asserted**: enter pass-through (target baud, PD7 low -> reset pulse).
     This handles hosts that assert DTR before setting the line coding.
   * Otherwise (eligible coding, DTR deasserted): stay in probe mode,
     `coding_valid = 1`, armed for a DTR edge.

3. **`SET_CONTROL_LINE_STATE`** (logical DTR/RTS):
   * DTR 0 -> 1 edge: if `coding_valid` and the stored coding is eligible,
     **enter pass-through** (target baud, PD7 low -> reset pulse, idle timer
     reset). Otherwise stay in probe mode with PD7 high (no reset pulse).
     RTS is stored, ignored by the mode rules and not connected on the Mega
     2560 schematic.
   * DTR 1 -> 0: if in pass-through, **return to probe mode** immediately
     (UART 1 Mbaud, PD7 high, `coding_valid = 0`, idle = 0). In probe mode
     nothing changes.

4. **In pass-through**, `mode_sel_activity()` resets the idle timer on any
   accepted bulk OUT payload, any received UART byte from the 2560, and any
   eligible line-coding change. Outbound USB ZLPs, recycled/invalid OUT
   packets and back-pressured OUT packets do not count.
   `mode_sel_tick(elapsed_ms)` accumulates idle time; at
   `MSP430PROG_BOOT_IDLE_TIMEOUT_MS` (5000 ms) of inactivity it returns to
   probe mode (UART 1 Mbaud, PD7 high, `coding_valid = 0`). The logical DTR
   flag is left as the host last set it; a later fresh coding while DTR is
   still asserted re-enters pass-through.

5. **Leaving pass-through always clears `coding_valid`.** A subsequent
   line coding must arrive before a DTR assertion can enter pass-through
   again. This is the OpenOCD safety property: after an upload, the stored
   coding in the host's tty may still be 115200, but a new tool that asserts
   DTR first without setting line coding stays in probe mode, and setting
   460800 is ineligible anyway.

6. **Flush policy:** any probe <-> pass-through change, baud change, USB bus
   reset or `SET_CONFIGURATION` flushes both 127-byte rings and resets the
   bulk packetiser, so no stale bytes cross a rate change.

### Worked examples

| Host / action | Result |
| --- | --- |
| OpenOCD `ti_fet`: opens port, `SET_LINE_CODING` 460800 (maybe DTR/RTS asserted first or later) | 460800 is not whitelisted -> probe mode. USART1 stays 1,000,000 8N1. PD7 stays high: no 2560 reset. If DTR was asserted first with a previous 115200 coding still stored, `coding_valid` is 0 (cleared when probe mode was entered), so it still stays in probe mode. |
| `pio device monitor` / pyserial at 460800, 500000 or 1000000, DTR/RTS any | Probe mode, 1 Mbaud link, no reset. |
| Arduino IDE upload or `avrdude -c wiring -P COMx -p atmega2560 -b 115200`: sets 115200, asserts DTR (either order) | Fresh 115200 8N1 + DTR asserted -> pass-through: USART1 = 115200 (117647, +2.12%), PD7 driven low -> reset pulse into the 2560 -> stock bootloader at 115200. Upload proceeds. When the port closes (DTR deassert) or after 5 s idle, probe mode at 1 Mbaud resumes. |
| `avrdude` at 57600, 250000, 38400, 19200 or 9600 (e.g. a 2560 bootloader rebuilt for another baud) | Pass-through at the requested baud; reset pulse on entry; same exit rules. |
| 1200-baud touch: host sets 1200 8N1 and asserts DTR (optionally deasserts again) | Pass-through at the bootloader rate 115200 with reset pulse; a following `SET_LINE_CODING` 115200/57600/... retunes without another pulse. On DTR deassert (or 5 s idle) back to probe. |
| Host asserts DTR first at default coding, then sets 115200 | DTR assertion at default 1,000,000 coding: probe, PD7 high. Then `SET_LINE_CODING` 115200 while DTR is asserted -> pass-through with reset pulse. |
| Terminal opens 115200 with DTR asserted and sends no upload | Enters pass-through (auto-reset like a stock Arduino), 2560 bootloader starts; after 5 s with no traffic the 16U2 returns to probe mode (1 Mbaud). Use a non-whitelisted baud (e.g. 460800 or 1000000) or no DTR to talk to the running MSP430Prog firmware without the pass-through window. |
| OpenOCD opens the port DTR-first after a previous 115200 upload | `coding_valid` was cleared on exit -> stays in probe mode; then 460800 also keeps probe mode. |
| Host sets 115200 7E1 or 2 stop bits and asserts DTR | Not 8N1 -> ineligible -> probe mode, PD7 high, no reset. |

The `mode_sel_t` unit tests and the CDC-level tests in `host-tests/` cover all
of these cases, including the OpenOCD sequences and the 1200-baud touch.

---

## 6. Buffers, packetisation and overflow behaviour

ATmega16U2 resources: **512 B SRAM**, **176 B USB DPRAM**, 16 KiB flash.

### Static memory budget

| Item | Bytes |
| --- | --- |
| RX ring storage (`MSP430PROG_RX_RING_SIZE` 128) | 128 (127 usable) |
| TX ring storage (`MSP430PROG_TX_RING_SIZE` 128) | 128 (127 usable) |
| `g_usb` protocol + mode state (`usb_cdc_t` + `mode_sel_t`) | 83 |
| Other statics (ring headers, ISR counters, stack-usage-free globals) | 34 |
| **Total static RAM (avr-size Data)** | **373 / 512 (139 B left for stack)** |
| Flash (avr-size Program) | **5874 / 16384** (12288 application limit, 4 KiB DFU bootloader preserved; .text ends at 0x16F1) |

`tools/check_size.py` enforces flash <= 12288 B and static RAM <= 400 B
(leaving >= 112 B stack; actual headroom is 139 B). Worst-case call chain
from `-fstack-usage`: `main` (2) -> `usb_hw_poll` (29, includes the 16-byte
EP0 scratch) -> `usb_cdc_setup` (10) plus nested USART1 RX ISR (17), well
inside the headroom. EP0, EP1, EP2 and EP3 are single-bank.

### USB DPRAM (176 B)

| Endpoint | Use | Size |
| --- | --- | --- |
| EP0 | control | 16 |
| EP1 IN (0x81) | interrupt, `SERIAL_STATE` notifications | 16 |
| EP2 OUT (0x02) | bulk, PC -> 2560 | 64 |
| EP3 IN (0x83) | bulk, 2560 -> PC | 64 |
| | **total** | **160 / 176 (16 B spare)** |

A compile-time `#error` in `fw_config.h` rejects endpoint sizes exceeding
176 B. Activation follows the datasheet order EP1, EP2, EP3; freeing on
deconfiguration goes EP3, EP2, EP1.

### Bulk IN (2560 -> PC): RX ring + packetiser

* USART1 RX interrupt pushes each byte into the 128-byte RX ring (127
  usable, one slot reserved to distinguish full from empty). The main loop
  moves bytes from the ring into the EP3 IN bank only when the bank is free
  (`TXINI`), so a host that is slow to read naturally leaves bytes in the
  ring.
* **Full packets:** as soon as at least 64 bytes are queued, a 64-byte
  packet is sent immediately.
* **Partial packets:** 1..63 bytes are flushed after
  `MSP430PROG_IN_FLUSH_MS` (1 ms) as a short packet (terminates the transfer
  for the host), or immediately if a ZLP is owed (see next point).
* **ZLP rule:** sending a 64-byte packet sets `zlp_due`. If more bytes are
  already queued (or arrive before the next IN opportunity) they are sent
  next: a short packet terminates the transfer by itself, another full packet
  keeps `zlp_due` set. If no bytes are queued, a zero-length IN packet is
  sent on the next free IN bank so a transfer ending exactly on a 64-byte
  boundary still has a short-packet terminator for hosts that require it.
  This mirrors the Bus Pirate CDC behaviour ("a full tail schedules one idle
  ZLP", `ZLPpending` / `CDC_Flush_In_Now` in `Firmware/core_usb/cdc.c`),
  re-implemented for AVR.
* **Worst-case TI FET frame:** a 260-byte frame arrives at 100 kB/s (2.6 ms
  at 1 Mbaud) and leaves as 4 x 64-byte packets + 1 short 4-byte packet (or
  a ZLP if it lands on a boundary). The 127-byte ring absorbs a full 64-byte
  packet plus 63 bytes while the previous packet waits for the host IN token.
  With a normal host servicing bulk IN every frame this never overflows. If
  the host stops reading for longer than the ring can absorb, the next byte
  is **not silently dropped**: `ring_push` refuses it, increments the
  saturating `overflow` counter, and the ISR latches the CDC `OverRun` bit.
  The main loop sees the overflow, flushes the corrupt backlog, resets the
  packetiser, and queues a **CDC `SERIAL_STATE` notification** on EP1 with
  `OverRun=1` (the error bits are reported once; DCD/DSR stay set). Remaining
  undelivered bytes are discarded rather than delivered as a truncated frame;
  the host protocol (TI FET framing/checksums) and port reopen recover the
  session.

### Bulk OUT (PC -> 2560): backpressure + TX ring

* When an EP2 OUT packet arrives (`RXOUTI`), `usb_cdc_out_plan()` decides:
  * packet length 0 (OUT ZLP) or > 64: drain and recycle, deliver nothing;
  * TX ring free space < packet length: **leave the OUT bank occupied**, so
    the USB controller NAKs further OUT packets (lossless backpressure)
    until USART1 drains the ring;
  * otherwise accept: move all bytes from `UEDATX` to the 128-byte TX ring
    (127 usable) and release the bank.
* A 64-byte packet takes about 640 us to transmit at 1 Mbaud. The main loop
  polls `UDRE1` and feeds `UDR1` from the TX ring (no TX interrupt needed).
* Because acceptance needs the whole packet's worth of free space, the TX
  ring cannot overflow in normal operation; if it ever does, the same
  overflow counter/serial-state overrun reporting applies.

### CDC SERIAL_STATE notification (EP1)

10-byte packet: `A1 20 00 00 00 00 02 00 <lo> <hi>`, where the 16-bit state
starts as `DCD | DSR` (0x0003) and ORs `Framing` (0x10, USART FE1),
`Parity` (0x20, UPE1) or `OverRun` (0x40, DOR1, ring overflow, TX overflow).
It is queued when the EP1 IN bank is free; a host that never polls EP1 simply
leaves the notification pending.

### LEDs

PD5 (TX LED) pulses low for 20 ms when a byte is handed to `UDR1`; PD4 (RX
LED) pulses low for 20 ms when USART1 RX receives a byte. Both are active
low as wired on the Mega 2560.

---

## 7. Pairing with the ATmega2560 firmware (`src/config.h`)

`src/config.h` now defaults to:

```c
#define MSP430PROG_HOST_BAUD 1000000UL
```

* 16U2 probe mode: USART1 `U2X=0, UBRR=0` -> 16 MHz / 16 / 1 = 1,000,000
  baud, 0% error.
* ATmega2560 Arduino core `Serial.begin(1000000)`: `U2X=1, UBRR=1` ->
  16 MHz / (8 x 2) = 1,000,000 baud, 0% error (verified in
  `HardwareSerial.cpp`).
* OpenOCD `ti_fet` still nominally requests 460800; the custom 16U2 accepts
  and stores it as virtual line coding and keeps the UART at 1 Mbaud. No
  OpenOCD line-coding patch is required for the internal link (any ti_fet
  patch series in the `openocd` workstream remains independent).
* **Stock-16U2 fallback:** if the 16U2 has *not* been reflashed, the stock
  Arduino bridge runs at the host-requested line coding. Build the 2560
  firmware with `-DMSP430PROG_HOST_BAUD=460800` (the old default) or
  `pio run -e mega2560 --build-flags=-DMSP430PROG_HOST_BAUD=460800`; 460800
  quantises to 500 kbaud on both sides. The TI FET `getCaps` reply reports
  `MSP430PROG_HOST_BAUD / 100` (10000 for 1 Mbaud), which fits in the 16-bit
  field.
* The 2560 itself still flashable through its stock 115200 8N1 serial
  bootloader via bootloader pass-through. If the 16U2 firmware is reflashed
  while the 2560 still runs an image built at 460800, either rebuild/reflash
  the 2560 with the new default or use the old fallback until both sides
  match.

---

## 8. Building and testing

The toolchain used to verify this work is PlatformIO's `toolchain-atmelavr`
7.3.0 (`avr-gcc 7.3.0`), which supports `-mmcu=atmega16u2` (device signature
`1E 94 89`).

```powershell
# from the atmega16u2 worktree root
$tc = "C:/Users/jschl/.platformio/packages/toolchain-atmelavr/bin"

make -C firmware TOOLCHAIN_DIR=$tc all size
# -> build/msp430prog_16u2.elf, build/msp430prog_16u2.hex, size check

make -C host-tests
# -> descriptor static check + native host tests (4229 checks)

make -C firmware TOOLCHAIN_DIR=$tc host-tests   # same host tests via firmware/Makefile
```

If `avr-gcc`, `avr-objcopy` and `avr-size` are on `PATH`, omit
`TOOLCHAIN_DIR`. If `avr-gcc` lacks ATmega16U2 device support, the build
fails at the first compile with "device not supported"; use a newer
`avr-gcc`/`gcc-avr` package (the PlatformIO toolchain above works).

Host tests (`host-tests/test_usb_cdc.c` + `test_descriptors_static.py`) do
not touch hardware and cover:

* descriptor bytes/fields, string UTF-16LE encoding, descriptor walk, DPRAM
  budget (also checked statically by parsing the C initializer lists);
* standard requests: GET_DESCRIPTOR (device/config/strings, truncation,
  ZLP on the 32-byte serial string, invalid types/indices/language IDs),
  SET_ADDRESS (applied after status ZLP; invalid values), GET/SET
  CONFIGURATION, GET_STATUS device/interface/endpoint, SET/CLEAR_FEATURE
  endpoint halt, GET/SET_INTERFACE, SET_DESCRIPTOR/SYNCH_FRAME/vendor stalls,
  new SETUP aborting a transfer in progress;
* CDC requests: GET/SET_LINE_CODING default/exact wire format/truncation/
  validation (stop, parity, data bits, baud 0, wrong length/direction/
  interface/value, zero/short/oversize data stage), SET_CONTROL_LINE_STATE
  validation, SEND_BREAK/encapsulated/unknown stalls, SERIAL_STATE
  notification bytes;
* mode selector: every rule and worked example above, DTR edge vs
  coding-while-DTR-asserted order, 1200-baud touch, OpenOCD 460800 and
  stale-coding safety, 5 s activity-extended timeout, non-8N1 rejection,
  baud table values and errors;
* ring buffer: FIFO order, capacity/wrap-around, saturation of overflow,
  partial push/pop, buffer flush, 128-byte producer/consumer interleaving;
* bulk path: 64-byte full packet + ZLP, partial flush timer (including
  16-bit millisecond wrap), ZLP-triggered immediate short packet, 64+short,
  64+64+short, 64+63, 127-byte ring, OUT ZLP/oversize recycling, backpressure,
  activity rules;
* reset behaviour: USB bus reset restores defaults/probe mode/line coding
  and advances the flush sequence; SET_CONFIGURATION(0)/(1) flush and clear
  halts while keeping the line coding.

Not covered by host tests: AVR register sequences in `avr_usb.c` /
`avr_uart.c` / `main.c` (reviewed against datasheet 7799 and compiled, not
simulated), and anything on real USB/UART hardware.

---

## 9. Flashing and recovering the 16U2

The 16U2 firmware is independent of the 2560 firmware: a bad 16U2 image
loses USB/COM but never prevents flashing the 2560 through its own ICSP
header. Two programming paths exist.

### 9.1 6-pin ICSP header (works even if the DFU bootloader was erased)

ICSP1 is the small 2x3 header next to the USB socket (not the larger 2560
ICSP header). Schematic pinout:

| Pin | Signal | 16U2 pin |
| --- | --- | --- |
| 1 | MISO2 | PB3 (17) |
| 2 | +5V | board 5 V |
| 3 | SCK2 | PB1 (15) |
| 4 | MOSI2 | PB2 (16) |
| 5 | RESET2 | RESET (24) |
| 6 | GND | GND |

This is the standard 6-pin AVR ISP layout (pin 1 near the USB connector in
the schematic symbol). Typical wiring: USBasp 10-pin-to-6-pin adapter, or an
Arduino Uno/Nano running ArduinoISP (`stk500v1`).

```powershell
make -C firmware TOOLCHAIN_DIR=$tc flash-isp
# default: avrdude -c usbasp -p atmega16u2 -P usb -b 115200 -D -U flash:w:build/msp430prog_16u2.hex:i
# Arduino as ISP:
make -C firmware TOOLCHAIN_DIR=$tc flash-isp ISP_PROG=stk500v1 ISP_PORT=COM5 ISP_BAUD=19200
```

* `-D` disables avrdude's automatic chip erase, so the top 4 KiB flash
  (0x3000-0x3FFF) holding the stock DFU bootloader is preserved. The image is
  only 5.9 KiB, well below 0x3000.
* The Makefile never writes fuses or lock bits. Leave the shipped fuses
  alone (16 MHz external clock/resonator, 4 KiB boot section, HWBE enabled).
  If in doubt read them first with
  `avrdude -c usbasp -p atmega16u2 -U lfuse:r:-:h -U hfuse:r:-:h -U efuse:r:-:h -U lock:r:-:h`.
  Community reports for Mega 2560 R3 boards read LFUSE 0xEF, HFUSE 0xD9,
  EFUSE 0xF4, LOCK 0xCF; the Arduino DFU makefile in ArduinoCore-avr shows
  EFUSE 0xF4, HFUSE 0xD9. Do not change LOCK or fuses unless you know you
  need to.
* If avrdude reports "chip signature mismatch" confirm the target is
  `atmega16u2` (signature `1E 94 89`), not `atmega2560` or `atmega8u2`.
* If a full chip erase was performed (e.g. `avrdude -e` or another tool),
  the DFU bootloader at 0x3000 is gone; the ICSP path still works, and DFU
  can be restored with Arduino's combined image (section 9.4).

### 9.2 DFU bootloader (`03EB:2FEF`, stock bootloader must be present)

1. Keep the board powered over USB. Briefly short ICSP1 pin 5 (RESET2) to
   pin 6 (GND), then release. The 16U2 resets with PD7/HWB pulled low by
   RN3D and enters the stock 4 KiB DFU bootloader.
2. The board re-enumerates as `03EB:2FEF` "ATmega16U2 DFU" (not a COM port).
   On Windows, bind Atmel's FLIP driver or WinUSB (Zadig) to that device for
   `dfu-programmer`; on Linux/macOS `dfu-programmer` usually needs no extra
   driver setup.
3. Program the application region:

```powershell
make -C firmware flash-dfu
# dfu-programmer atmega16u2 erase
# dfu-programmer atmega16u2 flash build/msp430prog_16u2.hex
# dfu-programmer atmega16u2 reset
```

(Or with Atmel FLIP: target ATmega16U2, USB, load the `.hex`, Erase/Program/
Verify.) After reset/unplug-replug the board enumerates again as
`2341:0042` "MSP430Prog USB Bridge".

### 9.3 Recovering a bad 16U2 image

* No COM port / unknown USB device: reflash through ICSP (9.1), or enter DFU
  by shorting ICSP1 pin 5-6 (9.2) if the DFU bootloader is still present.
* The 16U2 runs fine but the 2560 does not answer the host: check that the
  2560 firmware matches the bridge mode: rebuild/reflash the 2560 with the
  default `MSP430PROG_HOST_BAUD=1000000` for this firmware, or use
  `-DMSP430PROG_HOST_BAUD=460800` with the stock 16U2 image.
* 2560 unresponsive to uploads: the 2560 bootloader is in the 2560, not the
  16U2; use the 2560's own ICSP header or the RESET-EN/DTR check in the
  bench procedure. If the 16U2 firmware is bad, uploads cannot work because
  USB is gone.

### 9.4 Restoring the stock Arduino 16U2 firmware

Stock Mega 2560 R3 images (Arduino IDE 1.8.x `hardware/arduino/avr/firmwares/atmegaxxu2/`,
also ArduinoCore-avr `firmwares/atmegaxxu2/`):

* `arduino-usbserial/Arduino-usbserial-atmega16u2-Mega2560-Rev3.hex`
  (11,370 bytes; application only, for DFU) - also on GitHub at
  `ArduinoCore-avr/firmwares/atmegaxxu2/arduino-usbserial/`.
* `Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex`
  (application + 4 KiB DFU bootloader at 0x3000; for ICSP when DFU was
  erased). Present in Arduino IDE 1.8.x installations; older/current
  ArduinoCore-avr repositories keep the DFU source in
  `arduino-usbdfu/` rather than a prebuilt hex.

Restore via DFU (bootloader intact):

```powershell
dfu-programmer atmega16u2 erase
dfu-programmer atmega16u2 flash Arduino-usbserial-atmega16u2-Mega2560-Rev3.hex
dfu-programmer atmega16u2 reset
```

Restore via ICSP (full, including DFU):

```powershell
avrdude -c usbasp -p atmega16u2 -P usb -U flash:w:Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex:i
```

Then rebuild/reflash the 2560 with the stock-bridge baud fallback:
`pio run -e mega2560 --build-flags=-DMSP430PROG_HOST_BAUD=460800` (or the
original stock 2560 firmware). Do not use the Uno combined file for a Mega
2560.

---

## 10. Risks, limitations and what still needs hardware validation

Known risks / limitations:

* **No hardware run yet.** USB enumeration, DPRAM allocation (`CFGOK`),
  endpoint timing, UART sampling at 115200 (+2.12%) and 1 Mbaud, the
  DTR-to-RESET pulse through C7/RESET-EN, and the Atmega16U2 HWB/DFU entry
  must be validated on a real Mega 2560 using
  [docs/hardware/atmega16u2_reflash.md](docs/hardware/atmega16u2_reflash.md).
* **Ceramic resonator clock.** The Mega 2560 uses a 16 MHz ceramic resonator
  (CSTCE16M0V53-R0), not a quartz crystal. It is what the stock 16U2 and the
  2560 bootloader run from, but its tolerance consumes part of the UART and
  USB full-speed clock budget; this is one more reason to validate at both
  1 Mbaud and 115200 on the bench and to keep a scope/logic analyser handy.
* **230400 baud** at 16 MHz has -3.55% divisor error; it is whitelisted
  because some tooling requests it, but it may not be reliable with the
  bootloader. The stock Mega 2560 bootloader uses 115200.
* **Auto-reset side effects.** Opening the port at a whitelisted 8N1 baud
  with DTR asserted (typically 115200) behaves like a stock Arduino: the
  2560 is reset into the bootloader and the bridge spends up to 5 s in
  pass-through if no upload traffic follows. Tools that want the running
  MSP430Prog firmware should use 460800 or 1,000,000 (or avoid DTR); this is
  documented above but is a behavioural difference from the old
  "460800 is just a baud rate" setup.
* **5 s idle timeout.** A host that opens at 115200 and stays silent for
  more than 5 s before starting an upload falls back to probe mode at
  1 Mbaud; a subsequent fresh `SET_LINE_CODING` (or DTR toggle) re-arms it.
  Normal IDE/avrdude sessions start immediately and answer every command.
* **Overrun recovery** discards the corrupt RX backlog and relies on the
  host protocol/port reopen; it is reported via CDC `SERIAL_STATE` but many
  host drivers (including Windows `usbser.sys`) ignore that notification,
  so protocol-level checksums/timeouts remain the practical recovery path.
* **No suspend power management.** The firmware keeps the USB clock running
  and ignores suspend. This is fine for a bus/externally powered board but is
  not USB suspend-current compliant.
* **Fixed 8N1 UART.** Other framing is accepted as virtual line coding only.
  No RTS/CTS flow control; RTS is not wired to the 2560 on the Mega 2560.
* **Single CDC function.** No AVRISP/vendor USB personality; the Bus Pirate
  AVRISP-style "personality hook" was not ported (only the mode-selector
  concept is analogous).
* **Host-hosting USB BSL is out of scope.** The 16U2 cannot host the target
  MSP430 USB BSL; that remains with the PC-host tool and MAX3421E extension.

---

## 11. Design references and licensing

Bus Pirate v4 references consulted (read-only, no code copied):

* `C:\Users\jschl\dev\Bus_Pirate\Bootloaders\v4\README.md`, `bootloader.c`,
  `cdc.c`, `descriptors.h` - polled USB stack rationale ("no fast path drops
  EP0 transactions and no ISR shares C state with the parser"), strict
  request validation, 7-byte wire line coding, OUT ZLP recycling, 64-byte
  bulk endpoints, 1200-baud/touch ideas. Note that the Bootloaders/v4 files
  are CC-BY-3.0 (see `COPYING-USB.txt`); they were used as design reading
  only.
* `C:\Users\jschl\dev\Bus_Pirate\Firmware\core_usb\README.md`, `cdc.c`,
  `descriptors.h` - `ZLPpending` / `CDC_Flush_In_Now` short-packet/ZLP
  semantics, software A/B buffering (not needed on the single-bank AVR
  FIFOs), virtual line-coding metadata, "A full tail schedules one idle
  ZLP, not a synthetic application byte", reset/reconfiguration invalidation.
* `C:\Users\jschl\dev\Bus_Pirate\docs\core\usb.md` - CDC control request
  validation table, descriptor layout, invariants for BD ownership (adapted
  as: publish/clear flags in the order the AVR controller requires, never
  touch UEINTX after EP0 activation until a SETUP).
* `C:\Users\jschl\dev\Bus_Pirate\docs\dev\avrisp-design-notes.md` - the
  "personality hook" idea (`user_configured_init` delegating to an alternate
  personality) and the practice of documenting behaviour and limits per
  transport. This firmware has no alternate USB personality; the analogous
  hook is the portable `mode_sel` module selecting probe vs bootloader
  pass-through behind one CDC function.

What is original here: all source files under `firmware/src/` and
`host-tests/`, including the descriptor tables, USB/CDC state machine,
packetiser, mode selector, ring buffer, AVR register layer and test suite.
The only external material consulted for register sequences was the
ATmega8U2/16U2/32U2 datasheet 7799 (facts) and public Arduino core sources
(`HardwareSerial.cpp`, `USBCore.cpp`, `Arduino-usbserial.c`, LUFA headers)
to confirm hardware programming order and stock DTR polarity; no code was
copied from them. LUFA, Arduino's GPL-2.0/LGPL-2.1 sources and the Bus
Pirate CC-BY-3.0 files are therefore not incorporated and raise no licence
mixing question.

Licence: **GPL-3.0-or-later**, matching the repository `LICENSE`
(GNU GPL v3). Every new source file carries the MSP430Prog GPL-3.0-or-later
header.

---

## 12. Bench validation

Follow [docs/hardware/atmega16u2_reflash.md](docs/hardware/atmega16u2_reflash.md)
for the complete flashing, recovery and validation procedure, including the
test checklist:

1. back up the stock 16U2 flash and record fuses/VID:PID;
2. build + host-test + flash via ICSP (preserving DFU) or DFU;
3. enumerate and check descriptors (`2341:0042`, product string,
   endpoints 0x81/0x02/0x83);
4. probe mode with OpenOCD or a pyserial script at 460800 and at 1000000:
   DTR/RTS must not reset the 2560, line coding changes must not disturb the
   1 Mbaud link, 260-byte frames and 64-byte boundary cases must pass;
5. Arduino IDE / `avrdude` upload at 115200 with auto-reset, 1200-baud
   touch, 57600/250000 pass-through, idle timeout, OpenOCD-after-upload
   safety;
6. overrun/backpressure checks, LED check, power-cycle and recovery
   (DFU + ICSP) checks.

Record results per board (board revision, resonator marking, fuses, image
hash, host OS/driver). Until that is done, treat the firmware as
"host-tested; hardware validation pending".
