# B09 / T21 — Endpoint and USB DPRAM Trade-off Evaluation

Status: **decision note (T21); no production endpoint, descriptor or test
change**. T23/T32 integrated the relevant parts into
`BRIDGE_FIRMWARE.md`/`README.md`. Final hardware evidence (E06/T31,
2026-12-24: symmetric 500k one-way/full-duplex and 1M independent
full-duplex verified with zero loss/counters on the current 160/176
single-bank layout) confirms the endpoint layout is not the limiting
resource; **B09 is closed/not applicable for the current contract**.
Surviving triggers apply only to future measured evidence.

## Decision

Keep the current production endpoint layout unchanged:

| Endpoint | Use | Packet x banks | DPRAM |
| --- | --- | --- | ---: |
| EP0 | control | 16 x 1 | 16 |
| EP1 IN (0x81) | interrupt IN, CDC `SERIAL_STATE` notifications | 16 x 1 | 16 |
| EP2 OUT (0x02) | bulk OUT, PC -> 2560 | 64 x 1 | 64 |
| EP3 IN (0x83) | bulk IN, 2560 -> PC | 64 x 1 | 64 |
| EP4 | unused | - | 0 |
| **Total** | | | **160 / 176 (16 B spare)** |

No endpoint reconfiguration is implemented in T21. The accepted evidence at
T21 (T14/T15/T16/T17 cycle/size analysis, T18 harness with no hardware run,
T19/T20 tests and decision notes, and the then-current 392 B static RAM /
7428 B flash build) contained no hardware measurement showing that the
single-bank endpoint layout is the limiting resource. Final E06/T31 records
(2026-12-24; final T30 baseline flash 7642/RAM 393) measured symmetric
near-line-rate 500k one-way/full-duplex and 1M independent full-duplex with
zero counters and latency mean 0.973 ms on the current layout, so the
layout is not the limiting resource; B09's measured-justification trigger
was not met and the decision stands (B09 closed/not applicable). Surviving
triggers are for future evidence only.

If future evidence shows a specific measured IN-side bottleneck (trigger
conditions below), the only DPRAM-feasible IN-ping-pong option that retains
EP1/CDC notification and the default EP0/EP1 sizes is trading EP2 OUT packet
size for an EP3 64-byte ping-pong IN bank (16 B OUT: EP0 16 + EP1 16 +
EP2 16 + EP3 128 = 176/176). The alternative table row that fits 176/176 by
dropping EP1 (EP3 64x2 IN + EP2 32x1 OUT) loses the CDC notification
endpoint and is not recommended. Either trade needs separate owner approval
because it reduces PC->2560 bulk packet size (four-fold for 16 B OUT), and
no layout change may be made by default.

## Hardware facts and constraints (datasheet 7799D)

Source: ATmega8U2/16U2/32U2 datasheet 7799D, Chapter 20 (Features p.185,
Memory management 20.6 p.192-193), 21.3 Endpoint reset (p.197-198), 21.6
Endpoint activation (p.198-199), 21.18.12 UECFG1X / Tables 21-3 and 21-4
(p.215-216), 21.18.13 UESTA0X (p.217); cross-checked against
`firmware/src/board_profile.h:183-219`, `firmware/src/fw_config.h:71-114`,
`firmware/src/avr_usb.c:16-74,189-251`, `firmware/src/descriptors.c:102-125`
and `BRIDGE_FIRMWARE.md:89,408-441`.

* **176 bytes total USB DPRAM.** The controller supports:
  * EP0: programmable FIFO up to 64 bytes, default control endpoint,
    single bank.
  * EP1 and EP2: programmable FIFO up to 64 bytes, **one bank only**.
  * EP3 and EP4: programmable FIFO up to 64 bytes, **one or two banks**
    (ping-pong mode).
* Endpoint packet sizes are 8, 16, 32 or 64 bytes only (Table 21-3).
  Bank counts are 1 or 2; in Table 21-4 `EPBK[1:0]=00` is One Bank,
  `01` is Two Banks (ping-pong) and `10` is Reserved. `avr_usb.c:45`
  (`EP_CFG1_EPBK(banks)`) therefore maps `banks == 2` to `EPBK` bits `01`
  (`0x04`), not to the reserved encoding `10`.
