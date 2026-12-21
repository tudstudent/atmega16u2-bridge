# ATmega16U2 reflash and bench validation (Arduino Mega 2560)

Status: procedure for hardware validation. The firmware is host-tested only
(see `atmega16u2/README.md`). This page covers flashing the custom
MSP430Prog USB bridge firmware onto the Mega 2560's ATmega16U2, validating it
on the bench, and recovering or restoring the stock bridge. Companion
hardware notes from other workstreams (for example `bsl_protocol.md`) cover
target-side wiring and protocols; this page is limited to the USB bridge.

## 1. Scope and safety

- Board: Arduino Mega 2560 (Rev3, ATmega16U2 USB bridge). Early boards with
  an ATmega8U2 are NOT covered; do not flash this image into an 8U2.
- 16U2 pins used by the firmware:
  - PD2/RXD1 (pin 8) and PD3/TXD1 (pin 9): UART link to the 2560 USART0
    through 1 k resistors RN4A/RN4B.
  - PD7 (pin 13, HWB/CTS/DTR): output to C7 (100 nF) -> RESET-EN -> 2560
    RESET; has a 1 k pulldown RN3D. Driven high in probe mode, low only
    during bootloader pass-through entry/assertion.
  - PD4 (pin 10) = RX LED, PD5 (pin 11) = TX LED (active low).
  - USB D+/D- (pins 29/30) through 22 R; 16 MHz ceramic resonator on
    XTAL1/XTAL2 (pins 1/2).
- The 2560 and the 16U2 are independent MCUs. A bad 16U2 image removes
  USB/COM but never prevents programming the 2560 through its own 6-pin
  ICSP header.
- Use ESD precautions. Do not power the board from two sources at once while
  an ISP programmer is attached unless the programmer is known to tolerate
  it (USBasp usually powers the target from the ICSP +5V pin; disconnect USB
  or use a programmer with target-power isolation).
- Never write fuses or lock bits as part of this procedure. The firmware
  runs from the shipped 16 MHz external clock/resonator fuses and preserves
  the top 4 KiB boot section (0x3000-0x3FFF) by staying below 12 KiB and by
  using `avrdude -D` (no chip erase).

## 2. Prerequisites

1. Working git worktree `atmega16u2` with this firmware.
2. avr-gcc toolchain with `-mmcu=atmega16u2` support. Verified toolchain:
   PlatformIO `toolchain-atmelavr` 7.3.0 (`avr-gcc 7.3.0`), path
   `C:/Users/<user>/.platformio/packages/toolchain-atmelavr/bin`.
3. Programmer for the 16U2 ICSP header (USBasp, or a second Arduino running
   ArduinoISP), and/or `dfu-programmer` (plus Atmel FLIP/WinUSB driver on
   Windows) for DFU.
4. Host tools: `avrdude` (Arduino IDE 1.8.x / arduino-cli package includes
   one), Python 3 with `pyserial` for the loopback/baud tests, OpenOCD with
   the `ti_fet` driver workstream build for the probe-mode integration test,
   and optionally a logic analyser or oscilloscope (PD7, PD3, UART lines).
5. Stock recovery files (verified names):
   - `Arduino-usbserial-atmega16u2-Mega2560-Rev3.hex` (application only, for
     DFU; in Arduino IDE `hardware/arduino/avr/firmwares/atmegaxxu2/arduino-usbserial/`
     and in ArduinoCore-avr GitHub).
   - `Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex`
     (application + 4 KiB DFU bootloader at 0x3000; Arduino IDE 1.8.x
     `hardware/arduino/avr/firmwares/atmegaxxu2/`; for ICSP).
6. A working stock 2560 firmware baseline: the stock Arduino Mega 2560
   bootloader (115200 8N1, DTR auto-reset) and a known-good sketch or the
   current MSP430Prog image built for the bridge under test.

## 3. Build and host-test before touching hardware

Run from the worktree root (`atmega16u2/`):

```powershell
$tc = "C:/Users/jschl/.platformio/packages/toolchain-atmelavr/bin"

# 1. Firmware build + size guard
make -C firmware TOOLCHAIN_DIR=$tc clean all size

# Expected (avr-gcc 7.3, -Os), record actual values:
#   Program: 5874 bytes of 16384 (35.9%), application limit 12288 (leaves 4 KiB DFU)
#   Data:     373 bytes of 512 (72.9%), 139 bytes stack headroom
#   descriptor/DPRAM check: 160/176 bytes

# 2. Native host tests
make -C host-tests
# Expected:
#   descriptor static check: OK (...)
#   ATmega16U2 host tests: 4229 checks, 0 failures

# 3. 2560 firmware still builds with MSP430PROG_HOST_BAUD 1000000UL
pio run -e mega2560
```

