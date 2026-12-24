# B10/B11 / T21 — 2560-Side Flow Control and USB Interrupt/SOF Evaluation

Status: **decision note (T21); no production firmware, host-tool or cross-repo
code change**. T23/T32 integrated the relevant parts into
`BRIDGE_FIRMWARE.md` and checklist items S04/S03. B10's 2560-side work is a
**deferred/out-of-repository-scope recommendation pending explicit owner
authorization**; final E06/T31 hardware records (2026-12-24: 500k one-way/
full-duplex and 1M independent full-duplex verified zero counters, host
~99.8/device ~99.98-100.14 kB/s, latency mean 0.973 ms) show no loss under
the tested host, so B10 is a future guarantee option rather than a current
loss fix. B11 is **deferred / keep polled**: the final bench evidence does
not show polled scheduling as the bottleneck. The 16U2 repository does not
own the MSP430Prog ATmega2560 firmware or its host protocol implementation.

## Part A — B10: 2560-side flow control / pacing

### Decision

Keep the 16U2 bridge unchanged and document its deterministic loss behavior
for the 2560->PC direction. Do **not** implement protocol pacing/credits in
the 16U2 in T21 and do **not** edit the MSP430Prog 2560 repository or host
tooling. Recommend a separately authorized MSP430Prog task for 2560-side
credit/ACK/window flow control (or application retransmission if measured
round-trip latency makes a lossless window unable to sustain 100 kB/s), to be
designed only with explicit owner authorization after E06 measurements
(now recorded: mean RTT 0.973 ms; no controlled stall/credit RTT). Bootloader pass-through must remain
a separate raw compatibility path; any probe-mode protocol change must not
inject framing/credits into bootloader pass-through or alter OpenOCD/TI FET
wire compatibility without version negotiation.

### Hardware wiring: no RTS/CTS available

Verified from the Mega 2560 Rev3 schematic and existing design record
(`BRIDGE_FIRMWARE.md:89-99`, `board_profile.h:44-67`):

* 16U2 USART1 uses PD2 (RXD1) / PD3 (TXD1) wired to ATmega2560 USART0
  PE1/PE0 (8N1, fixed 1 Mbaud in probe mode; `board_profile.h:69-85`).
* 16U2 PD7 is the DTR/HWB output, coupled through C7 (100 nF) and the
  RESET-EN jumper to the 2560 RESET pin; it is used for the bootloader
  auto-reset pulse and HWB sampling. It cannot be repurposed as a flow-control
  pin without breaking reset/bootloader behavior.
* 16U2 PD6/RTS is **not connected to the 2560** on the Mega 2560. There is no
  CTS input from the 2560 and no spare PCB trace between the two devices.
  Hardware RTS/CTS flow control is therefore unavailable without a board
  rework, which is out of scope.
* The board profile defines only DTR and the two LEDs; RTS is stored as CDC
  metadata and is not wired (`mode_sel.c:157-175`, `BRIDGE_FIRMWARE.md:328-362,
  755-756`).

Consequently, the 2560->PC direction has no hardware backpressure path to the
2560. Only software protocol behavior on the 2560/host side, host scheduling,
or the 16U2's finite buffers can manage it.

### Current overflow failure model (T02/T08/T19)

The current data path is documented in `BRIDGE_FIRMWARE.md:408-500` and
implemented in `avr_uart.c`, `avr_usb.c`, `usb_cdc_proto.c` and `main.c`.

#### 2560 -> PC (USART1 RX ring -> EP3 bulk IN)

* USART1 RX ISR pushes each received byte into the 128-byte RX ring
  (`MSP430PROG_RX_RING_SIZE=128`, 127 usable bytes = **1.27 ms** at
  1 Mbaud/100 kB/s). EP3 has one 64-byte IN bank (`EP3 64x1`), which the main
  loop fills when the bank is free (`TXINI`). If a packet is armed in EP3
  and the host stops taking IN transfers, the 16U2 can hold at most **127 B
  in the ring + 64 B in the EP3 bank = 191 B = 1.91 ms** of 2560->PC data
  before the first byte is dropped. If the host drains at 64 kB/s (one 64 B
  IN per 1 ms frame) while the link supplies 100 kB/s, the net fill is
  ~36 B/ms, so ~191 B lasts about 5.3 ms before continuous overflow. These
  are analytical bounds from buffer sizes, not measured bench results; the
  actual arming/refill state affects the exact instant.