* DPRAM is allocated in ascending endpoint order (EP0 -> EP4). Clearing ALLOC
  slides higher endpoint memory down; activating an endpoint where a higher
  endpoint exists can otherwise conflict. The datasheet explicitly warns that
  `CFGOK` can be set even when a memory-allocation conflict exists
  (section 20.6, p.193), so a layout change needs both activation-order care
  and on-silicon `CFGOK`/data-integrity validation, not only a compile-time
  budget check.
* EP1 is the CDC ACM notification endpoint. The `SERIAL_STATE` packet is
  10 bytes (`usb_cdc_proto.c:28-35,817-836`), so the minimum allowed EP1
  packet size is 16 bytes (8 bytes fails the existing
  `USB_CDC_NOTIFY_MPS >= 10` static assertion).
* **It is impossible to double-bank both 64-byte bulk endpoints.**
  64 x 2 + 64 x 2 = 256 B, which is 80 B over the 176 B DPRAM *before*
  EP0/EP1. Even 64 x 2 IN + 64 x 1 OUT alone is 192 B, over 176 B before
  EP0/EP1; with the default EP0/EP1 it is 16 + 16 + 64 + 128 = 224 B,
  dropping EP1 still leaves 16 + 64 + 128 = 208 B, and even an 8 B EP0
  with EP1 removed is 8 + 64 + 128 = 200 B (see the options table). All
  exceed 176 B. 64 x 2 IN + 64 x 2 OUT is impossible under any budget.

### Current board-profile macros, guards and implementation coupling

`board_profile.h` provides `#ifndef`-guarded
`MSP430PROG_USB_DPRAM_BYTES` (default 176), `USB_CDC_EP0_MPS/BANKS`,
`USB_CDC_NOTIFY_MPS/BANKS`, `USB_CDC_BULK_MPS`,
`USB_CDC_BULK_OUT_BANKS` and `USB_CDC_BULK_IN_BANKS`. `fw_config.h` validates
MPS values (8/16/32/64), bank values (1/2), the 176-byte ceiling and the
bank-multiplied budget. `avr_usb.c` derives UECFG1X from the same macros and
clamps CFGOK failures through `ep_alloc_checked()`.

Verified compile-time behaviour (host preprocessing of
`firmware/src/fw_config.h` with `gcc -E -I firmware/src`):

* Defaults: accepted, budget `16*1 + 16*1 + 64*1 + 64*1 = 160 <= 176`.
* `-DUSB_CDC_BULK_OUT_BANKS=2`: rejected (`16+16+128+64 = 224 > 176`).
* `-DUSB_CDC_BULK_IN_BANKS=2`: rejected (`16+16+64+128 = 224 > 176`).
* `-DUSB_CDC_NOTIFY_BANKS=2`: **accepted by the budget** (`16+32+64+64 =
  176`), even though EP1 is hardware single-bank only.
* `-DUSB_CDC_EP0_BANKS=2`: **accepted by the budget** (`32+16+64+64 = 176`),
  even though EP0 is treated as single-bank by the datasheet's endpoint
  classification (the default is 1).
* `-DUSB_CDC_EP0_MPS=8`: accepted (`8+16+64+64 = 152`).
* `-DUSB_CDC_BULK_MPS=16 -DUSB_CDC_BULK_IN_BANKS=2`: accepted
  (`16+16+16+32 = 80`), but both bulk endpoints are 16 B because the MPS
  macro is shared.

Gaps if an endpoint layout change is ever authorized (documented here; **not
changed in T21**):

1. The compile-time budget guards do not encode the hardware bank
   capabilities: EP0, EP1 and EP2 must be 1 bank; only EP3/EP4 may be 2.
   Overriding `USB_CDC_NOTIFY_BANKS=2` or `USB_CDC_EP0_BANKS=2` passes the
   current budget check but asks the hardware for an unsupported two-bank
   EP1/EP0; depending on the controller this becomes a runtime `CFGOK` failure
   (EP1 disabled with a sticky diagnostic) or invalid endpoint behavior.
