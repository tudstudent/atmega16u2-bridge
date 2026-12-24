# ATmega16U2 Bridge — Master Audit & Fix Checklist

**Status:** software/documentation slices T01-T35 and hardware-found fixes T26-T31 **ACCEPTED (A-D OK)**; T35 neutral `BRIDGE_*` macro namespace/attribution cleanup accepted with byte-identical binaries (no reflash needed); T34 neutral USB identity (`ATmega16U2` / `ATmega16U2 USB Bridge`, profiles `USB_PROFILE=msp430prog` / `atmegaprog`, artifact `firmware/build/atmega16u2_bridge.hex`) is A-D OK, flashed/readback-verified, enumerated on Windows as `ATmega16U2 USB Bridge`, and smoke-tested (500k independent full-duplex verified zero counters, `benchmark-20261224-222956.json`); **T35** internal `BRIDGE_*` macro namespace + attribution comment cleanup (byte-identical firmware binaries) is **DELIVERED pending A-D audit**; T30 16U2 (tracked diff at acceptance `6d307a4f…`, flash 7642/RAM 393) is flashed/readback-verified and T31 2560 peer (10934/1792, sketch SHA `F124FEB1…`) uploaded/verified. E06 **CLOSED**: `benchmark-20261224-191634.json` all_verified=true (tx/rx 500k verified zero loss; independent full-duplex 500k verified host 99.815/agg 199.629/device 99.98 kB/s, latency mean 0.973 ms, counters 0); `benchmark-20261224-191725.json` independent full-duplex 1,000,000 B verified zero loss. ECHO loopback verified through 300k B; >300k ECHO overflow is 2560 peer clock-drift limit (B15, documented). E07 **PASS (closed)**; T32 final documentation/status/bench-log sync **DELIVERED**; T33 final comprehensive A-D re-audit **ACCEPTED (A-D OK)** on canonical tracked diff `398203baa460e70d56cdadc34bf2a77978ca4586` (after R-D docs-only fixes M1-M4; post-audit edits limited to status/closeout lines). **T34** (neutral default USB identity, build-time `USB_PROFILE` identities, artifact rename to `atmega16u2_bridge.hex`) is **ACCEPTED A-D OK**, hardware-verified and smoke-tested. **T35** (internal `BRIDGE_*` macro namespace and seed attribution cleanup, byte-identical binaries) is **DELIVERED pending A-D audit**. Remaining partial/open hardware items E01-E05 (plus D06 pass-through throughput gap) are recorded honestly below.
**Source basis:** read-only audit against Atmel ATmega8U2/16U2/32U2 datasheet **7799D-AVR-11/10** (official manual text `doc7799.pdf`), avr-libc `iom16u2.h`, ELF disassembly/map, host tests, and project documentation.

**Locked decision (user):** The bridge target is a **fixed 1 Mbaud 8N1 full-duplex link**. 2 Mbaud is not a supported runtime/bridge option and its claims/options are removed or marked out of scope.

**How to use:** Each item has an ID, severity, locations, problem, fix and acceptance check. Subagents should take one workstream/batch at a time and update this checklist only when an item is implemented and verified.

---

## 0. Locked Link Contract — 1 Mbaud Full-Duplex

**Definition**
- Physical link: ATmega16U2 USART1 (PD2/PD3) <-> ATmega2560 USART0 (PE0/PE1), **8N1**, byte-transparent.
- Rate: **1,000,000 baud exact**.
  - 16U2 side at 16 MHz: `U2X=0, UBRR=0`.
  - 2560 side at 16 MHz: exact 1 Mbaud (`U2X0=1, UBRR0=1` or equivalent exact setting).
- Duplex: **full duplex**, target **100 kB/s each direction / 200 kB/s aggregate**.
- Selection: **fixed at build time** in one board-profile/config constant; not runtime-selectable.
- CDC line coding: **virtual metadata only**; default reports 1,000,000 8N1 and never changes the physical probe-link rate. Non-1M line codings stay metadata and do not select a physical rate or pass-through.
- Bootloader pass-through: separate legacy compatibility path with its own baud whitelist; it is not the probe-link rate contract.
- Higher speeds: 2 Mbaud is **not supported**; UART hardware can generate it, but the bridge cannot sustain it full-duplex (see section 6).

- [x] **D01 — Document the link contract** — T23 accepted (A-D OK; fixed 1 Mbaud contract + structural limits documented) in README/BRIDGE_FIRMWARE/docs, including the definition above and a "Why higher rates are structurally not supported" section.
  - **Acceptance:** docs state fixed 1 Mbaud full-duplex target, exact divisors, virtual line coding, 2 Mbaud out of scope, structural limits.
- [x] **D02 — Create one source of truth for the link rate** (`LINK_BAUD=1000000UL`, `LINK_U2X=0`, `LINK_UBRR=0`) in config/board profile; add `#ifndef` guards; compile-time check ties probe baud, divisor and default line coding together; remove duplicated 1 Mbaud hardcoding.
  - **Acceptance:** changing/asserting the constant updates probe mode and default line coding consistently; `-D` overrides work.
  - **Status:** T01 accepted (A-D OK; candidate diff hash `157be8ac...`; host tests 4276/0).
- [x] **D03 — Remove 2 Mbaud claims/options and test rejection** — code/test T01 accepted; docs T23 accepted (A-D OK; all selectable-2M claims removed) from README/HANDOFF/BRIDGE_FIRMWARE; ensure probe path never programs 2 Mbaud; add host test that `SET_LINE_CODING(2000000)` stays virtual metadata and does not alter physical probe rate or enter pass-through.
  - **Acceptance:** no 2 Mbaud option in firmware or docs; test passes.
  - **Status:** code/test portion completed in T01 (A-D OK); docs portion remains for T23.
- [x] **D04 — Separate probe/fixed-link baud from bootloader whitelist** in `mode_sel.c`: `mode_sel_baud_whitelisted()` is only bootloader-pass-through eligibility; `mode_sel_baud_params()` must not use that whitelist to decide valid probe/fixed-link parameters.
  - **Acceptance:** adding/removing a bootloader rate cannot change the probe link rate.
  - **Status:** T01 accepted (A-D OK).
- [x] **D05 — Derive default CDC line coding from `LINK_BAUD`** instead of hardcoding `40 42 0F 00 00 00 08` in `usb_cdc_proto.c:67-77`.
  - **Acceptance:** GET_LINE_CODING default matches `LINK_BAUD`; wire field validation unchanged.
  - **Status:** T01 accepted (A-D OK).
- [ ] **D06 — Define acceptance/benchmark metrics:** **PARTIAL** — 1 Mbaud full-duplex measured table recorded (`docs/hardware/bench-2026-12-24/README.md`; 500k one-way/full-duplex and 1M independent full-duplex verified zero counters, host ~99.8/device ~99.98-100.14 kB/s, latency mean 0.973 ms, host OS/driver/USB metadata recorded; 64 B/frame 64 kB/s analytical model documented). Bootloader pass-through is functionally validated (E07: 115200 uploads, 57600/250000 echo, 1200 touch, 5 s timeout, virtual-coding safety) but has no pass-through throughput table (harness rejects non-1M host line coding by design).
  - **Acceptance:** measured table exists for 1 Mbaud full-duplex (done) and bootloader pass-through (functional validation only; no throughput table).

