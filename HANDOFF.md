# HANDOFF / orchestration state

## Objective

A standalone, reusable, high-performance ATmega16U2 USB<->UART bridge
firmware project (outside MSP430Prog) so a Mega 2560 (and other 16U2 boards)
can run the internal 16U2<->host-MCU UART link at a fixed exact rate
(default 1 Mbaud, 2 Mbaud option), with clean USB CDC descriptors, a
bootloader/upload passthrough mode, DFU/ICSP update tooling, native host
tests, benchmark evidence and docs.

## User decisions

- The 16U2 can be flashed with an AVRISP mkII on the 6-pin ICSP header;
  programming/recovery is not a blocker.
- The 16U2 bridge firmware must be a separate project, not embedded in the
  MSP430Prog repository (MSP430Prog keeps only its 2560-side configuration
  and pointers to this project).
- Only DeepSeek subagents via Singularity (`gateway/singularity-deepseek-flash`)
  are used; the primary agent orchestrates.

## Hardware facts / verified references

- ATmega16U2: 16 KB flash, 512 B SRAM, USB 2.0 full-speed device-only
  controller, 16 MHz crystal. UART1 (PD2/PD3) <-> ATmega2560 USART0 (PE0/PE1).
- Exact 16 MHz UART rates: 1,000,000 (U2X=1,UBRR=1 or U2X=0,UBRR=0);
  2,000,000 (U2X=1,UBRR=0). Stock Arduino 16U2 firmware takes baud from the
  host CDC SET_LINE_CODING; 460800 rounds to 500 kbaud on both ends.
- 16U2 6-pin ICSP header near USB connector; factory DFU bootloader.
- 16U2 cannot be a USB host (no OTG/host mode); target USB BSL host paths
  live in MSP430Prog workstreams (`usb-bsl`).

## Workstreams

| WS | Scope | Status |
|----|-------|--------|
| WS0 | Seed firmware prototype built in MSP430Prog worktree `atmega16u2` | done (`915b7b3`, `477befc`) |
| WS1 | Import prototype here; refactor to board profiles; finalize firmware | done (`4e87df3`); future board-profile extensions pending |
| WS2 | Build + flash/update tooling (avrdude/AVRISP mkII, DFU, manifest, recovery) | done (`c3c1aad`, merged `5ed74e7`; 206 tests + 12/12 self-test) |
| WS3 | Benchmarks (stock vs custom throughput/latency) + fast 2560-side UART driver notes | pending |
| WS4 | Docs, hardware notes, independent audits via DeepSeek subagents | pending |

## Next steps

1. When the MSP430Prog `atmega16u2` subagent completes: review its result,
   copy `atmega16u2/` (firmware + host tests + docs) into this repository as
   the seed commit, and remove the worktree from MSP430Prog (keeping only the
   2560-side `MSP430PROG_HOST_BAUD` default and a pointer in its docs).
2. Launch DeepSeek workstreams in worktrees of this repository for WS2
   (updater/DFU/manifest tooling, tested with fakes and avrdude dry runs) and
   WS3 (benchmark harness for 2560 loopback + host measurement).
3. Run independent audit rounds (code/host-tests/docs/hardware) and fix
   findings.
4. Hardware bring-up: flash via AVRISP mkII, verify probe link at 1 Mbaud,
   Arduino upload passthrough, DFU recovery; record measurements.