2. There is only one `USB_CDC_BULK_MPS` macro shared by both bulk endpoints
   and both descriptor entries. The candidate "EP3 64 x 2 IN + EP2 16 x 1 OUT"
   **cannot be expressed** with the current profile macros: setting
   `USB_CDC_BULK_MPS=64` and `USB_CDC_BULK_IN_BANKS=2` produces 224 B and is
   rejected; setting `USB_CDC_BULK_MPS=16` makes both bulk endpoints 16 B,
   not 64 B IN. Implementing it needs separate bulk-IN and bulk-OUT MPS
   macros, packetizer/ZLP changes in `usb_cdc_proto.c`
   (`USB_CDC_BULK_MPS` is used for full/partial/ZLP/OUT acceptance), and
   descriptor/static-test changes.
3. There are no `board_profile.h` macros for EP4; `EP_NOTIFY=1`,
   `EP_BULK_OUT=2`, `EP_BULK_IN=3` are fixed in `avr_usb.c:72-74`, endpoint
   addresses 0x81/0x02/0x83 are fixed in `usb_cdc_proto.h:75-77`, and
   `descriptors.c` and its static test hard-code three endpoints plus EP0.
   Moving bulk OUT to EP4 requires coordinated descriptor, protocol
   `GET_STATUS`/halt mapping, HAL, and host-test changes.
4. `USB_CDC_NOTIFY_MPS=8` is rejected by the existing
   `USB_CDC_NOTIFY_MPS >= 10` static assertion in `usb_cdc_proto.c:34-35`,
   so EP1 cannot be shrunk below 16 B while notifications are retained.

## Capacity and throughput model (derived, not measured)

Fixed link assumptions (locked contract): 1,000,000 baud 8N1 = 10 us per
byte = **100,000 B/s (100 kB/s) each direction**, target 200 kB/s aggregate.
USB full-speed has 1 ms frames. One 64-byte bulk packet per 1 ms frame is
**64 kB/s**, below the 100 kB/s target; sustaining 100 kB/s requires the host
to schedule on average **1.5625 bulk packets per 1 ms frame** in each
direction (100 B/ms / 64 B). This is the documented USB-scheduling ceiling
from `BRIDGE_FIRMWARE.md` and host/README.md, not a measured bench result.

Current single-bank endpoints are not a hard 64 kB/s cap: if the host
schedules multiple bulk transactions per frame, the main loop can refill EP3
or drain/release EP2 between transactions. Single-bank operation creates a
turnaround bubble after each transaction, bounded by the main-loop poll
latch/refill latency (the final E06/T31 records achieved host ~99.8 and
device ~99.98-100.14 kB/s per direction with zero counters; per-transaction
timing was not captured with a USB analyzer). Ping-pong (two banks on
EP3 or EP4) would let one bank wait in hardware while the other transfers,
removing one main-loop turnaround from the within-frame path.

Buffering/cycle reference values:

* 64 B at 1 Mbaud = 0.64 ms; 128 B = 1.28 ms; current RX ring = 127 usable
  bytes = 1.27 ms; current TX ring = 127 usable bytes = 1.27 ms.
* Current EP3 can hold one 64 B packet in hardware; RX ring holds 127 B
  more, so the 2560->PC path has up to ~191 B (~1.91 ms) of 16U2 buffering
  before overflow when a packet is armed in EP3 and the host stalls.
* T14 RX ISR: 58 cycles/byte = 36% of the 160-cycle byte period at 1 Mbaud
  (`avr_uart.c:242-360`). T15 bulk inner loop: 10 cycles/byte, so a 64 B copy
  is roughly 640 cycles plus loop/call overhead (~40 us at 16 MHz); an ISR
  must not perform such copies (see B11 note).
* T19 idle-gap partial flush: 3 UART byte times = 30 us nominal, rounded to
  Timer0 ticks = 9 x 4 us = 36 us; worst-case 1 ms. T19 governs framing
  latency, not the DPRAM capacity.

## Options evaluated (quantitative DPRAM/transaction trade-offs)

All totals assume the default EP0/EP1 sizes unless stated. "IN 128 B/frame"
etc. are theoretical if the host schedules the matching number of bulk
transactions per 1 ms frame and the main loop sustains refill.