Do not proceed to flashing if any step fails. Record the SHA-256 of
`firmware/build/msp430prog_16u2.hex` in the bench log.

## 4. Backup the board before flashing

With the board unpowered from USB and the ISP programmer attached to the
16U2 ICSP header (ICSP1, 2x3 near the USB socket):

Pinout (from the Mega 2560 Rev3 schematic):

| ICSP1 pin | Signal (16U2) | 6-pin ISP equivalent | 10-pin ISP equivalent |
| --- | --- | --- | --- |
| 1 | MISO2 (PB3) | MISO | pin 9 MISO |
| 2 | +5V | VCC | pin 2 VCC |
| 3 | SCK2 (PB1) | SCK | pin 7 SCK |
| 4 | MOSI2 (PB2) | MOSI | pin 1 MOSI |
| 5 | RESET2 (RESET) | RESET | pin 5 RESET |
| 6 | GND | GND | pins 4/6/8/10 GND |

(Standard AVR ISP 6-pin order on ICSP1: MISO, VCC, SCK, MOSI, RESET, GND.
Use a keyed 10-pin-to-6-pin adapter for USBasp and confirm pin 1 of the
adapter aligns with ICSP1 pin 1.)

```powershell
# Record fuses, lock bits and signature (read only)
avrdude -c usbasp -p atmega16u2 -P usb -U lfuse:r:-:h -U hfuse:r:-:h -U efuse:r:-:h -U lock:r:-:h

# Back up current flash (stock image including DFU bootloader) and EEPROM
avrdude -c usbasp -p atmega16u2 -P usb -U flash:r:stock_16u2_flash_backup.hex:i -U eeprom:r:stock_16u2_eeprom_backup.hex:i

# Record what the stock bridge enumerates as (Linux lsusb -v, Windows Device Manager, or macOS system_profiler)
```

Expected signature for ATmega16U2: `1E 94 89`. Community-reported fuse
readback on Mega 2560 R3 boards is typically LFUSE `0xEF`, HFUSE `0xD9`,
EFUSE `0xF4`, LOCK `0xCF`; record whatever the board actually reports and do
not write fuses.

For Arduino as ISP, replace `-c usbasp -P usb` with
`-c stk500v1 -P COMx -b 19200` (the programmer Arduino must be running
ArduinoISP; use the 16U2 ICSP header, not the 2560 header).

## 5. Flash options

### 5.1 ICSP (recommended; preserves DFU bootloader)

```powershell
make -C firmware TOOLCHAIN_DIR=$tc flash-isp
# runs: avrdude -c usbasp -p atmega16u2 -P usb -b 115200 -D -U flash:w:build/msp430prog_16u2.hex:i
```

- `-D` prevents avrdude's auto chip erase, so bytes at 0x3000-0x3FFF (DFU
  bootloader) stay untouched. The image occupies 0x0000..0x16F1 (5874 bytes).
- Verify:

```powershell
avrdude -c usbasp -p atmega16u2 -P usb -U flash:v:build/msp430prog_16u2.hex:i
```

- Also verify the bootloader region was not erased: read the last bytes of
  flash and compare against the backup (`avrdude ... -U flash:r:after.hex:i`
  and compare ranges 0x3000-0x3FFF with `stock_16u2_flash_backup.hex`; they
  must match).

### 5.2 DFU (stock DFU bootloader must be intact)

1. Power the board from USB.
2. Briefly short ICSP1 pin 5 (RESET2) to pin 6 (GND); release.
3. Confirm enumeration: USB ID `03EB:2FEF` "ATmega16U2 DFU" (Linux:
   `lsusb`; Windows: install Atmel FLIP driver or bind WinUSB with Zadig
   for dfu-programmer; macOS/Linux: `dfu-programmer`).
4. Program:

```powershell
make -C firmware flash-dfu
# dfu-programmer atmega16u2 erase
# dfu-programmer atmega16u2 flash build/msp430prog_16u2.hex
# dfu-programmer atmega16u2 reset
```

5. Unplug/replug USB. The board must enumerate as `2341:0042` with product
   "MSP430Prog USB Bridge" and a COM/ttyACM port.

If DFU is not present (previous full chip erase), use ICSP and restore the
combined image from section 9 first if DFU is wanted.

## 6. Enumeration checks

