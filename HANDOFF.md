# HANDOFF / orchestration state

## Objective

A standalone, reusable, high-performance ATmega16U2 USB<->UART bridge
firmware project (outside MSP430Prog) so a Mega 2560 (and other 16U2 boards
via build-time board profiles) can run the internal 16U2<->host-MCU UART
link at a **fixed exact 1,000,000 baud 8N1 full-duplex** rate, with clean USB
CDC descriptors, a separate bootloader/upload pass-through mode, DFU/ICSP
update tooling, native host/HAL tests, a reproducible benchmark harness and
honest documentation.

The locked link contract is fixed 1 Mbaud 8N1 full duplex (16U2 `U2X=0,
UBRR=0`; 2560 `U2X0=1, UBRR0=1`), target 100 kB/s each direction / 200 kB/s
aggregate. CDC line coding is virtual metadata only. **2 Mbaud is out of
scope and is not a selectable option** (structural reasons in
`BRIDGE_FIRMWARE.md` section 1/10 and `README.md`).

## User decisions

- The 16U2 can be flashed with an AVRISP mkII on the 6-pin ICSP1 header;
  programming/recovery is not a blocker (DFU path also documented).
- The 16U2 bridge firmware must be a separate project, not embedded in the
  MSP430Prog repository (MSP430Prog keeps only its 2560-side configuration
  and pointers to this project).
- Locked fixed 1 Mbaud 8N1 full-duplex link; 2 Mbaud claims/options removed
  or marked out of scope. Bootloader pass-through remains a separate legacy
  compatibility path with its own baud whitelist.
- Descriptor identity: `iSerialNumber=0`, no serial string; neutral default
  manufacturer/product strings `ATmega16U2` / `ATmega16U2 USB Bridge`;
  build-time identity profiles `USB_PROFILE=msp430prog` (legacy `MSP430Prog` /
  `MSP430Prog USB Bridge`) and `USB_PROFILE=atmegaprog` (`ATmegaProg` /
  `ATmegaProg USB Bridge`), no runtime selection; VID/PID `0x2341:0x0042`,
  bcdDevice `0x0100` and interface protocol `0x01` kept as documented
  compatibility defaults (risk documented; overridable via
  `board_profile.h`/build flags).
- USB suspend: accepted non-compliant behavior for this bus-powered bridge
  (T22/A19/E08 decision; `docs/suspend_and_hwb_policy.md`). No suspend
  implementation unless the owner authorizes a separate bounded task.
- HWB/PD7: reset sampling cannot be changed by firmware; external reset DFU
  entry is the expected manual/schematic model. Effective bench facts
  (2026-12-24): EFUSE `0xF4` (HWBE programmed) read; ISP reset -> stock DFU
  `03EB:2FEF`; power cycle -> custom application `2341:0042`. External/WDT
  reset formal check remains open (E04); do not unprogram HWBE.
- Only DeepSeek subagents via Singularity (`gateway/singularity-deepseek-flash`)
  are used; the primary agent orchestrates. Per `DEEPSEEK_DISPATCH_PLAN.md`,
  A-D `OK` is the terminal acceptance for each slice and the final audit;
  there is no A-G handover.

## Hardware facts / verified references

- ATmega16U2: 16 KiB flash (12 KiB application limit with the stock 4 KiB DFU
  bootloader at 0x3000-0x3FFF), 512 B SRAM, 176 B USB DPRAM, USB 2.0
  full-speed device-only controller, **16 MHz ceramic resonator** Y2
  `CSTCE16M0V53-R0` (not a quartz crystal; Mega 2560 Rev3 schematic).
  UART1 (PD2/PD3) <-> ATmega2560 USART0 (PE0/PE1).
- Exact 16 MHz UART rates: 1,000,000 (16U2 `U2X=0, UBRR=0`; 2560
  `U2X0=1, UBRR0=1`), both 0% error. 2,000,000 (`U2X=1, UBRR=0`) is exact
  in UART hardware but structurally not sustainable full-duplex and is not a
  supported bridge rate. Stock Arduino 16U2 firmware takes baud from the
  host CDC `SET_LINE_CODING`; 460800 rounds to 500 kbaud on both ends.
