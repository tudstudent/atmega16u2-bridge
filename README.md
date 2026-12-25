# ATmega16U2 USB <-> UART bridge firmware (standalone project)

GPL-3.0-or-later. Stand-alone replacement firmware and tooling for the
ATmega16U2 USB-to-UART bridge found on the Arduino Mega 2560 R3 (and, via
build-time board profiles, other ATmega16U2 boards such as the Uno R3).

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
needs a host path elsewhere).

## What this firmware changes compared with the stock Arduino 16U2 firmware

The stock Arduino ATmega16U2 firmware is a general-purpose USB-to-serial
bridge: it retunes its UART from the host's CDC line coding and is designed
to work with arbitrary Arduino sketches and baud rates. This project replaces
it with a **dedicated fixed-1-Mbaud bridge** for the Mega 2560's USART0 while
keeping Arduino-compatible USB identity and bootloader-upload compatibility.

| Aspect | Stock Arduino 16U2 firmware | This bridge firmware |
|--------|-----------------------------|----------------------|
| Primary purpose | Generic USB-serial bridge for any sketch/baud | Dedicated fixed-rate bridge between PC and ATmega2560 USART0 |
| Internal UART1 rate (normal/probe mode) | Follows the host's requested CDC line coding; arbitrary rates are rounded to available divisors | **Always exactly 1,000,000 baud 8N1** (`U2X=0, UBRR=0`), independent of host line coding; chosen for 0% division error at 16 MHz |
| Host CDC line coding | Selects the physical UART1 rate | **Virtual metadata**: default reports 1,000,000 8N1; other values (e.g. 460800, 2 Mbaud) are accepted/validated as metadata and never change the probe-link rate |
| Bootloader uploads (Arduino IDE / avrdude) | 2560 reset via DTR through the 16U2 | Same practical workflow: separate **bootloader pass-through** mode with a baud whitelist (9600-250000), 1200-baud touch, DTR reset-pulse handling and 5 s idle timeout; verified with avrdude `-c wiring` uploads |
| 2 Mbaud | Not a supported target here | Explicitly **out of scope and rejected** at compile time (16 MHz CPU/USB/SRAM cannot sustain full-duplex 2 Mbaud) |
| USB identity | Arduino VID/PID and stock strings | Arduino-compatible VID/PID `0x2341:0x0042` and CDC protocol `0x01` kept for driver compatibility; neutral default manufacturer/product strings `ATmega16U2` / `ATmega16U2 USB Bridge`, `iSerialNumber=0` (no fixed serial string). Build-time string profiles select `MSP430Prog` / `MSP430Prog USB Bridge` (`USB_PROFILE=msp430prog`) or `ATmegaProg` / `ATmegaProg USB Bridge` (`USB_PROFILE=atmegaprog`); no runtime selection |
| Performance design | Compatibility-focused polling/forwarding | Purpose-built for sustained line rate: naked RX/TX UART ISRs (58/62 cycles/byte), adaptive partial-packet flush and deferred ZLP, 8-byte unrolled AVR bulk copies (4.625 cycles/byte), fast main-loop timing/kick/ring paths; measured ~99.8 kB/s host-side and ~99.98-100.14 kB/s device-side per direction with zero loss and ~0.97 ms mean latency (see `docs/hardware/bench-2026-12-24/`) |
| CDC protocol/robustness | Stock Arduino behaviour | Configured-state request gating, uniform `min(reply, wLength)` reads, halt/clear-feature handling, full flush/reset on configuration/line changes, RX-overflow recovery that preserves PC->2560 TX data/backpressure, SERIAL_STATE notifications (initial DCD\|DSR, framing/parity/overrun) |
| Board support | Fixed Arduino boards | Build-time `board_profile.h` defaults for Mega 2560 R3 with `#ifndef` overrides for pins, links, identity and endpoints, plus `USB_PROFILE=` identity profiles under `firmware/profiles/`; **no runtime** board or baud selection |
| Bootloader/fuses/recovery | Stock 4 KiB DFU bootloader | **Stock 4 KiB DFU bootloader preserved byte-for-byte** at `0x3000-0x3FFF`; fuses unchanged; application area replaced via ICSP/JTAG or DFU; stock DFU still runs after ISP reset until power cycle |
| Hardware validation | Stock reference | Validated on a physical Mega 2560 R3: TX/RX 500 kB one-way and independent full-duplex 500 kB / 1 MB each way verified with zero counters; bootloader pass-through (115200 uploads, 57600/250000 echo, 1200-baud touch, 5 s timeout, virtual coding safety) verified; remaining optional bench checks documented honestly |