Board powered from USB only, 2560 running any sketch (or held in reset).

- USB identity: VID `0x2341`, PID `0x0042`, bcdDevice `0x0100`, manufacturer
  "MSP430Prog", product "MSP430Prog USB Bridge", serial "MSP430Prog-0001".
- Linux: `lsusb -v -d 2341:0042` (run as root or with usbfs access).
- Windows: Device Manager shows "MSP430Prog USB Bridge (COMx)" under Ports
  (usbser.sys), no yellow warning; the existing Arduino Mega 2560 driver
  binding may carry over because VID/PID are unchanged.
- Descriptor check from `lsusb -v`:
  - bDeviceClass 0x02 (Communications), bMaxPacketSize0 16;
  - one configuration (value 1, 2 interfaces, bus powered, 200 mA);
  - interface 0: class 0x02, subclass 0x02 (ACM), protocol 0x01, endpoint
    0x81 interrupt 16 bytes, interval 16 ms;
  - interface 1: class 0x0a, endpoints 0x02 bulk OUT 64 bytes and 0x83 bulk
    IN 64 bytes;
  - CDC functional descriptors: header 1.10, ACM capabilities 0x02, union
    0 -> 1, call management interface 1.
- Line coding default: `GET_LINE_CODING` returns `40 42 0F 00 00 00 08`
  (1,000,000 8N1) before the host sets anything. A quick pyserial check:

```python
import serial
s = serial.Serial("COMx", 460800, timeout=1)   # host baud is virtual in probe mode
print(s.get_settings())                        # may show 460800 from the host side
s.close()
```

- LEDs: TX LED (near pin 11/PD5) and RX LED (near pin 10/PD4) are off at
  idle. They pulse for 20 ms on traffic once the bridge is active.

## 7. Probe mode checks (default personality)

Setup: 2560 running MSP430Prog built with default
`MSP430PROG_HOST_BAUD=1000000UL` (1,000,000 8N1 on USART0, PE0/PE1).

1. **OpenOCD `ti_fet` integration**
   - Connect OpenOCD (with the openocd workstream's ti_fet patches/build)
     to the COM/ttyACM port with the usual target adapter.
   - OpenOCD requests 460800 and may assert DTR/RTS. Expected: the 2560 is
     NOT reset (probe stays in probe mode), the session connects, and TI FET
     identification (`getCaps`/version) succeeds.
   - Instrument if available: PD7 (16U2 pin 13) stays high throughout
     open, line-coding changes and DTR/RTS toggles; PD3 (16U2 TXD1) carries
     traffic at 1 Mbaud (1 us per bit, 10 us per 8N1 byte). Use a scope with
     at least 20 MS/s or a logic analyser.
2. **Virtual line coding**
   - With the 2560 running the same firmware, open the port at 9600, 57600,
     115200 (DTR deasserted or avoid DTR), 460800 and 1000000 and send TI
     FET version/caps requests from a pyserial script or OpenOCD. Expected:
     identical responses at every host rate; the 16U2-to-2560 link never
     changes from 1 Mbaud. (`GET_LINE_CODING` readback reflects the host's
     requested bytes as stored metadata; it does not control the UART.)
3. **Frame sizes and streaming**
   - Run a 260-byte TI FET frame exchange (or a raw 1 Mbaud loopback through
     the 2560 test firmware) in both directions; check payload integrity with
     a checksum on the 2560 side and host side.
   - Boundary cases: payloads that make the 2560-to-PC direction end exactly
     on a 64-byte boundary (e.g. 64, 128, 192, 256 bytes) and 1 byte short
     (63, 127, 191, 255). Expected: pyserial `read(n)` returns exact lengths
     without hanging for a missing/extra packet; a logic analyser/USB trace
     shows a terminating ZLP after the full 64-byte packet when more was
     requested and no extra ZLP when a short packet already terminated.
   - Latency: a 4-byte response should arrive within a few milliseconds
     (1 ms partial-flush timeout + USB frame).
4. **DTR/RTS safety in probe mode**
   - Toggle DTR and RTS from a terminal program while the 2560 is running
     MSP430Prog (no whitelisted coding armed, or at 460800/1000000).
     Expected: 2560 is not reset, PD7 stays high, no data corruption.
   - Open at 460800 with DTR asserted first and line coding afterwards;
     repeat with line coding first. Expected: probe mode in both orders.
5. **Backpressure and overrun**
   - Host-to-2560: send more than 127 bytes while pausing UART consumption
     on the 2560 (debug build or temporarily slow loop). Expected: USB OUT
     NAKs (host write blocks / slows), no bytes lost once the 2560 resumes.
   - 2560-to-PC: stop reading the COM port while the 2560 streams > 127
     bytes. Expected: once the ring overflows, the new byte is dropped, a
     CDC SERIAL_STATE notification with OverRun (bit 6) is sent on EP1
     (visible in `usbmon`/Wireshark on Linux), the RX backlog is flushed, and
     subsequent host reads do not return a truncated frame as if it were
     complete. Reopen/retry recovers.
6. **Bus reset / re-enumeration**
   - Unplug and replug the USB cable while the 2560 is idle and while
     streaming. Expected: the device re-enumerates, endpoints recover,
     stale data is flushed, and probe mode is restored (PD7 high, 1 Mbaud).

## 8. Bootloader pass-through checks

Setup: 2560 with the stock Arduino Mega 2560 bootloader (115200 8N1) and
Arduino IDE / `avrdude` (`-c wiring`).

1. **Arduino IDE upload** (order A: line coding then DTR):
   - Select "Arduino Mega or Mega 2560" and the COM port; click Upload with
     a simple Blink sketch.
   - Expected: 16U2's PD7 pulses low once on DTR assertion (falling edge
     coupled through C7 to 2560 RESET; scope on 2560 RESET or observe the
     board restart); USART1 switches to 115200; upload completes and the
     sketch runs after the port closes; 16U2 returns to probe mode (1 Mbaud,
     PD7 high).