* Host service at one 64 B packet per 1 ms frame is only **64 kB/s**, below
  the locked 100 kB/s direction target. Sustaining 1 Mbaud requires the host
  to schedule multiple bulk IN transactions per frame (average >= 1.5625
  packets/ms at 64 B). This host-scheduling dependency is recorded in
  host/README.md and BRIDGE_FIRMWARE.md; final E06 records on Windows 10
  22H2 build 19045 xHCI usbser.sys achieved ~99.8 kB/s host-side each
  direction with zero
  counters, while per-frame bulk transaction counts were not captured with
  a USB analyzer.
* On ring full, the RX ISR drops the incoming byte, saturates `overflow` at
  0xFF (A01/T02), and latches CDC `OverRun` (DOR1 hardware overrun maps to
  OverRun as well). The main loop sees the overflow event, reports
  `OverRun` through EP1 `SERIAL_STATE`, flushes the corrupt RX backlog and
  any pending EP3 IN bank, resets the bulk-IN packetizer (partial/ZLP state)
  and preserves the PC->2560 TX ring/EP2 backpressure (A10/T02). Bytes
  already dropped and the flushed backlog are lost; the byte stream is
  truncated from the host application's perspective.
* `SERIAL_STATE` is best-effort: EP1 notification is only sent when the host
  polls EP1, and many host drivers (including Windows `usbser.sys` per
  `BRIDGE_FIRMWARE.md:748-751`) ignore it. Recovery relies on the
  application/host protocol's framing, checksums, timeouts and/or port
  reopen (for example the TI FET framing/checksum path). There is no
  silent-corruption claim: overflow is a deterministic loss/flush event at
  the 16U2, reported as best-effort OverRun, and higher-layer integrity
  checks must detect/repair it.
* T19 (adaptive partial flush and deferred ZLP) changes short-packet/ZLP
  latency and framing: idle-gap partial flush ~36 us at 1 Mbaud (3 byte
  times rounded to Timer0 ticks), worst-case 1 ms, deferred ZLP grace 1 ms.
  It does not increase capacity: the ring remains 127 usable bytes and EP3
  remains one 64 B bank.

#### PC -> 2560 (EP2 bulk OUT -> TX ring -> USART1 TX)

* EP2 OUT has one 64-byte bank (`EP2 64x1`) and the TX ring has 127 usable
  bytes. `usb_cdc_out_plan()` accepts a packet only when TX ring free space
  is at least the packet length; otherwise the firmware leaves the EP2 bank
  occupied so the USB controller NAKs further OUT packets until USART1
  drains the ring (`avr_usb.c:534-579`, `usb_cdc_proto.c:777-793`). This is
  lossless backpressure: at most one 64 B accepted packet waits in the bank
  plus 127 B in the TX ring, and host retries are handled by USB NAKs. The
  TX ring's only producer is the main-context EP2 copy and the TX ISR only
  consumes it (T13/T15); TX overflow is structurally impossible in normal
  operation and is polled only as defense-in-depth (C08).
* If the 2560 is not consuming USART0 fast enough, overflow occurs on the
  2560 side (its USART/ring), which is outside this 16U2 repository; the T18
  reference sketch reports 2560-side overflow/framing/parity/DOR counters.
* The 16U2 cannot signal the host to stop the PC->2560 side faster than USB
  NAK backpressure; no data is dropped on this direction by the 16U2.

#### Bootloader pass-through separation