| Option | DPRAM budget | Hardware/transaction effect | Assessment |
| --- | ---: | --- | --- |
| **Current: EP0 16x1, EP1 16x1, EP2 64x1 OUT, EP3 64x1 IN** | **160 / 176** | 16 B spare; one 64 B bank each way; max 64 B/packet each way; no endpoint renumbering | **Keep.** Meets target with existing tests, descriptors and host behavior; no measured bottleneck justifying change. |
| **EP3 IN 64x2 + EP2 OUT 16x1** (EP0 16, EP1 16) | **176 / 176** | Adds 64 B hardware IN buffering (0.64 ms at 1 Mbaud); IN can hold 2 x 64 B and potentially sustain 128 B/frame = 128 kB/s if host schedules two INs/frame. EP2 becomes a 16 B max-packet single-bank endpoint; PC->2560 needs 6.25 OUT packets/ms at 100 kB/s (4x current 1.5625), and each packet still has per-transaction/host overhead. Requires split bulk MPS macros, protocol/descriptor/HAL/test changes. | Only conceivable DPRAM-feasible IN-side improvement, but heavily asymmetric: trades a 4x smaller OUT packet for 64 B more IN buffering. Rejected now; consider only with measured 2560->PC bottleneck and measured acceptable 16 B OUT behavior. |
| **EP3 IN 64x2 + EP2 OUT 16x1, EP0 8x1** | 168 / 176 | Still EP2 16 B; saves 8 B that cannot buy anything (remaining size steps are 8/16/32/64); slower control endpoint (8 B instead of 16 B, more control transactions) | Not useful; no additional bulk capacity for the 8 B saved. |
| **EP3 IN 64x2 + EP2 OUT 32x1, drop EP1** (EP0 16) | 176 / 176 | OUT 32 B (2x packets: 3.125/ms at 100 kB/s); loses CDC `SERIAL_STATE` notification endpoint/capability; descriptor/ACM and protocol changes | Not recommended: still loses OUT packet size, loses host error observability/CDC notification compliance. |
| **EP3 IN 2x32 (ping-pong) + EP2 OUT 64x1** (EP0 16, EP1 16) | 160 / 176 | Total hardware IN bytes unchanged (64 B = 2 x 32); ping-pong overlaps bank refill but max packet is 32 B: one IN/frame ceiling falls to 32 kB/s; 100 kB/s needs 3.125 IN packets/ms; 32 B packet boundary changes partial/ZLP tests; requires split MPS macros. | No DPRAM increase and lower per-frame ceiling; not justified. |
| **EP3 64x1 IN + EP4 64x1 OUT** (move OUT from EP2) | 160 / 176 | Same 64 B single bank per direction, just renumbered (EP2 unused); descriptors, endpoint-address macros, GET_STATUS/halt handling and HAL constants all change; EP4 ping-pong is not used (64x2 OUT does not fit: 16+16+64+128 = 224 > 176). | No capacity benefit; pure risk/churn. Reject. |
| **EP3 64x1 IN + EP4 32x2 OUT (ping-pong)** | 160 / 176 | OUT total buffered 64 B (2 x 32) vs 64 x 1 = 64 B; allows two 32 B OUT banks to be accepted without waiting for main refill, but max packet 32 B means 2x OUT transactions; one-packets/frame ceiling 32 kB/s; requires EP4 support and descriptor/protocol changes. | No total buffer gain, doubled OUT transaction count, lower per-frame ceiling; not justified without measurement. |
| **Both bulk 64x2** | 256+ before EP0/EP1 | Impossible: 256 B > 176 B; even 64x2 IN + 64x1 OUT + EP0 8 + no EP1 = 200 B > 176 B | Impossible on ATmega16U2. |
| **Single-bank bulk 32x1 each way** | 16+16+32+32 = 96 | Frees DPRAM only (DPRAM is not usable as SRAM); halves max packet and doubles transactions; no benefit | Reject. |
| **EP0 8x1, EP1 16x1, EP2 64x1, EP3 64x1** | 152 / 176 | Frees 8 B of unavailable-to-program DPRAM; slower EP0 control transfers (descriptor/control reads need more packets); descriptor `bMaxPacketSize0` changes | No useful trade; reject. |

### Why the IN-favoring option is unattractive without measurements

* The PC->2560 direction currently has lossless USB backpressure: when the
  127-byte TX ring cannot accept a whole packet, the EP2 OUT bank is left
  occupied and the controller NAKs further OUT packets
  (`avr_usb.c:534-579`, `usb_cdc_proto.c:777-793`). Reducing EP2 MPS from 64
  to 16 does not remove that backpressure, but it quadruples the accepted
  packet count (6.25 packets/ms at 100 kB/s) and the number of times the main
  loop must service EP2 OUT/ring/TX kick, while each 16 B packet is still
  single-bank. Any host driver that schedules only one OUT transaction per
  frame would be limited to 16 kB/s instead of 64 kB/s; even with multiple
  transactions the per-transaction scheduling uncertainty increases.
