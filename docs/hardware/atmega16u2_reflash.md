# ATmega16U2 reflash and bench validation (Arduino Mega 2560)

Status: flashing/validation procedure plus recorded results. The firmware is
**host-tested, AVR-HAL-simulated and hardware-validated (2026-12-24)** on an
Arduino Mega 2560 R3 (second-hand), Windows 10 22H2 build 19045 USB 3.0 xHCI
COM13 `usbser.sys`, with T30 16U2 firmware (7642/393) and the T31 independent
full-duplex 2560 peer: **E06 CLOSED** (500k one-way/full-duplex and 1M
independent full-duplex verified zero counters; latency mean 0.973 ms;
harness `measured_failed` is only the strict decimal 100.0 host target) and
**E07 PASS** (115200 uploads, 57600/250000 pass-through echo, 1200-baud
touch, 5 s timeout, virtual-coding safety). Stock backup/fuses/DFU path was
recorded (LFUSE `0xFF`/HFUSE `0xD9`/EFUSE `0xF4`/LOCK `0xFF`; EFUSE
`0xF4` HWBE programmed; ISP reset -> `03EB:2FEF`; power cycle -> app
`2341:0042`, historical T30 image enumerated as `MSP430Prog USB Bridge`;
current default strings are neutral `ATmega16U2` / `ATmega16U2 USB Bridge`,
and `USB_PROFILE=msp430prog` reproduces the legacy image SHA-256
`6a2f339f…`). Remaining partial/open checks E01-E05 are listed in
`../../AUDIT_CHECKLIST.md` section 4; bench summary/records are in
[`bench-2026-12-24/README.md`](bench-2026-12-24/README.md). This page covers
flashing the custom standalone ATmega16U2 USB bridge firmware onto the Mega
2560's ATmega16U2, validating it on the bench, and recovering or restoring
the stock bridge. Companion hardware notes from other workstreams (for example
`bsl_protocol.md`) cover target-side wiring and protocols; this page is
limited to the USB bridge.

## 1. Scope and safety

- Board: Arduino Mega 2560 (Rev3, ATmega16U2 USB bridge). Early boards with
  an ATmega8U2 are NOT covered; do not flash this image into an 8U2.
- 16U2 pins used by the firmware:
  - PD2/RXD1 (pin 8) and PD3/TXD1 (pin 9): UART link to the 2560 USART0
    through 1 k resistors RN4A/RN4B.
  - PD7 (pin 13, HWB/CTS/DTR): after reset it is an output to C7 (100 nF) ->
    RESET-EN -> 2560 RESET, driven high in probe idle and low only during
    bootloader pass-through entry/assertion; has a 1 k pulldown RN3D.
    **HWB/reset truth:** PD7/HWB is an input during reset and is sampled at
    the reset rising edge when HWBE is programmed (EFUSE default `0xF4`,
    bit 3 = 0); Port D is tri-stated during reset (manual 2.2.6 p.5, 12.2.1
    p.68) and RN3D pulls PD7 low. Firmware can drive PD7 high only after
    reset and cannot hold HWB high through reset or change the reset sample;
    no firmware fix exists. Bench 2026-12-24 observed EFUSE `0xF4` (HWBE
    programmed), ISP reset -> stock DFU `03EB:2FEF`, and power cycle -> app
    `2341:0042`; external/watchdog/brown-out reset formal verification
    remains open (E01/E04; do not assume untested reset sources enter DFU;
    do not unprogram HWBE casually). See `../suspend_and_hwb_policy.md` (A18).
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

1. Working checkout of this standalone repository (project root) with this
   firmware.
2. avr-gcc toolchain with `-mmcu=atmega16u2` support. Verified toolchain:
   PlatformIO `toolchain-atmelavr` 7.3.0 (`avr-gcc 7.3.0`), path
   `%USERPROFILE%\.platformio\packages\toolchain-atmelavr\bin`.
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

Run from the repository root:

```powershell
$tc = "$env:USERPROFILE\.platformio\packages\toolchain-atmelavr\bin"

# 1. Firmware build + size guard
make -C firmware TOOLCHAIN_DIR=$tc clean all size
# Optional build-time USB identity profiles (same sizes; neutral default
# identity is ATmega16U2 / ATmega16U2 USB Bridge):
#   make -C firmware TOOLCHAIN_DIR=$tc clean all USB_PROFILE=msp430prog
#   make -C firmware TOOLCHAIN_DIR=$tc clean all USB_PROFILE=atmegaprog

# Expected (avr-gcc 7.3; default -Os -flto, src/avr_uart.c -O2 -fno-lto;
# opt-out make LTO=0), record actual values:
#   Program: 7642/12288 bytes application limit (46.6% of 16384 total; leaves 4 KiB DFU)
#            .text ends at 0x1DDA
#   Data:     393/400 bytes guard limit (76.8% of 512 total; 7 B under guard),
#             raw stack headroom 119 B (static worst-case stack bound ~45 B per
#             BRIDGE_FIRMWARE.md section 6)
#   descriptor static check: OK (3 strings, no serial, DPRAM 160/176 bytes)

# 2. Native host tests (descriptor static check + portable + AVR HAL simulation)
make -C host-tests
# Expected:
#   descriptor static check: OK (device 18 B, config 67 B, 2 interfaces,
#     3 strings, no serial, DPRAM 160/176 bytes)
#   ATmega16U2 host tests: 15200 checks, 0 failures
#   ATmega16U2 AVR HAL simulation tests: 3986 checks, 0 failures

# 3. Python host tests + update-tool self-test (hardware-free)
python -m unittest discover -s host/tests -p "test_*.py"
#   Ran 266 tests OK (206 update16u2 + 60 benchmark-harness tests)
python host/update16u2.py self-test
#   self-test: 12/12 passed (simulated avrdude)
python host/benchmark_bridge.py self-check
#   8/8 passed; HOST-ONLY simulation only (not hardware evidence)

# 4. External companion application (MSP430Prog repository, NOT this
#    standalone repository): pio run -e mega2560_stock (default, 460800,
#    stock 16U2) or pio run -e mega2560_custom (1 Mbaud, this bridge);
#    see MSP430Prog README for current build size evidence
#    (distinct from the T31 benchmark peer sketch, 10934 B flash / 1792 B RAM)
```