2. **avrdude manual upload**:
   - `avrdude -c wiring -P COMx -p atmega2560 -b 115200 -U flash:w:Blink.ino.hex:i`
     (or `-U signature:r:-:h` for a read-only check). Expected: resets into
     bootloader and succeeds.
3. **DTR-before-coding order** (Linux tty / some drivers):
   - In Python/pyserial open the port with DTR asserted first, then set the
     baud to 115200 (or use `stty` after open); then run the avrdude session
     on the already-open tty if the tool allows it, or use a USB analyzer to
     confirm the order. Expected: pass-through entry occurs when
     `SET_LINE_CODING` 115200 arrives while DTR is already asserted; PD7
     goes low then and the 2560 resets.
4. **1200-baud touch**:
   - Set the port to 1200 8N1 and assert DTR (then optionally deassert).
     Expected: pass-through entry with USART1 at 115200 and one reset pulse
     (the 2560 enters the 115200 bootloader); a subsequent line coding of
     115200 keeps 115200 without a second reset pulse. Deasserting DTR (or
     5 s idle) returns to probe mode.
5. **Other whitelisted bauds**: 57600, 250000, 38400, 19200, 9600.
   - Useful with a 2560 bootloader rebuilt for 57600 (or raw UART tests):
     pass-through uses the divisor from the README table. 115200 (+2.12%)
     and 57600 (+0.39%) must upload reliably; record 230400 (-3.55%) as
     marginal/experimental.
6. **Idle timeout**:
   - Enter pass-through at 115200 with DTR held, send no traffic. After
     5 s the bridge must revert to probe mode: PD7 goes high, USART1 returns
     to 1 Mbaud (verify with a scope/logic analyser on PD3 or by sending a
     1 Mbaud TI FET request from the still-open handle to the running
     MSP430Prog firmware).
   - Repeat while sending/receiving dummy payload periodically (< 5 s gaps):
     pass-through must stay active and the idle timer must reset on each
     accepted OUT payload or received UART byte.
7. **OpenOCD-after-upload safety**:
   - Complete an upload at 115200, close the port, then open OpenOCD
     DTR-first (before it sets 460800). Expected: no pass-through entry, no
     PD7 reset pulse, OpenOCD session succeeds. This relies on
     `coding_valid` being cleared when pass-through ended.
8. **Non-8N1 rejection**:
   - Set 115200 7E1 or 2 stop bits and assert DTR. Expected: stays in probe
     mode, PD7 high, no reset. `GET_LINE_CODING` returns the stored bytes.

## 9. Recovery and restore

- **Custom image misbehaves but DFU works:** short ICSP1 pin 5-6 to enter
  `03EB:2FEF`, then `make -C firmware flash-dfu` or restore the stock image
  via DFU (section 9.4 of `atmega16u2/README.md`).
- **USB totally dead:** flash via ICSP (section 5.1). This works regardless
  of DFU or current flash contents. Verify signature `1E 94 89`.