Bootloader pass-through (`mode_sel.c`, `BRIDGE_FIRMWARE.md` sections 3, 5 and 7)
uses the same CDC data endpoints but a different mode: reset to the 2560
bootloader (PD7 low) and a raw 8N1 UART at a whitelisted rate (default
115200 for the stock bootloader; also 9600/19200/38400/57600/230400/250000,
1200-baud touch -> 115200). Stock Arduino/avrdude/bootloader protocols typically are
command/response and expect a byte-transparent serial stream at those rates;
OpenOCD `ti_fet` requests 460800 as virtual metadata and stays in probe mode
at the fixed 1 Mbaud link. Any flow-control envelope/credits added for the
probe-mode MSP430Prog protocol must be opt-in/negotiated and must never be
injected into or consumed from bootloader pass-through, and must not change
virtual line-coding/baud semantics.

### Evaluated 2560-side approaches (recommendation only)

No cross-repo code was inspected or changed for this evaluation; integration
details must be owned by the MSP430Prog 2560/host repository. The following
compares concrete options against the 16U2 buffer/RTT constraints.

| Approach | How it works | Benefits | Risks / costs |
| --- | --- | --- | --- |
| **A. Accepted loss policy (status quo)** | Keep 16U2 transparent; document deterministic overflow/flush and require host protocol checksum/timeout/retry/port reopen; host must schedule enough IN transactions and 2560 should not overrun its own RX. | No protocol/wire change; full binary transparency; lowest latency/complexity; bootloader/OpenOCD/TI FET unaffected. | Loss under host stall/insufficient IN scheduling; `OverRun` may be invisible to host; application must recover; cannot guarantee lossless under arbitrary host stalls. Satisfies B10 only via "documents deterministic loss behavior with no silent corruption claim". |
| **B. Credit / window / ACK flow control (recommended if lossless is required)** | Add a framed or distinguishable application-level protocol between host and 2560 (not the 16U2): host sends credit/window ACKs over the lossless PC->2560 direction as it consumes bytes; 2560 tracks unacknowledged bytes/packets and stops transmitting when the window is exhausted; resume on credit. | Can pause 2560 TX losslessly before the 16U2 ring overflows; works with 16U2 unchanged if framing is at protocol layer; credits travel in the already-lossless PC->2560 direction; 2560 has 8 KiB SRAM for protocol state/history. | Needs host + 2560 firmware support and version/tool negotiation; added header/ACK latency and possible round-trip stalls; binary transparency requires framing/escaping or a protocol envelope; TI FET/OpenOCD compatibility must be preserved/negotiated; bootloader path must remain raw. **Window/RTT limit:** with W bytes of outstanding credit and RTT R, lossless throughput <= W/R; to stay within 16U2 buffering W must be below ~191 B theoretical (conservative <=128 B leaving ~63 B margin). At 100 kB/s, W=128 B requires R <= 1.28 ms and W=191 B requires R <= 1.91 ms. If measured credit RTT is larger, a bounded lossless window cannot sustain 100 kB/s with the 16U2's 512 B SRAM; choose lower rate, retransmission, or accept loss. |
| **C. Open-loop pacing / rate limiting** | 2560 inserts gaps or limits burst size/chunk rate (e.g. <=64 B burst then delay) without host feedback. | Simple 2560-only change; no host protocol/ACK channel; reduces typical overflow risk under benign host scheduling; transparent payload possible if only timing changes. | Cannot guarantee lossless under an arbitrary host stall: eventually any continuous source overflows the finite buffer; pacing reduces throughput unconditionally; no adaptation to measured host drain; interacting with auto-reset/timing; still needs CRC/timeout recovery. |
| **D. Application retransmission / ARQ** | 2560 retains recent frames in its SRAM (or host requests retransmit of missing sequence numbers) and resends on NACK/timeout/checksum failure; host reassembles by sequence. | Can guarantee delivery over lossy 16U2 overflow without a strict tiny-window/RTT bound; tolerates arbitrarily long host stalls (sender pauses/retransmits); uses 2560's larger RAM. | Highest protocol complexity and latency; must frame/sequence/CRC payload while preserving binary transparency; retransmitting large frames overflows again unless bounded; TI FET/OpenOCD wire compatibility and bootloader separation require careful versioning; timeouts/duplicate handling/port reopen. |

### Protocol and integration requirements for a future flow-control task