**What stays compatible:** USB VID/PID, CDC-ACM class behaviour and Windows
`usbser.sys` usage; the 2560 reset/upload workflow through the 16U2
bootloader pass-through; the 16U2's 6-pin ICSP header and stock DFU
bootloader; and GPL-3.0-or-later licensing. **What callers must know:** the
normal application link is fixed at 1 Mbaud on the wire, so the 2560
application must use 1 Mbaud (MSP430Prog's ATmega2560 firmware, a downstream
consumer in a separate repository, defaults to its stock-16U2 profile
`mega2560_stock` at 460800 baud; the matching profile for this custom
1 Mbaud bridge is `mega2560_custom`, which adds
`-DMSP430PROG_HOST_BAUD=1000000UL`). Host tools that only set a virtual line
coding (e.g. OpenOCD at 460800) can still reach the fixed-rate probe link,
but generic Arduino serial use at arbitrary baud belongs on the stock
firmware. Full technical details are in `BRIDGE_FIRMWARE.md`.

## Link contract (locked)

- **Fixed 1,000,000 baud 8N1 full-duplex** internal link between the 16U2
  USART1 (PD2/PD3) and the ATmega2560 USART0 (PE0/PE1), byte-transparent.
- **Exact divisors at 16 MHz:** 16U2 side `U2X=0, UBRR=0`
  (`16 MHz / 16 / 1 = 1,000,000`); 2560 side `U2X0=1, UBRR0=1`
  (`16 MHz / (8 x 2) = 1,000,000`). Both are 0% error.
- **Target throughput:** 100,000 B/s (100 kB/s) each direction / 200 kB/s
  aggregate (1 Mbaud 8N1 = 10 bits per byte = 100,000 B/s).
- **Build-time constant:** `LINK_BAUD`, `LINK_U2X` and `LINK_UBRR` in
  `firmware/src/board_profile.h` are the single source of truth; compile-time
  checks in `fw_config.h` validate the exact divisor and reject 2 Mbaud.
