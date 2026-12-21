# ATmega16U2 USB <-> UART bridge firmware (standalone project)

GPL-3.0-or-later. Stand-alone replacement firmware and tooling for the
ATmega16U2 USB-to-UART bridge found on the Arduino Mega 2560 R3 (and, via
board profiles, other ATmega16U2 boards such as the Uno R3).

This project exists because the stock Arduino ATmega16U2 firmware is a
generic, shared USB-serial bridge: it programs its UART1 baud rate from the
host's CDC line coding so that any sketch/board/baud can use it. That is the
right design for a general-purpose Arduino bridge, but it is not optimized
for a dedicated, fixed-speed link between two 16 MHz AVRs (ATmega16U2 <->
ATmega2560 USART0):

- 16 MHz cannot divide arbitrary baud rates such as 460800 exactly; both ends
  happen to round 460800 to 500 kbaud (U2X=1, UBRR=3), which works only
  because the rounding matches on both sides.
- The 16U2 firmware has no protocol awareness, no fixed-link fast path,
  no board-specific identity, and no selectable personalities/modes.

The 16U2 USB controller is a full-speed (12 Mbit/s) **device-only**
controller: it cannot act as a USB host (the target MSP430 USB BSL therefore
needs a host path elsewhere). Its internal UART link to the 2560, however,
can run at exact rates at 16 MHz: 1 Mbaud (U2X=1, UBRR=1 or U2X=0, UBRR=0)
and 2 Mbaud (U2X=1, UBRR=0). At 2 Mbaud the 16U2 <-> 2560 UART is no longer
the bottleneck; USB full-speed bulk transfers (64-byte endpoints, 1 ms
frame scheduling) and 16U2 SRAM (512 B) are the real ceilings.

## Goals

1. Original GPL-3.0 ATmega16U2 firmware with a clean, robust USB CDC-ACM
   implementation and an optimized UART1 bridge to the host MCU.
2. **Fixed-rate probe/link mode** (default): the internal UART1 runs at a
   fixed exact baud (default 1 Mbaud, 2 Mbaud selectable) regardless of the
   host's virtual CDC line coding. OpenOCD/CLI line coding (e.g. 460800) is
   accepted as metadata and ignored for the physical link.
3. **Compatibility / bootloader mode**: keep the host MCU uploadable
   (Arduino IDE / avrdude via the 2560 serial bootloader) through a
   documented, deterministic mode selector (line-coding / 1200-baud touch /
   DTR rules), plus the 16U2's own DFU bootloader and 6-pin ICSP header for
   recovery or reflashing with an AVRISP mkII / USBasp.
4. **Reusable board profiles** so other firmwares/boards using the same
   16U2 bridge (e.g. Uno R3, custom 16U2 + AVR boards) can use the same
   firmware, with generic line-coding mode or fixed-link mode selectable at
   build time or runtime.
5. **Maximum performance within the hardware limits**: ISR-driven UART,
   zero-wait forwarding, correct CDC short-packet/ZLP handling, careful
   512 B SRAM budgeting, and measured throughput/latency (stock vs custom).
6. **Flash/bootloader update tooling**: build images, flash via AVRISP mkII
   (avrdude) on the 6-pin ICSP header, DFU update path, recovery procedure,
   versioning and image checks/manifest.

## Status

- Firmware imported from the MSP430Prog seed workstream (origin commits
  `915b7b3` firmware + host tests, `477befc` 2560-side 1 Mbaud default).
- `firmware/` builds for ATmega16U2 (avr-gcc 7.3, `-mmcu=atmega16u2 -Os`):
  5874 / 16384 bytes flash (application limit 12288 B so the 4 KiB DFU
  bootloader at 0x3000-0x3FFF stays untouched), static RAM 373 / 512 B.
  Host tests: 4229 checks, 0 failures.
- `host/update16u2.py` (merged `feature/update-tools`): AVRISP mkII /
  avrdude backup-flash-verify-restore, fuse safety, manifests and a DFU
  path. 206 host tests, 12/12 self-test checks. Bench guide:
  `docs/updating-16u2.md`.
- Hardware validation on a real Mega 2560 R3 is pending; see
  `docs/hardware/atmega16u2_reflash.md`.
- MSP430Prog's ATmega2560 firmware defaults to
  `MSP430PROG_HOST_BAUD=1000000UL` to match this bridge (stock-16U2 fallback:
  build with `-DMSP430PROG_HOST_BAUD=460800`).

## Layout

```
firmware/        ATmega16U2 USB CDC <-> USART1 bridge source, Makefile, size guard
host-tests/      native tests for the USB/CDC/mode-selector/ring-buffer logic
host/            update16u2.py (AVRISP mkII/avrdude + DFU) and its tests
docs/            flashing/recovery bench guides (docs/updating-16u2.md, docs/hardware/)
BRIDGE_FIRMWARE.md  firmware design, USB descriptor and mode-selector reference
```

See `BRIDGE_FIRMWARE.md` for the firmware architecture, descriptors, mode
rules (probe 1 Mbaud default, bootloader pass-through, DFU), and
`docs/hardware/atmega16u2_reflash.md` for the flashing/recovery procedure.