---

## 1. P0 Correctness / Hardware Layer Fixes

### High severity

- [x] **A01 — Fix RX overflow recovery after counter saturation** — T02 accepted (A-D OK; diff hash `6a1200c6...`; host tests 6275/0)
  - Locations: `main.c:165-170`, `main.c:98`, `main.c:190`, `ring.c:42-46`, `ring.c:23-26`, `ring.h:21`.
  - Problem: `ring_push()` saturates `overflow` at `0xFF`; main compares `ov != s_rx_overflow_seen`, so after saturation further drops never trigger flush/packetizer reset; `ring_clear_overflow()` is unused.
  - Fix: clear overflow atomically when handled, or add a sticky `overflowed` event flag in `ring_t`; optionally keep saturating count as diagnostic.
  - Acceptance: host test proves repeated overflows after saturation still flush and report `OverRun`.

- [x] **A02 — Fix flush/mode/baud ordering and discard pending USB endpoint banks** — T03 accepted (A-D OK; diff hash `6a708559...`; host 6512/0)
  - Locations: `main.c:173-192`, `avr_usb.c:231-273`, `avr_usb.c:356-362`, `usb_cdc_proto.c:594-598`.
  - Problem: mode/baud changes/flush apply one loop late; `service_bulk()` runs after `service_ep0()` against pre-flush state; `usb_cdc_data_reset()` does not clear pending EP2 OUT/EP3 IN banks; old-baud byte can be sent by `uart_tx_poll()` in same iteration; `zlp_due` reset while armed EP3 packet remains.
  - Fix: apply mode/baud/flush before bulk servicing in same poll (split control phase from data phase); discard/kill EP2/EP3 pending bank contents on mode/baud switch; reset packetizer consistently.
  - Acceptance: streaming during `SET_LINE_CODING`/`SET_CONFIGURATION` shows no stale bytes crossing the change and correct short/ZLP framing.

- [x] **A03 — Fix SET_ADDRESS HAL state and UADD/ADDEN sequencing** — T04 accepted (A-D OK; diff hash `8f14fa37...`; host 6532/0)
  - Locations: `avr_usb.c:142-145`, `avr_usb.c:147-158`, `avr_usb.c:213-221`; manual §21.7 p.199-200, §21.18.4 p.212.
  - Problem: `s_addr_wait_ready`/`s_addr_pending` not cleared when a new SETUP aborts pending SET_ADDRESS; code writes UADD+ADDEN simultaneously (`UDADDR = pending | ADDEN`), contrary to manual; UADD written after status ZLP queued.
  - Fix: clear HAL pending address state on `RXSTPI`; write UADD early with ADDEN=0; queue status ZLP; enable only ADDEN after status completion (preserve UADD).
  - Acceptance: aborting SET_ADDRESS with a second SETUP before status IN never enables stale address; normal enumeration works.

### Medium severity

- [x] **A04 — Fix halt ordering and halted-endpoint servicing** — T05 accepted (A-D OK; host 6789/0; 6366/376 size)
  - Locations: `avr_usb.c:226-306`, `avr_usb.c:356-362`.
  - Problem: `sync_halts()` after `service_bulk()`; halted endpoints still serviced; `CLEAR_FEATURE(HALT)` resets FIFO wiping an armed packet after packetizer advanced; packetizer state not reset on clear-halt.
  - Fix: call `sync_halts()` before `service_bulk()`; skip bulk/notify for halted endpoints; reset packetizer state when clearing EP3 halt.
  - Acceptance: halt/unhalt EP2/EP3 with queued data produces no extra packet, no silent 64 B loss, framing intact.

- [x] **A05 — Clear pending STALLRQ with STALLRQC** — T05 accepted (A-D OK)
  - Location: `avr_usb.c:51-58`; manual §21.18.10 p.214-215.
  - Problem: `UECONX=0` writes 0 to STALLRQ (no effect); re-enabled endpoints can remain stalled while firmware reports not halted.
  - Fix: explicitly write `STALLRQC` in `ep_clear()`/`ep_alloc()`; fix misleading comment.
  - Acceptance: halt EP2/EP3 then reconfigure/bus-reset without host CLEAR_FEATURE; endpoints respond; verify on silicon.

- [x] **A06 — Fix UEINTX ordering and remove FIFOCON use on EP0** — EP0 portion T04 accepted; data-endpoint portion T05 accepted (A-D OK)
  - Locations: `avr_usb.c:185,210,243,248,268,271,284`; manual §21.12 p.202, §21.13.1.1 p.204, §21.14.1.1 p.205.
  - Problem: clears `RXOUTI`/`TXINI` together with `FIFOCON` in one write; manual requires flag first then FIFOCON; EP0 must never use FIFOCON.
  - Fix: two separate writes in manual order for data endpoints; on EP0 clear only appropriate `RXSTPI`/`RXOUTI`/`TXINI`.
  - Acceptance: bench/scope verify EP0/EP1/EP2/EP3 transfers.

- [x] **A07 — Fix USART reconfiguration during active TX** — T06 accepted (A-D OK; host 6789/0; 6416/377 size)
  - Location: `avr_uart.c:31-49`; manual §18.5 p.154, §18.6.5 p.157, §18.11.6 p.171.
  - Problem: disables TXEN and immediately rewrites UBRR/format; disabling TX takes effect only after pending frame; mid-frame rate change corrupts last byte.
  - Fix: after disabling TX, wait for `TXC1` (bounded) before reprogramming; apply mode/baud change before `uart_tx_poll()` in same iteration.
  - Acceptance: baud switch mid-stream on scope shows no runt/corrupt frame and no old-baud byte after change.

- [x] **A08 — Fix UDINT clear-all race** — T07 accepted (A-D OK; host 6822/0; 6432/376 size)
  - Location: `avr_usb.c:345-354`; manual §21.18.2 p.210-211.
  - Problem: snapshots `UDINT` then writes `UDINT=0`, potentially clearing newly arrived `EORSTI`; firmware misses bus reset and state desynchronizes.
  - Fix: zero only observed flags (`UDINT = (uint8_t)~ud`, mask reserved bits) and/or re-read in loop to catch new `EORSTI`.
  - Acceptance: repeated bus resets at random phases never miss re-enumeration.

- [x] **A10 — Split RX overflow flush from TX-ring flush** — T02 accepted (A-D OK)
  - Locations: `main.c:93-100`, `main.c:165-170`.
  - Problem: RX overflow flushes both rings and discards up to 127 ACKed host->2560 bytes with no indication on that direction.
  - Fix: on RX overflow flush/reset only RX ring and IN packetizer; preserve TX ring/EP2 backpressure.
  - Acceptance: simulated RX overflow does not drop previously accepted PC->2560 payload.

- [x] **A17 — Reset mode/probe/notification state on SET_CONFIGURATION** — T03 accepted (A-D OK)
  - Location: `usb_cdc_proto.c:286-297`.
  - Problem: deconfiguration/reconfiguration preserves bootloader mode, PD7 low (2560 reset asserted), line coding and pending notifications.
  - Fix: force probe mode/PD7 high and clear `coding_valid`/DTR/RTS/notify on deconfiguration or configuration change; decide line-coding reset policy; update tests.
  - Acceptance: deconfigure while in pass-through returns PD7 high/probe and clears notifications.