If the owner authorizes B10 implementation in the MSP430Prog repository, the
task must define and verify at least:

1. **Layer/boundary:** flow control is in the MSP430Prog probe-mode
   application/host protocol (2560 firmware + host tool, and OpenOCD/TI FET
   patch only if needed); the 16U2 remains protocol-unaware unless a separate
   16U2 task is explicitly approved. Stock bootloader pass-through remains
   raw/unframed and is regression-tested separately.
2. **Negotiation and compatibility:** capability/version handshake after port
   open; old host or old 2560 falls back to raw/status-quo behavior; no
   injected bytes into bootloader or unrelated tools; virtual line coding
   (460800/OpenOCD, 1M) unchanged.
3. **Binary transparency:** all 0x00..0xFF payload bytes, including any
   delimiter/escape bytes, must round-trip exactly; framing/escaping overhead
   must be accounted for in the 100 kB/s target (header/ACK overhead reduces
   payload rate); existing TI FET frame boundaries/checksums and
   short-packet/ZLP semantics stay valid.
4. **Credit correctness:** define units (bytes or packets), window size W,
   ACK cadence/coalescing, wrap handling, zero-window/deadlock avoidance,
   timeout/recovery, reset/bus-reset/SET_CONFIGURATION/DTR/mode-change
   handling (flush credits with rings and packetizer), and what happens on
   duplicate/lost ACKs. The 2560 must not exceed W unacknowledged bytes, and
   W must be chosen from measured 16U2 drain/overflow behavior with margin
   below the 127 B ring + 64 B bank ceiling.
5. **Latency/throughput proof:** measure credit RTT and effective throughput
   on the target host/driver; compare W/R against 100 kB/s; if R >~1.9 ms
   choose retransmission/lower rate rather than claiming lossless full-rate
   operation.