* The 2560->PC direction is limited mainly by the host scheduling IN tokens
  and by the 127 B RX ring/T19 packetizer. Adding a second 64 B hardware bank
  helps only the within-frame refill bubble. If the measured problem is host
  scheduling (one 64 B IN/frame = 64 kB/s) or host stalls longer than the
  ring/bank capacity, DPRAM ping-pong does not fix it; B10 flow
  control/pacing or host scheduling changes are the right tools. If the
  measured problem is the 127 B RX ring overflowing under gaps between
  1.27 ms and 1.92 ms, B05/T20 evaluated ring repartition and found it
  RAM/ISR-prohibitive (393 B final static of 512 B, 7 B under the 400 B
  guard; T21 baseline was 392 B/8 B); DPRAM needs measurements showing
  exactly that within-frame EP3 refill turnaround is the gap source.
* The final firmware's static RAM guard has only 7 B headroom (393/400 B,
  so any added state draws on that 7 B before exceeding the 400 B limit);
  flash has 7642/12288 B (T21 baseline 392/400 B, 7428/12288 B). An
  endpoint change itself adds little/no static RAM, but any new capability
  macros/descriptor support/state must preserve the guard and stack proof.

## Host driver and compatibility considerations

* Generic CDC ACM host drivers (`usbser.sys`, Linux `cdc_acm`) bind by the
  interface/class descriptors and use the advertised endpoint addresses and
  `wMaxPacketSize`; the stock Arduino 16U2 image already uses different
  endpoint numbers (EP2 interrupt, EP4 bulk OUT, EP3 bulk IN) and continues
  to enumerate as CDC ACM. Changing endpoint numbers or bulk MPS is valid USB
  if descriptors and firmware match, but it changes host behavior:
  * EP2/EP3 bulk MPS 64 -> 16/32 changes host transfer granularity and
    transaction count and can change latency/throughput even with the same
    nominal link rate. It must be measured with the actual host
    OS/driver/USB scheduling notes (E06 record format) before adoption.
  * EP0 `bMaxPacketSize0` 16 -> 8 is legal USB 2.0 full-speed but slows
    enumeration/control reads; no benefit because the 8 B DPRAM saved cannot
    be used for another bulk bank.
  * Removing EP1 removes the CDC ACM notification endpoint (SERIAL_STATE);
    this risks host-driver/class-descriptor expectations and eliminates the
    only 16U2 host-visible error reporting path (already best-effort because
    many drivers ignore SERIAL_STATE). Not recommended.
* The default identity remains VID:PID `0x2341:0x0042`, bcdDevice `0x0100`
  (board_profile.h) even for a changed layout. Hosts/Windows can cache
  driver/port state for the same identity; a shipped layout change would
  need an explicit owner decision on bumping `bcdDevice` or identity (C07
  trade-off) and re-enumeration/clean-driver tests on the bench.
* Bootloader pass-through uses the same CDC data endpoints and serial port;
  changing bulk MPS/endpoints affects avrdude/Arduino IDE/OpenOCD traffic
  too, so pass-through (E07) would need re-validation alongside probe
  streaming (E06).
* No host tooling in this repository hard-codes the firmware's internal
  endpoint numbers. `host/benchmark_bridge.py` talks to the board through a
  CDC serial port (`pyserial`), and `host/update16u2.py` programs the 16U2
  over ISP with `avrdude` or optionally over the DFU bootloader with
  `dfu-programmer` (not a serial port); neither references EP1/EP2/EP3
  numbers. There are no cross-repo host changes in T21.

## What would justify implementing an endpoint/DPRAM change later

Only after future hardware evidence satisfies all of the following, and only
as a separate explicitly authorized implementation slice. Final E06/T31
records showed symmetric near-line-rate 500k/1M full-duplex with zero
counters, so the current layout is kept (B09 closed/not applicable):