### Low severity / robustness

- [x] **A09 — Fix Timer0 initialization order** — T07 accepted (A-D OK)
  - Location: `main.c:74-82`.
  - Problem: clock starts before `OCR0A` set and `TIFR0` not cleared -> possible spurious immediate tick.
  - Fix: write `OCR0A` before `TCCR0B` or clear `TIFR0` before enabling interrupt.
  - Acceptance: no extra initial tick in bench/logic check.

- [x] **A11 — Check endpoint `CFGOK` failures** — T08 accepted (A-D OK; host 6856/0; 6928/380 size)
  - Locations: `avr_usb.c:60-67`, `76-82`, `111-113`.
  - Problem: `ep_alloc()` return value ignored; failed allocation silently leaves endpoint nonfunctional.
  - Fix: check EP0/EP1/EP2/EP3 allocation; retry/flag/detach or skip unavailable endpoint; add diagnostic.
  - Acceptance: forced allocation failure handled deterministically.

- [x] **A12 — Check PLL lock result before attaching** — T08 accepted (A-D OK)
  - Location: `avr_usb.c:314-324`.
  - Problem: wait loop result ignored; device attaches even if `PLOCK` never sets.
  - Fix: bounded wait, verify lock, retry or remain detached on failure with indication.
  - Acceptance: no attach without PLOCK.

- [x] **A13 — Check/clear `OVERFI` on control and bulk OUT** — T08 accepted (A-D OK)
  - Locations: `avr_usb.c:165-199`, `232-252`; manual §21.16 p.207-208, §21.18.13 p.217.
  - Problem: oversize OUT packet silently truncated/accepted; `OVERFI` never acknowledged; may inhibit `RWAL`.
  - Fix: read `UESTA0X.OVERFI`, clear write-zero, treat packet as error/recycle/report.
  - Acceptance: oversize OUT packet rejected/reported, no truncated delivery.

- [x] **A14 — Reset data toggle on repeated CLEAR_FEATURE(HALT)** — T05 accepted (A-D OK)
  - Location: `avr_usb.c:293-305`.
  - Problem: if endpoint already unhalted, no `RSTDT`; host resynchronization via CLEAR_FEATURE does not reset toggle.
  - Fix: flag every CLEAR_FEATURE(HALT) as a toggle-reset request and issue `RSTDT` even if halt state unchanged.
  - Acceptance: repeated CLEAR_FEATURE resets toggle verified.

- [x] **A15 — Harden UEINTX read-modify-write against new flags (optional)** — T04 accepted (A-D OK; RXSTPI recheck, residual race documented)
  - Problem: `UEINTX &= ~mask` can clear a flag set between load and store.
  - Fix: re-check `RXSTPI` at end of `service_ep0()` and loop; document accepted residual risk if not fully solvable.

- [x] **A16 — Replace 8-bit RX activity sequence with wrap-proof flag** — T07 accepted (A-D OK)
  - Locations: `main.c:143-152`, `avr_uart.c:109`; boundary race with `mode_sel_tick()` at `main.c:139`.
  - Problem: exactly 256 bytes between polls hides activity/LED; activity check after timeout tick can lose same-iteration byte.
  - Fix: sticky activity flag cleared atomically by main or 16-bit counter; process activity before idle tick.
  - Acceptance: test/simulation for 256/512-byte gaps and timeout boundary.

- [ ] **A18 — Correct HWB/PD7 reset documentation and verify on hardware** — **PARTIAL** — decision/documentation note T22 accepted (A-D OK; `docs/suspend_and_hwb_policy.md`); T23/T32 doc corrections applied; hardware partial: EFUSE `0xF4` (HWBE programmed) read, ISP reset -> stock DFU `03EB:2FEF` and power-cycle -> app `2341:0042` observed; external/WDT reset formal verification still open (E04)
  - Location: `BRIDGE_FIRMWARE.md:106-118`; manual §23.6.3 p.231, Table 25-3 p.247.
  - Problem: docs claim PD7 high prevents HWB forcing bootloader on later warm resets; manual says PD7 is input sampled at reset rising edge; EFUSE default 0xF4 has HWBE programmed.
  - Fix: correct wording; bench-read EFUSE and verify POR/external/WDT reset behavior; no firmware fix for reset sampling.
  - Acceptance: documented actual board/reset behavior.

- [x] **A20 — Bootloader pass-through must survive standard avrdude/Arduino DTR reset pulse (found on bench T24/E07)** — **CLOSED** — T26 accepted (A-D OK; at acceptance portable 9606/0; HAL 3404/0; flash 7520/RAM 392); T30 reflash + E07 retest PASS: repeated 115200 `avrdude -c wiring` uploads verified (8130/9128/9694/9920/10500/10934/1826/1816 B), DTR release keeps pass-through at 115200 with PD7 high, 1200-baud touch/probe deassert, 57600/250000 echo, 5 s idle timeout and virtual-coding safety verified (`docs/hardware/bench-2026-12-24/README.md`; E07).
- [x] **A19 — Decide suspend policy** — **CLOSED / ACCEPTED NON-COMPLIANCE**: T22 accepted (A-D OK; `docs/suspend_and_hwb_policy.md`: bus-powered bridge keeps clock/PLL running, no sleep, no remote wakeup; T23 integrates)
  - Current: `SUSPI` cleared, clock/PLL kept running, `usb_cdc_suspend()` unused.
  - Fix: either implement `SUSPI`/`WAKEUPI` handling (freeze clock/sleep, wake restore) or explicitly document accepted non-compliance for bus-powered use.
  - Acceptance: decision documented; implementation test if done.

---

## 2. P1 Performance and 1 Mbaud Optimization

- [x] **B01 — Interrupt-driven UART TX** — T13 accepted (A-D OK; host 8397/0; HAL 555/0; flash 7136/RAM 382)
  - Locations: `avr_uart.c:41-49`, `avr_uart.c:72-82`, `main.c:194`.
  - Problem: polled TX with 1-byte UDR + shift register cannot sustain 1 Mbaud; main-loop copies exceed 10 us byte time.
  - Fix: `UDRIE1` + `USART1_UDRE_vect`, ring SPSC (main producer, ISR consumer), enable only when ring nonempty, disable during `uart_apply()`/baud change.
  - Acceptance: scope shows continuous 1 Mbaud TX with no gaps under simultaneous USB/EP0 traffic; no loss across baud switch.

- [x] **B02 — Optimize RX ISR** — T14 accepted (A-D OK; 58 cycles/byte; host 8397/0; HAL 1660/0; flash 7126/RAM 382)
  - Location: `avr_uart.c:84-110`; current compiled ISR ~132-145 cycles/byte.
  - Problem: out-of-line `ring_push()` causes 12-register prologue/epilogue; ~82-90% CPU at 1 Mbaud alone.
  - Fix: inline/specialize ring push, avoid call-clobber register saves, streamline error-flag path; target <=60 cycles/byte.
  - Acceptance: disassemble/measure new ISR; sustained 1 Mbaud RX with CPU headroom and no overflow under normal host scheduling.

