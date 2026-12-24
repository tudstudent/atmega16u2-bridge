# B05 / T20 — Ring Repartition and Full-Capacity Evaluation

Status: **decision note (T20); no production ring-code change**. T23/T32
integrated the relevant parts into `BRIDGE_FIRMWARE.md`/`README.md`. Final
hardware evidence (E06/T31, 2026-12-24: 500k one-way/full-duplex and 1M
independent full-duplex verified with zero loss/counters on 128+128 rings)
shows no ring-capacity bottleneck; the decision to keep the current layout
stands (B05 closed/revalidated). Surviving triggers remain only for future
measured evidence.

## Decision

Keep the current production ring layout unchanged:

- RX ring `MSP430PROG_RX_RING_SIZE = 128` (127 usable bytes = 1.27 ms at
  1 Mbaud 8N1).
- TX ring `MSP430PROG_TX_RING_SIZE = 128` (127 usable bytes = 1.27 ms at
  1 Mbaud 8N1).
- Power-of-two sizes, single-byte wrapped `head`/`tail`, one reserved slot,
  mask-based indexing, and the specialized T14 RX ISR.

No ring repartition is implemented in T20. The available evidence at T20
(T14/T15 cycle analysis and the accepted host/HAL tests; T18 harness not yet
run on hardware) did not show an RX overflow bottleneck that would justify
the RAM/ISR/interrupt-ordering and TX-throughput risk of a 192 RX + 64 TX
full-capacity redesign. Subsequent bench work (T29/T30) found the remaining
full-duplex loss was CPU hot-path margin, not ring capacity: after T30 the
final E06/T31 records (`benchmark-20261224-191634.json`,
`benchmark-20261224-191725.json`; summary
[`hardware/bench-2026-12-24/README.md`](hardware/bench-2026-12-24/README.md))
verify 500k one-way/full-duplex and 1,000,000 B each-direction independent
full-duplex with zero overflow/loss/counters, so B05's measured-RX-overflow
trigger was not met and no repartition is justified. The 128+128 layout is
kept.

## Measured/compiled state (final T30/T31 baseline; T20 snapshot in parentheses)

| Item | Final value | Source |
| --- | --- | --- |
| Firmware size | **7642 B flash / 393 B static RAM** (T20 snapshot: 7428/392) | `make -C firmware TOOLCHAIN_DIR=<path-to-platformio-toolchain-atmelavr>/bin size` |
| RAM guard | 393 / 400 B policy limit; **7 B under guard** (T20: 8 B) | `firmware/tools/check_size.py` |
| Raw SRAM stack headroom | 512 - 393 = **119 B** (T20: 120 B) | `check_size.py` / ELF `.bss` |
| Main-chain stack bound | **~38 B** (main 0 B frame; `service_ep0` 18 pushes + 16 B locals + return address = 36 B, plus leaf call = 38 B) | LTO disassembly per `BRIDGE_FIRMWARE.md` section 6 |
| Worst interrupt preemption | **7 B** (naked RX ISR 5 saved bytes + 2-byte return; naked TX ISR 4 + 2 = 6 B; Timer0 7 B) | T30 final disassembly per `BRIDGE_FIRMWARE.md` section 6 |
| Worst-case stack footprint | **~45 B** (38 + 7), leaving ~74 B of the 119 B raw headroom; at the 400 B guard limit ~67 B remains | static bound from disassembly, not a hardware stack watermark |
| Host portable tests | **15200 checks, 0 failures** (T20: 9464) | `make -C host-tests check` |
| AVR HAL simulation tests | **3986 checks, 0 failures** (T20: 3404) | `make -C host-tests check` |
| Static descriptor check | OK (device 18 B, config 67 B, DPRAM 160/176 B) | `make -C host-tests static` |
| Host Python tests | **266 tests OK** (206 update16u2 + 60 benchmark; T20: 251) | `python -m unittest discover -s host/tests -p "test_*.py"` |
| T14 RX ISR | **58 cycles/byte** (11 prologue + 25 body + 15 epilogue inside vector + 7 hardware/JMP); 36% of the 160 cycles/byte available at 1 Mbaud | `avr_uart.c` comment and disassembly |
| T15/T30 bulk inner loop | T15: 10 cycles/byte; **T30: 4.625 cycles/byte** (8-byte unrolled AVR copies; EP2/EP3 pair 1489 -> 738 cycles) | T30 accepted record; `BRIDGE_FIRMWARE.md` |
| T19 coherent timing / latency | Present and host/HAL tested; final E06 hardware RTT min 0.8414 / mean 0.9732 / median 0.9549 / p95 1.0551 / max 1.8842 ms | `benchmark-20261224-191634.json`; T30-only mean 0.917 ms (`185046`) |