6. **2560 side:** bounded code/RAM budget within the 2560 firmware (8 KiB
   SRAM, well above 16U2's 512 B), no blocking of USART0 interrupts during
   flash/protocol work beyond known limits, preserve MSP430Prog existing
   behavior and OpenOCD/TI FET session semantics.

### Acceptance tests for B10 (when a future task is authorized)

* **Host stall pause/resume:** at 1 Mbaud 2560->PC stream, host stops reading
  for longer than the 16U2 191 B/other buffers (e.g. 10-100 ms); with flow
  control, 2560 pauses losslessly, no 16U2 `OverRun`/drop, host resumes and
  receives complete byte count/checksum sequence; credits recover and
  throughput resumes. If loss policy chosen instead, record deterministic
  drop/flush/OverRun behavior and protocol recovery, with no silent
  corruption claim.
* **Sustained full-duplex:** >=10 s at 100 kB/s each direction (200 kB/s
  aggregate) on target host/driver with zero 16U2 RX overflow/error counts and
  zero 2560-side overflow/framing/parity/DOR, matching counts/checksums;
  record achieved kB/s, latency and transaction/frame behavior (E06-style
  bench record metadata).
* **PC->2560 lossless backpressure:** stall/overdrive PC->2560 while checking
  TX ring preservation, NAK retry, no dropped bytes and no stale bytes across
  mode/baud/SET_CONFIGURATION flush boundaries.
* **Binary transparency:** exhaustive 0x00..0xFF payload patterns through the
  framing/credit path, boundary/short/64 B/ZLP cases, and mixed control/data
  sequences; no byte substitution/escape loss.
* **Compatibility:** OpenOCD `ti_fet` at requested 460800 (virtual, physical
  1 Mbaud), pyserial at 1 Mbaud, existing MSP430Prog host workflow; old
  host/old firmware fallback; bootloader pass-through via Arduino IDE/avrdude
  at 115200, 57600/250000, 1200-baud touch kept-asserted and deassert paths,
  5 s idle timeout, reset pulse and post-upload OpenOCD safety (E07); no
  flow-control bytes appear in bootloader traffic.
* **Fault cases:** dropped/garbled credit or data frame, timeout/retry,
  sequence/credit wrap, port close/reopen, USB bus reset/SET_CONFIGURATION
  during a window, 2560 reset, and credit exhaustion/deadlock recovery.

## Part B — B11: USB interrupt / SOF evaluation

### Decision

**Keep the polled USB design unchanged. Defer/do not implement USB
endpoint interrupts or SOF servicing**; final E06/T31 hardware records
(latency mean 0.973 ms, min 0.8414/p95 1.0551/max 1.8842 ms, near-line-rate
500k/1M full-duplex verified zero counters) do not demonstrate a specific
latency/throughput need that polling cannot meet. `UDIEN=0` and `UEIENX=0`
remain as in `usb_hw_init()`
(`avr_usb.c:729-772`). B11 is low-priority optional work and any future
implementation is an architecture/behavior change needing explicit owner
approval.

### Current polled design and evidence

* `main.c:296` calls `usb_hw_poll_control()` then `main.c:352` calls
  `usb_hw_poll_data(now, now_tick)` each iteration; all UENUM/endpoint
  register accesses occur in the single main-loop context
  (`avr_usb.h:5-9,38-56`, `BRIDGE_FIRMWARE.md:192-196`). The USART1 RX/TX
  ISRs access only USART/ring state and do not touch UENUM or USB registers;
  Timer0 ISR only increments `s_ms`.
* Control/data phases are deliberately ordered so mode/baud changes and
  flushes are applied before bulk servicing in the same poll (A02/T03;
  `main.c:292-356`). Halt/unhalt synchronization runs before bulk service
  (A04); the TX ISR consumes the TX ring while main is its sole producer
  (T13/T15); T14's naked RX ISR assumes the current ring layout/single-byte
  indices; T19's packetizer uses coherent Timer0 `ms` + sub-ms tick samples.
* T16 restructured the loop to prioritize EP3 IN refill/EP2 OUT/TX service
  and skip redundant UENUM/halt work; T17 applied LTO and AVR UART `-O2`;
  T19 uses Timer0 sub-ms phase for the ~36 us partial-flush idle gap and the
  1 ms ZLP grace. The main loop is a continuous busy poll with no sleep.
* Final T30 baseline: flash **7642/12288 B**, static RAM **393/512 B**
  (limit 400 B -> **7 B static guard headroom**; 119 B raw stack headroom;
  worst-case stack estimate ~45 B = 38 B main chain + 7 B ISR preemption,
  leaving ~74 B raw margin; T21 snapshot was 7428/392 B, 8 B guard, ~50 B
  stack). T14 RX ISR 58 cycles/byte, T28 TX ISR 62 cycles/byte (120/160 =
  75% full-duplex ISR load), T30 unrolled bulk copies 4.625 cycles/byte.
  Final E06 hardware records: latency mean 0.973 ms, verified 500k/1M
  full-duplex zero counters; main-loop period and NAK/transaction counts
  were not captured with external instrumentation.

### What interrupt/SOF could change and why it is not justified now

1. **SOF interrupt only (UDIEN.SOFE, USB general vector).**
   * Benefit: a 1 kHz frame-aligned event/flag (every 1 ms full-speed frame);
     potentially useful for frame-aligned scheduling or waking from sleep.
     It does **not** provide sub-millisecond phase, so it cannot replace
     Timer0 for T19's ~36 us idle-gap flush; it is also absent during USB
     suspend/resume and is not a substitute for the already-present Timer0
     1 ms tick.
   * Cost/risk: a tiny ISR (clear SOFI per manual write-zero rule while
     preserving other UDINT flags, set one volatile flag) costs roughly
     30-40 cycles per frame including interrupt response/vector (derived
     estimate ~0.2-0.25% CPU, 1 kHz) plus >=1 B static RAM; main still has
     to poll/service endpoints, so it adds little over the current busy
     loop. USB general vector is ahead of Timer0/USART vectors in the AVR
     vector priority order (manual Table 11-1, vectors 12/13 vs timer/USART
     later), so it can delay USART RX if long. Useful mainly if the loop is
     later changed to sleep (not current design; suspend policy is A19/T22).
2. **USB endpoint interrupt with flag-only ISR, main still copies data.**
   * Intended benefit: wake/flag main immediately on EP3 `TXINI`, EP2
     `RXOUTI` or EP0 events so the main loop does not wait up to one poll
     iteration; could reduce refill/NAK bubbles under loop jitter.
   * UENUM race and shared-context risks: endpoint registers are banked by
     UENUM (manual 21.5 p.198); an asynchronous USB ISR preempting main
     between `UENUM=EPn` and the endpoint register accesses can change the
     selected endpoint and corrupt the sequence. The ISR would have to save
     and restore UENUM, and main would need USB interrupts masked (or global
     `cli()`) around every UENUM/endpoint sequence. Because the ISR must
     clear/acknowledge the endpoint flag or disable its enable bit to avoid
     immediate re-entry, ownership of UEINTX flags, flag-before-FIFOCON
     ordering (A06/T05), `s_ep_ready`/`s_hw_halt`/`sync_halts`, the CDC
     packetizer (`g_usb.in`), ring SPSC ownership (RX ISR producer/main
     consumer; TX main producer/TX ISR consumer) and the control/flush
     ordering (A02/T03) all become concurrent-state problems. It also
     complicates the "T03 apply/flush before bulk service in the same poll"
     guarantee unless USB data interrupts are masked across the flush/apply
     phase.
   * Priority/stack/memory cost: USB general/endpoint vectors are vectors
     12/13, higher priority than Timer0 and USART1 (manual Table 11-1).
     Hardware clears I on ISR entry; a C ISR adds saved-register/return
     stack (needs a worst-case stack proof; current static RAM is
     393/512 B = 119 B raw headroom, 7 B under the 400 B static guard, and
     the worst-case stack footprint of ~45 B leaves ~74 B of that raw
     headroom, or ~67 B at the 400 B guard limit). Even a small
     flag-only ISR plus volatile flags draws on the 7 B static guard
     headroom and needs new HAL/host tests and bench validation. Endpoint
     event rate at
     100 kB/s is ~1563 full 64 B packets/s per direction if host schedules
     full packets; a ~30-50 cycle flag ISR overhead is ~0.6-1% CPU at both
     directions (derived estimate), small by itself, but it buys nothing
     unless measured poll latency is a problem.
3. **Full data servicing/copy in a USB ISR (including bulk 64 B copies).**
   * Reject for this platform: a 64 B copy at T15's 10 cycles/byte is ~640
     cycles plus call/loop overhead (~40 us at 16 MHz), which is ~4 UART
     byte times at 1 Mbaud. While an AVR ISR runs with I cleared, USART1 has
     only a two-level receive buffer; a third byte arriving before service
     causes `DOR1`/OverRun (manual 18.7.4 Receiver Error Flags; the two-level
     receive FIFO is described in manual 18.11.1). In addition, ISR-side ring
     producer/consumer changes break the T13/T14/T15 SPSC assumptions and the
     main-loop T16/T19 packetizer/flush ordering, and add stack/RAM/flash
     beyond the current guard.
4. **Replacing Timer0 timing with SOF:** reject. Timer0 CTC 1 ms plus TCNT0
   gives proven coherent sub-ms phase for T19; SOF is 1 ms granularity only,
   has no phase, and disappears in suspend.

### Triggers for reconsidering B11 (future measured evidence; final E06 did not meet them)

Implement USB interrupt/SOF only if all of the following are established on
hardware, not by preference (final E06/T31 records show near-line-rate
verified 500k/1M full-duplex and mean RTT 0.973 ms with polling, so B11 is
deferred/keep polled):

1. Measured main-loop worst-case poll period (under full-duplex 100 kB/s
   load, excluding intentional startup/PLL or baud-reconfiguration drains)
   causes a measurable loss of throughput or latency that polling itself
   explains: e.g. EP3 `TXINI` refill/NAK gaps or EP2 `RXOUTI` service delays
   during T18 benchmark runs, T19 partial-flush/idle-gap misses, or
   host-observed throughput/latency below target while USB transactions per
   frame are sufficient and 2560/ring/B10 causes are excluded.
2. Measurements show the delay is due to main-loop iteration/scheduling
   latency (e.g. long EP0/setup or LED/housekeeping paths, or poll-period
   spikes), not host scheduling, 64 B/frame host behavior, ring capacity,
   flow control, or 2560-side limits. If the gap is host scheduling or a
   host stall, a 16U2 USB ISR cannot fix it; B10/measurement first.
3. A bounded design can be proven to fit the existing 7 B static-RAM guard
   (or an explicitly approved guard change) and stack budget, and cannot
   delay the 58-cycle RX ISR / USART two-level buffer enough to cause DOR.

If measurements show no such issue (the outcome of the final E06 bench
records), keep the polled design and record that decision in E09/S02.

### Proposed bounded design if later triggered (not implemented)

If a future authorized task demonstrates need, prefer the smallest design:

* **Stage 1 (low risk):** SOF-only event (if frame-aligned timing/wake is
  needed): enable only `SOFE`, ISR clears only observed SOFI using the
  manual write-zero rule (preserving EORSTI/SUSPI/other UDINT flags), sets a
  single volatile tick/flag; no endpoint register access, no UENUM changes,
  no data copies; Timer0 remains for sub-ms phase. Still needs cycle/stack/
  RAM proof and host/HAL tests; do not replace Timer0.
* **Stage 2 (only with explicit approval):** flag-only endpoint interrupts
  with strict ownership: ISR saves/restores UENUM (read current EPNUM,
  push/save, select endpoint, clear/mask its event, restore UENUM), performs
  no packet copy/packetizer/ring mutation, and communicates one atomic event
  flag; main remains the sole owner of `g_usb`, ring ends, flush/apply
  ordering and packetizer; main masks USB endpoint interrupts or global
  interrupts around every UENUM/endpoint sequence and across control/flush
  transitions, and re-arms after service. Preserve manual UEINTX ordering
  (RXOUTI/TXINI before FIFOCON; EP0 no FIFOCON), A15 RXSTPI recheck,
  halt/unhalt sync before bulk, and clear only observed flags. ISR worst-case
  must stay well under one 1 Mbaud byte time (160 cycles, ideally far less)
  and not block USART RX; measure stack watermark/static RAM (393/400 final),
  disassemble cycle count, add HAL simulation/host tests, and validate on
  the bench (E02/E06). If the ISR ever needs a 64 B copy or packetizer state
  mutation, reject and keep polling.

## Measurement status / honesty

* Final hardware measurements exist under `docs/hardware/bench-2026-12-24/`
  (summary `README.md`): E06/T31 500k one-way/full-duplex and 1M independent
  full-duplex verified zero counters (host ~99.8/device ~99.98-100.14 kB/s
  per direction), latency mean 0.973 ms, host OS/driver metadata recorded
  (Windows 10 22H2 build 19045 xHCI usbser.sys). Not measured: host-stall
  overflow duration
  under controlled saturation, credit RTT (B10 not implemented), NAK/IN
  transaction counters, main-loop period, or stack watermark. T18's
  `template` is `pending_hardware` and `self-check` is explicitly simulated
  (not evidence). T14 58 cycles/byte, T28 62 cycles/byte and T30 4.625
  cycles/byte are accepted disassembly/cycle analysis, not bench figures.
  All rates, buffer durations, BDP/throughput and ISR-cycle numbers above
  are analytical derivations from source, datasheet and fixed link
  constants, and are labelled as such.
* T21 baseline checks (historical at T21; final T30/T31 baseline in
  parentheses): `make -C host-tests check` static OK (DPRAM 160/176 B),
  host portable 9464/0 (**15200/0**), AVR HAL simulation 3404/0
  (**3986/0**); firmware flash 7428/16384 B (**7642/12288 B**), static RAM
  392/512 B (**393/512 B**, limit 400 -> 7 B under, 119 B raw stack
  headroom); Python tests 251 (**266** OK = 206 update16u2 + 60 benchmark);
  template/self-check remain non-evidence; `git diff --check` clean.