- [x] **B03 — Optimize bulk endpoint copies** — T15 accepted (A-D OK; 10 cyc/byte inner loop; host 8397/0; HAL 3053/0; flash 7194/RAM 382)
  - Locations: `avr_usb.c:238-247`, `260-267`.
  - Problem: per-byte out-of-line `ring_push`/`ring_pop` ~40-45 cycles/byte; 64 B copy ~160-180 us pure CPU.
  - Fix: copy directly against ring storage/contiguous segments and update head/tail once; preserve portable `out_plan`/`in_plan` rules and backpressure guarantees.
  - Acceptance: 64 B copy substantially faster; portable host tests unchanged; loopback no loss.

- [x] **B04 — Restructure main loop and remove per-iteration overhead** — T16 accepted (A-D OK; host 8397/0; HAL 3145/0; flash 7342/RAM 382)
  - Locations: `main.c:128-210`, `avr_usb.c:289-306`, `356-362`.
  - Problem: `uart_tx_poll` after USB copies; double `update_dtr_pin()`; `sync_halts()` writes `UENUM` every loop even when unchanged; housekeeping every iteration.
  - Fix: prioritize TX/EP3 IN refill/UART service; only sync halts when state changed; remove duplicate GPIO update; keep EP0 latency bounded.
  - Acceptance: measured loop period reduction; no enumeration/flush regression.

- [x] **B05 — Evaluate ring repartition with full-capacity/asymmetric design** — **CLOSED/REVALIDATED** — T20 accepted (A-D OK; decision note `docs/ring_repartition_evaluation.md`: keep 128+128); T30 fixed the remaining CPU margin and final E06/T31 records verify 500k one-way/full-duplex and 1M independent full-duplex with zero loss/counters on the current rings; no ring-capacity bottleneck observed. Revisit only if future evidence meets the documented triggers.
  - Locations: `fw_config.h:40-41`, `ring.h`, `ring.c`, `fw_config.h:35-38`.
  - Problem: 127 B usable each; at 1 Mbaud 127 B = 1.27 ms; one 64 B/frame host service = 64 kB/s < 100 kB/s -> overflow. 256 B ring would require 501 B static RAM (only 11 B stack), not viable.
  - Option: same 256 B storage repartition with full-capacity ring design, e.g. 192 B RX + 64 B TX (requires 16-bit/full-flag ring redesign and TX ISR for 64 B TX). RX becomes 1.92 ms @1 Mbaud.
  - Action: adopt only after B01/B02/B03 measurements; update tests/docs; keep stack headroom within enforced budget.
  - Acceptance: measured RX overflow reduction under frame jitter; static RAM/stack guard passes.

- [x] **B06 — Adaptive partial-packet flush and deferred ZLP** — T19 accepted (A-D OK after R-D; host 9464/0; HAL 3404/0; flash 7428/RAM 392; coherent ms/tick sampling)
  - Locations: `usb_cdc_proto.c:532-574`, `fw_config.h:64`, `avr_usb.c:269-272`.
  - Problem: 1 ms flush observed at 1 ms tick granularity (effective ~1-2 ms latency); immediate ZLP at 64 B boundary when ring momentarily empty wastes IN transaction.
  - Fix: consider idle-gap flush (e.g. 2-3 byte times) with 1 ms worst case; defer ZLP briefly while data likely arriving; preserve host short-packet/ZLP framing contracts.
  - Acceptance: latency improves without fragmenting continuous 1 Mbaud streams; host tests updated for ZLP cases.

- [x] **B07 — Build optimization and size guard** — T17 accepted (A-D OK; LTO default + avr_uart -O2 -fno-lto; flash 6924/RAM 382; guard boundaries tested)
  - Problem: current `-Os` leaves 6,414 B flash free; no LTO; compile-time DPRAM guard ignores bank multipliers.
  - Fix: evaluate `-flto`/targeted `-O2`; keep flash <=12,288 B and static RAM within limit; update DPRAM config guard to include EPBK/banks.
  - Acceptance: size guard passes with new flags; compile-time DPRAM budget accounts for banks.

