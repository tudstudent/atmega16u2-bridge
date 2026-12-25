# Standalone ATmega16U2 USB bridge firmware

Original GPL-3.0-or-later firmware for the ATmega16U2 on an Arduino Mega 2560
(Rev3). It replaces the stock Arduino USB-to-serial bridge with a bridge
that

* talks the modern TI MSP-FET V2 serial/HAL protocol to MSP430Prog on the
  ATmega2560 over a **fixed, exact 1,000,000 baud 8N1 full-duplex** internal
  UART link (probe mode, default; locked contract), and
* switches to a **separate bootloader pass-through** legacy compatibility
  path so the ATmega2560 stays flashable from the Arduino IDE / `avrdude`
  through the same COM port.

The link is **fixed at build time** (`LINK_BAUD=1000000`, `LINK_U2X=0`,
`LINK_UBRR=0` in `board_profile.h`, checked by `fw_config.h`). CDC line
coding is virtual metadata only. **2 Mbaud is out of scope and is not a
supported option** (see "Why higher rates are structurally not supported"
below and section 10); non-1M codings including 2,000,000 are stored and
validated as metadata and never select a physical rate or pass-through.

Status: **host-tested, AVR-HAL-simulated and hardware-validated (2026-12-24).**
The portable protocol, mode-selector and ring-buffer code passes native host
tests (**15200 checks, 0 failures**); the AVR register layer (`avr_usb.c`,
`avr_uart.c`) passes the bounded host HAL simulation (**3986 checks,
0 failures**) that checks register sequences and state transitions (not
silicon timing/electrical behaviour); the AVR image compiles for
`-mmcu=atmega16u2` with avr-gcc 7.3 (flash **7642/12288 B** application
limit, 16384 total; static RAM **393/400 B** guard limit, 512 total, 7 B
under guard and 119 B raw stack headroom) (see
[Building and testing](#8-building-and-testing)). The T30 image was flashed
and readback-verified on an Arduino Mega 2560 R3 (second-hand) with the T31
2560 benchmark peer; **E06** final records
(`docs/hardware/bench-2026-12-24/benchmark-20261224-191634.json` and
`benchmark-20261224-191725.json`, summary in
[docs/hardware/bench-2026-12-24/README.md](docs/hardware/bench-2026-12-24/README.md))
verify 500,000 B one-way/full-duplex and 1,000,000 B independent full-duplex
with zero counters (host ~99.8 kB/s each direction with USB overhead,
device ~99.98-100.14 kB/s; harness `measured_failed` is only the strict
decimal 100.0 host target), round-trip latency mean 0.973 ms, and **E07**
bootloader pass-through passed (115200 uploads, 57600/250000 echo, 1200-baud
touch, 5 s timeout, virtual-coding safety). ECHO loopback above ~300k B is
limited by the 2560 peer's clock-drift rings (B15). Remaining partial/open
hardware checks are E01-E05 (board marking, register stress, controlled
overflow saturation/SERIAL_STATE, external/WDT reset, temperature/second
board) as recorded in `AUDIT_CHECKLIST.md` section 4. Use
[docs/hardware/atmega16u2_reflash.md](docs/hardware/atmega16u2_reflash.md)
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

* **Probe mode (default, locked fixed link):** the 16U2's USART1 runs at a
  fixed **1,000,000 baud 8N1 full duplex** (`U2X=0, UBRR=0`; 16 MHz / 16 =
  1,000,000 exactly; `LINK_BAUD`/`LINK_U2X`/`LINK_UBRR` are build-time
  constants in `board_profile.h`). The ATmega2560 side uses `U2X0=1,
  UBRR0=1` for exact 1 Mbaud. Target throughput is **100 kB/s
  (100,000 B/s) each direction / 200 kB/s aggregate**. Host CDC line coding
  is accepted/stored as virtual metadata only (default reports 1,000,000 8N1
  wire bytes `40 42 0F 00 00 00 08`, derived from `LINK_BAUD`), like the Bus
  Pirate's virtual CDC line coding. OpenOCD `ti_fet` can request 460800 (or
  any other rate, including 2,000,000); it is harmless, stays virtual
  metadata and never changes the UART link or enters pass-through. DTR/RTS
  are ignored and the 2560 is never reset from probe mode.
* **Bootloader pass-through (separate legacy compatibility path):** a fresh
  eligible 8N1 line coding at a whitelisted baud {9600, 19200, 38400, 57600,
  115200, 230400, 250000, plus 1200-baud touch -> 115200} combined with
  logical DTR assertion switches USART1 to that baud and drives the 16U2's
  PD7/DTR output low, which C7 (100 nF) and the RESET-EN link couple into the
  ATmega2560 RESET pin. The 2560 starts its stock 115200 8N1 serial
  bootloader and the IDE/`avrdude` uploads through the same COM port. The
  session ends on an ineligible/non-8N1 line coding or 5 s of inactivity.
  DTR deassert does **not** end pass-through: it releases PD7 high (stock
  DTR polarity) and keeps the pass-through baud, so the standard
  `avrdude -c wiring` / Arduino short DTR reset pulse works. This
  whitelist/legacy path is separate from the fixed 1 Mbaud probe-link rate
  contract and cannot change it.

### Link contract summary

| Item | Value |
| --- | --- |
| Physical link | ATmega16U2 USART1 (PD2/PD3) <-> ATmega2560 USART0 (PE0/PE1), 8N1, byte-transparent |
| Rate | **1,000,000 baud exact**, fixed at build time (`LINK_BAUD=1000000UL`, `LINK_U2X=0`, `LINK_UBRR=0`); 2 Mbaud rejected by compile-time guard |
| 2560 side | `Serial.begin(1000000)` / `U2X0=1, UBRR0=1` -> 16 MHz / (8 x 2) = 1,000,000 baud exact (0% error) |
| Duplex / target | Full duplex; target 100,000 B/s each direction (100 kB/s) / 200 kB/s aggregate |
| CDC line coding | Virtual metadata only; default reports 1,000,000 8N1 and never changes the physical probe-link rate; non-1M codings do not select a physical rate or pass-through |
| Bootloader pass-through | Separate legacy compatibility path with its own baud whitelist; not part of the probe-link rate contract |
| Higher speeds | **2 Mbaud is not supported** (out of scope); see structural reasons below |

### Why higher rates are structurally not supported

The UART hardware can generate exact 2 Mbaud at 16 MHz (`U2X=1, UBRR=0`) and
USB full speed can carry 2 MBit/s, but a sustained 2 Mbaud full-duplex bridge
is **not feasible** on this hardware/architecture and is out of scope
(checklist S01/S05):

* **No DMA and 16 MHz CPU:** at 1 Mbaud there are 160 CPU cycles per byte.
  The T14 naked RX ISR is **58 cycles/byte** (36% of that budget) and the
  T28 naked TX ISR is **62 cycles/byte** (39%), so full-duplex USART ISR
  load alone is **120/160 = 75%**, leaving ~40 cycles/byte-period (~25%,
  4000 cycles/ms) for bulk copies and the main loop's USB control/bulk/
  ZLP, packetizer timing, LEDs and mode logic. T30 reduces the bulk-copy
  inner loops to **4.625 cycles/byte** (unrolled 8-byte AVR segments, was
  10 cycles/byte) and the 64-byte service paths to ~367 cycles (EP3 IN) and
  ~371 cycles (EP2 OUT), down from ~743/~746 (static disassembly path
  counts), plus a ~262-cycle fixed main poll and ~356 cycles with a
  waiting-partial packetizer poll (was ~320/~436 under T29 accounting).
  This roughly halves per-packet service latency at the 75% ISR load and
  restores main-loop headroom so the 2560->PC ring can be drained into EP3
  promptly; T30/T31 E06 hardware records verify 500,000 B and 1,000,000 B
  independent full-duplex losslessly with zero counters, while these cycle
  figures remain analytical disassembly counts. At 2 Mbaud the
  byte period halves to 80 cycles, so the two USART ISRs alone would exceed
  the entire CPU budget before any main-loop or bulk-copy work.
* **176 B USB DPRAM with single-bank 64 B bulk endpoints:** current
  allocation is 160/176 B (EP0 16, EP1 16, EP2 64 OUT, EP3 64 IN, all one
  bank). EP1/EP2 are hardware single-bank only; double-banking both 64 B
  bulk endpoints would need 256 B before EP0/EP1, impossible in 176 B. At
  2 Mbaud full duplex (200 kB/s each way) USB would need >=3.125 64-byte
  packets per 1 ms frame in each direction, far beyond what single-bank
  service and the 16 MHz loop can sustain.
* **512 B SRAM / 128+128 B rings:** the rings take 256 B of storage plus
  headers; total static RAM is 393/512 B (7 B under the 400 B guard, 119 B
  raw stack headroom). A 2 Mbaud byte arrives every 5 us; the 127-byte usable
  ring absorbs only ~0.64 ms, and a larger ring does not fit (a 256 B RX
  ring + TX ring + stack exceeds 512 B; see section 6 and T20 note).
* **1 ms USB full-speed frames:** one 64-byte bulk packet per frame is only
  64 kB/s. Sustaining 1 Mbaud (100 kB/s each way) already requires the host
  to schedule on average 1.5625 bulk packets per frame each direction; at
  2 Mbaud it would require 3.125 packets/frame each way, multiplying the
  host-scheduling dependency.
* **No hardware flow control wiring:** PD6/RTS is not connected on the Mega
  2560 and there is no CTS input from the 2560; the 2560->PC direction has
  no hardware backpressure path, so faster rates only shrink the overflow
  window (127 B ring + 64 B EP3 bank = ~191 B, ~1.91 ms at 1 Mbaud, ~0.96 ms
  at 2 Mbaud) without any way to pause the 2560.
* **Ceramic resonator clock / U2X=1:** the 16 MHz clock is a ceramic
  resonator (tolerance risk vs the crystal/USB requirement, S06). At
  2 Mbaud `U2X=1, UBRR=0` leaves no divider margin and halves all timing
  slack for USB, UART sampling and ISR latency.

Because of these structural limits, the firmware defines the fixed 1 Mbaud
contract, rejects `LINK_BAUD == 2000000UL` at compile time, and keeps
`SET_LINE_CODING(2000000)` as virtual metadata that stays in probe mode.
Sustained 2 Mbaud may be possible only in burst/one-way bench experiments and
is not a supported bridge option.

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
| USB suspend current compliance / low-power sleep | **Accepted non-compliance** (S08, `docs/suspend_and_hwb_policy.md`): `SUSPI`/`WAKEUPI` are acknowledged and ignored, `FRZCLK` stays clear, PLL/USB clock/CPU stay running, no sleep and no remote wakeup. Bus-powered board; host-initiated resume keeps device state and normal polling continues. |

The Bus Pirate v4 design (upstream Bus Pirate repository paths
`Bootloaders/v4/`, `Firmware/core_usb/`, `docs/core/usb.md`,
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
| HWB: with the HWBE fuse programmed (extended fuse bit 3 = 0; default 0xF4 has it programmed), PD7/HWB is configured as input during reset and sampled at the reset rising edge; low selects the boot-loader reset vector. Port D is tri-stated during reset and RN3D pulls PD7 low; firmware cannot hold HWB high through reset or change the reset sample | Datasheet 2.2.6 (p.5), 12.2.1 (p.68), 23.6.3, Table 23-5 (p.231), Table 25-3 (p.247) |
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
C7 to the 2560 RESET. With HWBE programmed (extended fuse default `0xF4`
bit 3 = 0), the datasheet configures PD7/HWB as **input during reset** and
**samples it at the reset rising edge**; low selects the boot-loader reset
vector (`0x3000` with stock `BOOTSZ=00`). Port D pins are **tri-stated when
a reset condition becomes active** (manual 2.2.6 p.5, 12.2.1 p.68), so a
firmware drive-high does not survive reset; RN3D holds PD7 low during reset.
This firmware can only drive PD7 high **after** reset (probe idle); it cannot
make HWB high at a later reset and there is no firmware fix for the reset
sample.

Recorded bench facts (2026-12-24, E01/E04 partial): EFUSE `0xF4` read
(HWBE programmed, bit 3 = 0); ISP reset (briefly shorting the 16U2 RESET pin
to GND, i.e. ICSP1 pin 5 to pin 6) enumerated as the stock DFU bootloader
`03EB:2FEF`; power cycle (POR) enumerated as the custom application
`2341:0042` (historical T30 image, pre-rebrand, enumerated as `MSP430Prog USB
Bridge`; the current default strings are neutral `ATmega16U2` /
`ATmega16U2 USB Bridge`); the stock 4 KiB DFU bootloader was
preserved at `0x3000-0x3FFF`. The reset-source explanation for the power-on
behaviour is not proven, and formal verification of external/WDT/brown-out
reset sources remains open (E04): do not claim untested reset sources enter
or skip DFU. Do not unprogram HWBE to "fix" power-on behaviour: it disables
hardware boot/DFU forcing while the bootloader remains the only non-ISP
recovery path. See `docs/suspend_and_hwb_policy.md` (A18) and
`docs/hardware/bench-2026-12-24/README.md`.

---

## 3. Architecture

```
                PC (Windows / Linux / macOS)
                       |
                       |  USB 2.0 full speed, CDC ACM (12 Mbit/s)
                       |  VID 0x2341 PID 0x0042 (default), COM port
                       v

   +---------------------------------------------------------------+
   |  ATmega16U2 (IC4, 16 MHz resonator, 16 KiB flash, 512 B SRAM) |
   |                                                               |
   |   avr_usb.c  -- polled USB device controller (EP0/1/2/3)      |
   |        |            ^                                         |
   |        v            |                                         |
   |   usb_cdc_proto.c (portable: standard + CDC requests, EP0     |
   |        |            packetiser, bulk IN/OUT rules)            |
   |        |  mode_sel.c (portable mode rules)  ring.c (portable) |
   |        v            v                        v                |
   |   avr_uart.c: USART1, 8N1, fixed 1 Mbaud in probe mode,       |
   |               RX ISR ring, TX ISR ring, error/activity flags  |
   |   PD7/DTR output after reset (HWB input sampled at reset)     |
   |   PD7 --(falling edge on pass-through entry)--> C7 -> RESET   |
   +--------------------|------------------------|-----------------+
                        |                        ^
                        | PD3/TXD1 -> 1k RN4B    | PD2/RXD1 <- 1k RN4A
                        | -> PE0/RXD0            | <- PE1/TXD0
                        v                        |
   +---------------------------------------------------------------+
   |  ATmega2560 (IC3, 16 MHz)                                     |
   |  Serial (USART0): MSP430Prog 2560 firmware (custom profile)   |
   |  at 1,000,000 8N1, or stock Arduino Mega 2560 serial          |
   |  bootloader at 115200 8N1 when bootloader pass-through        |
   |  has pulsed RESET                                             |
   +---------------------------------------------------------------+
```

Files:

```
firmware/
  Makefile                   all / size / build / clean / flash-isp / flash-dfu / host-tests
                             (USB_PROFILE=msp430prog|atmegaprog build-time identity profiles)
  tools/check_size.py        flash (<= 12288 B app region) and RAM (<= 400 B static) guard
  profiles/
    msp430prog.h             build-time legacy identity: MSP430Prog / MSP430Prog USB Bridge
    atmegaprog.h             build-time identity: ATmegaProg / ATmegaProg USB Bridge
  src/
    board_profile.h          Mega 2560 defaults: pins, LINK_BAUD/LINK_U2X/LINK_UBRR,
                             boot rate/timeout, VID/PID/bcdDevice/protocol, neutral
                             ATmega16U2 USB strings, endpoint packet sizes/banks,
                             DPRAM size (all #ifndef)
    fw_config.h              profile validation, compile-time divisor/DPRAM/ring/
                             timer/packetizer guards and LINK_BAUD compile checks
    descriptors.c/.h         device, configuration, LANGID/manufacturer/product
                             descriptors (PROGMEM on AVR; no serial string)
    usb_cdc_proto.c/.h       portable USB/CDC control + data state machine (no AVR regs)
    mode_sel.c/.h            portable probe / bootloader pass-through selector + baud table
    ring.c/.h                portable SPSC byte ring with overflow counter
    avr_usb.c/.h             ATmega16U2 USB controller hardware layer (polled)
    avr_uart.c/.h            USART1 driver (RX ISR ring, TX ISR ring, baud switching)
    main.c                   init, 1 ms Timer0 tick + sub-ms TCNT0 phase, main bridge
                             loop, flush ordering, LEDs, mode switching
host-tests/
  Makefile                   make / make check / make static / make clean
  test_usb_cdc.c             portable host tests (15200 checks)
  test_avr_hal.c             bounded AVR HAL simulation tests (3986 checks)
  avr_sim.c/.h, stubs/       SFR/FIFO model and host avr-libc stubs for the HAL tests
  test_descriptors_static.py static C-initializer descriptor layout check (3 strings,
                             no serial, bank-aware DPRAM 160/176 B)
host/
  update16u2.py              AVRISP mkII/avrdude + DFU backup/flash/verify/restore tool
  benchmark_bridge.py        D06/B08 throughput/latency harness (T31 duplex-independent; hardware records in docs/hardware/bench-2026-12-24/)
  bench_2560/bench_2560.ino  reference ATmega2560 benchmark peer sketch (T31 DUPLEX mode, 10934/1792 B)
docs/
  updating-16u2.md           update tool bench guide
  hardware/atmega16u2_reflash.md  bench flashing and validation procedure
  ring_repartition_evaluation.md, endpoint_dpram_evaluation.md,
  flow_control_and_usb_interrupt_evaluation.md, suspend_and_hwb_policy.md
                             accepted T20/T21/T22 decision notes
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
`UEIENX=0`; B11 decision, kept; final E06 records (~0.97 ms mean RTT and
near-line-rate verified transfers) do not justify a change).
All `UENUM`/endpoint accesses happen in the single main-loop context, so
there is no register-selection race with the USART1 interrupts. There are
three interrupts: the Timer0 compare-match ISR increments a 16-bit
millisecond counter; the USART1 RX ISR (naked, hand-scheduled) pushes into
the RX ring, latches error/activity flags and maps FE1/UPE1/DOR1;
the USART1 UDRE TX ISR (naked, hand-scheduled, T28) pops one byte per UDRE1
event from the TX ring into `UDR1`, sets the sticky TX activity flag, clears
`TXC1` before each write and disables `UDRIE1` when the ring is empty.
USART ISRs touch only USART/ring
state, never `UENUM` or USB registers. Main loop `usb_hw_poll_control()`
handles bus reset/EP0/configuration, then mode/baud changes and flushes are
applied **before** `usb_hw_poll_data()` services bulk endpoints in the same
poll (A02/T03); halt/unhalt sync runs before bulk service (A04); main is the
TX ring's sole producer and calls `uart_tx_kick()` after queuing bytes
(T13/T15).

---

## 4. USB descriptors

Defaults are in `firmware/src/board_profile.h` (included by `fw_config.h`;
override with `EXTRA_CFLAGS`/`CPPFLAGS`/`BOARD_PROFILE`/`USB_PROFILE`; the
`USB_PROFILE=msp430prog` and `USB_PROFILE=atmegaprog` profiles are
force-included from `firmware/profiles/` before `board_profile.h`):

| Descriptor field | Value |
| --- | --- |
| bcdUSB | 0x0200 |
| bDeviceClass/SubClass/Protocol | 0x02 / 0x00 / 0x00 (CDC) |
| bMaxPacketSize0 | 16 (matches `USB_CDC_EP0_MPS`) |
| idVendor / idProduct | **0x2341 / 0x0042** (Arduino Mega 2560 compatibility identity) |
| bcdDevice | 0x0100 (default, `BRIDGE_USB_BCD_DEVICE`) |
| iManufacturer / iProduct / iSerialNumber | 1 / 2 / **0** (no serial string; C01) |
| Strings | 3 string descriptors total: 0 LANGID `0x0409`, 1 neutral default "ATmega16U2", 2 neutral default "ATmega16U2 USB Bridge". Build-time profiles substitute "MSP430Prog"/"MSP430Prog USB Bridge" (`USB_PROFILE=msp430prog`) or "ATmegaProg"/"ATmegaProg USB Bridge" (`USB_PROFILE=atmegaprog`). No `"MSP430Prog-0001"` string and no 32-byte serial descriptor; string index 3 stalls |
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
automatically; Windows still binds `usbser.sys`. The default product string is
the neutral "ATmega16U2 USB Bridge" so the standalone bridge does not identify
as MSP430Prog in Device Manager / `lsusb`; build-time profiles select
"MSP430Prog USB Bridge" (`USB_PROFILE=msp430prog`, the historical identity) or
"ATmegaProg USB Bridge" (`USB_PROFILE=atmegaprog`).

**Serial identity (C01):** `iSerialNumber = 0` and there is no serial string.
The ATmega16U2 has no guaranteed-unique chip serial exposed to firmware and
EEPROM provisioning is out of scope, so the old constant
`"MSP430Prog-0001"` was removed: every board reporting the same serial
collides in multi-board COM/by-id setups and can make the host reuse a
cached port/driver association. Consequence: the OS cannot create a stable
per-board by-id name across USB ports; identify boards by physical USB port
path (or per-port udev rule) instead. The 3-string descriptor count and
absence of `"MSP430Prog-0001"` are enforced by the static descriptor check.

**Identity/compatibility risk (C07):** the defaults are intentional for
Arduino IDE / `avrdude` / existing `usbser.sys` compatibility, not a claim
of USB-IF certification or Arduino endorsement:

* `0x2341` is Arduino's USB-IF vendor ID; using it on a product shipped as
  anything other than a Mega 2560 compatible bridge carries trademark/
  USB-IF and host-misidentification risk and needs explicit owner approval
  before changing the shipping identity. The default is overridable with
  `-DBRIDGE_USB_VID=0x....u -DBRIDGE_USB_PID=0x....u` (then add the
  IDs to the Arduino `boards.txt` if IDE auto-detection is wanted).
* `bcdDevice = 0x0100` matches the stock/historical 16U2 identity; host
  driver/port caches may treat this custom firmware like the stock
  USB-serial firmware. It is kept for compatibility and remains overridable
  with `-DBRIDGE_USB_BCD_DEVICE=0x0101u` if the owner accepts the
  identity change.
* Interface 0 protocol `0x01` ("AT commands (V.250)") is kept for CDC ACM
  driver matching. Some hosts (Linux ModemManager, Windows modem
  enumerators) may send AT probe commands to a `0x01` interface; those bytes
  would be forwarded to the 2560 as ordinary serial payload and could
  disturb an application session. Switching to protocol 0x00/0x02 would avoid
  that probing but can change driver matching; default is unchanged.

All identity/string values live in `firmware/src/board_profile.h` and are
`#ifndef`-guarded (override via `EXTRA_CFLAGS`, `CPPFLAGS`, `BOARD_PROFILE=...`,
or a build-time profile header selected by `USB_PROFILE=...`). String overrides
must change the UTF-16LE byte list and character count together
(`bLength = 2 + 2 x characters`). `USB_PROFILE=msp430prog` and
`USB_PROFILE=atmegaprog` force-include `firmware/profiles/<name>.h` before
`board_profile.h`; profile definitions are guarded per macro, a missing
profile file fails the build clearly, and `BOARD_PROFILE`/`-D` overrides still
take precedence. There is no runtime identity selection. The 2026-12-24 bench
records used the historical pre-rebrand T30 image with the legacy MSP430Prog
strings; the current default differs only in descriptor string bytes and
`USB_PROFILE=msp430prog` reproduces that legacy image (same 7642/393 size,
SHA-256 `6a2f339f…`).

### Standard requests implemented

**State gating (C02):** device-recipient standard requests (`GET_DESCRIPTOR`,
`SET_ADDRESS`, `GET_CONFIGURATION`, `SET_CONFIGURATION`, device `GET_STATUS`)
work in Default, Address and Configured states. Interface/endpoint-recipient
standard requests and **all CDC class requests stall unless the device is
configured** (USB 2.0 9.2, CDC PSTN 1.2); after `SET_CONFIGURATION(0)` they
stall again.

**Read length policy (C03):** every control-read reply uses uniform
`min(reply_len, wLength)` semantics. A shorter `wLength` truncates the reply;
`wLength == 0` completes the read with only the status IN ZLP. Requests with
a required `wLength` (no-data requests require 0; `SET_LINE_CODING` requires
7) still validate it and stall on mismatch. The internal remaining length is
16-bit (`uint16_t remain`, C04) with static bounds checks on the reply/OUT
buffers.

* `GET_DESCRIPTOR`: device (index 0, wIndex 0), configuration (index 0,
  wIndex 0), string indices **0..2 only** (index 0 is LANGID and needs
  wIndex 0; indices 1/2 need wIndex 0x0409; index 3 and above stall — there
  is no serial string). Returns `min(reply, wLength)` bytes; adds a
  terminating ZLP only when the reply length is a multiple of the 16-byte
  EP0 packet size **and** shorter than `wLength`. Device qualifier,
  other-speed configuration, BOS, interface/endpoint descriptors,
  `SET_DESCRIPTOR` and unknown types stall.
* `SET_ADDRESS` (0..127, wIndex 0, wLength 0). The address is applied only
  after the zero-length IN status packet has been consumed: a new SETUP
  cancels any pending address; UADD is written with `ADDEN=0` when the SETUP
  is handled, `ADDEN` is set only when the controller signals the status IN
  bank is free again (A03/T04).
* `GET_CONFIGURATION` (1 byte, `wValue=0`, `wIndex=0`, returns
  `min(1, wLength)`), `SET_CONFIGURATION` (0 or 1, wIndex 0, wLength 0;
  other values stall). **Every valid `SET_CONFIGURATION` resets the bridge
  state** (A17/T03/T09): clears halt state/toggle-reset requests and the
  packetizer, asks the main loop to flush both rings, and returns to probe
  defaults — probe mode, PD7/DTR high, logical DTR/RTS cleared, line coding
  back to the `LINK_BAUD` 8N1 default, stale `SERIAL_STATE` notifications and
  error bits cleared. `SET_CONFIGURATION(0)` disables the non-control
  endpoints and leaves no notification pending; `SET_CONFIGURATION(1)`
  allocates EP1/EP2/EP3 in DPRAM and queues one fresh **initial
  `SERIAL_STATE` notification with DCD|DSR** (0x0003). Address and the new
  configuration selection are retained.
* `GET_STATUS`: device (2 bytes 0x0000: bus powered, no remote wakeup),
  interface 0/1 (0x0000), endpoint (halt bit for 0x81/0x02/0x83; 0x00/0x80
  accepted as EP0 and always return 0). `wValue` must be 0; `wLength` uses
  the uniform `min(reply, wLength)` policy (so wLength 0 is a status-only
  read, wLength 1 truncates; it is not strictly required to be 2). Unknown
  endpoints/interfaces and wrong directions stall.
* `SET_FEATURE` / `CLEAR_FEATURE`: endpoint recipient (`bmRequestType` 0x02),
  feature 0 (`ENDPOINT_HALT`) on 0x81, 0x02 or 0x83 only, `wLength` 0. Device
  remote wakeup is not advertised and stalls; EP0 and invalid endpoints
  stall. Every `CLEAR_FEATURE(ENDPOINT_HALT)` requests a data-toggle reset
  even if the endpoint was already unhalted (A14); clearing a halted endpoint
  resets its FIFO, and clearing EP3 halt also resets the IN packetizer
  (A04/T05).
* `GET_INTERFACE` / `SET_INTERFACE`: interfaces 0 and 1, alternate setting 0
  only (`GET_INTERFACE` returns `min(1, wLength)`).
* Everything else (vendor requests, `SYNCH_FRAME`, unknown requests) stalls.
  A new SETUP always aborts any transfer in progress, clears a pending
  address/transfer and clears a protocol stall (A15 RXSTPI recheck).

### CDC ACM class requests

All CDC class requests stall unless the device is configured (C02) and must
target the control interface (`wIndex == 0`) with the exact `bmRequestType`
listed; class requests to the data interface or wrong
recipients/directions stall.

| Request | bmRequestType | Validation | Behaviour |
| --- | --- | --- | --- |
| `SET_LINE_CODING` 0x20 | 0x21 | configured; `wValue==0`, `wIndex==0`, `wLength==7`; 7-byte OUT data stage | Validates fields, stores the 7 wire bytes, feeds the mode selector; status IN ZLP. Invalid payload/short/oversize/zero OUT data stalls and leaves the stored coding unchanged |
| `GET_LINE_CODING` 0x21 | 0xA1 | configured; `wValue==0`, `wIndex==0` | Returns `min(7, wLength)` bytes of the stored wire coding (wLength 0 is status-only) |
| `SET_CONTROL_LINE_STATE` 0x22 | 0x21 | configured; `wIndex==0`, `wLength==0`, `wValue & ~3 == 0` (reserved bits 15..2 must be zero; malformed values stall without changing DTR/RTS, C06) | Stores bit 0 = DTR, bit 1 = RTS and feeds the mode selector |
| `SEND_BREAK` 0x23 | - | not advertised (`bmCapabilities=0x02`) | stalls |
| Encapsulated commands, comm features, unknown | - | - | stall |

### Line coding semantics

Line coding is kept as the **seven wire bytes** of CDC PSTN 1.2 Table 17:
`dwDTERate` little-endian (4 bytes), `bCharFormat` (0 = 1 stop, 1 = 1.5,
2 = 2), `bParityType` (0 none, 1 odd, 2 even, 3 mark, 4 space), `bDataBits`
(5, 6, 7, 8 or 16). No native struct or enum is ever copied from the wire.
Validation: stop <= 2, parity <= 4, data bits in {5, 6, 7, 8, 16}; any
32-bit baud value including 0 is accepted and stored (it is virtual metadata
and never divides anything). **1.5 stop bits is accepted with every supported
data width** (C06): the CDC 1.5-stop/5-bit convention is not enforced
cross-field because `bCharFormat` is metadata only and the physical link
always uses the 8N1 classification; rejecting it would break host
compatibility without hardware benefit.

Default coding (power-up / bus reset / `SET_CONFIGURATION`): **1,000,000
baud, 8N1**, wire bytes `40 42 0F 00 00 00 08`, derived from `LINK_BAUD` by
static assertions tying probe baud, divisor and default line coding together.
That is intentionally the actual probe link rate, so a host that never sends
`SET_LINE_CODING` still sees a truthful value; `coding_valid = 0` and
1,000,000 is not in the pass-through whitelist, so DTR alone cannot enter
pass-through. Normal hosts (Arduino IDE, `avrdude`, OpenOCD, pyserial) set
line coding explicitly when opening the port.

In **probe mode** the coding is virtual: USART1 stays at 1,000,000 8N1.
In **bootloader pass-through** the UART runs 8N1 at the selected baud (see
the table below). Non-8N1 framing (including 1.5 stop bits, 5/6/7/16-bit data
widths, or any parity) is accepted and stored as valid metadata but never
selects pass-through. `SET_CONTROL_LINE_STATE` reserved `wValue` bits are
rejected by stall (C06).

USART1 divisor table (16 MHz, `mode_sel_baud_params()`):

| Line coding baud | Mode | U2X | UBRR | Actual baud | Error |
| --- | --- | --- | --- | --- | --- |
| 9600 | pass-through | 1 | 207 | 9615 | +0.16% |
| 19200 | pass-through | 1 | 103 | 19231 | +0.16% |
| 38400 | pass-through | 1 | 51 | 38462 | +0.16% |
| 57600 | pass-through | 0 | 16 | 58,823.5 | **+2.12%** (legacy Arduino-core exception; see caveat) |
| 115200 | pass-through | 1 | 16 | 117647 | +2.12% |
| 230400 | pass-through | 1 | 8 | 222222 | -3.55% (marginal; not used by stock bootloaders) |
| 250000 | pass-through | 1 | 7 | 250000 | 0% |
| 1200 | 1200-baud touch: UART 115200 + reset | 1 | 16 | 117647 | +2.12% |
| 460800, 500000, 1000000, 2000000, any other | probe (virtual metadata; 2 Mbaud out of scope) | 0 | 0 | 1,000,000 | 0% |

**57600 divisor caveat (C09):** 57600 uses the Arduino core's legacy 16 MHz
exception `U2X=0, UBRR=16` -> `16,000,000 / (16 x 17) = 58,823.5 baud`
= **+2.12%** error. It is kept so the
bridge matches the Arduino core/2560 behavior for 57600 at 16 MHz. A closer
divider would be `U2X=1, UBRR=34` -> `16,000,000 / (8 x 35) = 57,142.9 baud`
= -0.79%, but that would diverge from the Arduino legacy setting; 57600
(+2.12%) pass-through was verified bidirectionally on hardware with a
temporary 2560 echo sketch (E07). 115200 at +2.12% is the same divisor the
Arduino core and stock 16U2 use at 16 MHz and passed repeated Mega 2560
bootloader uploads on hardware (E07). 230400 at -3.55% is marginal and has
not been individually hardware-tested (not used by stock bootloaders; other
whitelisted bauds share the same divisor/path).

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
and does not reset the 2560. In pass-through (T26/A20) PD7 keeps mirroring
logical DTR while the mode and pass-through baud stay selected: DTR release
releases PD7 high without leaving pass-through, and DTR re-assertion drives
PD7 low again (a new reset edge because PD7 was high). In probe mode PD7 is
always driven high, so DTR/RTS activity never resets the 2560.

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
   * DTR 0 -> 1 edge in probe mode: if `coding_valid` and the stored coding
     is eligible, **enter pass-through** (target baud, PD7 low -> reset
     pulse, idle timer reset). Otherwise stay in probe mode with PD7 high
     (no reset pulse). RTS is stored, ignored by the mode rules and not
     connected on the Mega 2560 schematic; an RTS-only change does not
     alter PD7 or the idle timer.
   * DTR 0 -> 1 edge while already in pass-through (T26/A20): stay in
     pass-through and keep `uart_baud` (no UART retune or flush), drive PD7
     low (a new falling edge/reset pulse because PD7 was high while DTR was
     deasserted), and reset the idle timer.
   * DTR 1 -> 0 release (T26/A20): **does not end pass-through.** Stay in
     `MODE_BOOTLOADER` with the selected `uart_baud` (115200, 1200-touch
     115200, or the whitelisted rate), release PD7 high (stock DTR polarity;
     positive edge clamped by D2), keep `coding_valid = 1`, and reset the
     idle timer. This is what makes the standard `avrdude -c wiring` /
     Arduino short DTR reset pulse work: the assertion falling edge resets
     the 2560 into its bootloader and the bridge remains at 115200 for the
     STK500v2 sync after the release. In probe mode DTR release changes
     nothing (PD7 stays high).

4. **In pass-through**, `mode_sel_activity()` resets the idle timer on any
   accepted bulk OUT payload, any received UART byte from the 2560, any
   eligible line-coding change, and any DTR state change. Outbound USB ZLPs,
   recycled/invalid OUT packets and back-pressured OUT packets do not count.
   `mode_sel_tick(elapsed_ms)` accumulates idle time; at
   `BRIDGE_BOOT_IDLE_TIMEOUT_MS` (5000 ms) of inactivity it returns to
   probe mode (UART 1 Mbaud, PD7 high, `coding_valid = 0`). The logical DTR
   flag is left as the host last set it; a later fresh coding while DTR is
   still asserted re-enters pass-through.

5. **Leaving pass-through (ineligible/non-8N1 coding or idle timeout, not
   DTR release) always clears `coding_valid`.** A subsequent line coding must
   arrive before a DTR assertion can enter pass-through again. This is the
   OpenOCD safety property: after the pass-through session ends, the stored
   coding in the host's tty may still be 115200, but a new tool that asserts
   DTR first without setting line coding stays in probe mode, and setting
   460800 is ineligible anyway. While a pass-through session is still live
   (within the 5 s idle window), DTR re-assertion is an in-session reset
   edge as on stock Arduino hardware, and the following 460800 coding still
   exits to probe mode immediately.

6. **Flush policy:** any probe <-> pass-through change, baud change, USB bus
   reset or `SET_CONFIGURATION` flushes both 127-byte rings and resets the
   bulk packetiser, so no stale bytes cross a rate change. DTR release or
   re-assertion inside pass-through changes neither mode nor baud, so it
   does not flush the data path.

### Worked examples

| Host / action | Result |
| --- | --- |
| OpenOCD `ti_fet`: opens port, `SET_LINE_CODING` 460800 (maybe DTR/RTS asserted first or later) | 460800 is not whitelisted -> probe mode. USART1 stays 1,000,000 8N1. PD7 stays high: no 2560 reset. If DTR was asserted first with a previous 115200 coding still stored, `coding_valid` is 0 (cleared when probe mode was entered), so it still stays in probe mode. |
| `pio device monitor` / pyserial at 460800, 500000 or 1000000, DTR/RTS any | Probe mode, 1 Mbaud link, no reset. |
| Arduino IDE upload or `avrdude -c wiring -P COMx -p atmega2560 -b 115200`: sets 115200, asserts DTR (either order) | Fresh 115200 8N1 + DTR asserted -> pass-through: USART1 = 115200 (117647, +2.12%), PD7 driven low -> reset pulse into the 2560 -> stock bootloader at 115200. Upload proceeds. Dropping DTR (short avrdude/Arduino reset pulse) keeps pass-through at 115200 with PD7 high (T26/A20, see next row). After 5 s idle or an ineligible coding, probe mode at 1 Mbaud resumes. |
| Standard `avrdude -c wiring` / Arduino DTR pulse: `SET_LINE_CODING` 115200, DTR 1 for ~100 us, then DTR 0, then STK500v2 sync at 115200 | DTR 1 enters pass-through: USART1 = 115200, PD7 low reset pulse. DTR 0 release keeps `MODE_BOOTLOADER` and USART1 = 115200, releases PD7 high (stock DTR polarity), keeps `coding_valid = 1`, resets the idle timer and does not flush the data path. The 2560 bootloader starts after the falling edge and the sync at 115200 succeeds. A later DTR 1 while still in pass-through drives PD7 low again (new reset edge); timeout or ineligible/non-8N1 coding exits to probe mode. |
| `avrdude` at 57600, 250000, 38400, 19200 or 9600 (e.g. a 2560 bootloader rebuilt for another baud) | Pass-through at the requested baud; reset pulse on entry; same DTR release/timeout/ineligible-coding exit rules. |
| 1200-baud touch: host sets 1200 8N1 and asserts DTR, **keeping DTR asserted** | Enters pass-through with USART1 at the bootloader rate 115200 and one reset pulse. A following eligible 8N1 `SET_LINE_CODING` (e.g. 115200/57600) while DTR stays asserted retunes in pass-through to that baud without another reset pulse. |
| 1200-baud touch, then DTR deasserted | DTR release does not end pass-through: it releases PD7 high, keeps `MODE_BOOTLOADER` and USART1 at 115200, keeps `coding_valid = 1`, and restarts the idle timer. A following eligible 115200 coding while DTR is deasserted stays in pass-through at 115200 with no new reset pulse; re-asserting DTR while the session is still live drives PD7 low again (reset edge) without changing mode or baud. The session ends after 5 s idle or an ineligible/non-8N1 coding, which clears `coding_valid`; a later DTR edge alone then stays in probe mode. |
| Host asserts DTR first at default coding, then sets 115200 | DTR assertion at default 1,000,000 coding: probe, PD7 high. Then `SET_LINE_CODING` 115200 while DTR is asserted -> pass-through with reset pulse. |
| Terminal opens 115200 with DTR asserted and sends no upload | Enters pass-through (auto-reset like a stock Arduino), 2560 bootloader starts; during the 5 s window DTR release/re-assertion keeps pass-through and only mirrors PD7 (releasing high / driving low again) and restarts the idle timer. After 5 s with no traffic the 16U2 returns to probe mode (1 Mbaud), clears `coding_valid`, and leaves the logical DTR flag as the host last set it. A fresh eligible coding while DTR is still asserted re-enters pass-through; a DTR toggle after that exit does not re-arm. Use a non-whitelisted baud (e.g. 460800 or 1000000) or no DTR to talk to the running MSP430Prog firmware without the pass-through window. |
| OpenOCD opens the port DTR-first after a previous 115200 upload session has ended (5 s idle timeout or ineligible coding) | `coding_valid` was cleared on exit -> stays in probe mode; then 460800 also keeps probe mode. If OpenOCD opens within the still-live 5 s pass-through window and asserts DTR first, that is an in-session reset edge (PD7 low as on stock); its 460800 coding then immediately exits to probe mode and clears `coding_valid`. |
| Host sets 115200 7E1, 2 stop bits or 1.5 stop bits and asserts DTR | Not 8N1 -> ineligible -> probe mode, PD7 high, no reset (the framing is still accepted as valid line-coding metadata). An ineligible/non-8N1 coding also exits an active pass-through session immediately. |

The `mode_sel_t` unit tests, CDC-level tests and bounded AVR HAL simulation
tests in `host-tests/` cover these rules and sequences, including the
avrdude/Arduino DTR reset pulse (assert then release keeps pass-through at
115200), DTR re-assertion inside pass-through, the OpenOCD sequences and the
1200-baud touch (deassert keeps pass-through; timeout/ineligible coding
exits). Hardware pass-through validation passed (E07, 2026-12-24): repeated
115200 avrdude uploads, 57600/250000 bidirectional echo, 1200-baud touch
deassert/assert paths, 5 s idle timeout, virtual/OpenOCD-style coding
safety, and post-test independent full-duplex verification; OpenOCD binary
itself and the other whitelisted bauds were not individually run (shared
path).

---

## 6. Buffers, packetisation and overflow behaviour

ATmega16U2 resources: **512 B SRAM**, **176 B USB DPRAM**, 16 KiB flash.

### Static memory budget

Build flags (T17/B07): default `-Os -flto`; `src/avr_uart.c` is built with
`-O2 -fno-lto` because the naked RX/TX ISR asm references
`g_uart_rx_ring`/`s_rx_storage`/`g_uart_tx_ring`/`s_tx_storage` by symbol name (the
`-O2` also covers the non-ISR UART driver code). `make LTO=0` disables LTO
as an opt-out. `make clean` is needed after flag changes.

| Item | Bytes |
| --- | --- |
| RX ring storage (`BRIDGE_RX_RING_SIZE` 128) | 128 (127 usable) |
| TX ring storage (`BRIDGE_TX_RING_SIZE` 128) | 128 (127 usable) |
| Ring headers (`g_uart_rx_ring` + `g_uart_tx_ring`, 6 bytes each; T30 exported for inline accessors) | 12 |
| `g_usb` protocol + mode state (`usb_cdc_t` + `mode_sel_t`, incl. T29 `halt_dirty`) | 98 |
| Other statics (main state incl. `s_dtr_pin_high`, USB HAL state, UART flags/latches) | 27 |
| **Total static RAM (avr-size Data)** | **393 / 512 (119 B raw stack headroom; guard limit 400 B -> 7 B under guard)** |
| Flash (avr-size Program) | **7642 / 16384** (12288 application limit, 4 KiB DFU bootloader preserved; `.text` ends at 0x1DDA) |

`tools/check_size.py` enforces flash <= 12288 B and static RAM <= 400 B,
leaving >= 112 B of the 512 B SRAM before stack use. **Stack bound** (static
estimate from the final disassembly, not a hardware stack watermark): the
main-chain bound is **~38 B** (`main` 0 B frame; `service_ep0` 18 pushes +
16 B locals + return address = 36 B plus a leaf call = 38 B); the worst
interrupt preemption is **7 B** (naked RX ISR: 5 saved bytes + 2-byte
interrupt return; naked TX ISR: 4 saved bytes + 2 = 6 B; Timer0 7 B);
worst-case footprint is therefore **~45 B**. That leaves ~74 B of the 119 B
raw headroom; at the 400 B guard limit (112 B raw) ~67 B would remain. The
non-LTO `-fstack-usage` figures (C functions) are `__vector_19` 7, `main` 2,
`service_ep0` 29, `usb_cdc_setup` 12, `service_ep3_in_packet` 9,
`service_ep2_out_packet` 5, `usb_cdc_in_plan_avail` 6, `usb_cdc_in_plan` 9
(T29 moved the partial-idle calculation out of line and shrank the EP3
service prologue; T30's LTO disassembly shows the service functions use
call-clobbered registers only, with the segment copy helpers inlined).
EP0, EP1, EP2 and EP3 are single-bank.

### USB DPRAM (176 B)

| Endpoint | Use | Packet x banks | DPRAM |
| --- | --- | --- | ---: |
| EP0 | control | 16 x 1 | 16 |
| EP1 IN (0x81) | interrupt, `SERIAL_STATE` notifications | 16 x 1 | 16 |
| EP2 OUT (0x02) | bulk, PC -> 2560 | 64 x 1 | 64 |
| EP3 IN (0x83) | bulk, 2560 -> PC | 64 x 1 | 64 |
| EP4 | unused | - | 0 |
| | **total** | | **160 / 176 (16 B spare)** |

Hardware constraints (datasheet 7799D 20.1/20.6/21.18.12): 176 B total
DPRAM; EP0 is single-bank; EP1/EP2 are hardware single-bank only; EP3/EP4
can be one or two banks (ping-pong). Packet sizes are 8/16/32/64 bytes.
DPRAM is allocated in ascending endpoint order (EP0 -> EP4); activating EP1,
EP2, EP3 follows that order and deconfiguration frees EP3, EP2, EP1.
`fw_config.h` rejects endpoint sizes/banks outside the supported encodings
and applies the bank multiplier to the 176 B budget (default
`16*1 + 16*1 + 64*1 + 64*1 = 160`).

**It is impossible to double-bank both 64-byte bulk endpoints**:
64x2 + 64x2 = 256 B, already over 176 B before EP0/EP1; even 64x2 IN + 64x1
OUT + EP0 8 + no EP1 = 200 B exceeds 176 B. **Decision (T21/B09):** keep the
current 160/176 layout; E06/T31 measured symmetric near-line-rate 500k/1M
full-duplex traffic with zero counters confirms the layout is not the
limiting resource (B09 closed/not applicable). The only
DPRAM-feasible IN-ping-pong option retaining EP1 is EP3 64x2 IN + EP2 16x1
OUT (16+16+16+128 = 176/176), which makes PC->2560 packet size four times
smaller and needs split bulk MPS macros, descriptor/protocol/test changes and
explicit owner approval. Do not change the layout without measured
justification satisfying the trigger conditions in
`docs/endpoint_dpram_evaluation.md` (measured IN-side bottleneck not
explained by host scheduling/ring/2560, measured acceptable OUT trade-off, no
better alternative, and full implementation proof including on-silicon
`CFGOK`/data-integrity validation). The current compile-time budget also does
not encode the hardware bank capabilities (EP0/EP1/EP2 must stay 1 bank; see
gaps documented in the evaluation note).

### Bulk IN (2560 -> PC): RX ring + packetiser

* USART1 RX interrupt pushes each byte into the 128-byte RX ring (127
  usable = 1.27 ms at 1 Mbaud, one slot reserved to distinguish full from
  empty). The T14 naked RX ISR is **58 cycles/byte** (11 prologue + 25 body +
  15 epilogue inside the vector + 7 hardware/JMP = 36% of the 160-cycle byte
  budget at 1 Mbaud; accepted disassembly/cycle analysis, not a bench
  measurement). The main loop moves bytes from the ring into the EP3 IN bank
  only when the bank is free (`TXINI`), so a host that is slow to read
  naturally leaves bytes in the ring.
* **Full packets:** as soon as at least 64 bytes are queued, a 64-byte
  packet is sent immediately.
* **Partial packets (T19/B06 adaptive idle-gap flush, T29 hot path):**
  1..63 bytes wait for an idle gap of `BRIDGE_IN_IDLE_BYTES` (default 3)
  UART byte times (10 bit times each at the current UART baud) before
  flushing as a short packet. The gap is computed once when a partial packet
  starts waiting, in Timer0 ticks:
  `ceil(10 x ticks_per_ms x 1000 / baud) x IDLE_BYTES`, capped at the
  worst-case `BRIDGE_IN_FLUSH_MS` (1 ms). The helper is out-of-line and
  resolves the common fixed 1 Mbaud probe rate to a compile-time constant
  (**9 ticks**), with the 32-bit divide only on a non-probe partial start
  (T30 skips even the helper call for the probe baud and resolves the
  constant inline).
  At the fixed 1 Mbaud rate and 4 us Timer0 tick: 10 us byte time -> 3
  ticks; gap = 3 x 3 = 9 ticks = **36 us** (3 byte times = 30 us nominal
  before tick rounding). New bytes keep resetting the idle-gap window, so a
  continuous 1 Mbaud stream (a byte every ~10 us) forms full 64-byte packets
  instead of being fragmented, while short responses flush in ~36 us.
  Regardless of continuing activity, a partial packet is flushed no later
  than `BRIDGE_IN_FLUSH_MS` (1 ms) after it was first seen. The packetizer
  uses coherent (ms, Timer0 tick) samples from the main loop's combined
  atomic sample/latch block (`s_ms`/`TCNT0` read with `OCF0A` before/after
  and retry if a compare-match split the read) and modular 16-bit ms
  differences, so the 0xFFFF->0x0000
  wrap or a compare-match straddle cannot trigger an early flush. T29
  replaces the per-poll 32-bit `elapsed_ticks()` multiply with an exact
  16-bit comparison for the default 1 ms cap: `dms >= 2` is above every
  valid threshold (>= `TPM+1` ticks), while `dms == 0/1` compares the signed
  sub-ms tick delta (+ `TPM` for `dms == 1`), preserving the negative-tick
  clamp and all T19 boundaries. T30 further reduces the threshold compare to
  exact 8-bit tick arithmetic (for `dms == 0` the delta is in `[-TPM+1,
  TPM-1]`, and for `dms == 1` with `now_tick < since_tick` the condition is
  `since_tick - now_tick <= TPM - threshold`; thresholds are static-asserted
  `<= TPM <= 255`), with host tests sweeping ms/tick/wrap boundaries against
  the reference 32-bit calculation. The non-default
  `BRIDGE_IN_FLUSH_MS != 1` build keeps the full 32-bit helper. Static
  disassembly: `service_ep3_in_packet` is now 572 B (T29: 474 B; T30 inlines
  the unrolled EP3 copy), saves 0 call-saved registers in the LTO target
  build (T29 saved 2, pre-T29 13), and a steady partial-wait poll (same path
  accounting including the service return) costs ~89 cycles vs ~115 cycles
  for the T29 code (~109 in the T29 record); a first-observation partial
  poll also avoids the out-of-line idle-gap helper call at 1 Mbaud.
* **ZLP rule with deferred grace:** sending a full 64-byte packet sets
  `zlp_due`. If more bytes are already queued (or arrive before the next IN
  opportunity) they are sent next: a short packet terminates the transfer by
  itself, another full packet keeps `zlp_due` set. If the ring is empty
  after a full packet, the terminating ZLP is deferred for
  `BRIDGE_IN_ZLP_GRACE_MS` (default 1 ms) before consuming an IN
  transaction, so a momentarily empty ring during a continuous 1 Mbaud
  stream does not waste a host IN slot. Data arriving during the grace
  cancels the empty-ring wait and is framed by the partial/full rule above;
  if the ring is still empty when the grace expires, a zero-length IN packet
  is sent so a transfer ending exactly on a 64-byte boundary still has a
  short-packet terminator for hosts that require it. This mirrors the Bus
  Pirate CDC behaviour ("a full tail schedules one idle ZLP",
  `ZLPpending` / `CDC_Flush_In_Now` in `Firmware/core_usb/cdc.c`),
  re-implemented for AVR, with T19 host tests covering 64-byte boundary,
  partial-flush and deferred-ZLP cases.
* **Capacity and worst-case TI FET frame:** a 260-byte frame arrives at
  100 kB/s (2.6 ms at 1 Mbaud) and leaves as 4 x 64-byte packets + 1 short
  4-byte packet (or a ZLP if it lands on a boundary). The 127-byte ring
  absorbs a full 64-byte packet plus 63 bytes while the previous packet waits
  for the host IN token; with an armed EP3 bank the path holds up to 191 B
  (~1.91 ms) before overflow. With a normal host servicing bulk IN
  frequently enough this does not overflow. Host service at only one 64-byte
  packet per 1 ms frame is 64 kB/s, below the 100 kB/s target; sustaining
  1 Mbaud needs the host to schedule on average >=1.5625 bulk packets per
  frame each direction (USB-scheduling dependency; the 64 B/frame limit is
  analytical, while final E06 records measured ~99.8 kB/s host-side each
  direction on Windows 10 22H2 build 19045 xHCI usbser.sys with host
  OS/driver metadata
  recorded).
* **RX overflow recovery (A01/T02/A10):** if the host stops reading for
  longer than the ring can absorb, the next byte is **not silently
  dropped**: the RX ISR refuses it, increments the saturating `overflow`
  counter (saturating at 0xFF), and latches `OverRun` in the error bits.
  The main loop atomically takes/clears the overflow counter with
  `ring_take_overflow()` inside a short critical section, so drops after
  saturation and drops around the clear are still observed/reported (the
  counter is not compared against a stale "last seen" value). It reports
  `OverRun=1` through the CDC `SERIAL_STATE` notification on EP1 (error bits
  are reported once; DCD/DSR stay set), flushes **only the corrupt
  RX/2560->PC backlog** (RX ring, IN packetizer, pending EP3 IN bank) and
  preserves the PC->2560 TX ring and EP2 OUT backpressure state. Remaining
  undelivered bytes are discarded rather than delivered as a truncated
  frame; the host protocol (TI FET framing/checksums/timeouts) and port
  reopen recover the session. Many host drivers (including Windows
  `usbser.sys`) ignore `SERIAL_STATE`; there is no silent-corruption claim.

### Bulk OUT (PC -> 2560): backpressure + TX ring

* When an EP2 OUT packet arrives (`RXOUTI`), `usb_cdc_out_plan()` decides:
  * packet length 0 (OUT ZLP) or > 64: drain and recycle, deliver nothing;
  * TX ring free space < packet length: **leave the OUT bank occupied**, so
    the USB controller NAKs further OUT packets (lossless backpressure)
    until USART1 drains the ring;
  * otherwise accept: copy all bytes from `UEDATX` to the 128-byte TX ring
    (127 usable) and release the bank. The T15 direct two-segment copy
    (B03/T30) writes contiguous ring segments and publishes `head` once.
    T30 snapshots head/tail/mask once per packet and uses an unrolled 8-byte
    AVR copy loop (`lds UEDATX`/`st Z+`) at **4.625 cycles/byte** (was T15's
    10 cycles/byte; 64-byte contiguous copy ~295 vs ~639 cycles), with the
    host build executing equivalent C segment loops. The complete 64-byte
    EP2 accept+copy+flags path is ~371 cycles (was ~746; static disassembly
    path count, not a bench measurement); RXOUTI is cleared before FIFOCON
    per the manual.
* **TX is interrupt-driven (T13/B01, T28/B13):** a 64-byte packet takes about
  640 us to transmit at 1 Mbaud. The main loop is the TX ring's sole producer
  and calls `uart_tx_kick()` after the data phase; the USART1 `UDRE` ISR
  (`USART1_UDRE_vect`) is a naked hand-scheduled AVR ISR (portable C
  equivalent in host simulation) that pops **one byte per UDRE1 event** into
  `UDR1`, clears `TXC1` before each write while preserving `U2X1` (so
  `uart_apply()` can wait for real transmitter drain), sets the sticky TX
  activity flag, and disables `UDRIE1` when the ring becomes empty. Its hot
  path is **62 cycles/byte** (9 prologue + 33 body + 13 epilogue inside the
  vector + 7 hardware/JMP, versus ~92 cycles for the old C ISR); it checks
  UDRE1/head/tail, advances/masks tail with the compile-time ring mask
  (supports configured power-of-two TX ring sizes), handles a stale/spurious
  enable on an empty ring by disabling `UDRIE1` without touching
  `UCSR1A`/`UDR1`/`TXC1`, and treats non-empty with UDRE1 clear as a no-op.
  Combined with the 58-cycle RX ISR, full-duplex USART ISR load is
  **120/160 = 75%** of the 1 Mbaud CPU budget, leaving ~40 cycles/byte-period
  (~25%, 4000 cycles/ms) for main/USB/bulk copies (analytical disassembly
  figures; final E06/T31 hardware records verify 500k/1M full-duplex with
  zero loss, while remaining cycle/latency limits are main-loop/USB service
  and host scheduling). T29/T30 add a `uart_tx_kick()` no-op
  fast path inline in `avr_uart.h`: when the observed `UDRIE1` bit already
  matches the non-empty-ring / `g_uart_tx_ready` state (the common
  full-duplex and idle cases), it returns without the `SREG`/`cli` critical
  section, `UCSR1B` write or out-of-line call (~18 cycles in the inlined
  main loop vs ~24 including call before); any mismatch calls the
  out-of-line slow path that re-evaluates under `cli` and re-reads
  `UCSR1B`, so a TX-ISR empty-ring disable race is still handled exactly as
  before (T13/T28 semantics). TX ring head/tail are volatile single-byte
  SPSC indices (main producer, ISR consumer); T30 exports both ring headers
  for inline accessors (`uart_rx_ring()`/`uart_tx_ring()` in the header).
  `uart_set_baud()`/`uart_tx_flush()` stop `UDRIE1` in a critical section; `uart_apply()` disables RX/TX and
  interrupts, waits boundedly for `TXC1` if a frame is in flight, reprograms
  `UBRR1`/`UCSR1C`/`U2X1`, and leaves `UDRIE1` disabled so the caller flushes
  and later kicks — no old-baud byte can be emitted after a change
  (A07/T06).
* **Main-loop no-op overhead (T29/T30):** `update_dtr_pin()` writes PD7 only
  when the cached output level changes (cache starts high after
  `gpio_init()`, so startup/reset/pass-through edges are preserved);
  the coherent sample reads `s_ms`/`TCNT0` once inside the short atomic
  section while keeping the `OCF0A` before/after coherence retry (T29 saved
  one 16-bit `LDS` pair + compare per iteration); endpoint halt/toggle synchronization is
  driven by a `halt_dirty` flag set only by SET/CLEAR_FEATURE endpoint
  requests (cleared after `sync_halts()` and by configure/bus reset) instead
  of six field loads/compares every iteration; the HAL reports CFGOK
  failures and EP0 `OVERFI` directly through `SERIAL_STATE` OverRun at the
  fault site so `main()` no longer polls `usb_hw_diag()` each loop; the RX
  error latch is only rewritten when nonzero; and the EP1 notification
  check tests `notify_pending` before the endpoint/halt fields. Static
  path accounting: ~109 cycles saved on the 1 Mbaud partial-wait packetizer
  poll (before adding the ~105-cycle first-observation case), plus ~32
  fixed no-op cycles per loop (sample, halt dirty, diag removal, kick fast
  path, less the ~3-cycle conditional PD7 cache compare). T30 merges the
  coherent (ms, tick) sample and sticky-latch consumption into one atomic
  section with inline ring accessors, gates the two LED deadline compares on
  `elapsed != 0` (identical expiry point; same-ms polls are redundant),
  uses inline ring/`uart_tx_kick` accessors, snapshots each ring's
  head/tail/mask once per packet, and reworks the fast timing path above.
  Static path accounting: fixed probe full-duplex poll ~262 cycles (TXINI
  armed, no EP0/EP1/EP2 event, same-ms elapsed), ~356 cycles with a waiting
  partial poll, and ~634 cycles for a full 64-byte EP3 send iteration (was
  ~320/~436 plus the old 743-cycle copy path under T29); the 64-byte EP3 IN
  service path is ~367 cycles and EP2 OUT ~371 cycles (both ~50% of T29).
  At ~100 kB/s each direction this saves ~1.17k cycles/ms on bulk copies
  alone (~7.3% of total CPU) plus ~58 cycles per poll and ~26 per
  partial-wait poll, restoring headroom below the 4000 cycles/ms main-loop
  ceiling left by the 75% ISR load. E06/T31 final hardware records verify
  500 KB one-way/independent full-duplex and 1,000,000 B independent
  full-duplex losslessly with zero counters; measured throughput/latency
  live in `docs/hardware/bench-2026-12-24/README.md`, while the cycle counts
  in this section remain analytical disassembly figures.
* **TX overflow reporting (C08):** because acceptance requires the whole
  packet's free space and the main-context EP2 copy is the TX ring's only
  producer, the TX ring cannot overflow in normal operation. The main loop
  still polls/takes `ring_take_overflow(uart_tx_ring())` atomically as
  defense-in-depth and reports `OverRun` via `SERIAL_STATE`; it does **not**
  flush the TX ring or disturb accepted PC->2560 bytes/EP2 backpressure
  (A10). The PC->2560 direction is lossless under USB NAK backpressure; if
  the 2560 itself cannot consume USART0 fast enough, overflow occurs on the
  2560 side (outside this firmware; the T18 reference sketch reports those
  counters).

### CDC SERIAL_STATE notification (EP1)

10-byte packet: `A1 20 00 00 00 00 02 00 <lo> <hi>`, where the 16-bit state
starts as `DCD | DSR` (0x0003) and ORs `Framing` (0x10, USART FE1),
`Parity` (0x20, UPE1) or `OverRun` (0x40, USART DOR1, RX ring overflow, TX
overflow, EP0/EP2 OVERFI; hardware CFGOK diagnostics are also reported as
`OverRun` by the HAL at the fault site (T29), while PLL failure leaves the
device detached/`USB_HW_DIAG_PLL_FAIL`).
DCD and DSR are permanently asserted and included in every notification;
Break and Ring are never asserted (`SEND_BREAK` is not advertised and there
is no ring-input source). Error bits are reported once and then cleared back
to the `DCD | DSR` baseline. **Initial notification:** selecting
configuration 1 queues one fresh `DCD | DSR` notification; deconfiguration
to 0 and bus reset clear any pending notification. It is queued when the EP1
IN bank is free; a host that never polls EP1 simply leaves the notification
pending. The test suite covers the initial notification, error-bit mapping,
and clearing behavior.

### LEDs

PD5 (TX LED) pulses low for 20 ms when the TX ISR hands a byte to `UDR1`
(sticky TX activity flag consumed by main); PD4 (RX LED) pulses low for
20 ms when USART1 RX receives a byte (including a byte dropped on ring
overflow, via the sticky RX activity flag). Both are active low as wired on
the Mega 2560.

---

## 7. Pairing with the ATmega2560 firmware (`src/config.h`)

The pairing settings below belong to the downstream MSP430Prog ATmega2560
firmware (separate repository, its own `src/config.h` and `platformio.ini`),
not to this bridge's neutral `BRIDGE_*` macro namespace. MSP430Prog provides
two 16U2-pairing profiles (only those two rates are accepted; `#error` for
2 Mbaud or anything else):

```c
#define MSP430PROG_HOST_BAUD_STOCK  460800UL  /* mega2560_stock (default) */
#define MSP430PROG_HOST_BAUD_CUSTOM 1000000UL /* mega2560_custom */
#ifndef MSP430PROG_HOST_BAUD
#define MSP430PROG_HOST_BAUD MSP430PROG_HOST_BAUD_STOCK
#endif
```

* **This custom 1 Mbaud bridge:** build/flash the downstream
  `pio run -e mega2560_custom` env, which extends `mega2560_stock` and adds
  `-DMSP430PROG_HOST_BAUD=1000000UL` (`MSP430PROG_HOST_BAUD_CUSTOM`).
  16U2 probe mode: USART1 `U2X=0, UBRR=0` -> 16 MHz / 16 / 1 = 1,000,000
  baud, 0% error.
* ATmega2560 Arduino core `Serial.begin(1000000)`: `U2X=1, UBRR=1` ->
  16 MHz / (8 x 2) = 1,000,000 baud, 0% error (verified in
  `HardwareSerial.cpp`).
* OpenOCD `ti_fet` still nominally requests 460800; the custom 16U2 accepts
  and stores it as virtual line coding and keeps the UART at 1 Mbaud. No
  OpenOCD line-coding patch is required for the internal link (any ti_fet
  patch series in the `openocd` workstream remains independent).
* **Stock-16U2 firmware:** `mega2560_stock` is the downstream default; build
  `pio run -e mega2560_stock` (460800 baud). The stock Arduino bridge follows
  the host-requested line coding, and 460800 quantises to the same 500 kbaud
  divisor (`U2X=1, UBRR=3`) on both sides. The TI FET `getCaps` reply reports
  `MSP430PROG_HOST_BAUD / 100` (10000 for 1 Mbaud, 4608 for 460800), which
  fits in the 16-bit field.
* Both downstream envs keep `upload_speed = 115200` and DTR/RTS-safe monitor
  defaults (`monitor_dtr = 0`, `monitor_rts = 0`); the 2560 itself remains
  flashable through its stock 115200 8N1 serial bootloader via bootloader
  pass-through. If the 16U2 firmware is reflashed while the 2560 still runs
  the `mega2560_stock` image, rebuild/reflash the 2560 with
  `mega2560_custom` (or return the 16U2 to stock) until both sides match.

---

## 8. Building and testing

The toolchain used to verify this work is PlatformIO's `toolchain-atmelavr`
7.3.0 (`avr-gcc 7.3.0`), which supports `-mmcu=atmega16u2` (device signature
`1E 94 89`).

```powershell
# from the repository root
$tc = "$env:USERPROFILE\.platformio\packages\toolchain-atmelavr\bin"

make -C firmware TOOLCHAIN_DIR=$tc clean all size
# -> build/atmega16u2_bridge.elf/.hex, size guard:
#    flash 7642/16384 bytes (application limit 12288), static RAM 393/512 bytes
#    (guard limit 400 -> 7 B under guard; raw stack headroom 119 B)
# default flags: -Os -flto; src/avr_uart.c: -O2 -fno-lto; opt-out: make LTO=0
# build-time USB identity profiles:
#    make -C firmware TOOLCHAIN_DIR=$tc clean all USB_PROFILE=msp430prog
#    make -C firmware TOOLCHAIN_DIR=$tc clean all USB_PROFILE=atmegaprog

make -C host-tests
# -> descriptor static check OK (device 18 B, config 67 B, 2 interfaces,
#    3 strings, no serial, DPRAM 160/176 bytes)
# -> portable host tests: 15200 checks, 0 failures
# -> AVR HAL simulation tests: 3986 checks, 0 failures

python -m unittest discover -s host/tests -p "test_*.py"
# -> 266 tests OK (206 update16u2 tests + 60 benchmark-harness tests)
python host/update16u2.py self-test           # 12/12 passed (simulated avrdude)
python host/benchmark_bridge.py self-check    # 8/8 passed; host-only simulation, NOT evidence

make -C firmware TOOLCHAIN_DIR=$tc host-tests   # same host tests via firmware/Makefile
```

If `avr-gcc`, `avr-objcopy` and `avr-size` are on `PATH`, omit
`TOOLCHAIN_DIR`. If `avr-gcc` lacks ATmega16U2 device support, the build
fails at the first compile with "device not supported"; use a newer
`avr-gcc`/`gcc-avr` package (the PlatformIO toolchain above works). Run
`make clean` after changing build/profile flags. Board-profile overrides use
`EXTRA_CFLAGS`/`CPPFLAGS` (e.g. `-DBRIDGE_USB_BCD_DEVICE=0x0101u`),
`BOARD_PROFILE=path/to/profile.h`, or `USB_PROFILE=msp430prog` /
`USB_PROFILE=atmegaprog` for the build-time USB string identities; the default
board profile is the Mega 2560 with neutral `ATmega16U2` / `ATmega16U2 USB
Bridge` strings. A missing `USB_PROFILE` file fails the build with a clear
error, and profile headers are build dependencies (run `make clean` when
switching profiles).

Host tests (`host-tests/test_usb_cdc.c`, `test_avr_hal.c` + `avr_sim.c`/
`stubs/`, and `test_descriptors_static.py`) do not touch hardware and cover:

* descriptor bytes/fields, string UTF-16LE encoding, descriptor walk,
  **3 strings with no serial string** (`iSerialNumber=0`, no
  `"MSP430Prog-0001"`, no 32-byte serial descriptor/ZLP), bank-aware DPRAM
  budget and static C-initializer layout check;
* standard requests: GET_DESCRIPTOR (device/config/strings 0..2, truncation,
  ZLP when a reply is a multiple of 16 bytes and shorter than `wLength`,
  invalid types/indices/language IDs), configured-state gating, SET_ADDRESS
  (applied after status ZLP; abort/supersede; invalid values), GET/SET
  CONFIGURATION (bridge state reset, initial `SERIAL_STATE`, flush sequence),
  GET_STATUS device/interface/endpoint with uniform `min(reply, wLength)`,
  SET/CLEAR_FEATURE endpoint halt and toggle reset, GET/SET_INTERFACE,
  SET_DESCRIPTOR/SYNCH_FRAME/vendor stalls, new SETUP aborting a transfer in
  progress;
* CDC requests: configured-state gating; GET/SET_LINE_CODING default derived
  from `LINK_BAUD`, exact wire format, truncation, validation (stop incl.
  1.5-stop virtual acceptance for all data widths, parity, data bits, baud 0,
  wrong length/direction/interface/value, zero/short/oversize data stage);
  SET_CONTROL_LINE_STATE validation including reserved-bit rejection;
  SEND_BREAK/encapsulated/unknown stalls; SERIAL_STATE notification
  bytes/initial DCD|DSR/error-once behaviour; 2 Mbaud virtual rejection;
* mode selector: every rule and worked example above, DTR edge vs
  coding-while-DTR-asserted order, the T26/A20 avrdude/Arduino DTR reset
  pulse (assert then release keeps `MODE_BOOTLOADER`, selected baud and
  `coding_valid`, releases PD7 high and does not flush), DTR re-assertion
  inside pass-through (PD7 low reset edge, idle timer reset, no retune),
  1200-baud touch (deassert keeps 115200 pass-through; timeout or
  ineligible coding exits and clears `coding_valid`), OpenOCD 460800 and
  stale-coding safety, 5 s activity-extended timeout and fresh-coding
  re-arm, non-8N1 rejection, baud table values and errors;
* ring buffer: FIFO order, capacity/wrap-around, saturation/recovery of
  overflow, partial push/pop, buffer flush, 128-byte producer/consumer
  interleaving;
* bulk path: 64-byte full packet + ZLP, adaptive idle-gap partial flush and
  1 ms worst-case bound (including 16-bit millisecond wrap, coherent ms/tick
  sample straddles, and T29/T30 fast-timing edge cases: same-ms negative
  tick clamp, `dms >= 2` immediate due, exact 250-tick boundary with sub-ms
  phase, baud-0 probe fallback, 8-bit vs reference 32-bit idle/flush
  boundary sweeps and `usb_cdc_in_plan_avail()` equivalence),
  deferred-ZLP grace, 64+short, 64+64+short, 64+63, 127-byte ring, OUT
  ZLP/oversize recycling, backpressure, activity rules;
* reset behaviour: USB bus reset restores defaults/probe mode/line coding/
  address/configuration and advances the flush sequence; SET_CONFIGURATION(0)/
  (1) resets probe mode/PD7/default line coding/notifications, clears halts,
  flushes and advances the flush sequence; CLEAR_FEATURE(ENDPOINT_HALT)
  toggle/FIFO/packetizer handling.

The **bounded AVR HAL simulation** (`test_avr_hal.c` + `avr_sim.c`/`stubs/`)
compiles the real `avr_usb.c` and `avr_uart.c` against an SFR/FIFO model and
checks register sequences and state transitions: PLL lock/CFGOK failure
handling/detach, UDINT flag clear/race handling, SET_ADDRESS sequencing/abort,
EP0/data-endpoint UEINTX/FIFOCON ordering, OVERFI handling, halt/toggle/FIFO
reset ordering, UART apply/TX/RX ISR latching, stale/spurious TX empty-ring
disable and TX ring-wrap semantics (portable C path; the target naked asm TX
ISR is verified by disassembly/cycle analysis), T29 `uart_tx_kick()` no-op
fast-path write-count/race checks (T30 inline fast path + slow-path
recheck), `halt_dirty` halt-sync gating, direct HAL CFGOK/OVERFI
SERIAL_STATE reporting, T29/T30 partial timing and snapshot ring copies
through the HAL (`usb_hw_poll_data`), SOFI/SUSPI acknowledgement and
mode/flush state transitions. It does **not** claim silicon timing/electrical correctness.

Bench-only paths not simulated by host tests (T23/E02/E03/E07): `main.c`
Timer0 init order, activity-before-tick and flush-before-bulk loop ordering,
LED timing, asynchronous ISR/main concurrency, USB transceiver/bus-reset/
toggle behaviour, DPRAM allocation physics and the CFGOK-with-conflict caveat,
PLL lock timing, USART baud accuracy/TXC timing, HWB/EFUSE reset sampling,
and host USB enumeration/throughput/latency. Hardware E06/E07 exercised
these paths on the bench 2026-12-24 (enumerations, uploads, 1 Mbaud
throughput/latency, pass-through, DFU/power-cycle reset, EFUSE readback);
remaining partial/open hardware checks are E01-E05 as listed in
`AUDIT_CHECKLIST.md` section 4 and `docs/hardware/bench-2026-12-24/README.md`.
The host/HAL simulation itself still does not claim silicon timing/electrical
correctness.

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
# default: avrdude -c usbasp -p atmega16u2 -P usb -b 115200 -D -U flash:w:build/atmega16u2_bridge.hex:i
# Arduino as ISP:
make -C firmware TOOLCHAIN_DIR=$tc flash-isp ISP_PROG=stk500v1 ISP_PORT=COM5 ISP_BAUD=19200
```

* `-D` disables avrdude's automatic chip erase, so the top 4 KiB flash
  (0x3000-0x3FFF) holding the stock DFU bootloader is preserved. The image is
  only **7642 bytes** (`.text` at 0x0000..0x1DDA, ~7.5 KiB), well below
  0x3000 (12288). The `host/update16u2.py` tool in `docs/updating-16u2.md`
  provides a backed-up read-modify-write alternative that snapshots the
  bootloader region and verifies read-back.
* The Makefile never writes fuses or lock bits. Leave the shipped fuses
  alone (16 MHz external clock/resonator selection `CKSEL=1111`, 4 KiB boot
  section `BOOTSZ=00`, `SPIEN` programmed). **EFUSE `0xF4` bit 3 = 0 means
  HWBE is programmed**, so a low PD7/HWB at the reset rising edge forces the
  bootloader vector. Caution: unprogramming HWBE (bit 3 = 1) disables
  hardware boot/DFU entry forcing and would remove the expected ICSP1
  pin-short DFU recovery path; do not change it casually (see
  `docs/suspend_and_hwb_policy.md`). If in doubt read the fuses first with
  `avrdude -c usbasp -p atmega16u2 -U lfuse:r:-:h -U hfuse:r:-:h -U efuse:r:-:h -U lock:r:-:h`.
  Community reports for Mega 2560 R3 boards read LFUSE 0xEF, HFUSE 0xD9,
  EFUSE 0xF4, LOCK 0xCF; the Arduino DFU makefile in ArduinoCore-avr shows
  EFUSE 0xF4, HFUSE 0xD9. The bench board (2026-12-24) read LFUSE 0xFF,
  HFUSE 0xD9, EFUSE 0xF4 (HWBE programmed), LOCK 0xFF. Confirm your board's
  actual fuses with `probe` (E01) and do not change LOCK or fuses unless you
  know you need to.
* If avrdude reports "chip signature mismatch" confirm the target is
  `atmega16u2` (signature `1E 94 89`), not `atmega2560` or `atmega8u2`.
* If a full chip erase was performed (e.g. `avrdude -e` or another tool),
  the DFU bootloader at 0x3000 is gone; the ICSP path still works, and DFU
  can be restored with Arduino's combined image (section 9.4).

### 9.2 DFU bootloader (`03EB:2FEF`, stock bootloader must be present)

1. Keep the board powered over USB. Briefly short ICSP1 pin 5 (RESET2) to
   pin 6 (GND), then release. With the expected stock fuses (`EFUSE 0xF4`,
   HWBE programmed, bit 3 = 0), PD7/HWB is an input sampled at the reset
   rising edge: Port D is tri-stated during reset and RN3D pulls PD7 low,
   so the 16U2 is expected to select the stock 4 KiB DFU bootloader reset
   vector (`0x3000`). Bench 2026-12-24: EFUSE `0xF4` (HWBE programmed) was
   read, ISP reset entered stock DFU `03EB:2FEF`, and a power cycle ran the
   custom application `2341:0042`. External/WDT reset behavior and DFU-flash
   tooling were not formally exercised (E04 partial; `dfu-programmer` is not
   installed on the bench host). Firmware cannot hold HWB high through reset
   or force HWB high at the reset sample. Keep the caveat in
   `docs/updating-16u2.md` section 7.1 / `docs/suspend_and_hwb_policy.md`.
2. The board re-enumerates as `03EB:2FEF` "ATmega16U2 DFU" (not a COM port).
   On Windows, bind Atmel's FLIP driver or WinUSB (Zadig) to that device for
   `dfu-programmer`; on Linux/macOS `dfu-programmer` usually needs no extra
   driver setup.
3. Program the application region:

```powershell
make -C firmware flash-dfu
# dfu-programmer atmega16u2 erase
# dfu-programmer atmega16u2 flash build/atmega16u2_bridge.hex
# dfu-programmer atmega16u2 reset
```

(Or with Atmel FLIP: target ATmega16U2, USB, load the `.hex`, Erase/Program/
Verify.) After reset/unplug-replug the board enumerates again as
`2341:0042` "ATmega16U2 USB Bridge" (manufacturer "ATmega16U2", no serial
string, 3 string descriptors) with the default build; profiles built with
`USB_PROFILE=msp430prog` or `USB_PROFILE=atmegaprog` enumerate with their
selected strings (`MSP430Prog USB Bridge` / `ATmegaProg USB Bridge`). A board
flashed with the historical pre-rebrand T30 image still reports
`MSP430Prog USB Bridge` until reflashed.

### 9.3 Recovering a bad 16U2 image

* No COM port / unknown USB device: reflash through ICSP (9.1), or enter DFU
  by shorting ICSP1 pin 5-6 (9.2) if the DFU bootloader is still present.
* The 16U2 runs fine but the 2560 does not answer the host: check that the
  2560 firmware matches the bridge mode: rebuild/reflash the 2560 with the
  downstream `mega2560_custom` profile (`-DMSP430PROG_HOST_BAUD=1000000UL`)
  for this firmware, or with `mega2560_stock` (default 460800) when using the
  stock 16U2 image.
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

Then rebuild/reflash the 2560 with the downstream stock-16U2 profile
`pio run -e mega2560_stock` (default 460800; or the original stock 2560
firmware). Do not use the Uno combined file for a Mega 2560.

---

## 10. Risks, limitations and remaining hardware checks

### Structural limitations accepted/documented (checklist S01-S08)

These are documented limitations, not firmware fixes (except where an
explicitly bounded future task is named). Accepted decision notes:
`docs/ring_repartition_evaluation.md` (T20/B05),
`docs/endpoint_dpram_evaluation.md` (T21/B09),
`docs/flow_control_and_usb_interrupt_evaluation.md` (T21/B10/B11) and
`docs/suspend_and_hwb_policy.md` (T22/A18/A19).

* **S01 — 2 Mbaud continuous full-duplex is out of scope.** UART hardware
  can generate exact 2 Mbaud (`U2X=1, UBRR=0`) and USB full speed can carry
  it, but 16 MHz CPU without DMA, 176 B DPRAM single-bank limits, 512 B
  SRAM/rings, 1 ms USB frames, no hardware flow control wiring and the
  ceramic resonator clock make sustained 2 Mbaud full-duplex infeasible. It
  is not a supported runtime/bridge option; `fw_config.h` rejects
  `LINK_BAUD == 2000000UL`, and `SET_LINE_CODING(2000000)` stays virtual
  metadata in probe mode (see section 1).
* **S02 — 512 B SRAM and 176 B USB DPRAM ceilings.** Cannot fit a 256 B RX
  ring + TX ring + stack (520 B > 512 B), and cannot double-bank both 64 B
  bulk endpoints (256 B > 176 B before EP0/EP1). Current budget: static RAM
  393/512 B (7 B under the 400 B guard), DPRAM 160/176 B, rings 128+128 B
  (127 usable each = 1.27 ms at 1 Mbaud). **Decision (T20/T21, revalidated
  by E06/T31):** keep the current ring layout and endpoint layout unchanged;
  final hardware records show sustained 500k/1M full-duplex with zero loss
  and no ring-capacity bottleneck (B05/B09 not triggered). Do not
  repartition rings (e.g. 192 RX + 64 TX full-capacity)
  or change endpoints (e.g. EP3 64x2 IN + EP2 16x1 OUT = 176/176) unless the
  measured triggers in the T20/T21 notes are met and a separate owner-approved
  slice implements and proves RAM/stack/ISR/descriptor/CFGOK behavior.
* **S03 — USB full-speed 1 ms scheduling / host dependency.** One 64-byte
  bulk packet per 1 ms frame is only 64 kB/s, below the 100 kB/s direction
  target. Sustaining 1 Mbaud requires the host to schedule on average
  >=1.5625 bulk packets per frame in each direction and the host
  OS/driver/USB topology determines actual scheduling. The T18/D06 harness
  records host OS/driver/USB metadata and target pass/fail; host scheduling
  must not be inferred from a single run, and no target pass is claimed
  without it. Final E06 records on Windows 10 22H2 build 19045 xHCI usbser.sys achieved
  ~99.8 kB/s host-side each direction (~99.98-100.14 kB/s device-reported)
  with zero counters; per-frame transaction counts were not captured with a
  USB analyzer.
* **S04 — No hardware RTS/CTS wiring between 16U2 and 2560.** On the Mega
  2560, 16U2 PD6/RTS is not connected and there is no CTS input from the
  2560; PD7 is used for DTR/reset/HWB. The 2560->PC direction therefore has
  no hardware backpressure path: overflow is a deterministic loss event
  (incoming byte dropped, `OverRun` reported best-effort via
  `SERIAL_STATE`, corrupt RX backlog + pending EP3 bank flushed, packetizer
  reset; PC->2560 TX ring/EP2 backpressure preserved) with no
  silent-corruption claim; recovery relies on host protocol
  framing/checksums/timeouts/port reopen. PC->2560 is lossless via USB NAK
  backpressure. **B10 recommendation only:** 2560-side protocol
  credit/ACK/window flow control (or pacing/ARQ) belongs in a separately
  authorized MSP430Prog 2560/host task (B10 deferred/out of repo scope);
  E06/T31 hardware records show zero loss at 500k/1M full-duplex under the
  tested host, but future owner-approved work may still use the measured
  results; the 16U2 stays transparent and bootloader pass-through
  remains raw/unframed with no injected flow-control bytes. Credit-window
  bound: with W outstanding bytes and RTT R, lossless throughput <= W/R;
  with W <= ~128 B (margin below 191 B), 100 kB/s needs R <= ~1.28 ms.
* **S05 — No DMA / 16 MHz CPU is the fundamental throughput ceiling.** At
  1 Mbaud there are 160 CPU cycles per byte: T14 RX ISR 58 cycles/byte
  (36%) + T28 TX ISR 62 cycles/byte (39%) = 120 cycles/byte (75%) under
  full duplex, leaving ~40 cycles/byte-period (~4000 cycles/ms) for bulk
  copies plus main-loop USB control/bulk/ZLP packing and mode/timing/LED
  work. T29 cut the T19 partial-timing poll from ~285 to ~109 cycles; T30
  snapshots ring state once, unrolls the copy loops to 4.625 cycles/byte
  (was 10; full 64-byte EP3/EP2 service ~367/~371 cycles vs ~743/~746),
  reduces the steady partial-wait poll to ~89 cycles and the fixed main poll
  to ~262 cycles (~356 with a waiting partial packetizer), roughly halving
  per-packet service latency under the 75% ISR load. T14/T15/T28/T29/T30
  are accepted disassembly/cycle-analysis figures, not bench throughput
  measurements; final E06/T31 hardware records confirm 500k/1M full-duplex
  lossless operation, while the cycle figures remain the analytical basis
  for why 2 Mbaud has no CPU headroom (80 cycles/byte < 120 ISR cycles) and
  why the remaining full-duplex limits are host USB scheduling and the
  127+64-byte RX buffer
  window.
* **S06 — Ceramic resonator vs manual USB/clock tolerance requirement.** The
  Mega 2560 Rev3 uses a 16 MHz ceramic resonator Y2 `CSTCE16M0V53-R0`, not a
  quartz crystal. The datasheet/manual USB full-speed accuracy requirement
  (±0.25% crystal/external-clock) and UART margins are consumed by resonator
  tolerance; this is a hardware limitation. Validate USB enumeration and
  1 Mbaud/115200 UART at temperature/board margin on the bench (E05); do not
  change fuses casually.
* **S07 — No USB host/OTG, no alternate USB personality, single CDC
  function.** The ATmega16U2 USB controller is device-only; it cannot host
  the target MSP430 USB BSL (that remains with the PC-host tool and
  MAX3421E extension). There is no AVRISP/DFU/vendor USB personality behind
  the COM port; "mode" only selects the UART/bootloader behaviour behind the
  fixed CDC ACM function (Bus Pirate personality-hook idea was not ported).
* **S08 — USB suspend accepted non-compliance and fixed serial removal.**
  For this bus-powered bridge, suspend is **accepted as non-compliant**
  (T22/A19): `SUSPI`/`WAKEUPI` are acknowledged via the normal write-zero
  `UDINT` handling and otherwise ignored; `FRZCLK` stays clear, PLL/USB
  clock/CPU/Timer0/USART stay running, the CPU never sleeps, and there is no
  remote-wakeup capability. On host-initiated resume the controller is still
  clocked, flags are acknowledged and normal polling continues; address,
  configuration, line coding, mode, DTR/RTS and endpoint state are not reset
  (no `EORSTI`). During host suspend the UART and main loop keep running:
  2560->PC bytes follow the normal RX ring/overflow/`OverRun`/flush model, and
  PC->2560 bytes already in the TX ring continue draining via the TX ISR;
  there is no USB delivery during suspend and no lossless guarantee across
  suspend. Current draw is not reduced to USB suspend limits (no bench
  current measurement claimed); E08 records accepted non-compliance unless
  the owner authorizes a separate bounded suspend implementation. Fixed
  serial: `iSerialNumber=0`, no serial string (no `"MSP430Prog-0001"` legacy
  fixed serial); EEPROM provisioning is out of scope, so the OS cannot create a stable
  per-board by-id name across USB ports — use physical port path/per-port
  rules.

### Decision triggers for future work (not implemented now)

* **B05 ring repartition** (`docs/ring_repartition_evaluation.md`):
  implement only with future bench evidence of an observed RX overflow
  bottleneck where host-service/occupancy gaps are materially between 1.27 ms
  and 1.92 ms, measured PC->2560/duplex preservation with a 64 B TX ring, a
  rewritten verified RX/TX/bulk cycle/stack proof, and static RAM <= 400 B
  plus documented stack margin. Final E06/T31 500k/1M full-duplex runs had
  zero overflow, so B05 is not triggered now. If measured gaps exceed
  1.92 ms, host scheduling/flow control is the remedy, not a larger ring.
* **B09 endpoint/DPRAM change** (`docs/endpoint_dpram_evaluation.md`):
  implement only with measured IN-side asymmetry/bottleneck not explained by
  host scheduling/rings/2560, measured acceptable OUT packet-size trade-off,
  no better alternative, and full split-MPS/descriptor/protocol/HAL/tests/
  on-silicon `CFGOK` proof (separate owner-approved slice).
* **B10 2560-side flow control** (`docs/flow_control_and_usb_interrupt_evaluation.md`):
  recommendation only (deferred / out of repository scope); needs explicit
  owner authorization and a separate MSP430Prog repository task (E06
  measurements are recorded), protocol negotiation/transparency/compatibility
  tests, and raw bootloader pass-through separation.
* **B11 USB interrupt/SOF** (`docs/flow_control_and_usb_interrupt_evaluation.md`):
  keep the polled USB design (`UDIEN=0`, `UEIENX=0`); final E06 bench
  records (mean RTT 0.973 ms, near-line-rate verified 500k/1M full duplex)
  do not show a latency/throughput need that polling fails to meet. Revisit
  only if future measurements show a specific need not explained by host
  scheduling, 64 B/frame behavior, ring capacity, flow control or 2560-side
  limits, with a bounded design fitting the 7 B static guard headroom and
  stack proof and not delaying the 58-cycle RX / 62-cycle TX USART ISRs or
  the USART two-level buffer.
* **A18 HWB/PD7 reset** (`docs/suspend_and_hwb_policy.md`): no firmware fix
  exists or is proposed. PD7 is input during reset and sampled at the reset
  rising edge when HWBE is programmed (`EFUSE 0xF4` bit 3 = 0); Port D is
  tri-stated during reset and RN3D pulls PD7 low, so firmware can only drive
  PD7 high after reset. Bench 2026-12-24 observed EFUSE `0xF4` read, ISP
  reset -> stock DFU `03EB:2FEF`, and power cycle -> custom app
  `2341:0042`; external/watchdog/brown-out reset formal verification
  remains open (E01/E04). Do not unprogram HWBE.

### Known risks and behavioural caveats

* **Hardware validation status (2026-12-24).** USB enumeration (historical
  pre-rebrand T30 image: `2341:0042`, `MSP430Prog USB Bridge`,
  COM13/usbser.sys; current default differs only in descriptor string bytes
  and uses neutral `ATmega16U2` / `ATmega16U2 USB Bridge`), HWB/EFUSE
  readback (`0xF4`), ISP reset -> stock DFU `03EB:2FEF`, power cycle -> app,
  bootloader pass-through (E07: repeated 115200 uploads, 57600/250000 echo,
  1200 touch, 5 s timeout, virtual-coding safety) and 1 Mbaud
  throughput/latency/full-duplex (E06: 500k one-way/full-duplex and 1M
  independent full-duplex verified, zero counters, latency mean 0.973 ms;
  `docs/hardware/bench-2026-12-24/README.md`) were validated on a real Mega
  2560 R3. Remaining partial/open: E01 physical board-revision/resonator
  marking; E02 scope-level P0 register stress (SET_ADDRESS abort/halt
  queue/bus-reset race); E03 controlled hardware overflow saturation and
  SERIAL_STATE driver check (overflow path is software-tested/observed
  indirectly); E04 external/WDT reset formal check; E05 temperature/second
  board/resonator tolerance. The T18/T31 benchmark harness template
  (`pending_hardware`) and self-check (simulated, explicitly not evidence)
  remain host-only; final records are under
  [docs/hardware/bench-2026-12-24/](docs/hardware/bench-2026-12-24/README.md).
* **Performance figures are analytical/disassembly, not bench measurements.**
  T14 RX ISR 58 cycles/byte, T28 TX ISR 62 cycles/byte (120/160 = 75%
  full-duplex ISR load), T15 bulk 10 cycles/byte -> T30 unrolled 4.625
  cycles/byte, T29/T30 partial timing poll ~89 cycles (was ~285 pre-T29,
  ~115 T29 path under the same count) and main-loop poll ~262-356 cycles,
  buffer
  durations (1.27 ms rings, ~1.91 ms RX path with armed EP3 bank), T19
  idle-gap 36 us/worst-case 1 ms and deferred-ZLP grace 1 ms, and stack/USB
  scheduling bounds above are derived from source/datasheet/disassembly.
  They must be distinguished from the measured hardware results in E06/E07
  records (`docs/hardware/bench-2026-12-24/README.md`).
* **HWB/DFU timing uncertainty.** See A18 above and
  `docs/suspend_and_hwb_policy.md`: EFUSE `0xF4` was read, ISP reset entered
  stock DFU `03EB:2FEF`, and power cycle ran the app; external/WDT reset
  sources are not formally verified as DFU entry (E04 open). Do not claim
  untested reset sources; do not unprogram HWBE.
* **Baud accuracy:** 57600 uses the legacy `U2X=0, UBRR=16` exception at
  **+2.12%** (matching Arduino core behavior); a closer
  `U2X=1, UBRR=34` (-0.79%) is not used for compatibility. 115200 is +2.12%
  (same as stock Arduino 16U2); 230400 is -3.55% and marginal/experimental
  (not used by stock bootloaders). 1 Mbaud is 0% exact. E07 hardware-tested
  115200 (uploads) and 57600/250000 (echo); the remaining whitelisted bauds
  share the same path but were not individually exercised (230400 marginal).
* **Auto-reset side effects.** Opening the port at a whitelisted 8N1 baud
  with DTR asserted (typically 115200) behaves like a stock Arduino: the
  2560 is reset into the bootloader and the bridge spends up to 5 s in
  pass-through if no upload traffic follows. Tools that want the running
  MSP430Prog firmware should use 460800 or 1,000,000 (or avoid DTR).
* **DTR release/re-assertion (T26/A20).** In pass-through DTR release is
  not an exit condition: it keeps `MODE_BOOTLOADER` and the selected UART
  baud, releases PD7 high and restarts the idle timer; a later DTR assertion
  drives PD7 low again (a new reset edge) without retuning or flushing. This
  is required for the standard `avrdude -c wiring`/Arduino short DTR reset
  pulse. Exit is only by ineligible/non-8N1 line coding or the 5 s idle
  timeout; both clear `coding_valid`, preserving the OpenOCD stale-coding
  safety after the session ends. While a pass-through session is still
  live, a DTR re-assertion still pulses the 2560 reset like stock Arduino
  hardware.
* **5 s idle timeout.** A host that opens at 115200 and stays silent for
  more than 5 s falls back to probe mode at 1 Mbaud and clears
  `coding_valid`; the logical DTR flag stays as the host last set it. DTR
  release/re-assertion during the window does not end pass-through (it
  restarts the idle window). A subsequent **fresh** eligible
  `SET_LINE_CODING` re-arms pass-through (immediately if DTR is still
  asserted, otherwise on the next DTR assertion/edge). A DTR toggle alone
  after the timeout does not re-arm it.
* **Overrun recovery** discards the corrupt RX backlog (RX-only) and relies
  on the host protocol/port reopen; it is reported via CDC `SERIAL_STATE`
  but many host drivers (including Windows `usbser.sys`) ignore that
  notification, so protocol-level checksums/timeouts remain the practical
  recovery path. No silent-corruption claim.
* **Identity/protocol compatibility risk (C07):** VID/PID `0x2341:0x0042`
  and protocol `0x01` are intentional Arduino-compatibility defaults with
  trademark/USB-IF and host AT-probing risks; bcdDevice `0x0100` matches the
  stock identity and may reuse host driver/port caches. Overridable in
  `board_profile.h`/build flags; see section 4.
* **Fixed 8N1 UART.** Other framing (including 1.5 stop bits, accepted as
  valid virtual metadata) never selects pass-through. No RTS/CTS flow
  control; RTS is stored metadata only and not wired to the 2560.
* **Single CDC function.** No AVRISP/vendor USB personality; the Bus Pirate
  AVRISP-style "personality hook" was not ported (only the mode-selector
  concept is analogous).
* **Host-hosting USB BSL is out of scope.** The 16U2 cannot host the target
  MSP430 USB BSL; that remains with the PC-host tool and MAX3421E extension.

---

## 11. Design references and licensing

Bus Pirate v4 references consulted (read-only, no code copied):

* Bus Pirate v4 repository `Bootloaders/v4/README.md`, `bootloader.c`,
  `cdc.c`, `descriptors.h` - polled USB stack rationale ("no fast path drops
  EP0 transactions and no ISR shares C state with the parser"), strict
  request validation, 7-byte wire line coding, OUT ZLP recycling, 64-byte
  bulk endpoints, 1200-baud/touch ideas. Note that the Bootloaders/v4 files
  are CC-BY-3.0 (see `COPYING-USB.txt`); they were used as design reading
  only.
* Bus Pirate v4 repository `Firmware/core_usb/README.md`, `cdc.c`,
  `descriptors.h` - `ZLPpending` / `CDC_Flush_In_Now` short-packet/ZLP
  semantics, software A/B buffering (not needed on the single-bank AVR
  FIFOs), virtual line-coding metadata, "A full tail schedules one idle
  ZLP, not a synthetic application byte", reset/reconfiguration invalidation.
* Bus Pirate v4 repository `docs/core/usb.md` - CDC control request
  validation table, descriptor layout, invariants for BD ownership (adapted
  as: publish/clear flags in the order the AVR controller requires, never
  touch UEINTX after EP0 activation until a SETUP).
* Bus Pirate v4 repository `docs/dev/avrisp-design-notes.md` - the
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
(GNU GPL v3). Every source file carries the standalone ATmega16U2 USB bridge
project GPL-3.0-or-later header (T35 neutralized the remaining seed
attribution comments); the legacy `MSP430Prog` USB identity exists only as
the build-time `USB_PROFILE=msp430prog` profile, not the default.

---

## 12. Bench validation

Follow [docs/hardware/atmega16u2_reflash.md](docs/hardware/atmega16u2_reflash.md)
for the complete flashing, recovery and validation procedure, including the
test checklist:

1. back up the stock 16U2 flash and record fuses/EFUSE (`0xF4`/HWBE=0),
   signature and VID:PID (E01);
2. build + host-test + flash via ICSP (preserving DFU) or DFU;
3. enumerate and check descriptors (`2341:0042`, default manufacturer
   "ATmega16U2", product "ATmega16U2 USB Bridge", or the selected
   `USB_PROFILE=msp430prog`/`atmegaprog` strings; no serial
   string/`iSerialNumber=0`, 3 strings; endpoints 0x81/0x02/0x83);
4. probe mode with OpenOCD or a pyserial script at 460800 and at 1000000
   (and 2,000,000 as virtual metadata only): DTR/RTS must not reset the
   2560, line coding changes must not disturb the 1 Mbaud link, 260-byte
   frames and 64-byte boundary cases must pass, T19 adaptive partial flush
   and deferred-ZLP behavior must show exact reads and correct ZLP traces;
5. Arduino IDE / `avrdude` upload at 115200 with auto-reset (T26/A20:
   short DTR reset pulse, then release must keep 115200 pass-through and
   PD7 high for the STK500v2 sync), 1200-baud touch (DTR kept asserted
   retune vs deassert keeping 115200 pass-through until timeout or
   ineligible coding), 57600 (+2.12% legacy divisor)/250000 pass-through,
   5 s idle timeout with fresh-coding re-arm, OpenOCD-after-upload safety
   (E07);
6. overrun/backpressure checks (RX-only flush preserving PC->2560,
   `SERIAL_STATE` OverRun best-effort), LED check, power-cycle and recovery
   (DFU + ICSP) checks;
7. HWB/DFU/reset behavior: record EFUSE readback, power-on vs external vs
   WDT reset enumeration, confirm expected external-reset DFU and no 2560
   DTR pulse resetting the 16U2 (E01/E04);
8. suspend behavior: record accepted non-compliance/host-resume behavior
   and current if feasible (E08);
9. **D06 benchmark measurements:** run `host/benchmark_bridge.py run`
   against `host/bench_2560/bench_2560.ino` at 1,000,000 8N1 full duplex
   with real port/metadata: record achieved kB/s each way and aggregate,
   latency, overflow/error counters, host OS/driver and USB scheduling;
   record bootloader pass-through measurements separately with actual
   evidence. `template` (`pending_hardware`) and `self-check` (simulated)
   are not evidence; do not copy placeholder values into results.

Recorded final results (2026-12-24, second-hand Mega 2560 R3, Windows 10
22H2 build 19045 xHCI usbser.sys): E06 `benchmark-20261224-191634.json` all_verified=true
(tx 500k host 99.972/device 100.142 kB/s; rx 500k 99.838/99.998 kB/s;
duplex-independent 500k each way host 99.815/aggregate 199.629/device 99.98
kB/s; latency mean 0.973 ms; counters 0) and `benchmark-20261224-191725.json`
duplex-independent 1,000,000 B each way host 99.825/aggregate 199.649/device
99.98 kB/s, counters 0; ECHO `duplex` verified
zero counters through 300k B and limited above ~300k only by the 2560
peer's clock-drift rings (B15). E07 pass-through passed (115200 uploads,
57600/250000 echo, 1200 touch, 5 s timeout, virtual-coding safety). See
`docs/hardware/bench-2026-12-24/README.md` for the table, caveats (harness
`measured_failed` is only the strict 100.0 host target) and reproduction
commands. Remaining partial/open checks E01-E05 and absent pass-through
throughput table (D06 functional E07 validation only) are tracked in
`AUDIT_CHECKLIST.md` section 4.