1. **Measured IN-side asymmetry/bottleneck:** On a real Mega 2560/16U2 bench
   at the fixed 1 Mbaud full-duplex link, 2560->PC sustained/streaming or
   `ECHO` measurements show NAKed/retried IN transactions, EP3 `TXINI`
   refill gaps, or RX overflow/OverRun events while the host is offering IN
   tokens at the needed rate and the 127 B RX ring/EP3 bank is the limiting
   resource; the shortfall is not explained by host scheduling (e.g. one
   64 B IN/frame), 2560-side RX/TX overflow, PC->2560 backpressure, or
   T19 framing. Measurements must include host OS/driver/USB topology and
   transaction rates per frame.
2. **Measured acceptable OUT trade-off:** PC->2560 measurements with the
   candidate EP2 packet size (16 B for the 64x2 IN option, or 32 B if
   dropping EP1 is separately approved) still meet the locked 100 kB/s
   each-direction/200 kB/s aggregate target and latency/backpressure
   expectations in full-duplex, or the owner explicitly accepts a lower OUT
   target/reduced full-duplex operation. Because 16 B/32 B increases the OUT
   packet rate, measure actual host driver behavior, not just USB bus math.
3. **No better alternative:** B10 flow control/pacing (or host scheduling /
   ring options already evaluated in T20) cannot address the measured loss
   within the existing buffering, and a hardware two-bank IN demonstrably
   closes the measured gap. If the measured gap is a host stall longer than
   ~1.9 ms or host scheduling below 1 packet/frame, endpoint ping-pong is not
   the remedy.
4. **Implementation proof:** split per-direction bulk MPS macros, add
   capability compile guards (EP0/EP1/EP2 banks fixed at 1, EP3/EP4 1..2,
   budget including banks, no invalid 8 B notification), update
   descriptors/static checks/`usb_cdc_proto` packetizer/endpoint address and
   GET_STATUS/halt mapping/HAL activation order, add targeted host/HAL tests,
   verify CFGOK and data integrity on silicon (A11/E02), preserve T01-T20
   host/HAL/static/Python tests and size guard, re-validate bootloader
   pass-through (E07) and record measured before/after throughput, latency
   and overflow evidence. Compile-time budget alone is not sufficient
   because of the datasheet 20.6 `CFGOK`-with-conflict caveat.

Final E06/T31 hardware evidence showed no such bottleneck, so the current
layout is kept and the decision is recorded in S02/E09 (B09 closed/not
applicable).

## Measurement status and baseline verification

* Final hardware records exist under `docs/hardware/bench-2026-12-24/`
  (summary `README.md`): E06/T31 500k one-way/full-duplex and 1M independent
  full-duplex verified zero counters, host ~99.8/device ~99.98-100.14 kB/s
  per direction, latency mean 0.973 ms on Windows 10 22H2 build 19045 xHCI
  usbser.sys.
  Template/self-check remain host-only/non-evidence. NAK counts, USB-analyzer
  transactions per frame and loop-period measurements were not captured.
* T14 58 cycles/byte, T28 62 cycles/byte TX ISR and T30 4.625 cycles/byte
  unrolled copies are accepted disassembly/cycle analysis figures, not bench
  throughput measurements. Datasheet/buffer calculations above are derived
  analytical bounds, not measured results.
* T21 baseline checks (historical at T21, no production source/test changes):
  * `make -C host-tests check`: descriptor static check OK (device 18 B,
    config 67 B, 2 interfaces, 3 strings, no serial, DPRAM 160/176 bytes);
    host portable 9464 checks, 0 failures; AVR HAL simulation 3404 checks,
    0 failures.
  * `make -C firmware ... size`: flash 7428/16384 B (application limit
    12288), static RAM 392/512 B (limit 400, stack headroom 120 B).
  * `python -m unittest discover -s host/tests -p "test_*.py"`: 251 tests OK.
* Final T30/T31 baseline (supersedes T21 snapshot): descriptor static check
  OK; host portable **15200/0**; AVR HAL simulation **3986/0**; Python
  **266 tests OK** (206 update16u2 + 60 benchmark); flash **7642/12288 B**
  (with `.text` ending 0x1DDA, LTO=0 8170/393, IN_FLUSH_MS=2 7816/393);
  static RAM **393/512 B** (limit 400 -> 7 B under, 119 B raw stack
  headroom); `git diff --check` clean.