- [x] **B08 — Build a real benchmark/latency harness** — T18 accepted (A-D OK after R-D; harness + sketch + template/self-check; 45 tests at T18, 60 benchmark tests final under T31); hardware execution completed under E06/T30/T31 with records in `docs\hardware\bench-2026-12-24\` (summary `README.md`): `benchmark-20261224-191634.json`/`191725.json` all_verified=true, 500k/1M full-duplex zero counters; template/self-check remain non-evidence.
  - Problem: no benchmark harness or hardware measurements; README/HANDOFF claim measured throughput/latency and maximum performance without evidence.
  - Fix: create 2560<->16U2<->PC loopback/streaming test; measure sustained/short-burst throughput both directions, full-duplex, latency, overflow/error counters, CPU/loop behavior; record board/host/driver/baud.
  - Acceptance: evidence-backed table in docs for 1 Mbaud full-duplex and bootloader pass-through.

- [x] **B09 — Analyze endpoint/DPRAM trade-offs only if measurements justify (optional)** — **CLOSED / NOT APPLICABLE for current contract**: T21 accepted (A-D OK after R-D; `docs/endpoint_dpram_evaluation.md`); measured bench traffic is symmetric (~100 kB/s each way) and double-banking both 64 B bulk endpoints is structurally impossible in 176 B DPRAM; keep current EP0 16 + EP1 16 + EP2 64 OUT + EP3 64 IN layout. Revisit only for a future measured strongly asymmetric workload with explicit owner approval.
  - Facts: 176 B DPRAM; EP1/EP2 single-bank; EP3/EP4 ping-pong capable; impossible to double-bank both 64 B bulk endpoints; options like EP3 64x2 + EP2 <=16 B hurt PC->2560 throughput.
  - Action: do not change endpoint layout by default; only consider after B08 if traffic is strongly asymmetric; update descriptors/endpoints/tests/docs and verify `CFGOK`.
  - Acceptance: decision recorded with measured justification if changed.

- [x] **B10 — Define/implement 2560-side pacing or application flow control** — **DEFERRED / OUT OF REPOSITORY SCOPE**: T21 accepted (A-D OK; recommendation in `docs/flow_control_and_usb_interrupt_evaluation.md`); no wired RTS/CTS on Mega 2560; requires owner approval and separate MSP430Prog/2560 protocol task; one-way 500 kB bench transfers pass ~100 kB/s with zero loss; revisit only if real app traffic needs guaranteed 2560->PC flow control after T30/bench matrix.
  - Problem: no hardware RTS/CTS wired between 16U2 and 2560; 2560->host overflow cannot be throttled; host drivers may ignore `SERIAL_STATE`.
  - Fix: add application-level credit/ACK/window or pacing in MSP430Prog protocol/2560 firmware, or document accepted overflow policy and host requirements.
  - Acceptance: sustained 1 Mbaud stream under host stall either pauses losslessly via protocol or documents deterministic loss behavior with no silent corruption claim.

- [x] **B11 — Optional USB interrupt/SOF improvement (low priority)** — **DEFERRED / KEEP POLLED**: T21 accepted (A-D OK; evaluated; final E06 bench latency mean 0.973 ms (min 0.8414, p95 1.0551, max 1.8842) and near-line-rate verified 500k/1M full-duplex do not justify interrupt/SOF complexity and `UENUM` race/stack risk; T30-only record mean 0.917 ms; revisit only if future bench proves polled USB scheduling is the bottleneck)
  - Current polled USB design avoids `UENUM` race with USART ISR.
  - Action: only after B01-B08 if latency/loop measurements demand; if used, limit ISR to event flags/SOF timing and serialize `UENUM` access.

- [x] **B12 — Remove dead/unused code and verify map after changes** — T16 accepted (A-D OK; portable/test helpers documented + GC-verified)
  - Current unused/largely unused: `usb_cdc_suspend()`, `usb_cdc_activity()`, `ring_push_buf()`, `ring_pop_buf()`, `ring_clear_overflow()` (unused; will be used by A01).
  - Acceptance: no dead helpers left in map unless intentionally part of API/tests; flash/RAM map recorded.
- [x] **B13 — Full-duplex 16U2 CPU path (found on bench T24/E06):** TX UDRE ISR 92 cycles/byte + RX 58 = 150/160 left main starved; T28 accepted (A-D OK; naked TX ISR 62 cyc + RX 58 = 120/160=75%; host 9606/0, HAL 3971/0; flash 7502/RAM 392); T29 accepted (A-D OK; 16-bit partial timing fast path, kick/DTR/diag/halt no-op reductions; flash 7444/RAM 393; host 9630/0, HAL 3986/0); E06 after T29: tx/rx 500k verified ~100kB/s, duplex 16k/32k/100k verified ~99.9 device kB/s, full 500k duplex still missed ~273-279 B late -> T30 fixed remaining hot path; final E06/T31 closes the full-duplex 500k/1M gap losslessly (zero counters).
- [x] **B14 — Full-duplex 500 KB lossless margin (found on bench T24/E06):** optimize remaining main-loop/poller/copy hot-path CPU safely; **T30 accepted A-D OK** (diff `6d307a4f…`; unrolled copies 10->4.625 cyc/B; EP2/EP3 pair 1489->738 cyc; flash 7642/RAM 393; portable 15200/0, HAL 3986/0, python 251 at T30 acceptance -> 266 after T31 benchmark tests), flashed + readback-verified; E06 retest: tx/rx 500k verified zero loss, latency mean 0.917 ms, echo duplex 16k/32k/100k/250k/300k verified zero 16U2/2560 counters. Remaining >300k echo overflow diagnosed as **2560 peer RX ring overflow from ~0.15-0.17% clock-rate mismatch** (16U2 TX 100.14 kB/s vs 2560 TX 100.00 kB/s measured by 2560 micros; 2560 DONE `rx_overflow` 70/149/~325 B for 350k/400k/500k, loss grows linearly after ~3.06 s; host received every byte 2560 echoed; instrumentation showed both 2560 rings saturate) — not a 16U2 defect. T31 independent full-duplex peer/harness mode validates sustained 500k (host 99.815/agg 199.629/device 99.98 kB/s) and 1M B (host 99.825/agg 199.649/device 99.98 kB/s) losslessly with zero counters (`benchmark-20261224-191634.json`, `benchmark-20261224-191725.json`).
- [x] **B15 — Echo benchmark clock-drift limitation (found on bench T30/E06):** **CLOSED/DOCUMENTED** — T31 accepted A-D OK; ECHO `duplex` >~300k B overflows the 2560 reference peer's 255 B RX+TX rings because the 16U2 ceramic resonator runs ~0.15-0.17% faster than the 2560 clock (loss 70/149/~325 B at 350k/400k/500k; host receives all echoed bytes); fixed 1 Mbaud bridge cannot lockstep frequencies; limitation documented in sketch header, harness docstring/help, host/README; new independent full-duplex mode validates sustained 500k/1M losslessly.

---

## 3. Protocol, Descriptor and Host Robustness

- [x] **C01 — Fixed serial number strategy** — T10 accepted (A-D OK; iSerialNumber=0, serial string removed; host 7122/0; 6948/380 size) (`descriptors.c:35`, `118-124`): every board currently reports `MSP430Prog-0001`; multi-board COM/by-id collision. Fix: EEPROM-provisioned serial or `iSerialNumber=0`; update tests/docs.
  - **Acceptance:** decision documented; host enumeration behavior recorded.
- [x] **C02 — Gate interface/endpoint/class requests on configured state** — T09 accepted (A-D OK; host 7123/0; 6964/380 size) (`usb_cdc_proto.c:121-205`, `299-376`): currently accepted before `SET_CONFIGURATION`; tests encode this. Fix: gate on `u->configured`; configure in tests.
  - **Acceptance:** unconfigured CDC requests stall; configured tests pass.
- [x] **C03 — Decide strict wLength policy** — T09 accepted (A-D OK; uniform min(reply_len,wLength) policy) (`usb_cdc_proto.c:122,278,300`): GET_STATUS requires exactly 2; GET_CONFIGURATION/GET_INTERFACE stall on 0. Either keep strict and document or accept/truncate uniformly; update tests if changed.
- [x] **C04 — Widen control IN remaining length** — T09 accepted (A-D OK) (`usb_cdc_proto.c:450`): `remain` cast to `uint8_t`; latent truncation for replies >255 B. Fix: use `uint16_t remain`; add bounds/static assertions for `in_ram[8]`/`out_buf[7]`.
- [x] **C05 — Initial SERIAL_STATE behavior** — T09 accepted (A-D OK) (`usb_cdc_proto.c:384,605-609`): initial DCD|DSR state never notified until an error; Break/Ring never generated. Decide whether to queue an initial notification after configuration; document DCD/DSR/Break/Ring behavior.
- [x] **C06 — Line-coding/control-line validation strictness** — T09 accepted (A-D OK) (`usb_cdc_proto.c:80-98,360`): 1.5 stop bits accepted for all data widths; SET_CONTROL_LINE_STATE rejects reserved bits instead of ignoring. Decide/document; adjust tests if behavior changes.
- [x] **C07 — VID/PID/bcdDevice/AT-protocol identity risk** — T10 accepted (A-D OK; risk documented in source, defaults preserved) (`fw_config.h:21-29`, `descriptors.c:19-57`): default Arduino VID/PID `2341:0042` with same bcdDevice; protocol 0x01 may attract modem AT probing. Document intentional compatibility and trademark/USB-IF risk; consider bumping bcdDevice for custom firmware; keep Arduino IDE/avrdude compatibility requirement explicit.
- [x] **C08 — TX overflow reporting claim** — T10 accepted (A-D OK; atomic TX overflow report implemented + structural note) (`BRIDGE_FIRMWARE.md:488-492`, `main.c:165`, `avr_usb.c:241`): doc claims TX-ring overflow gets same overflow/SERIAL_STATE reporting; TX overflow is never polled and `ring_push(tx)` result ignored. Fix: check/clear `uart_tx_ring()->overflow` and report, or correct docs (current TX ring cannot overflow by design).
- [x] **C09 — 57600 baud accuracy/doc/divisor** — T23 accepted (A-D OK; +2.12% documented, divisor caveat) (`mode_sel.c:95-101`, `BRIDGE_FIRMWARE.md:307`, `reflash.md:290`): actual `U2X=0,UBRR=16` = 58,823.5 baud = **+2.12%**, not +0.39% (manual Table 18-12 p.175 says 2.1%). Fix docs; consider `U2X=1,UBRR=34` = -0.79% unless Arduino legacy compatibility requires the exception; document matching 2560 behavior.
  - **Acceptance:** docs/tests match chosen divisor and error.
- [x] **C10 — 1200-baud touch worked-example contradiction** — T23 accepted (A-D OK) (`BRIDGE_FIRMWARE.md:397` vs `mode_sel.c:164-166`): example says host may optionally deassert DTR then following 115200 retunes without another pulse; code deassert enters probe and clears `coding_valid`. Fix example text or add latch state if intended; add deassert-path test.
- [x] **C11 — DTR toggle re-arm doc error** — T23 accepted (A-D OK) (`BRIDGE_FIRMWARE.md:744-746`): after 5 s timeout `coding_valid` cleared; DTR toggle alone does not re-arm. Fix wording to require fresh line coding (+DTR asserted/edge).
- [x] **C12 — Stack-usage documentation correction** — T23 accepted (A-D OK) (`BRIDGE_FIRMWARE.md:421-427`): worst chain is slightly larger through `mode_sel_on_line_coding` (~53 B main chain + 17 B ISR ~70 B), still inside 139 B; update doc.
- [x] **C13 — HANDOFF clock inconsistency** — T23 accepted (A-D OK) (`HANDOFF.md:24` says 16 MHz crystal; docs/schematic say ceramic resonator): fix wording.
- [x] **C14 — Remove/update performance and feature claims** — T23 accepted (A-D OK; stale claims removed) in README/HANDOFF/BRIDGE_FIRMWARE: 2 Mbaud selectable, reusable board profiles, "ISR-driven UART/zero-wait forwarding", "measured throughput/latency", "no TX interrupt needed". Align with locked 1 Mbaud contract and actual implementation after B01-B08.
- [x] **C15 — Fix defective 16-bit millisecond wrap test** — T11 accepted (A-D OK after R-D repair; host 8397/0 + HAL 448/0) (`test_usb_cdc.c:1626-1633`): currently latches 0xFFF0 and checks 0xFFF1 (never crosses 0xFFFF->0x0000). Fix test to latch near 0xFFFF and verify flush at 0x0000+; update BRIDGE_FIRMWARE test-coverage claim.
- [x] **C16 — Expand tests and fix test defects** — T11 accepted (A-D OK; bounded AVR HAL simulation harness + portable coverage; bench-only scope documented):
  - `host-tests/Makefile` excludes `main.c`, `avr_usb.c`, `avr_uart.c`: add HAL/main tests or a simulation/hardware-in-the-loop harness covering A01-A19.
  - Configuring tests: `test_cdc_requests` runs unconfigured; update if C02 chosen.
  - Fixed serial tests lock in `"MSP430Prog-0001"`; update if C01 chosen.
  - Overlapping `memcpy` in `usb_cdc_setup(&u, u.setup)` helper calls is UB; use local copy/`memmove`.
  - Add tests for overflow saturation/recovery, flush ordering, 2M line coding virtual rejection, 1200 deassert path, CLEAR_FEATURE repeated halt, initial SERIAL_STATE.
- [x] **C17 — Board profile abstraction and build overrides** — T12 accepted (A-D OK; board_profile.h, override hooks; host 8397/0 + HAL 448/0) (`fw_config.h`, `Makefile:55-57`, `main.c` pins, `descriptors.c`, endpoints): README goal not implemented; pins/LEDs/DTR/UART1/endpoints/IDs/probe baud hardcoded; `CFLAGS :=` blocks `-D` overrides; several macros lack `#ifndef`. Fix: board-profile header + `#ifndef` guards + `EXTRA_CFLAGS`/`CPPFLAGS`; include regulator note (`REGCR.REGDIS` for 3.0-3.6 V boards only).
- [x] **C18 — Add compile-time checks** — T12 accepted (A-D OK; ring/DPRAM/descriptor/profile checks active) for ring power-of-two size, `ring_init` size, DPRAM bank-aware budget, descriptor lengths/initializer consistency; keep check_size limits aligned.