Static RAM breakdown (from the final T30 map/firmware docs):

| Component | Bytes |
| --- | ---: |
| `s_rx_storage` (128) + `s_tx_storage` (128) | 256 |
| `s_rx_ring` (6) + `s_tx_ring` (6): 2-byte `buf` pointer + `head` + `tail` + `overflow` + `mask` each | 12 |
| `g_usb` (`usb_cdc_t` + `mode_sel_t`, incl. T29 `halt_dirty`) | 98 |
| Other statics (main state, USB HAL state, UART flags/latches) | 27 |
| **Total** | **393** |

## Options evaluated

All rates assume the fixed 1 Mbaud 8N1 link: 10 us/byte, 100,000 B/s, and
160 CPU cycles/byte at 16 MHz.

| Option | Storage / headers | Usable RX / TX | RX / TX absorb window at 1 Mbaud | Static RAM / guard | Assessment |
| --- | --- | --- | --- | --- | --- |
| **Current: 128 RX + 128 TX** | 256 B / 12 B | 127 B / 127 B | 1.27 ms / 1.27 ms | 392 B at T20 / **393 B final**; 7 B under 400; 119 B raw stack | Meets guard and stack; T14/T15/T19 intact; E06/T31 verified 500k/1M zero loss. Keep. |
| **Proposed: 192 RX + 64 TX, full capacity** | 256 B / >=12 B (full/non-power-of-two state adds header bytes) | 192 B / 64 B | 1.92 ms / 0.64 ms | ~392-394+ B at T20 (~393-395+ B final; 6-8 B guard at best; 16-bit indices ~397 B, 3 B guard); raw stack ~116-120 B | RX +0.65 ms (+51% window) but TX -0.63 ms (-50%), and requires non-power-of-two/full-capacity redesign. Not justified (no overflow in E06). |
| **192 RX + 128 TX** (or 256 RX + 64 TX) | 320 B storage (+64 B) | 192 / 127 (or 255 / 63) | 1.92 / 1.27 ms | 392 + 64 = **456 B** at T20 (457 B final), 57 B over the 400 guard; raw stack only 55 B with ~45 B worst-case estimate (~10 B margin) | Rejected: violates guard and leaves effectively no stack safety margin; header growth makes it worse. 64 TX one-slot is also unusable (see below). |
| **256 RX + 128 TX** | 384 B storage (+128 B) | 255 / 127 | 2.55 ms / 1.27 ms | 392 + 128 = **520 B** at T20 (521 B final) **> 512 B SRAM** | Impossible on the ATmega16U2. |
| **128 RX + 128 TX full-capacity** (power-of-two) | 256 B | 128 / 128 | 1.28 ms / 1.28 ms | 393 B (header may stay 6 B if counters are free-running; T20: 392 B) | Only +1 byte (+0.01 ms, +0.8%) per ring; not worth breaking the simple wrapped-index/mask design, T14 ISR asm/proof and T15/T19/HAL test assumptions. |
| **128 RX + 64 TX** | 192 B storage (-64 B) | 127 / 63 one-slot (unusable for 64 B OUT) or 64 full-capacity | 1.27 ms / 0.64 ms | ~328 B (T20) / ~329 B final; 71 B under guard | Frees RAM but does not increase the 1.27 ms RX window; one-slot 63 B TX cannot accept a 64 B packet; not a B05 solution. |

### Why 192 RX + 64 TX is not a low-risk same-budget edit

1. **64 B TX ring is only usable at full capacity.** `usb_cdc_out_plan()`
   accepts a bulk OUT packet only when `ring_free(tx) >= packet_len`
   (`firmware/src/usb_cdc_proto.c:777-793`). A 64-byte buffer with the current
   one-reserved-slot design has `ring_free` = 63 maximum, so every 64-byte
   PC->2560 packet would remain in backpressure forever. Full-capacity TX is
   mandatory for this partition.