- ICSP1 6-pin header near the USB connector (MISO2 PB3, +5V, SCK2 PB1,
  MOSI2 PB2, RESET2 RESET, GND); factory DFU bootloader enumerates as
  `03EB:2FEF`. **Bench-read stock fuses (2026-12-24): LFUSE `0xFF`,
  HFUSE `0xD9`, EFUSE `0xF4` (HWBE programmed, bit 3 = 0), LOCK `0xFF`.**
  Backup is under `backups\16u2-backup-20261224-143702\` (gitignored;
  flash SHA-256 `1850cf5e…`); the stock 4 KiB DFU bootloader is preserved
  (`0x3000-0x3FFF`, SHA-256
  `e441d3c0dd295997e75dc11bafdad061bc22281a143aa086fb6df6a587b6aa06`);
  custom application images were flashed and readback-verified repeatedly.
  ISP reset -> DFU `03EB:2FEF`; power cycle -> custom app `2341:0042`
  (historical T30 image enumerated as `MSP430Prog USB Bridge`; current default
  strings are neutral `ATmega16U2` / `ATmega16U2 USB Bridge`, and
  `USB_PROFILE=msp430prog` rebuilds the legacy image byte-for-byte, SHA-256
  `6a2f339f…`). HWB/PD7 is an input sampled at the reset rising
  edge; Port D is tri-stated during reset and RN3D pulls PD7 low, so firmware
  cannot hold HWB high through a reset. PD7 also drives C7/RESET-EN to the
  2560 RESET after reset.
- 16U2 cannot be a USB host (no OTG/host mode); target USB BSL host paths
  live in MSP430Prog workstreams (`usb-bsl`).

## Workstreams

| WS | Scope | Status |
|----|-------|--------|
| WS0 | Seed firmware prototype built in MSP430Prog worktree | done (`915b7b3`, `477befc`) |
| WS1 | Import prototype; refactor to board-profile defaults and fixed 1 Mbaud contract; P0 correctness/protocol/perf fixes | done through accepted Stage 1-5 slices T01-T29 + hardware-found T26-T31 (`DEEPSEEK_DISPATCH_PLAN.md`, `AUDIT_CHECKLIST.md`) |
| WS2 | Build + flash/update tooling (avrdude/AVRISP mkII, DFU, manifest, recovery) | done (`c3c1aad`, merged `5ed74e7`); **266 Python tests** total (206 updater/host tool tests + 60 benchmark-harness tests); `update16u2.py self-test` 12/12; `benchmark_bridge.py self-check` 8/8; backed up/flashed/readback-verified on the bench 2026-12-24 |
| WS3 | Benchmarks + decision notes (rings, endpoints/DPRAM, flow control, suspend/HWB) | harness/sketch/decision notes done (T18-T22); **hardware benchmark validated (E06 closed)**: T30 16U2 + T31 independent-full-duplex 2560 peer, final records in `docs/hardware/bench-2026-12-24/` (summary `README.md`); ECHO B15 clock-drift limitation documented |
| WS4 | Docs sweep (T23), hardware validation (T24/T30/T31), final docs sync (T32), final comprehensive audit (T33), USB identity rebrand (T34) and neutral macro namespace cleanup (T35) | T23 accepted; T30/T31 hardware fixes accepted (A-D OK); E06/E07 closed; T32 final docs/status/bench-log sync delivered; T33 final comprehensive A-D re-audit **ACCEPTED (A-D OK)** on canonical tracked diff `398203baa460e70d56cdadc34bf2a77978ca4586` (post-audit status closeout); T34 neutral default `ATmega16U2` identity + `USB_PROFILE` profiles + `atmega16u2_bridge` artifact **ACCEPTED (A-D OK; tracked diff `08c2f17d…`), flashed/readback-verified and enumerated on Windows as `ATmega16U2 USB Bridge`, post-rebrand 500k independent full-duplex smoke verified zero counters (`benchmark-20261224-222956.json`)** (default/profile builds 7642/393, legacy profile image SHA-256 `6a2f339f…` matches T30); T35 neutral `BRIDGE_*` macro namespace + seed-attribution comment cleanup **ACCEPTED (A-D OK; tracked diff `49c71052…`)** with byte-identical default `7248f3aa…`, `msp430prog` `6a2f339f…`, `atmegaprog` `91678459…`; 7642/393, 15200/0, 3986/0, 266 Python OK, self-check 8/8; no reflash needed |

Current verified baseline (T30 16U2 + T31 2560 peer; T34 rebrand keeps the
same sizes and changes only descriptor string bytes/default identity; T35
renames the internal macro namespace `MSP430PROG_*` -> neutral `BRIDGE_*`
and neutralizes seed attribution comments with byte-identical binaries, so
the legacy MSP430Prog USB identity is only a build-time
`USB_PROFILE=msp430prog` profile, not the default):
default firmware build (`firmware/build/atmega16u2_bridge.hex`)
flash **7642/12288 B** application limit (16384 total; `.text` ends 0x1DDA),
static RAM **393/400 B** guard limit (512 total; 7 B under guard; 119 B raw
stack headroom); LTO=0 8170/393, non-default `BRIDGE_IN_FLUSH_MS=2` 7816/393;
descriptor static check OK (device 18 B, config 67 B, 2 interfaces, 3
strings, no serial, DPRAM 160/176 B); host portable tests **15200/0**, AVR
HAL simulation tests **3986/0**; Python host tests **266 OK**; T30 16U2
image and T31 2560 sketch (`F124FEB1…`, 10934/1792) flashed/readback-verified.
Hardware results: `benchmark-20261224-191634.json` `all_verified=true`
(tx/rx 500k verified; independent full-duplex 500k each way host 99.815 /
aggregate 199.629 / device 99.98 kB/s; latency mean 0.973 ms; counters 0);
`benchmark-20261224-191725.json` independent full-duplex 1,000,000 B each
way verified host 99.825 / aggregate 199.649 / device 99.98 kB/s, counters
0; harness `measured_failed` is only the strict decimal 100.0 host target.
E07 pass-through PASS (uploads/57600/250000 echo/1200 touch/5 s timeout/
virtual-coding safety). Remaining partial/open items: E01 marking,
E02 register stress, E03 controlled saturation/SERIAL_STATE, E04 external/
WDT formal reset check, E05 temperature/second board; D06 pass-through
throughput table absent (functional E07 validation only). `git diff --check`
clean.

## Next steps

1. **T34 accepted and hardware-verified:** neutral default USB identity
   (`ATmega16U2` / `ATmega16U2 USB Bridge`), build-time
   `USB_PROFILE=msp430prog` / `USB_PROFILE=atmegaprog` profiles, and artifact
   rename to `firmware/build/atmega16u2_bridge.hex` passed A-D audit `OK`
   (tracked diff `08c2f17d…`), flashed/readback-verified (hex SHA `7248f3aa…`),
   enumerated on Windows COM13 as `ATmega16U2 USB Bridge`, and smoke-tested
   (500k independent full-duplex verified zero counters,
   `benchmark-20261224-222956.json`). T33 final comprehensive DeepSeek A-D
   re-audit was accepted (A-D `OK`) on the previous candidate; the repository
   is standalone (gitignored build/backup artefacts excluded from version
   control) and ready for commit/push of the branding update.
2. **T35 accepted and byte-identical:** internal macro namespace renamed
   `MSP430PROG_*` -> neutral `BRIDGE_*` across firmware/tests/tools/profiles
   and active docs, `"Part of MSP430Prog"` attribution comments neutralized,
   and historical raw bench records left untouched (bench summary notes the
   historical `MSP430PROG_IN_FLUSH_MS` name and updated harness hash); A-D
   audit `OK` on tracked diff `49c71052…`. Default/profile firmware binaries
   are byte-identical (hex SHA-256 `7248f3aa…` / `6a2f339f…` / `91678459…`),
   so no reflash or power-cycle is needed; repository ready for owner
   commit/push.
3. Optional residual bench checks only if a future bench session is
   available (honestly not required for the validated 1 Mbaud contract):
   E01 physical marking record, E02 scope-level register stress, E03
   controlled saturation/`SERIAL_STATE` driver check, E04 formal
   external/WDT reset, E05 temperature/second board, D06 pass-through
   throughput table.
4. Optional only if owner-authorised and future evidence triggers them:
   2560-side protocol flow control (B10, separate MSP430Prog repository
   task; harness intentionally rejects non-1M pass-through measurements),
   ring repartition (B05) / endpoint DPRAM change (B09) / USB interrupt/SOF
   (B11) per the triggers in the T20/T21 decision notes, or a bounded USB
   suspend implementation. Do not change accepted T01-T31 structure without
   measured justification and owner approval.