---

## 4. Hardware Validation and Acceptance

- [ ] **E01 — Baseline:** **PARTIAL** — full stock flash/EEPROM/fuses backup at `backups\16u2-backup-20261224-143702\` (gitignored; flash SHA-256 `1850cf5e…`), fuses LFUSE `0xFF`/HFUSE `0xD9`/EFUSE `0xF4`/LOCK `0xFF` read, stock 4 KiB DFU bootloader preserved (`0x3000-0x3FFF`, SHA-256 `e441d3c0…`), T30/T31/firmware images flashed+readback-verified repeatedly; build/host tests/size guard pass. Still to record: physical board-revision/resonator marking (bench record notes a second-hand Mega 2560 R3).
- [ ] **E02 — Validate P0 register-sequence fixes on hardware:** **PARTIAL** — enumerated `USB\VID_2341&PID_0042` (historical pre-rebrand T30 image `MSP430Prog USB Bridge`, COM13/Windows 10 22H2 build 19045 usbser.sys; current default strings are neutral `ATmega16U2` / `ATmega16U2 USB Bridge`), avrdude uploads, boot path, PING/latency/throughput verified; still open: scope-level P0 register stress (SET_ADDRESS normal + abort before status IN, halt/unhalt EP2/EP3 queued data, UEINTX/FIFOCON order, flush during SET_LINE_CODING/SET_CONFIGURATION, baud switch mid-TX, bus reset EORSTI race, PLL/CFGOK behavior).
- [ ] **E03 — Validate overflow behavior:** **PARTIAL/OPEN** — overflow behavior software-tested and observed indirectly in bench runs; still need controlled hardware RX saturation -> flush/report, RX overflow preserves TX ring, error bits/SERIAL_STATE notification behavior with host drivers.
- [ ] **E04 — Validate HWB/DFU/reset behavior:** **PARTIAL** — EFUSE `0xF4` (HWBE programmed) read, stock DFU `03EB:2FEF` present at `0x3000-0x3FFF`, ISP reset -> DFU and power-cycle -> app `2341:0042` observed, recovery/flash path works; still open: external/WDT reset formal check (and `dfu-programmer`/FLIP bench flashing; not installed on bench host).
- [ ] **E05 — Validate clock/tolerance:** **OPEN / HARDWARE-DEPENDENT** — USB enumeration and 1 Mbaud full-duplex stable on one bench board (16 MHz ceramic resonator; mean RTT 0.973 ms, near-line-rate 500k/1M transfers with zero counters); temperature/board-margin and ideally second board/resonator not yet tested; manual §20.2 ±0.25% caveat documented; do not change fuses casually.
- [x] **E06 — Benchmark 1 Mbaud full-duplex:** **CLOSED (validated, ECHO clock-drift limitation documented as B15)** — `benchmark-20261224-191634.json` (T30 16U2 + T31 2560 peer) all_verified=true: tx 500k verified host 99.972/device 100.142 kB/s zero counters; rx 500k verified 99.838/99.998 zero counters; duplex-independent 500k verified host 99.815 / aggregate 199.629 / device 99.98 kB/s zero counters; latency mean 0.973 ms (min 0.841/p95 1.055); warmup 50k OK. `benchmark-20261224-191725.json`: independent full-duplex 1,000,000 B verified host 99.825 / aggregate 199.649 / device 99.98 kB/s zero counters; only the saved records above are cited as evidence (no unrecorded repeat-run numbers). ECHO loopback (explicit `duplex` mode) verified zero counters 16k/32k/100k/250k/300k B; >300k ECHO overflows only the 2560 peer rings due to ~0.15-0.17% clock mismatch (B15; host receives every echoed byte). Harness `measured_failed` status is the strict decimal 100.0 host target (host 99.8 with overhead) while every transfer verifies and device runs ~99.98 kB/s per direction.
- [x] **E07 — Validate bootloader pass-through:** **PASS (hardware validated 2026-12-24)** — 115200 avrdude `-c wiring` uploads verified repeatedly (8130/9128/9694/9920/10500/10934/1826/1816 B); 57600 pass-through bidirectional byte echo verified with temporary 2560 echo sketch; 250000 pass-through echo verified; 1200-baud touch: line coding 1200 + DTR low stays in probe (PING works, 2560 uptime continuous), DTR assert edge enters bootloader pass-through at 115200 and resets 2560 (no PONG), followed by verified avrdude upload; 5 s idle timeout observed (after 5.5 s idle, previously-working 57600 echo no longer returns exact data -> 16U2 returned to probe/1 Mbaud; fresh 115200 upload re-armed it); virtual/OpenOCD-style line coding safety: 460800, 1M, 2M and non-8N1 57600-even with DTR toggles all stayed in probe with continuous 2560 uptime/no reset (PING PONG verified); DTR deassert/reassert and recovery exercised via the above; T31 benchmark sketch restored (10934 B verified) and independent full-duplex 100k verified post-tests. Remaining minor: OpenOCD binary not physically run (virtual-coding safety exercised via pyserial equivalent); other whitelisted bauds (9600/19200/38400/230400) share the same tested path; full stock DFU recovery path unchanged from baseline.
- [x] **E08 — Optional USB compliance:** **CLOSED AS ACCEPTED NON-COMPLIANCE** per A19/T22 — suspend/resume not implemented (bus-powered bridge, documented in `docs/suspend_and_hwb_policy.md`).
- [x] **E09 — Update status/docs** from "hardware validation pending" only with recorded evidence; record decisive limits and measured 1 Mbaud results — **DONE (T32 docs/status/bench-log sync delivered; T33 final comprehensive A-D audit accepted OK; post-audit status closeout only)**: README/HANDOFF/BRIDGE_FIRMWARE/docs/host README updated to T30/T31 final baseline and E06/E07 evidence, bench summary `docs/hardware/bench-2026-12-24/README.md` added, remaining E01-E05 partial/open dispositions preserved honestly. Standalone repository ready for owner publication (gitignored build/backup artefacts excluded).

### T34 — Neutral USB identity rebrand (ACCEPTED A-D OK; hardware-verified)

- [x] **T34 — Neutral default USB identity, build-time per-project profiles, and neutral artifact name** — **ACCEPTED A-D OK** (tracked diff `08c2f17d92a5d15f771ae03839b07f0389f472db`; profiles `msp430prog.h` SHA `72686E67…`, `atmegaprog.h` SHA `BC938A03…`). User issue: default manufacturer/product `MSP430Prog` / `MSP430Prog USB Bridge` and `msp430prog_16u2.hex` output were leftover MSP430Prog seed branding; this standalone 16U2 bridge must be reusable for ATmegaProg/SWD/other projects without identifying as MSP430Prog.
  - **Scope/evidence:** `firmware/src/board_profile.h` defaults are now `ATmega16U2` (10 chars, 22-byte descriptor) / `ATmega16U2 USB Bridge` (21 chars, 44-byte descriptor); macro names `BRIDGE_USB_*` (the same USB identity macros, renamed from the T34-era prefix by T35), VID `0x2341`, PID `0x0042`, bcdDevice `0x0100`, protocol `0x01`, LANGID `0x0409`, `iSerialNumber=0` unchanged. Added force-include-compatible per-macro-guarded profiles `firmware/profiles/msp430prog.h` (legacy `MSP430Prog` / `MSP430Prog USB Bridge`) and `firmware/profiles/atmegaprog.h` (`ATmegaProg` / `ATmegaProg USB Bridge`); `firmware/Makefile` adds `USB_PROFILE=` (force-include before `board_profile.h`, profile dependency, clear missing-file error, keeps `BOARD_PROFILE`/`CPPFLAGS`/`EXTRA_CFLAGS`) and output rename to `firmware/build/atmega16u2_bridge.elf/.hex/.map`.
  - **Verification:** clean default build 7642/393 B (same bounds; legacy profile build byte-identical to T30 legacy image hex SHA-256 `6a2f339f…`), default hex SHA-256 `7248f3aa…`, `USB_PROFILE=msp430prog` 7642/393 B (SHA-256 `6a2f339f…`), `USB_PROFILE=atmegaprog` 7642/393 B (SHA-256 `91678459…`); descriptor UTF-16LE strings verified in each HEX/ELF; static descriptor check OK incl. new profile consistency checks, portable 15200/0, HAL 3986/0, Python 266 OK; docs/commands updated to neutral default/profiles and historical bench records clearly labeled legacy without editing raw records. Hardware flash/power-cycle/enumeration + quick bench/smoke completed after A-D OK: neutral default hex SHA-256 `7248f3aa592a38700194bafc20d0934903eab57eabe549629ae53dad67016d22` flashed via JTAGICE full-image workflow (16,384 B flash + 512 B EEPROM verified; independent readback byte-identical; stock bootloader SHA `e441d3c0…` preserved); user power-cycled; Windows device `USB\VID_2341&PID_0042\6&32CC9ABE&0&1` reports `DEVPKEY_Device_BusReportedDeviceDesc = ATmega16U2 USB Bridge` (COM13); post-rebrand `duplex-independent` 500,000 B verified host 99.814 / aggregate 199.628 / device 99.98 kB/s, zero counters (`benchmark-20261224-222956.json`). T34 is the final hardware-verified firmware state (identical code to T30; descriptor string bytes only).
- [x] **T34 review gate:** independent A-D audit `OK`; hardware reflash/power-cycle/enumeration + smoke passed; post-audit docs sync/commit/push.

### T35 — Neutral `BRIDGE_*` macro namespace and attribution cleanup (ACCEPTED A-D OK)

- [x] **T35 — Rename internal compile-time macro namespace `MSP430PROG_*` -> neutral `BRIDGE_*` and neutralize remaining seed attribution comments** — **ACCEPTED A-D OK** (tracked diff `49c71052a21119ce28b1cd67fd79501f2a801474`; byte-identical default/profile binaries, no reflash/power-cycle needed). User issue: internal compile-time macros and remaining seed attribution comments across firmware/tests/tools/docs still carried MSP430Prog branding; the standalone bridge should be neutral for reuse by ATmegaProg/SWD/other projects.
  - **Scope:** renamed all bridge-owned macros to `BRIDGE_*` (USB identity/profile `BRIDGE_USB_*`, packetizer `BRIDGE_IN_FLUSH_MS`/`BRIDGE_IN_IDLE_BYTES`/`BRIDGE_IN_ZLP_GRACE_MS`, rings `BRIDGE_RX_RING_SIZE`/`BRIDGE_TX_RING_SIZE`, clock/baud/pin/boot/endpoint/DPRAM macros, and header guards `BRIDGE_*_H`) across firmware sources/headers, `firmware/profiles/msp430prog.h` + `atmegaprog.h`, `firmware/Makefile`, `firmware/tools/check_size.py`, host tests/stubs/static parser symbol lists, and active docs. Neutralized `"Part of MSP430Prog, GPL-3.0-or-later."` headers to the standalone bridge project header, file-header wording, and seed comments; kept legitimate downstream-consumer references (`MSP430Prog` name/profile/2560 firmware's own `MSP430PROG_HOST_BAUD`, historical `MSP430Prog-0001` serial guard) clearly labelled. Edited `host/benchmark_bridge.py` docstrings only (3 lines: macro rename + neutral application wording; functional code unchanged). Raw preserved bench records `docs/hardware/bench-2026-12-24/benchmark-*`, `host/bench_2560/bench_2560.ino` and `host/tests/*.py` untouched; bench summary README notes the historical `MSP430PROG_IN_FLUSH_MS` macro mentions renamed `BRIDGE_IN_FLUSH_MS` (behavior unchanged) and records the updated harness hash with the pre-T35 hash as historical (raw records only store tool name/version `0.1.0`, not a harness hash). Internal namespace is neutral `BRIDGE_*`; legacy MSP430Prog identity is only the build-time `USB_PROFILE=msp430prog` profile, not the default. No functional/codegen changes.
  - **Files changed (41):** `AUDIT_CHECKLIST.md`, `BRIDGE_FIRMWARE.md`, `DEEPSEEK_DISPATCH_PLAN.md`, `HANDOFF.md`, `README.md`; `docs/endpoint_dpram_evaluation.md`, `docs/flow_control_and_usb_interrupt_evaluation.md`, `docs/hardware/atmega16u2_reflash.md`, `docs/hardware/bench-2026-12-24/README.md`, `docs/ring_repartition_evaluation.md`; `firmware/Makefile`, `firmware/profiles/atmegaprog.h`, `firmware/profiles/msp430prog.h`, `firmware/tools/check_size.py`, `firmware/src/app.h`, `avr_uart.c`, `avr_uart.h`, `avr_usb.c`, `avr_usb.h`, `board_profile.h`, `descriptors.c`, `descriptors.h`, `fw_config.h`, `main.c`, `mode_sel.c`, `mode_sel.h`, `ring.c`, `ring.h`, `usb_cdc_proto.c`, `usb_cdc_proto.h`; `host-tests/Makefile`, `avr_sim.c`, `avr_sim.h`, `test_avr_hal.c`, `test_descriptors_static.py`, `test_usb_cdc.c`, `stubs/avr/interrupt.h`, `stubs/avr/io.h`, `stubs/util/delay.h`; `host/README.md`, `host/benchmark_bridge.py`.
  - **Verification:** clean default build (PlatformIO avr-gcc 7.3) flash/RAM **7642/393** and hex SHA-256 `7248F3AA592A38700194BAFC20D0934903EAB57EABE549629AE53DAD67016D22` (expected, byte-identical); clean `USB_PROFILE=msp430prog` 7642/393 hex SHA-256 `6A2F339FF6BB9FF98174EC7248C6ADF8A967F1E84B0492859FB8E765DD01A877`; clean `USB_PROFILE=atmegaprog` 7642/393 hex SHA-256 `91678459E96AD480E0CC9CC7CBBDF11FA69B017F2E860A34E8572D7008DD78BC`; LTO=0 8170/393 and `EXTRA_CFLAGS="-DBRIDGE_IN_FLUSH_MS=2u"` 7816/393 both pass; final default build rebuilt clean with hash above. Host tests: descriptor static check OK, portable 15200/0, HAL 3986/0, Python host suite 266 OK, `benchmark_bridge.py self-check` 8/8, `update16u2.py self-test` 12/12; `git diff --check` clean; no `BRIDGE_BRIDGE_` double prefix. Protected hashes unchanged (`host/bench_2560/bench_2560.ino` SHA-256 `F124FEB1E1172E2F81FBBDADAA325FFB85E6E256A9A940A1987CB85D7D08A120`, raw bench records untouched). `host/benchmark_bridge.py` new SHA-256 `92E4375B51956D800B10B86812A9A4965DA4E75384A3C7DB9C884F367CC90FEE` (pre-T35 `E0BD8B18CD7BD209F8317E6325B9AA75530E1BE699544471F3C5D7B7F253DCDB` historical).
  - **Next (completed):** independent T35 A-D audit returned `OK` on tracked diff `49c71052…`; binaries are byte-identical so no reflash/power-cycle is needed; owner commit/push remains.

---

## 5. Accepted Structural Limitations / Not Firmware Fixes (Document Only)

- [x] **S01 — 2 Mbaud continuous full-duplex is out of scope:** UART can generate exact 2 Mbaud (`U2X=1,UBRR=0`) and USB FS can carry it, but 16 MHz CPU without DMA, 176 B DPRAM single-bank limits, 512 B SRAM/ring, 1 ms frames and no hardware flow control make sustained full-duplex infeasible; 2 Mbaud may be burst/one-way only and is not a supported option.
- [x] **S02 — 512 B SRAM and 176 B USB DPRAM ceilings:** cannot fit 256 B RX ring + TX ring + stack; cannot double-bank both 64 B bulk endpoints; document with budget table.
- [x] **S03 — USB full-speed 1 ms scheduling/host dependency:** host scheduling can limit IN throughput; document 64 B/frame model and measured behavior.
- [x] **S04 — No hardware RTS/CTS wiring between 16U2 and 2560** on Mega 2560: overflow protection requires 2560-side protocol pacing/credits (B10) or accepted loss policy.
- [x] **S05 — No DMA / 16 MHz CPU** is the fundamental throughput ceiling.
- [x] **S06 — Ceramic resonator vs manual's crystal/external-clock USB ±0.25% requirement:** hardware limitation; document tolerance risk and bench validation.
- [x] **S07 — No USB host/OTG, no alternate USB personality, single CDC function:** out of scope as documented.
- [x] **S08 — Suspend compliance and fixed serial (if not provisioned):** either implement or explicitly accept/document.

---

## 6. Suggested Subagent Dispatch Order

1. **Batch 1 (correctness foundation):** D01-D06 + A01-A10 (including A17/A16).
2. **Batch 2 (remaining HAL/CDK robustness):** A11-A19 + C01-C08.
3. **Batch 3 (1 Mbaud performance):** B01-B08 + B12.
4. **Batch 4 (tuning/tests/docs/system control):** B05-B11 + C09-C18 + E01-E09.
5. Re-run host tests, size guard, and hardware validation after every batch; update checklist only when verified.