2. **Full-capacity 64 B TX changes the refill behaviour.** With 64 usable
   bytes, the ring can hold exactly one 64-byte packet and only becomes
   acceptable again when it is completely empty (`ring_free == 64`). At
   1 Mbaud the UART drains 64 B in 0.64 ms, but any USB/loop delay before
   the next 64 B packet is accepted forms a refill bubble; the current 127 B
   ring can hold a full packet plus 63 B and refill after only ~10 us of
   draining. Final E06/T31 records validate PC->2560 sustained ~99.8 host /
   100.14 device kB/s and full-duplex latency mean 0.973 ms with the
   current 127 B ring; a 64 B TX-ring alternative would have to be
   re-measured against that baseline, so this throughput risk cannot be
   cleared by assumption.
3. **192 is not a power of two and does not fit the byte-indexed
   reserved-slot model.**
   - `fw_config.h:42-69` currently requires both sizes to be powers of two
     `2..128` and rejects larger/non-power-of-two sizes at compile time.
   - With wrapped byte indices `0..191`, `head == tail` is ambiguous between
     empty and 192 bytes full. Distinguishing full requires extra shared
     state (e.g. a `full` flag) or wider/duplicate indices. A `full` flag
     would add header bytes, require ordering rules between the RX ISR
     producer and main consumer (and TX ISR consumer/main producer), and
     breaks every current `head != tail` non-empty test
     (`avr_uart.c:183` `uart_tx_kick()`, `avr_usb.c:613` EP3 service gate,
     `ring_flush()`/`ring_take_overflow()`/`ring_count()`/`ring_free()` and
     their host/HAL tests). `ring_flush()` currently writes only `tail` from
     main with no critical section; a shared full flag would need an
     interrupt-safe protocol against the RX ISR.
   - A safer alternative, monotonic 8-bit counters with `index = count mod
     192`, does not work directly for 192 because 256 is not a multiple of
     192: after 256 pushes the modulo-256 counter no longer determines the
     modulo-192 storage index. A separate index/phase field or modulo
     arithmetic is required.
   - 16-bit head/tail indices avoid the ambiguity but add at least 4 bytes to
     the two rings (396 B static, only 4 B under the 400 guard) and 16-bit
     loads/stores are non-atomic on AVR: main/ISR accesses would need
     interrupt masking or retry protocols, adding stack/cycle cost and race
     risk.
4. **T14 RX ISR assumptions and cycle cost.**
   - The naked RX ISR hard-codes `s_rx_ring+2/+3/+4` for `head`/`tail`/
     `overflow` (pinned by `_Static_assert(offsetof(...))` in
     `avr_uart.c:38-45`) and single-byte `lds`/`sts`. A ring_t layout change
     or 16-bit indices breaks the assembly; the static assert catches the
     layout change but the ISR still needs rewriting.
   - The mask is compiled into the ISR as a literal `andi` and only handles
     powers of two `2..128` (`avr_uart.c:278-294`). 192 needs a compare/wrap
     branch or full-state logic in the hot path instead of one `andi`.
   - The current clean-byte path is 58 cycles/byte. Any non-power-of-two
     wrap and full-state check adds instructions to the clean path (at least
     a compare/conditional wrap and extra state access); a conservative
     static estimate is roughly +3 to +7 cycles/byte (about 61-65
     cycles/byte, ~38-41% of the 160-cycle budget) before a new
     hand-scheduled ISR is written and disassembled. That is not a measured
     figure, but it directly consumes main-loop/T15/USB headroom and
     invalidates the accepted T14 58-cycle proof until re-verified.
   - `bulk_ep2_to_tx_ring()` and `bulk_rx_ring_to_ep3()` use `mask`,
     `uint8_t` head/tail and the two-segment wrap split
     `first = (mask - index) + 1` (`avr_usb.c:435-501`). Non-power-of-two
     and full-capacity semantics require rewriting both bulk copies and
     their wrap/backpressure tests.
5. **T19 packetizer/tests and preservation risk.** `usb_cdc_in_plan()` uses
   `ring_count()` into a `uint8_t avail` (fits 192), but the 127-byte ring
   boundary, partial/ZLP timestamps, full-drop cases and HAL fill/wrap tests
   are written around the current 127-byte capacity (e.g.
   `test_avr_hal.c` fills 127 bytes and asserts `head/tail` modulo 128;
   `test_usb_cdc.c` checks 127 usable and wrapped head/tail). A size change
   forces broad test/oracle updates and gives a new packetizer boundary to
   qualify, with no hardware evidence yet that T19 timing/overflow behaviour
   needs it.