- **DFU erased by a chip erase:** restore
  `Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex` via ICSP
  (`avrdude -c usbasp -p atmega16u2 -P usb -U flash:w:...:i`, then verify
  the application at 0x0000 and the bootloader at 0x3000-0x3FFF are
  present), then reflash our firmware with `-D` or via DFU.
- **Stock restore:** flash
  `Arduino-usbserial-atmega16u2-Mega2560-Rev3.hex` via DFU, or the
  COMBINED hex via ICSP; unplug/replug; the board must enumerate as Arduino
  Mega 2560 (`2341:0042`, product "Arduino Mega 2560"/compatible) with a COM
  port and accept Arduino IDE uploads again.
- **2560 firmware after stock restore:** rebuild/reflash the 2560 with
  `-DMSP430PROG_HOST_BAUD=460800` (stock bridge) or restore the stock 2560
  sketch. With the custom 16U2, rebuild/reflash the 2560 with the default
  `MSP430PROG_HOST_BAUD=1000000UL`.

## 10. Bench checklist

Copy this checklist into the bench log; record pass/fail, observed values
and the host OS/browser or driver versions.

| # | Check | Expected | Result |
| --- | --- | --- | --- |
| B1 | Host tests `make -C host-tests` | 4229 checks, 0 failures; static descriptor check OK | |
| B2 | Firmware build + size | flash 5874 B (<= 12288), static RAM 373 B, DPRAM 160/176 | |
| B3 | 2560 build `pio run -e mega2560` | SUCCESS, RAM ~1545 B, flash ~20314 B | |
| B4 | Backup stock flash/fuses recorded | files + fuse bytes logged | |
| B5 | Flash via ICSP with `-D` (or DFU) | verify ok; 0x3000-0x3FFF unchanged | |
| E1 | Enumeration | 2341:0042, "MSP430Prog USB Bridge", serial "MSP430Prog-0001", COM port | |
| E2 | Descriptor dump | EP 0x81 int 16 / 0x02 bulk 64 / 0x83 bulk 64; 2 interfaces; CDC funcs | |
| E3 | Default line coding | 40 42 0F 00 00 00 08 (1,000,000 8N1) | |
| P1 | OpenOCD ti_fet at 460800 | connects; 2560 not reset; PD7 stays high | |
| P2 | Line coding 9600..1000000 in probe mode | link stays 1 Mbaud, identical responses | |
| P3 | 260-byte frames both directions | payload integrity | |
| P4 | 64-byte boundary / short-packet / ZLP cases | exact reads, no hang, correct ZLP trace | |
| P5 | DTR/RTS toggles at 460800/1000000 | no 2560 reset, PD7 high | |
| P6 | OUT backpressure | no loss, host NAKs while ring full | |
| P7 | IN ring overrun | SERIAL_STATE OverRun notified, backlog flushed, recovery | |
| P8 | Unplug/replug while streaming | re-enumerates, probe mode restored, clean restart | |
| L1 | Arduino IDE upload (115200) | auto-reset, upload succeeds, sketch runs | |
| L2 | avrdude `-c wiring -b 115200` | signature/read and write succeed | |
| L3 | DTR-first then coding order | pass-through entry with one reset pulse | |
| L4 | 1200-baud touch | enters 115200 pass-through + reset; 115200 follows without re-pulse | |
| L5 | 57600 / 250000 pass-through | UART at requested baud; works with matching bootloader/raw test | |
| L6 | Idle timeout in pass-through | reverts to probe after 5 s idle; activity extends it | |
| L7 | OpenOCD DTR-first after upload | stays probe, no reset pulse, session works | |
| L8 | 115200 7E1 / 2 stop + DTR | stays probe, PD7 high | |
| M1 | TX/RX LEDs | PD5/PD4 pulse 20 ms on traffic, off at idle | |
| M2 | Power cycle | re-enumerates cleanly, probe mode, 1 Mbaud | |
| R1 | DFU entry via ICSP1 pin 5-6 short | enumerates 03EB:2FEF; `make flash-dfu` works | |
| R2 | Restore stock usbserial via DFU | enumerates as Arduino Mega 2560; IDE upload works | |
| R3 | Restore via combined hex (ICSP) | app + DFU bootloader present; DFU reachable | |

Notes to record for each board: board revision/marking, resonator marking
(CSTCE16M0V53-R0 expected), fuse readback, 16U2 flash SHA-256 flashed,
host OS and driver, whether the 16U2's PD7 idle level and C7 reset pulse were
verified with a scope/logic analyser, and any deviation from the expected
results above. Until these checks are completed on hardware, the status of
the firmware remains "host-tested; hardware validation pending".