Do not proceed to flashing if any step fails. Record the SHA-256 of
`firmware/build/atmega16u2_bridge.hex` in the bench log. The AVR HAL simulation
tests check register sequences/state transitions against a bounded
SFR/FIFO model; they do not claim silicon timing/electrical correctness, and
bench-only paths (main-loop ordering, USB transceiver, PLL/TXC timing, HWB
reset sampling, host enumeration) are exercised/recorded on the bench under
E06/E07 and the remaining E01-E05 items in `../../AUDIT_CHECKLIST.md`.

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
readback on Mega 2560 R3 boards is typically LFUSE `0xEF` (some `0xFF`),
HFUSE `0xD9`, EFUSE `0xF4`, LOCK `0xCF`; the bench board read LFUSE `0xFF`,
HFUSE `0xD9`, EFUSE `0xF4`, LOCK `0xFF` and was backed up under
`backups\16u2-backup-20261224-143702\` (gitignored; flash SHA-256
`1850cf5e…`, bootloader preserved SHA-256 `e441d3c0…`). Record whatever
the board actually reports and do not write fuses.

For Arduino as ISP, replace `-c usbasp -P usb` with
`-c stk500v1 -P COMx -b 19200` (the programmer Arduino must be running
ArduinoISP; use the 16U2 ICSP header, not the 2560 header).

## 5. Flash options

### 5.1 ICSP (recommended; preserves DFU bootloader)

```powershell
make -C firmware TOOLCHAIN_DIR=$tc flash-isp
# runs: avrdude -c usbasp -p atmega16u2 -P usb -b 115200 -D -U flash:w:build/atmega16u2_bridge.hex:i
```

- `-D` prevents avrdude's auto chip erase, so bytes at 0x3000-0x3FFF (DFU
  bootloader) stay untouched. The T30 image occupies 0x0000..0x1DDA (7642
  bytes, well below 0x3000). The `host/update16u2.py` workflow in
  `../updating-16u2.md` is a backed-up read-modify-write alternative that
  snapshots the bootloader region and verifies read-back; an ISP backup/
  flash/readback-verify workflow was used on the bench 2026-12-24.
- Verify:

```powershell
avrdude -c usbasp -p atmega16u2 -P usb -U flash:v:build/atmega16u2_bridge.hex:i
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
# dfu-programmer atmega16u2 flash build/atmega16u2_bridge.hex
# dfu-programmer atmega16u2 reset
```

5. Unplug/replug USB. The board must enumerate as `2341:0042` CDC ACM with
   default manufacturer "ATmega16U2", product "ATmega16U2 USB Bridge" (or the
   selected `USB_PROFILE=msp430prog` / `atmegaprog` identity), no serial
   string (`iSerialNumber=0`, 3 strings) and a COM/ttyACM port.

If DFU is not present (previous full chip erase), use ICSP and restore the
combined image from section 9 first if DFU is wanted.

## 6. Enumeration checks

Board powered from USB only, 2560 running any sketch (or held in reset).

- USB identity: VID `0x2341`, PID `0x0042`, bcdDevice `0x0100`, neutral
  default manufacturer "ATmega16U2", product "ATmega16U2 USB Bridge"
  (build-time profiles `USB_PROFILE=msp430prog` -> "MSP430Prog" / "MSP430Prog
  USB Bridge", `USB_PROFILE=atmegaprog` -> "ATmegaProg" / "ATmegaProg USB
  Bridge"), **`iSerialNumber=0` (no serial string)**; 3 string descriptors
  total (LANGID, manufacturer, product); string index 3 stalls. There is no
  `"MSP430Prog-0001"` legacy fixed serial string
  and no 32-byte serial descriptor; identify boards by physical USB port
  path (OS per-board by-id name is unavailable; C01).
- Identity/compatibility risk (C07): VID/PID `0x2341:0x0042`, bcdDevice
  `0x0100` and interface protocol `0x01` are intentional
  Arduino-IDE/avrdude/usbser.sys compatibility defaults. `0x2341` is
  Arduino's USB-IF vendor ID (trademark/USB-IF and host-misidentification
  risk for non-Mega-2560 products); bcdDevice `0x0100` may cause host
  driver/port caches to reuse stock configuration; protocol `0x01` may
  attract AT-command probing from modem services, which would be forwarded
  to the 2560 as payload. Defaults are unchanged; override VID/PID/bcdDevice
  via `board_profile.h`/build flags if the owner accepts the trade-off.
- Linux: `lsusb -v -d 2341:0042` (run as root or with usbfs access).
- Windows: Device Manager shows "ATmega16U2 USB Bridge (COMx)" under Ports
  (usbser.sys) with the default build (legacy "MSP430Prog USB Bridge" with
  `USB_PROFILE=msp430prog`), no yellow warning; the existing Arduino Mega 2560
  driver binding may carry over because VID/PID are unchanged.
- Descriptor check from `lsusb -v`:
  - device descriptor 18 bytes, config 67 bytes, bDeviceClass 0x02
    (Communications), bMaxPacketSize0 16, iSerialNumber 0;
  - one configuration (value 1, 2 interfaces, bus powered, 200 mA);
  - interface 0: class 0x02, subclass 0x02 (ACM), protocol 0x01, endpoint
    0x81 interrupt 16 bytes, interval 16 ms;
  - interface 1: class 0x0a, endpoints 0x02 bulk OUT 64 bytes and 0x83 bulk
    IN 64 bytes;
  - CDC functional descriptors: header 1.10, ACM capabilities 0x02, union
    0 -> 1, call management interface 1.
- Line coding default: `GET_LINE_CODING` returns `40 42 0F 00 00 00 08`
  (1,000,000 8N1, derived from `LINK_BAUD`) before the host sets anything.
  Host line coding is virtual metadata in probe mode; non-1M codings
  (including 2,000,000, which is out of scope and not a physical option)
  never change the physical link. A quick pyserial check:

```python
import serial
s = serial.Serial("COMx", 460800, timeout=1)   # host baud is virtual in probe mode
print(s.get_settings())                        # may show 460800 from the host side
s.close()
```

- LEDs: TX LED (near pin 11/PD5) and RX LED (near pin 10/PD4) are off at
  idle. They pulse for 20 ms on traffic once the bridge is active.

## 7. Probe mode checks (default personality)

Setup: 2560 running MSP430Prog built with the downstream `mega2560_custom`
profile (`-DMSP430PROG_HOST_BAUD=1000000UL`; 1,000,000 8N1 on USART0,
PE0/PE1). That macro and its profile choice belong to the downstream
MSP430Prog 2560 firmware, not to this bridge's neutral `BRIDGE_*` namespace.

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
     115200, 230400, 250000 (keep DTR deasserted for these whitelisted rates,
     otherwise DTR assertion enters bootloader pass-through), 460800,
     1000000 and 2000000 and send TI FET version/caps requests from a
     pyserial script or OpenOCD. Expected: identical responses at every host
     rate; the 16U2-to-2560 link never changes from 1 Mbaud. 2,000,000 is
     accepted only as virtual metadata and is out of scope as a physical
     rate. (`GET_LINE_CODING` readback reflects the host's requested bytes as
     stored metadata; it does not control the UART.)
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
     Partial 1..63-byte packets use T19 adaptive idle-gap flush (3 UART byte
     times, ~36 us threshold at 1 Mbaud, worst case 1 ms); an empty ring after
     a full 64-byte packet defers the terminating ZLP for up to the 1 ms
     grace (`BRIDGE_IN_ZLP_GRACE_MS`) before using an IN transaction.
   - Latency: a 4-byte response should arrive within a few milliseconds
     (adaptive initial partial flush ~36 us at 1 Mbaud + deferred-ZLP grace
     up to 1 ms when a ZLP is owed + USB frame scheduling). Hardware E06
     measured round-trip min 0.8414 / mean 0.9732 / median 0.9549 / p95
     1.0551 / max 1.8842 ms (`benchmark-20261224-191634.json`; T30-only
     record mean 0.917 ms in `benchmark-20261224-185046.json`).
4. **DTR/RTS safety in probe mode**
   - Toggle DTR and RTS from a terminal program while the 2560 is running
     MSP430Prog (no whitelisted coding armed, or at 460800/1000000).
     Expected: 2560 is not reset, PD7 stays high, no data corruption.
   - Open at 460800 with DTR asserted first and line coding afterwards;
     repeat with line coding first. Expected: probe mode in both orders.
5. **Backpressure and overrun**
   - Host-to-2560: send more than 127 bytes while pausing UART consumption
     on the 2560 (debug build or temporarily slow loop). Expected: USB OUT
     NAKs (host write blocks / slows; EP2 bank stays occupied for lossless
     backpressure), no bytes lost once the 2560 resumes. TX overflow is
     structurally impossible in normal operation (main is the sole TX-ring
     producer; acceptance needs whole-packet free space) but is polled as
     defense-in-depth and reported as OverRun without flushing the TX ring.
   - 2560-to-PC: stop reading the COM port while the 2560 streams more than
     the buffering can absorb (127 B RX ring + up to 64 B armed in EP3 =
     ~191 B, ~1.91 ms at 1 Mbaud). Expected: once the ring overflows, the
     incoming byte is dropped, the saturating overflow counter latches, a CDC
     SERIAL_STATE notification with OverRun (bit 6) is queued on EP1
     (visible in `usbmon`/Wireshark on Linux; best-effort because many host
     drivers ignore it), and **only the RX path is flushed** (RX backlog,
     IN packetizer, pending EP3 bank) while the PC->2560 TX ring/EP2
     backpressure stays intact. Subsequent host reads do not return a
     truncated frame as if it were complete; reopen/retry or protocol
     checksum/timeout recovers. Repeated overflows after counter saturation
     must still be reported. Note the initial DCD|DSR SERIAL_STATE
     notification queued on configuration is expected on EP1.
6. **Bus reset / re-enumeration**
   - Unplug and replug the USB cable while the 2560 is idle and while
     streaming. Expected: the device re-enumerates, endpoints recover,
     stale data is flushed, and probe mode is restored (PD7 high, 1 Mbaud,
     default 1,000,000 8N1 line coding, address 0, unconfigured until the
     host configures; SET_CONFIGURATION(1) queues a fresh initial DCD|DSR
     notification).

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
   - Set the port to 1200 8N1 and assert DTR, **keeping DTR asserted**.
     Expected: pass-through entry with USART1 at 115200 and one reset pulse
     (the 2560 enters the 115200 bootloader). While DTR stays asserted, a
     following eligible 8N1 line coding (e.g. 115200) retunes in pass-through
     to that baud without a second reset pulse.
   - Deasserting DTR does **not** end pass-through (T26/A20): PD7 releases
     high (stock DTR polarity) and the bridge keeps pass-through at 115200
     with `coding_valid = 1` and the idle timer restarted; a later DTR
     assertion drives PD7 low again (new reset edge) without retuning.
     Only 5 s idle or an ineligible/non-8N1 coding returns to probe mode
     (1 Mbaud, PD7 high) and clears `coding_valid`. After that, a new 115200
     coding with DTR deasserted stays in probe; re-entering pass-through
     requires a fresh eligible coding plus DTR assertion (or the coding
     arriving while DTR is already asserted). E07 hardware-validated the
     1200-touch probe deassert path and DTR-assert bootloader entry/upload.
5. **Other whitelisted bauds**: 57600, 250000, 38400, 19200, 9600.
   - Useful with a 2560 bootloader rebuilt for 57600 (or raw UART tests):
     pass-through uses the divisor table in `BRIDGE_FIRMWARE.md` section 4.
     115200 (+2.12%) and 57600 (**+2.12%**, `U2X=0, UBRR=16` -> 58,823.5 baud,
     the Arduino-core legacy exception) must upload reliably;
     a closer `U2X=1, UBRR=34` divider (-0.79%) is not used for Arduino
     compatibility. Record 230400 (-3.55%) as marginal/experimental.
6. **Idle timeout**:
   - Enter pass-through at 115200 with DTR held, send no traffic. After
     5 s the bridge must revert to probe mode: PD7 goes high, USART1 returns
     to 1 Mbaud (verify with a scope/logic analyser on PD3 or by sending a
     1 Mbaud TI FET request from the still-open handle to the running
     MSP430Prog firmware).
   - After timeout, `coding_valid` is cleared and the logical DTR flag is
     left as the host last set it. A **fresh** eligible `SET_LINE_CODING`
     re-arms pass-through (immediately if DTR is still asserted, otherwise
     on the next DTR assertion/edge); a DTR toggle alone does not re-arm it.
   - Repeat while sending/receiving dummy payload periodically (< 5 s gaps):
     pass-through must stay active and the idle timer must reset on each
     accepted OUT payload, received UART byte or eligible line-coding change.
7. **OpenOCD-after-upload safety**:
   - Complete an upload at 115200, close the port, then open OpenOCD
     DTR-first (before it sets 460800). Expected: no pass-through entry, no
     PD7 reset pulse, OpenOCD session succeeds. This relies on
     `coding_valid` being cleared when pass-through ended.
8. **Non-8N1 rejection**:
   - Set 115200 7E1, 2 stop bits or 1.5 stop bits and assert DTR. Expected:
     stays in probe mode, PD7 high, no reset. `GET_LINE_CODING` returns the
     stored bytes (1.5 stop bits is accepted as valid virtual metadata for
     any data width but is not 8N1). SET_CONTROL_LINE_STATE with reserved
     `wValue` bits (beyond DTR/RTS) stalls and does not change DTR/RTS.

## 9. Recovery and restore

- **Custom image misbehaves but DFU works:** short ICSP1 pin 5-6 to enter
  `03EB:2FEF` (bench-observed with EFUSE `0xF4`/HWBE programmed on the
  bench board; confirm on your board per E01/E04), then
  `make -C firmware flash-dfu` or restore the stock image via DFU
  (section 9.4 of `../../BRIDGE_FIRMWARE.md`; the DFU tool path itself was
  not exercised on the bench host because `dfu-programmer` is not installed).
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
- **2560 firmware after stock restore:** rebuild/reflash the 2560 with the
  downstream default `pio run -e mega2560_stock` profile (460800, stock
  bridge) or restore the stock 2560 sketch. With the custom 16U2,
  rebuild/reflash the 2560 with `pio run -e mega2560_custom`
  (`-DMSP430PROG_HOST_BAUD=1000000UL`).

## 10. Bench checklist

Copy this checklist into the bench log; record pass/fail, observed values
and the host OS/browser or driver versions.

| # | Check | Expected | Result |
| --- | --- | --- | --- |
| B1 | Host tests `make -C host-tests` | static OK (device 18 B, config 67 B, 2 interfaces, 3 strings, no serial, DPRAM 160/176); portable 15200 checks, 0 failures; AVR HAL sim 3986 checks, 0 failures | |
| B2 | Firmware build + size | flash 7642 B (<= 12288; .text ends 0x1DDA), static RAM 393 B (guard 400, 7 B under, 119 B raw stack headroom), DPRAM 160/176 | |
| B3 | External companion MSP430Prog 2560 build `pio run -e mega2560_stock` (stock 16U2, 460800) / `pio run -e mega2560_custom` (this bridge, 1 Mbaud); not in this standalone repo | SUCCESS per sibling MSP430Prog README (distinct from T31 benchmark peer sketch: 10934 B flash / 1792 B RAM) | |
| B4 | Backup stock flash/fuses recorded | files + fuse bytes logged | |
| B5 | Flash via ICSP with `-D` (or DFU) | verify ok; 0x3000-0x3FFF unchanged | |
| B6 | Python host tests + self-test | 266 tests OK (206 update16u2 + 60 benchmark); self-test 12/12; benchmark self-check 8/8 (host-only/simulated, not evidence) | |
| E1 | Enumeration | 2341:0042 CDC ACM, default manufacturer "ATmega16U2", product "ATmega16U2 USB Bridge" (or selected `USB_PROFILE` identity), no serial string (`iSerialNumber=0`, 3 strings), COM port | |
| E2 | Descriptor dump | device 18 B, config 67 B, 2 interfaces, 3 strings/no serial; EP 0x81 int 16 / 0x02 bulk 64 / 0x83 bulk 64; CDC funcs | |
| E3 | Default line coding | 40 42 0F 00 00 00 08 (1,000,000 8N1); non-1M codings virtual metadata only | |
| P1 | OpenOCD ti_fet at 460800 | connects; 2560 not reset; PD7 stays high | |
| P2 | Line coding 9600..2000000 in probe mode | link stays 1 Mbaud, identical responses; 2,000,000 stays virtual metadata (out of scope) | |
| P3 | 260-byte frames both directions | payload integrity | |
| P4 | 64-byte boundary / short-packet / ZLP cases | exact reads, no hang, adaptive partial flush + deferred-ZLP trace correct | |
| P5 | DTR/RTS toggles at 460800/1000000 | no 2560 reset, PD7 high | |
| P6 | OUT backpressure | no loss, host NAKs while TX ring full; PC->2560 TX ring preserved across RX overflow | |
| P7 | IN ring overrun | SERIAL_STATE OverRun queued (best-effort), RX backlog + pending EP3 flushed, PC->2560 preserved, recovery; repeated overflow after saturation reported | |
| P8 | Unplug/replug while streaming | re-enumerates, probe mode restored, default coding, initial DCD|DSR notification after configuration, clean restart | |
| L1 | Arduino IDE upload (115200) | auto-reset, upload succeeds, sketch runs | |
| L2 | avrdude `-c wiring -b 115200` | signature/read and write succeed | |
| L3 | DTR-first then coding order | pass-through entry with one reset pulse | |
| L4 | 1200-baud touch | enters 115200 pass-through + reset; with DTR kept asserted a 115200 coding retunes without re-pulse; DTR deassert keeps pass-through (PD7 high); timeout/ineligible coding returns probe | |
| L5 | 57600 / 250000 pass-through | UART at requested baud (57600 uses U2X=0/UBRR=16 = +2.12% legacy exception; 230400 -3.55% marginal); works with matching bootloader/raw test | |
| L6 | Idle timeout in pass-through | reverts to probe after 5 s idle; activity extends it; fresh SET_LINE_CODING required to re-arm (DTR toggle alone not enough) | |
| L7 | OpenOCD DTR-first after upload | stays probe, no reset pulse, session works | |
| L8 | 115200 7E1 / 2 stop / 1.5 stop + DTR | stays probe, PD7 high (1.5-stop accepted as metadata but not 8N1) | |
| F1 | EFUSE/HWB reset behavior | EFUSE 0xF4 (HWBE=0) observed; bench saw ISP reset -> DFU `03EB:2FEF` and power cycle -> app `2341:0042`; external/WDT formal check open (E01/E04); firmware cannot hold HWB high through reset | |
| S1 | Host suspend/resume | accepted non-compliance: no sleep/clock freeze/remote wakeup; host resume continues; record current if feasible (E08) | |
| M1 | TX/RX LEDs | PD5/PD4 pulse 20 ms on traffic, off at idle | |
| M2 | Power cycle | re-enumerates cleanly, probe mode, 1 Mbaud | |
| M3 | Benchmark 1 Mbaud full duplex (E06/D06) | `host/benchmark_bridge.py run` with metadata: achieved kB/s each way/aggregate, latency, overflow/error counters, host OS/driver/USB scheduling, target 100/200 kB/s; bootloader pass-through measured separately; template/self-check not evidence. Final E06 records: 500k/1M verified zero counters, host ~99.8/device ~99.98-100.14 kB/s, latency mean 0.973 ms; see `bench-2026-12-24/README.md` | |
| R1 | DFU entry via ICSP1 pin 5-6 short | enumerates 03EB:2FEF; `make flash-dfu` works | |
| R2 | Restore stock usbserial via DFU | enumerates as Arduino Mega 2560; IDE upload works | |
| R3 | Restore via combined hex (ICSP) | app + DFU bootloader present; DFU reachable | |

Notes to record for each board: board revision/marking, resonator marking
(CSTCE16M0V53-R0 expected), fuse/EFUSE readback, 16U2 flash SHA-256 flashed,
host OS and driver, whether the 16U2's PD7 idle level and C7 reset pulse were
verified with a scope/logic analyser, HWB/reset-source observations
(POR/external/WDT; external reset expected DFU with HWBE programmed), accepted
suspend non-compliance/host-resume behavior (E08), benchmark records
(achieved kB/s each way/aggregate, latency, overflow/error counters, host
OS/driver/USB scheduling metadata; E06/D06), and any deviation from the
expected results above. On the 2026-12-24 bench, E06/E07 were completed and
recorded; remaining items are E01 physical marking, E02 scope-level register
stress, E03 controlled overflow saturation/SERIAL_STATE, E04 external/WDT
reset formal check and E05 temperature/second board (plus the absent
pass-through throughput table), as listed in `../../AUDIT_CHECKLIST.md`
section 4. The firmware status is **host-tested, AVR-HAL-simulated and
hardware-validated** for the completed paths; do not turn the remaining
partial/open checks into verified claims.