## What would justify implementing a repartition later

Implement a bounded 192 RX + 64 TX (or another measured partition) only if
future hardware evidence satisfies all of the following (final E06/T31
records showed zero overflow at 500k/1M full-duplex, so the current decision
is keep 128+128; B05 closed/revalidated):

1. **Observed RX overflow bottleneck:** On a real Mega 2560 bench with the
   fixed 1 Mbaud full-duplex link and normal host/USB scheduling, measured
   RX drops/OverRun events occur in probe-mode streaming/full-duplex. Future
   bench work must establish this with 16U2 `OverRun`/SERIAL_STATE evidence
   (USB analyzer or host driver counters; pyserial does not expose
   SERIAL_STATE), the 2560-side overflow/error counters and checksum/count
   failures from the T18/T31 harness, and/or bench instrumentation. The
   associated host-service / IN-token gap or ring-occupancy measurements
   show material gaps between **1.27 ms and 1.92 ms** (the range a 192 B RX
   ring would absorb), or repeated occupancy measurements show the 127 B
   ring is the limiting resource. If gaps exceed 1.92 ms, 192 B would not
   fix the loss; if drops are caused by a host that is not scheduling IN
   transfers, single-bank DPRAM, or the 2560 side, ring repartition is not
   the remedy.
2. **TX/duplex preservation evidence:** Bench measurements of PC->2560
   throughput, OUT backpressure/NAK behaviour, full-duplex throughput and
   latency with the candidate 64 B full-capacity TX ring show no regression
   against the locked 100 kB/s each-direction / 200 kB/s aggregate target and
   no framing/loss regression compared with the recorded E06 baseline
   (tx host 99.972/device 100.142 kB/s; independent duplex host 99.815 /
   aggregate 199.629 / device 99.98 kB/s; latency mean 0.973 ms); otherwise
   select a different partition (with measured justification) or address
   flow control in T21/B10 rather than shrinking TX.
3. **Cycle/CPU proof:** A rewritten RX ISR (and TX ISR/bulk copies) has a
   recorded disassembly cycle count and stack proof, with T14/T15/T16/T19
   behaviour and USB/main-loop headroom preserved. The 58 cycles/byte T14
   record must be replaced by a verified new figure, not assumed.
4. **Budget proof:** Final ELF static RAM <= 400 B guard, raw stack headroom
   still exceeds the derived worst-case stack + ISR preemption with a
   documented margin, and all host, HAL, static, firmware build/size and
   targeted full-capacity/non-power-of-two tests pass.
5. **If future evidence shows no overflow under realistic traffic** (or only
   under deliberate host stalls beyond any small ring), keep 128+128, record
   the decision in S02, and direct overflow-loss policy or pacing/flow-control
   work to T21 (B10) instead.

## Measurement status / honesty

- T18 (`host/benchmark_bridge.py`, 2560 sketch) exists; host-only tests pass
  (final 266 Python tests include 60 `test_benchmark_bridge.py` tests);
  `template` is `pending_hardware` and `self-check` is simulated, not
  evidence. Final hardware records now exist under
  `docs/hardware/bench-2026-12-24/` (summary `README.md`): T30 + T31
  `benchmark-20261224-191634.json` all_verified=true (tx/rx 500k verified;
  independent full-duplex 500k each way host 99.815/aggregate 199.629/device
  99.98 kB/s; latency mean 0.973 ms; all counters 0) and
  `benchmark-20261224-191725.json` independent full-duplex 1,000,000 B each
  way host 99.825/aggregate 199.649/device 99.98 kB/s, counters 0. The
  harness records 2560-side overflow/error counters and host
  count/checksum mismatches; the 16U2 `SERIAL_STATE.OverRun` bit requires a
  USB analyzer or host driver counters (not captured). These records show
  no RX overflow on the current rings.
- T14's 58 cycles/byte, T28's 62 cycles/byte TX ISR and T30's 4.625 cycles/
  byte unrolled copies are accepted disassembly/cycle-analysis figures, not
  oscilloscope/bench throughput measurements. E06/T31 records are the source
  for measured 1 Mbaud full-duplex performance; pass-through is functionally
  validated under E07 with no throughput table.