- **CDC line coding is virtual metadata only:** the default reports
  1,000,000 8N1 (wire bytes `40 42 0F 00 00 00 08`, derived from `LINK_BAUD`)
  and never changes the physical probe-link rate. Any non-1M coding
  (including OpenOCD's 460800 and 2,000,000) is stored and validated as
  metadata and keeps probe mode.
- **Bootloader pass-through is a separate legacy compatibility path** with
  its own baud whitelist (9600, 19200, 38400, 57600, 115200, 230400, 250000
  plus the 1200-baud touch); it is not part of the probe-link rate contract.
- **2 Mbaud is out of scope and is not a supported option.** UART hardware
  can generate exact 2 Mbaud (`U2X=1, UBRR=0`) and USB full speed can carry
  it, but the bridge cannot sustain it full-duplex: 16 MHz CPU without DMA
  (58 cycles/byte RX ISR + 62 cycles/byte TX ISR = 120/160 = 75% of the
  160-cycle byte budget at 1 Mbaud), 176 B USB DPRAM with single-bank 64 B
  bulk endpoints, 512 B SRAM (256 B rings; 393/512 B used), 1 ms USB frame
  scheduling, no RTS/CTS flow control wiring between the 16U2 and 2560, and
  the ceramic resonator clock. See `BRIDGE_FIRMWARE.md` section 1 and
  section 10 for the full rationale.

## Goals

1. Original GPL-3.0 ATmega16U2 firmware with a clean, robust USB CDC-ACM
   implementation and an optimized UART1 bridge to the host MCU.
2. **Fixed-rate probe/link mode** (default, permanently fixed at 1 Mbaud
   8N1): the internal UART1 runs at the exact build-time link rate
   regardless of the host's virtual CDC line coding. OpenOCD/CLI line coding
   (e.g. 460800) is accepted as metadata and ignored for the physical link.
3. **Compatibility / bootloader mode**: keep the host MCU uploadable
   (Arduino IDE / avrdude via the 2560 serial bootloader) through a
   documented, deterministic mode selector (line-coding / 1200-baud touch /
   DTR rules), plus the 16U2's own DFU bootloader and 6-pin ICSP header for
   recovery or reflashing with an AVRISP mkII / USBasp.
4. **Reusable board profiles at build time:** `board_profile.h` defaults to
   the Mega 2560 Rev3 and every profile macro is `#ifndef`-guarded so other
   16U2 designs can override pins, link constants, identity, endpoints and
   strings via `EXTRA_CFLAGS`, `CPPFLAGS`, `BOARD_PROFILE=` or
   `USB_PROFILE=` (`firmware/profiles/`). There is no runtime board, identity
   or link-rate selection.
5. **Performance within the hardware limits:** interrupt-driven RX and TX
   UART, optimized bulk-endpoint copies, adaptive partial-packet flush and
   deferred ZLP, correct CDC short-packet/ZLP handling, careful 512 B SRAM
   budgeting, and a reproducible benchmark harness. Final hardware
   measurements are recorded under `docs/hardware/bench-2026-12-24/`
   (summary in `docs/hardware/bench-2026-12-24/README.md`); see Status below.
6. **Flash/bootloader update tooling**: build images, backup/flash/verify/
   restore via AVRISP mkII (avrdude) on the 6-pin ICSP header, fuse safety,
   DFU update path, recovery procedure, and image checks/manifests.
7. **Honest documentation:** current source behaviour, accepted protocol
   decisions, structural limitations S01-S08, measured results versus
   analytical figures, and remaining partial/open hardware checks are
   documented without unverified claims.

## Status

- Firmware imported from the MSP430Prog seed workstream (origin commits
  `915b7b3` firmware + host tests, `477befc` 2560-side 1 Mbaud default);
  corrected/optimized through accepted DeepSeek Track A slices T01-T31
  (see `DEEPSEEK_DISPATCH_PLAN.md` and `AUDIT_CHECKLIST.md`). T32 is the
  final documentation/status/bench-log sync; T33 final comprehensive A-D
  re-audit **ACCEPTED (A-D OK)** on canonical tracked diff
  `398203baa460e70d56cdadc34bf2a77978ca4586` (this status line is the
  post-audit closeout sync). T34 rebranded the default USB string identity to
  neutral `ATmega16U2` / `ATmega16U2 USB Bridge`, added build-time
  `USB_PROFILE=msp430prog` / `USB_PROFILE=atmegaprog` profiles, and renamed
  the build artifact to `firmware/build/atmega16u2_bridge.hex`; T34 is
  **ACCEPTED (A-D OK)**, flashed/readback-verified, enumerated on Windows as
  `ATmega16U2 USB Bridge` (COM13), and smoke-tested (500,000 B independent
  full-duplex verified, zero counters, `benchmark-20261224-222956.json`).
  T35 renamed the internal compile-time macro namespace `MSP430PROG_*` ->
  neutral `BRIDGE_*` (code, tests, tools, profiles and active docs) and
  neutralized the remaining seed attribution comments; it is **ACCEPTED
  (A-D OK; tracked diff `49c71052…`)** with byte-identical default/profile
  firmware binaries (no reflash/power-cycle needed)
  (default hex SHA-256 `7248f3aa…`, `USB_PROFILE=msp430prog` `6a2f339f…`,
  `USB_PROFILE=atmegaprog` `91678459…`). The legacy MSP430Prog USB identity
  is only the build-time `USB_PROFILE=msp430prog` profile, not the default.
- `firmware/` builds for ATmega16U2 with avr-gcc 7.3. Default build flags are
  `-Os -flto`, except `src/avr_uart.c` which is built with `-O2 -fno-lto`
  (naked RX/TX ISR symbols and the TX ISR hot path); `make LTO=0` disables
  LTO as an opt-out (8170 B flash / 393 B RAM). Current guarded T30 build:
  **flash 7642 / 12288 B** application limit (16384 total; the 4 KiB DFU
  bootloader at 0x3000-0x3FFF stays untouched; `.text` ends at 0x1DDA),
  **static RAM 393 / 400 B** guard limit (512 total; 7 B under guard;
  119 B raw stack headroom); non-default `IN_FLUSH_MS=2` build is
  7816/393 B. T30's hot-path work: 8-byte unrolled AVR bulk copies
  **4.625 cycles/byte** (was 10), EP2/EP3 service pair **1489 -> 738
  cycles**, inline timing/kick/ring fast paths; RX ISR 58 cycles/byte, TX
  ISR 62 cycles/byte (120/160 = 75% full-duplex ISR load).
- Host tests (`make -C host-tests check`): descriptor static check OK
  (device 18 B, config 67 B, 2 interfaces, 3 strings, no serial, DPRAM
  160/176 bytes); portable host tests **15200 checks, 0 failures**; AVR HAL
  simulation tests **3986 checks, 0 failures**. Python host tests
  (`python -m unittest discover -s host/tests -p "test_*.py"`): **266 tests
  OK** (206 update16u2 + 60 benchmark; was 251 before T31);
  `host/update16u2.py self-test` 12/12; `host/benchmark_bridge.py
  self-check` 8/8 (host-only simulation, not hardware evidence).
- Current descriptor/protocol identity: `iSerialNumber = 0` and no serial
  string (3 strings: LANGID and the neutral default manufacturer/product
  strings "ATmega16U2" / "ATmega16U2 USB Bridge"); build-time profiles select
  the legacy `MSP430Prog` / `MSP430Prog USB Bridge` strings with
  `USB_PROFILE=msp430prog`, or `ATmegaProg` / `ATmegaProg USB Bridge` with
  `USB_PROFILE=atmegaprog` (run `make clean` when switching profiles). VID/PID
  `0x2341:0x0042`, bcdDevice `0x0100`, interface protocol `0x01` are intentional
  Arduino-compatibility defaults with documented trademark/host-probing risk
  (see `BRIDGE_FIRMWARE.md` section 4). All bridge firmware/test/tool
  configuration macros use the neutral `BRIDGE_*` namespace (T35); the
  legacy `MSP430Prog` identity is only the build-time
  `USB_PROFILE=msp430prog` profile, not the default. The historical
  2026-12-24 T30 bench image and raw bench records predate this rebrand and
  used the legacy MSP430Prog strings and `msp430prog_16u2.hex` artifact path;
  only descriptor string bytes changed, and `USB_PROFILE=msp430prog` rebuilds
  that legacy image with the same SHA-256 (`6a2f339f…`). Protocol behaviour includes
  configured-state request gating, uniform `min(reply, wLength)` reads,
  initial DCD|DSR `SERIAL_STATE` notification on configuration, virtual
  1.5-stop acceptance, reserved-bit rejection and full reset of bridge state
  on `SET_CONFIGURATION`.
- **Hardware validation completed 2026-12-24** on an Arduino Mega 2560 R3
  (second-hand) with Windows 10 22H2 build 19045, USB 3.0 xHCI, COM13,
  `usbser.sys` (initial runs used the pre-rebrand T30 image whose descriptor
  strings were legacy MSP430Prog; the current neutral default differs only in
  descriptor string bytes and builds to the same 7642/393 size):
  - **T34 neutral identity** (`ATmega16U2` / `ATmega16U2 USB Bridge`; hex SHA
    `7248f3aa…`, same 7642/393 code and string-only binary delta vs T30)
    flashed + independently readback verified; Windows reports
    `BusReportedDeviceDesc = ATmega16U2 USB Bridge` on VID `2341:0042` COM13;
    post-rebrand 500,000 B independent full-duplex verified zero counters
    (`benchmark-20261224-222956.json`).
  - T30 16U2 firmware (7642/393) flashed + independently readback verified;
    stock 4 KiB DFU bootloader preserved (`0x3000-0x3FFF`, boot SHA-256
    `e441d3c0dd295997e75dc11bafdad061bc22281a143aa086fb6df6a587b6aa06`);
    stock flash/EEPROM/fuses backed up under
    `backups\16u2-backup-20261224-143702\` (gitignored; flash SHA-256
    `1850cf5e…`), fuses read LFUSE `0xFF`, HFUSE `0xD9`, EFUSE `0xF4`
    (HWBE programmed), LOCK `0xFF`.
  - T31 2560 benchmark peer (`host/bench_2560/bench_2560.ino`, SHA-256
    `F124FEB1E1172E2F81FBBDADAA325FFB85E6E256A9A940A1987CB85D7D08A120`;
    flash **10934 B**, RAM **1792 B**) uploaded and verified; new
    `DUPLEX <n> <rx_seed> <tx_seed>` independent full-duplex peer mode.
  - **E06 CLOSED:** `benchmark-20261224-191634.json` (`all_verified=true`):
    tx 500,000 B host 99.972/device 100.142 kB/s; rx 500,000 B host
    99.838/device 99.998 kB/s; independent full-duplex 500,000 B each
    direction host 99.815 kB/s (aggregate 199.629 kB/s), device 99.98 kB/s
    per direction; round-trip latency min 0.8414 / mean 0.9732 / median
    0.9549 / p95 1.0551 / max 1.8842 ms; warm-up 50k full-duplex/sink/source
    passed; all counters 0. `benchmark-20261224-191725.json`: independent
    full-duplex **1,000,000 B each direction** verified host 99.825 kB/s
    (aggregate 199.649 kB/s), device 99.98 kB/s, counters 0. Only the
    saved records above are cited as evidence (no unrecorded repeat-run
    numbers are claimed).
    `benchmark-20261224-185046.json`: T30 one-way tx/rx 500k + latency
    (mean 0.917 ms). The harness `status: measured_failed` reflects only
    the strict decimal 100.0 kB/s host-side target (host overhead gives
    ~99.8 kB/s); every transfer verifies and the device runs at ~99.98-100.14
    kB/s line rate.
  - **ECHO `duplex` clock-drift caveat (B15):** explicit ECHO loopback is
    verified with zero counters through 300,000 B (16k/32k/100k/250k/300k).
    Above ~300k the 2560 peer's 255+255 B rings overflow due to a measured
    ~0.15-0.17% clock-rate mismatch (16U2 TX ~100.145 kB/s vs 2560 TX
    ~100.000 kB/s by 2560 `micros()`): 350k loses 70 B, 400k 149 B, 500k
    ~325 B linearly after ~3.06 s; the host receives every byte the 2560
    echoed. This is not a 16U2 loss; the fixed 1 Mbaud bridge cannot
    lockstep board clocks. Use `duplex-independent` for sustained
    full-duplex evidence.
  - **E07 PASS (bootloader pass-through):** repeated 115200 avrdude
    `-c wiring` uploads verified (8130/9128/9694/9920/10500/10934/1826/1816
    B); 57600 and 250000 pass-through bidirectional echo verified with
    temporary 2560 echo sketches; 1200-baud touch deassert path stays probe
    (PING works, continuous 2560 uptime) while DTR assert enters bootloader
    at 115200 and resets the 2560 (no PONG), followed by verified upload;
    5 s idle timeout observed (after 5.5 s idle, 57600 echo stops; fresh
    upload re-arms); virtual/OpenOCD-style 460800/1M/2M and non-8N1
    57600-even with DTR toggles stayed probe with continuous 2560 uptime
    and no reset; T31 sketch restored/verified (10934 B) and post-test 100k
    independent full-duplex verified. OpenOCD binary itself was not
    physically run (virtual-coding safety exercised via pyserial equivalent);
    other whitelisted bauds (9600/19200/38400/230400) share the tested path.
  - **DFU/recovery baseline:** EFUSE `0xF4` (HWBE programmed) read; ISP
    reset -> stock DFU `03EB:2FEF`; power cycle -> custom application
    `2341:0042` (historical T30 image enumerated as `MSP430Prog USB Bridge`;
    current default enumerates as `ATmega16U2` / `ATmega16U2 USB Bridge`);
    custom app flashed/readback verified repeatedly. `dfu-programmer` is not
    installed on the bench host, so the DFU-flash tool path itself was not
    exercised; stock restore from backup was not recorded.
  - **Remaining partial/open hardware items (honest):** E01 physical
    board-revision/resonator marking not recorded; E02 scope-level P0
    register stress (SET_ADDRESS abort, halt queue, bus-reset race) not run;
    E03 controlled hardware saturation / `SERIAL_STATE` driver check not
    run (overflow behavior software-tested/observed indirectly); E04
    external/WDT reset formal check open (EFUSE/HWBE/stock DFU/reset-power-
    cycle path observed); E05 temperature/second board/resonator tolerance
    open (ceramic resonator ±0.25% caveat); D06 bootloader pass-through is
    functionally validated (E07) but has no throughput table. See
    `AUDIT_CHECKLIST.md` section 4 and
    `docs/hardware/bench-2026-12-24/README.md`.
- Benchmark harness: `host/benchmark_bridge.py` plus the reference 2560
  sketch `host/bench_2560/bench_2560.ino` implement the D06/B08 recording
  workflow and host-only self-check/template. Usage: `python
  host/benchmark_bridge.py self-check` / `template` (host-only, not
  evidence) and `python host/benchmark_bridge.py run --port COMx ...`
  against the sketch for measured records; see `host/README.md` for exact
  invocation and required board/host/driver metadata. Modes: `tx`, `rx`,
  `duplex-independent` (independent `DUPLEX` peer streams, default `all`
  runs tx/rx/duplex-independent/latency) and explicit-only ECHO `duplex`
  (B15 caveat above) plus `latency`. Final records and reproduction commands:
  `docs/hardware/bench-2026-12-24/README.md`.
- Decision notes integrated into the firmware docs:
  `docs/ring_repartition_evaluation.md` (keep 128+128 rings; E06/T31
  sustained 500k/1M zero-loss results show no ring-capacity bottleneck),
  `docs/endpoint_dpram_evaluation.md` (keep 160/176 single-bank layout;
  symmetric traffic and 176 B DPRAM make both-bulk ping-pong impossible;
  B09 closed/not applicable), `docs/flow_control_and_usb_interrupt_evaluation.md`
  (B10 2560-side flow control deferred/out of repo scope pending owner
  approval; B11 polled USB kept given ~0.97 ms latency and near-line-rate
  verified transfers), `docs/suspend_and_hwb_policy.md` (A19/E08 accepted
  non-compliant USB suspend; A18 HWB/PD7 reset truth with EFUSE `0xF4`
  observed, external/WDT formal check still open).
- MSP430Prog's ATmega2560 firmware (downstream consumer, separate
  repository) defaults to its stock-16U2 profile `mega2560_stock` at 460800
  baud; the matching profile for this custom 1 Mbaud bridge is
  `mega2560_custom`, which passes `-DMSP430PROG_HOST_BAUD=1000000UL`
  (`MSP430PROG_HOST_BAUD_CUSTOM`). Only those two rates are supported;
  2 Mbaud and other rates are rejected at compile time. That macro and its
  env/profile choices are owned by the downstream MSP430Prog 2560 firmware,
  not part of this bridge's `BRIDGE_*` namespace. (The custom bridge ignores
  host virtual CDC line coding, so 460800 can still open the bridge.)

## Structural limitations (summary; details in `BRIDGE_FIRMWARE.md` section 10)

- **S01:** 2 Mbaud continuous full-duplex is out of scope (see Link contract
  above); it is not a selectable option and the firmware rejects the link
  constant at compile time.
- **S02:** 512 B SRAM / 176 B USB DPRAM ceilings prevent larger rings or
  double-banked 64 B bulk endpoints; current 128+128 B rings and 160/176 B
  endpoint layout are kept (revalidated by E06/T31).
- **S03:** USB full-speed 1 ms scheduling/host dependency: one 64 B bulk
  packet per frame is only 64 kB/s, below the 100 kB/s target; the host must
  schedule multiple transactions per frame and record OS/driver/USB
  scheduling metadata. Final hardware records (Windows 10 22H2 build 19045
  xHCI usbser.sys)
  achieved ~99.8 kB/s host-side each direction with zero counters; the
  64 B/frame limit remains an analytical model.
- **S04:** No hardware RTS/CTS wiring between the 16U2 and 2560; 2560->PC
  overflow is a deterministic drop/`OverRun`/RX-flush event, PC->2560 keeps
  lossless USB NAK backpressure; 2560-side protocol flow control (B10) is a
  separately authorized MSP430Prog task, deferred/out of repo scope.
- **S05:** No DMA and a 16 MHz CPU are the fundamental throughput ceiling.
- **S06:** The Mega 2560 uses a 16 MHz ceramic resonator
  (CSTCE16M0V53-R0), not a quartz crystal; the manual's ±0.25% crystal
  requirement caveat remains an open hardware-dependent check (E05;
  temperature/second board not tested).
- **S07:** No USB host/OTG, no alternate USB personality, single CDC
  function; hosting the target MSP430 USB BSL remains out of scope.
- **S08:** USB suspend behavior is accepted as non-compliant for this
  bus-powered bridge (`SUSPI`/`WAKEUPI` acknowledged and ignored, clock/PLL
  kept running, no sleep, no remote wakeup); there is no per-board fixed
  serial string (`iSerialNumber=0`).

## Layout

```
firmware/        ATmega16U2 USB CDC <-> USART1 bridge source, Makefile, size guard
                 (board_profile.h defaults, fw_config.h checks, profiles/
                 build-time USB identity profiles; output build/atmega16u2_bridge.hex)
host-tests/      native tests for portable logic (test_usb_cdc.c), bounded AVR
                 HAL simulation tests (test_avr_hal.c + avr_sim.c/stubs) and
                 static descriptor check (test_descriptors_static.py)
host/            update16u2.py (AVRISP mkII/avrdude + DFU), benchmark_bridge.py,
                 bench_2560/bench_2560.ino, and their tests
docs/            flashing/recovery bench guides (updating-16u2.md,
                 hardware/atmega16u2_reflash.md), bench records and summary
                 (hardware/bench-2026-12-24/README.md) and T20/T21/T22
                 decision notes
BRIDGE_FIRMWARE.md  firmware design, USB descriptor, protocol, mode-selector,
                 memory/performance and structural-limitation reference
HANDOFF.md       project state, workstreams and next steps
```

## Documentation

- `BRIDGE_FIRMWARE.md`: firmware architecture, link contract, descriptors,
  protocol, mode rules, memory/performance data, building/testing, flashing
  and structural limitations S01-S08.
- `docs/hardware/bench-2026-12-24/README.md`: summary/table of the final
  hardware bench records (T30 16U2 + T31 2560 peer), caveats and reproduction
  commands.
- `docs/updating-16u2.md`: bench guide for `host/update16u2.py`
  (backup/flash/verify/restore/fuses/DFU).
- `docs/hardware/atmega16u2_reflash.md`: flashing, enumeration, probe-mode,
  bootloader pass-through and recovery bench checklist.
- `host/README.md`: update-tool reference and benchmark harness usage,
  template/self-check honesty rules, measured records and remaining
  hardware-check status.
- `docs/ring_repartition_evaluation.md`,
  `docs/endpoint_dpram_evaluation.md`,
  `docs/flow_control_and_usb_interrupt_evaluation.md`,
  `docs/suspend_and_hwb_policy.md`: accepted T20/T21/T22 decision notes with
  triggers for revisiting structural limits.
