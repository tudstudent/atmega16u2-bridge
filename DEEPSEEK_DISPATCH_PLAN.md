# DeepSeek-Only Dispatch Plan — ATmega16U2 Bridge

**Authority:** external control workspace workflow prompt `control/docs/refactor-project/prompts/WORKFLOW.md` and the DeepSeek standards:
- `IMPLEMENTER-DEEPSEEK.md` (I-D)
- `AUDIT-DEEPSEEK.md` (A-D)
- `REPAIR-DEEPSEEK.md` (R-D)

**Model restriction:** DeepSeek only. **No GPT implementer, no GPT audit (A-G), no GPT subworkers, no GPT prompt usage.**

**Acceptance rule for this project (user decision):** A-D `OK` is the terminal acceptance for each task and for the final audit. There is no A-G handover step.

**Locked link decision:** Fixed **1 Mbaud 8N1 full-duplex** link; 2 Mbaud is not a supported runtime/bridge option. Full definition is in `AUDIT_CHECKLIST.md` section 0.

**Current status (post-T35, 2026-12-24):** T01-T34 accepted A-D OK (including hardware-found T26-T31 and T34 neutral USB identity/profiles); T34 neutral default `ATmega16U2` / `ATmega16U2 USB Bridge` image (artifact `firmware/build/atmega16u2_bridge.hex`) is flashed/readback-verified, enumerated on Windows as `ATmega16U2 USB Bridge`, and smoke-tested (`benchmark-20261224-222956.json`, 500k independent full-duplex verified zero counters); profiles `USB_PROFILE=msp430prog` (byte-identical to legacy T30 image) and `USB_PROFILE=atmegaprog` available; T30 16U2 + T31 2560 peer hardware-validated (E06 closed, E07 PASS, ECHO B15 clock-drift limitation documented). T32 final documentation/status/bench-log sync delivered. **T33 final comprehensive A-D re-audit ACCEPTED (A-D OK)** on canonical tracked diff `398203baa460e70d56cdadc34bf2a77978ca4586` (after R-D docs-only correction of M1-M4); post-audit edits were limited to status/closeout documentation lines. **T34** (neutral default `ATmega16U2` USB identity, `USB_PROFILE=msp430prog`/`atmegaprog` build-time profiles, `firmware/build/atmega16u2_bridge.hex` artifact rename) is **ACCEPTED A-D OK** and hardware-verified (default hex SHA-256 `7248f3aa…`, legacy profile reproduces T30 image SHA-256 `6a2f339f…`, profiles 7642/393 B, all host tests green). **T35** (internal compile-time macro namespace `MSP430PROG_*` -> neutral `BRIDGE_*`, seed attribution comment cleanup, active docs sync; default/profile binaries byte-identical) is **DELIVERED pending A-D audit**. Hardware residual items E01-E05 and D06 (pass-through throughput table absent) remain honestly partial/open as recorded below and in `AUDIT_CHECKLIST.md` section 4. After T35 A-D audit, owner commits/pushes (byte-identical binaries mean no reflash/power-cycle expected).

---

## Execution Rules

1. **One active slice at a time.** Do not start all checklist items as one assignment. Keep each I-D/R-D assignment bounded to the slice below.
2. **Per-slice loop:** I-D → A-D → (if `CHANGES REQUIRED`: R-D → **same A-D session**) → repeat until A-D `OK`. Then start the next slice.
3. **Audit independence:** the A-D auditor is not the implementer/repair author. Reuse the same A-D session across rounds for that slice; do not replace it for compaction, extra rounds or disagreement.
4. **Do not skip audits.** Every slice gets its own A-D gate. The final comprehensive A-D audit happens after all implementation slices are accepted.
5. **Shared assignment/response contract:** each dispatch includes task ID/objective/required outcomes/scope/exclusions, ownership and current audit session, exact candidate/WIP, primary references, writable/protected paths, required checks/acceptance criteria, prior findings/closures and designated next recipient. Each return uses `STATUS/CANDIDATE/DELIVERED/VERIFICATION/LIMITATIONS/NEXT`; A-D returns `VERDICT/CANDIDATE/COVERAGE/FINDINGS/CLOSURES/LIMITATIONS/NEXT`.
6. **Stage gate:** after all slices in a stage have passed their slice A-D audits, dispatch an independent **Stage Final Audit (A-D)** over the whole stage (all stage slices + integrated candidate/evidence). Only an A-D `OK` closes the stage; `CHANGES REQUIRED` goes to R-D and returns to the same stage A-D auditor. Do not start the next stage until the stage gate passes.
7. **Candidate identity:** record the exact candidate at slice entry and exit (git status/diff + file list or commit if one exists). Do not overwrite/revert unexpected changes.
7. **Verification:** run required host tests, static descriptor check and size guard for changed firmware; add targeted tests for each finding. Hardware-dependent checks are marked as bench validation, not falsely claimed.
8. **Owner decisions:** any change to the locked 1 Mbaud contract, protocol requirements, scope or hardware behavior needs explicit user/orchestrator approval before incorporation.

---

## Slice List (small, focused, sequential)

Each slice lists the `AUDIT_CHECKLIST.md` IDs it must resolve. IDs not listed remain untouched.

### Stage 1 — Contract and core correctness — **STAGE 1 FINAL AUDIT: A-D OK (ACCEPTED)** (candidate diff `4cd97fac51b13c60266a614c94b4a54d36b35ec3`, host 6856/0, flash 6928, RAM 380)

- [x] **T01 — Link constant, probe/mode separation, default line coding, 2 Mbaud rejection** — **ACCEPTED A-D OK** (candidate diff hash `157be8acb2c914d5af7eb30da2326404526640c2`; 4276 host checks/0 failures; 5874/373 size).
  - Covers: **D02, D03 (code), D04, D05**.
  - Focus: `fw_config.h`, `mode_sel.c/.h`, `usb_cdc_proto.c`, host tests.
  - Outcome: single fixed 1 Mbaud link constant/divisor; probe baud decoupled from bootloader whitelist; default CDC coding derived from link constant; 2 Mbaud line coding stays virtual metadata; no 2 Mbaud physical option.
  - Acceptance: host tests pass incl. new 2M virtual-rejection test; exact 1M divisor verified.

- [x] **T02 — RX overflow recovery and RX-only flush** — **ACCEPTED A-D OK** (candidate diff hash `6a1200c65a0d55b16f95303e9fc7dd77473c78d7`; 6275 host checks/0 failures; 5866/372 size; T01 preserved).
  - Covers: **A01, A10**.
  - Focus: `ring.c/.h`, `main.c`, host tests.
  - Outcome: overflow event detection works even after counter saturation; overflow clears atomically; RX overflow flushes/resets only RX/IN path and preserves TX ring.
  - Acceptance: saturation/recovery host test; TX-ring preservation test/argument; existing tests pass.

- [x] **T03 — Flush ordering, pending USB banks, SET_CONFIGURATION reset** — **ACCEPTED A-D OK** (diff hash `6a7085595ed8c79dcdd9d2514b9ffe8a72fb7875`; host 6512/0; 6062/372 size).
  - Covers: **A02, A17**.
  - Focus: `main.c`, `avr_usb.c`, `usb_cdc_proto.c`, tests.
  - Outcome: mode/baud changes/flush applied before bulk service in same poll; pending EP2/EP3 banks discarded on mode/baud flush; `SET_CONFIGURATION` resets mode/PD7/notify state per approved behavior; old-baud byte prevented.
  - Acceptance: host/portable tests for state reset + code-level/manual verification of HAL order; no stale bytes crossing flush.

- [x] **T04 — EP0 SET_ADDRESS and control endpoint sequence** — **ACCEPTED A-D OK** (diff hash `8f14fa37a5b44def5f82f69aecf69a62b7404fbc`; host 6532/0; 6146/372 size).
  - Covers: **A03, A06 (EP0 portion), A15 (optional hardening if bounded)**.
  - Focus: `avr_usb.c` `service_ep0`, `usb_cdc_proto.c` if needed.
  - Outcome: clear HAL pending address state on new SETUP; UADD written with ADDEN=0 then only ADDEN enabled after status; EP0 uses no FIFOCON; flag clear order follows manual.
  - Acceptance: targeted test/verification of abort path; normal enumeration sequence; existing protocol tests pass.

- [x] **T05 — Endpoint halt/stall/FIFO ordering and bulk service** — **ACCEPTED A-D OK** (diff hash `4462750a1831598fecc17c7b62b7f12f8e302571`; host 6789/0; 6366/376 size).
  - Covers: **A04, A05, A06 (data-endpoint portion), A14**.
  - Focus: `avr_usb.c` `ep_clear`, `sync_halts`, `service_bulk`, `usb_hw_poll`; protocol requests if needed.
  - Outcome: STALLRQ cleared via STALLRQC; `sync_halts()` before `service_bulk()`; halted endpoints skipped; CLEAR_FEATURE(HALT) resets packetizer/toggle correctly; data endpoints clear flag then FIFOCON separately.
  - Acceptance: halt/unhalt reasoning/tests; existing tests pass; targeted host checks for any portable state change.

- [x] **T06 — USART reconfiguration during active TX** — **ACCEPTED A-D OK** (diff hash `cc5723fc5775e3a31c9560c8b3b8fa1703383983`; host 6789/0; 6416/377 size).
  - Covers: **A07**.
  - Focus: `avr_uart.c`, `main.c` if apply-timing change needed.
  - Outcome: wait for `TXC1`/safe idle before changing UBRR/framing; mode/baud changes applied without old-baud byte emission.
  - Acceptance: code/manual sequence verified; host tests unaffected; bench scope check listed for E02.

- [x] **T07 — UDINT race, Timer0 init, RX activity flag** — **ACCEPTED A-D OK** (diff hash `d33a2a25cc52c3a894ee196eaeea915d0151a2a2`; host 6822/0; 6432/376 size).
  - Covers: **A08, A09, A16**.
  - Focus: `avr_usb.c` (`usb_hw_poll` UDINT handling), `main.c`, `avr_uart.c/.h`.
  - Outcome: only observed UDINT flags cleared/re-check loop; Timer0 initialized without spurious tick; wrap-proof RX activity flag and activity-before-tick ordering.
  - Acceptance: portable tests for activity/overflow interactions; code verification of register order.

- [x] **T08 — Endpoint/clock robustness: CFGOK, PLOCK, OVERFI** — **ACCEPTED A-D OK** (diff hash `4cd97fac51b13c60266a614c94b4a54d36b35ec3`; host 6856/0; 6928/380 size).
  - Covers: **A11, A12, A13**.
  - Focus: `avr_usb.c`.
  - Outcome: check/handle `ep_alloc` CFGOK; bounded verified PLL lock with no blind attach; `OVERFI` detected/cleared and treated as error.
  - Acceptance: code-level/manual verification; existing tests pass; bench note for allocation/error injection.

### Stage 2 — Protocol, descriptors, tests, docs corrections — **STAGE 2 FINAL AUDIT: A-D OK (ACCEPTED)** (tracked diff `93c93d1b77fd2615f53c03c1197fe6957c58e7a9` + `board_profile.h`; host 8397/0; HAL 448/0; firmware 6948/380)

- [x] **T09 — Protocol state and request compliance** — **ACCEPTED A-D OK** (diff hash `427174d50aa1b214321d256ff2a1c327f238ed44`; host 7123/0; 6964/380 size).
  - Covers: **C02, C03, C04, C05, C06**.
  - Focus: `usb_cdc_proto.c/.h`, host tests.
  - Outcome: decide/implement configured-state gating, wLength policy, `uint16_t remain`, initial SERIAL_STATE policy, validation strictness; update tests to encode approved behavior.
  - Acceptance: host tests updated/pass; any user-visible protocol behavior change documented.

- [x] **T10 — Descriptor identity and config robustness** — **ACCEPTED A-D OK** (diff hash `ff4f19ea859a0a639e8be626e4521d6fd3b223b6`; host 7122/0; 6948/380 size).
  - Covers: **C01, C07, C08 (TX overflow behavior or doc decision)**.
  - Focus: `descriptors.c/.h`, `fw_config.h`, docs, tests.
  - Outcome: serial identity strategy implemented/documented; VID/PID/bcdDevice/AT protocol risk documented; TX overflow claim either implemented or corrected.
  - Acceptance: descriptor static/host tests pass; docs consistent.

- [x] **T11 — Test suite repairs and coverage expansion** — **ACCEPTED A-D OK after R-D** (tracked diff `714cfba46383527d2b8e5c7c0fe6146836b5cc71` + T11 untracked test files; host 8397/0; HAL sim 448/0; firmware 6948/380).
  - Covers: **C15, C16 (and test parts of T09/T10)**.
  - Focus: `host-tests/test_usb_cdc.c`, `host-tests/test_descriptors_static.py`, `host-tests/Makefile`, any new test harness.
  - Outcome: fix defective 16-bit wrap test; remove overlapping memcpy UB in tests/helper; add/repair coverage for overflow, flush/ordering portable logic, 2M virtual rejection, configurations, fixed serial decision; define how AVR register layer is verified (portable simulation or documented bench-only gap).
  - Acceptance: all host tests pass; new tests fail on old behavior and pass on fixed behavior.

- [x] **T12 — Board profile abstraction and build override hooks** — **ACCEPTED A-D OK** (tracked diff `93c93d1b77fd2615f53c03c1197fe6957c58e7a9` + `board_profile.h`; host 8397/0; HAL 448/0; firmware 6948/380).
  - Covers: **C17, C18**.
  - Focus: `fw_config.h`/new board profile header, `Makefile`, pin/endpoint/ID/probe-baud definitions, compile-time checks.
  - Outcome: board-specific values centralized with `#ifndef` guards and `EXTRA_CFLAGS`/`CPPFLAGS`; ring-size/DPRAM bank-aware/descriptor compile-time checks.
  - Acceptance: default build unchanged behavior/size limits; documented override example works; tests/size guard pass.

### Stage 3 — 1 Mbaud performance implementation — **STAGE 3 FINAL AUDIT: A-D OK (ACCEPTED)** (diff `77e05ad0348dfb80b9fb1339c2744b7916c8ad0c`; host 8397/0; HAL 3145/0; flash 6924/RAM 382; LTO=0 7364/382)

- [x] **T13 — Interrupt-driven UART TX** — **ACCEPTED A-D OK** (diff hash `a706b04cbdf5e44d28cc5a1cce6af4cc5ac496d9`; host 8397/0; HAL 555/0; 7136/382 size).
  - Covers: **B01**.
  - Focus: `avr_uart.c/.h`, `main.c`, host-testable logic if extracted.
  - Outcome: UDRIE1 TX ISR feeding `UDR1` from TX ring; enable/disable policy; safe interaction with `uart_apply()`/baud switch and flush.
  - Acceptance: code/ISR review; size guard; host tests pass; bench TX scope check listed.

- [x] **T14 — RX ISR optimization** — **ACCEPTED A-D OK** (diff hash `d370b71553fe08dd2a7f7d02fd143630b22b1d7f`; 58 cyc/byte; host 8397/0; HAL 1660/0; 7126/382 size).
  - Covers: **B02**.
  - Focus: `avr_uart.c`, `ring.h`/`ring.c` (inline push/specialization as appropriate).
  - Outcome: reduce RX ISR from ~132-145 cycles/byte toward <=60 cycles/byte while preserving error flags, overflow semantics, activity signal.
  - Acceptance: disassembly/cycle estimate/measurement recorded; host tests pass; no semantic regression.

- [x] **T15 — Bulk endpoint copy optimization** — **ACCEPTED A-D OK** (diff hash `f57b860dc5fc395c89b64ad2c0fc4dfbc6912c42`; host 8397/0; HAL 3053/0; 7194/382 size; 10 cyc/byte).
  - Covers: **B03**.
  - Focus: `avr_usb.c` OUT/IN copy loops, ring API.
  - Outcome: direct/contiguous ring copy with batched index updates preserving `usb_cdc_out_plan`/`in_plan` rules and backpressure.
  - Acceptance: code/cycle estimate; host tests pass; loopback/bench check listed.

- [x] **T16 — Main loop restructure and dead-code cleanup** — **ACCEPTED A-D OK** (diff hash `459dc0a9f7ead7e9ef9d59eef8b22c94ce1af50b`; host 8397/0; HAL 3145/0; 7342/382 size).
  - Covers: **B04, B12**.
  - Focus: `main.c`, `avr_usb.c`, unused helper cleanup.
  - Outcome: prioritize UART/TX/EP3 service; remove duplicate `update_dtr_pin`, skip redundant `sync_halts`/UENUM work; remove or intentionally keep unused helpers.
  - Acceptance: code review/measurement; host tests pass.

- [x] **T17 — Build tuning and memory guard** — **ACCEPTED A-D OK** (diff hash `77e05ad0348dfb80b9fb1339c2744b7916c8ad0c`; flash 6924/RAM 382; host 8397/0; HAL 3145/0; LTO=0 7364/382).
  - Covers: **B07** (and any remaining C18 guard update).
  - Focus: `Makefile`, `tools/check_size.py`, compile guards.
  - Outcome: evaluate `-flto`/targeted `-O2` within flash/RAM/stack limits; update DPRAM bank-aware guard; record flash/RAM before/after.
  - Acceptance: build/size guard/host tests pass; documented flags.

### Stage 4 — Measurements, framing tuning, system items — **STAGE 4 FINAL AUDIT: A-D OK (ACCEPTED)** (tracked diff `0a118b978839b166178a094390599fe0c124376d` + T18–T22 docs/untracked files; host 9464/0; HAL 3404/0; python 251; flash 7428/RAM 392)

- [x] **T18 — Benchmark harness and 1 Mbaud measurements** — **ACCEPTED A-D OK after R-D** (tracked diff `b9ddcbd639654671b86ac528a5194ba4d73538d6` + `benchmark_bridge.py`/test/sketch; 251 host Python tests at acceptance; hardware measurement was pending at acceptance and was later completed under E06/T30/T31).
  - Covers: **B08, D06 evidence** (and measurement input for later items).
  - Focus: benchmark tooling/docs, 2560 loopback/stream tests if available; distinguish host-only/portable harness from hardware bench.
  - Outcome: reproducible throughput/latency harness and recording template; run on hardware when available; record stock vs custom if possible.
  - Acceptance: harness commands/results documented; no unverified performance claims.
  - Follow-up status: hardware measurement was completed later under T30/T31/E06 (`docs/hardware/bench-2026-12-24/README.md`); pass-through throughput table remains absent (D06 partial; functional E07 validation only).

- [x] **T19 — Adaptive partial flush and deferred ZLP** — **ACCEPTED A-D OK after R-D** (diff hash `0a118b978839b166178a094390599fe0c124376d`; host 9464/0; HAL 3404/0; 7428/392 size; coherent ms/tick sampling).
  - Covers: **B06**.
  - Focus: `usb_cdc_proto.c`, `avr_usb.c`, host tests.
  - Outcome: tune partial flush/ZLP policy without breaking host short-packet/ZLP semantics; latency improvement argument.
  - Acceptance: host tests updated/pass incl. 64B boundary cases; behavior documented.

- [x] **T20 — Ring repartition/full-capacity evaluation and implementation** — **ACCEPTED A-D OK** (decision note `docs/ring_repartition_evaluation.md`; no ring code change at acceptance pending future measured evidence; later final E06/T31 zero-loss 500k/1M records revalidated keeping 128+128, B05 closed; tracked diff `0a118b97...` unchanged at acceptance; host 9464/0; HAL 3404/0; 7428/392 size at acceptance).
  - Covers: **B05**.
  - Focus: ring design, `fw_config.h`, tests, size/stack guard.
  - Outcome: decide based on T14/T15/T18 measurements whether to repartition (e.g. 192 RX + 64 TX full-capacity); implement only approved design with stack/size proof.
  - Acceptance: measured overflow improvement; size/stack guard and tests pass.
  - Follow-up status: B05 closed/revalidated after final E06/T31 500k/1M full-duplex zero-loss records; keep 128+128 rings.

- [x] **T21 — Endpoint/DPRAM trade-off decision and optional flow control** — **ACCEPTED A-D OK after R-D** (tracked diff `0a118b97...` unchanged; decision docs `endpoint_dpram_evaluation.md`, `flow_control_and_usb_interrupt_evaluation.md`).
  - Covers: **B09, B10, B11**.
  - Focus: decision record; if user authorizes, implement 2560-side protocol pacing/credits (may be separate repo/task) or optional USB interrupt/SOF improvements.
  - Outcome: explicit documented decision for each; do not change endpoint layout without measured justification; no unapproved cross-repo changes.
  - Acceptance: decision recorded with evidence; any approved implementation audited as its own slice.

- [x] **T22 — Suspend policy and HWB/validation documentation decisions** — **ACCEPTED A-D OK after R-D** (new `docs/suspend_and_hwb_policy.md`; tracked diff `0a118b97...` unchanged).
  - Covers: **A18, A19**.
  - Focus: docs/implementation decision; HWB manual alignment.
  - Outcome: document HWB behavior accurately; choose suspend implementation or accepted non-compliance.
  - Acceptance: docs updated; optional suspend implementation gets its own bounded task if selected.

### Stage 5 — Final documentation and acceptance

- [x] **T23 — Documentation correction sweep and structural limitations** — **ACCEPTED A-D OK** (tracked diff `105df8239535a74a45e7e10db0486457ffceefd8`; docs updated; host 9464/0; HAL 3404/0; python 251; firmware 7428/392; stale claims removed).
  - Covers: **D01, D03 (docs), D06 (docs), C09, C10, C11, C12, C13, C14, A18 (docs), S01-S08**, plus consistency with final code/perf results.
  - Focus: `README.md`, `BRIDGE_FIRMWARE.md`, `HANDOFF.md`, `docs/updating-16u2.md`, `docs/hardware/atmega16u2_reflash.md`, `AUDIT_CHECKLIST.md` statuses.
  - Outcome: fixed 1 Mbaud full-duplex contract; 2 Mbaud out-of-scope rationale; corrected 57600 math, 1200 touch, DTR re-arm, TX overflow, HWB, stack, crystal/resonator; structural limitations documented; remove all unimplemented claims.
  - Acceptance: A-D reviews docs against manual/code; no claims without evidence.

- [x] **T24 — Hardware validation execution (bench campaign)** — **COMPLETED 2026-12-24 (with E01-E05 partial/open residuals recorded below)** — bench: Arduino Mega 2560 R3 (second-hand), Windows 10 22H2 build 19045 USB 3.0 xHCI COM13 usbser.sys (manual JTAGICE wiring not used during benchmark runs); early campaign used pre-T30 images (7428/7520/7642 B over time), final T30 image 7642/393 flashed+readback-verified and T31 peer 10934/1792 uploaded/verified; stock backup under `backups\16u2-backup-20261224-143702\` (gitignored), fuses LFUSE 0xFF/HFUSE 0xD9/EFUSE 0xF4/LOCK 0xFF, stock 4 KiB DFU preserved; E07 upload exposed A20 DTR-pulse bug -> T26 fixed/retested; final E06 records `benchmark-20261224-191634.json`/`191725.json` (all_verified=true, 500k/1M zero loss) and E07 PASS (115200 uploads, 57600/250000 echo, 1200 touch, 5 s timeout, virtual-coding safety). Residuals: E01 board/resonator marking not recorded; E02 scope-level P0 register stress not run; E03 controlled hardware saturation/SERIAL_STATE check not run; E04 external/WDT reset formal check + DFU tool path open; E05 temperature/second board open; D06 pass-through throughput table absent. See `AUDIT_CHECKLIST.md` section 4 and `docs/hardware/bench-2026-12-24/README.md`.
  - Covers: **E01-E09**.

### Hardware-found fix slices

- [x] **T31 — Add sustained independent full-duplex mode to benchmark peer/harness (E06 follow-up: echo overflows 2560 peer rings after ~3 s due to ~0.16% 16U2/2560 clock-rate mismatch, not 16U2 loss)** — add a new non-echo full-duplex benchmark mode (e.g. `duplex-independent` / `full` with peer command `DUPLEX <n> <rx_seed> <tx_seed>`): host simultaneously writes pattern(rx_seed) to 2560 while 2560 simultaneously generates pattern(tx_seed) back, each direction independent at 1 Mbaud line rate; peer reports both rx/tx counts, sums, elapsed, and all rx error counters; harness runs concurrent reader/writer threads, verifies both directions and zero counters, records same throughput metrics/targets/JSON/CSV/Markdown; keep existing `echo`/tx/rx/latency behavior and tests; update peer sketch, `host/benchmark_bridge.py`, `host/tests/test_benchmark_bridge.py`, docs/protocol comments. Why: ECHO requires 2560 TX clock to exactly match 16U2 TX clock; measured 16U2 TX = 100.14 kB/s vs 2560 TX = 100.00 kB/s (both measured by 2560 micros), so at 3 s the 2560's 255+255 B rings saturate (300k echo verified zero counters; 350k loses 70 B, 400k 149 B, 500k ~325 B = linear drift). Independent full-duplex isolates the bridge directions and validates sustained 500k+ duplex losslessly. Scope: `host/bench_2560/bench_2560.ino`, `host/benchmark_bridge.py`, `host/tests/test_benchmark_bridge.py`, benchmark docs/comments only; no 16U2 firmware changes; 2560 sketch RAM/flash budget check; keep T27 sketch behavior for existing modes; A-D audit, then build/upload 2560 sketch and run benchmark/E06 record. **ACCEPTED A-D OK**: canonical tracked diff hash `8bd4091c0d9d9e5a76d2b82390009199c80f04f1` (PowerShell-pipe hash `11f6fed5…`); sketch SHA-256 `F124FEB1E1172E2F81FBBDADAA325FFB85E6E256A9A940A1987CB85D7D08A120` (10934 B flash / 1792 B RAM); benchmark_bridge.py SHA-256 `E0BD8B18CD7BD209F8317E6325B9AA75530E1BE699544471F3C5D7B7F253DCDB`; tests SHA-256 `E455EAA3767F82FF1A026E15E83A480D109864EE90DFD72653ECBF11CAC2CC4F`; README SHA-256 `3D93DCD0B0AD92600D79124B11B244556027FE1ED512852E4E516235001A8127`; host 266 tests OK, self-check 8/8; firmware T30 state unchanged (7642/393, 15200/0, 3986/0). Hardware: new 2560 sketch built 10934/1792 and uploaded/verified via bootloader pass-through; E06 records under `docs/hardware/bench-2026-12-24/` `benchmark-20261224-191634.json` (all_verified=true: tx 500k verified host 99.972/dev 100.142; rx 500k verified 99.838/99.998; duplex-independent 500k verified host 99.815 / aggregate 199.629 / dev 99.98 kB/s; latency mean 0.973 ms; warmup 50k OK; all counters 0) and `benchmark-20261224-191725.json` (independent full-duplex 1,000,000 B verified host 99.825 / aggregate 199.649 / dev 99.98 kB/s, zero counters); only the saved records are cited as evidence (no unrecorded repeat-run numbers). Note `status=measured_failed` is harness strict decimal target flag (host 99.8 < 100.0 due to host overhead); every transfer verified and device ~99.98 kB/s line rate.

- [x] **T30 — Recover full-duplex 500 KB lossless margin (E06 follow-up: rare 16U2 RX overflow/loss ~273 B/500k; 100k verified at 99.98 device/99.63 host)** — **ACCEPTED A-D OK** (tracked diff hash `6d307a4f7143b88fa63da0464ece90ba8fc065e3`; 8-byte unrolled AVR bulk copies 10->4.625 cycles/B; EP2/EP3 service pair 1489->738 cycles; inline kick/ring/timing fast paths; flash 7642/RAM 393, LTO=0 8170/393, non-default IN_FLUSH_MS=2 7816/393; portable 15200/0, HAL 3986/0, python 251; full image 16,384 B + EEPROM 512 B written and independently readback-verified incl. bootloader sha `e441d3c0…`; user power-cycled; T30 E06 retest: tx 500k verified host 99.969/device 100.142 kB/s zero counters, rx 500k verified 99.842/99.998 zero counters, latency mean 0.917 ms (`benchmark-20261224-185046.json`); duplex 16k/32k/100k verified ~99.97 device / 98.6-99.6 host kB/s zero counters, warmup 50k passes, 250k/300k echo verified zero counters; 350k/400k/500k echo fails with 2560 peer `rx_overflow` = lost bytes (70/149/~325) after ~3.06 s; instrumentation proved 2560 TX+RX rings saturate due to ~0.15-0.17% clock-rate mismatch between 16U2 resonator and 2560 clock (not 16U2 loss; host received all 2560-echoed bytes) -> T31 independent full-duplex peer mode). **Original acceptance scope:** — after T29, warmup 50k passes, tx/rx 500k verified ~100 kB/s, duplex 16k/32k/100k verified ~99.9 device kB/s; full 500k duplex still misses ~273-279 B at final 288-byte chunk (two RX-ring overflow/backlog-flush events over ~5 s) while earlier 2560 diag showed all echoed/counters 0. Optimize remaining CPU margin safely (no protocol shortcut/ring semantic break): main-loop/poller overhead, bulk copy inner loops (~10 cyc/B), USB/service fast paths, timing-sample frequency, any safe ISR savings preserving T06/T28/T29 semantics; target zero loss 500k full duplex. If evidence shows ring capacity is true limit, evaluate safe B05 path separately; do not adopt risky shortcuts. Scope: firmware hot paths/main/avr_usb/avr_uart, tests/HAL sim, docs size/perf; A-D audit then reflash/E06.

- [x] **T29 — Optimize full-duplex main-loop/partial-timing hot path (B05/B13 follow-up from E06)** — **ACCEPTED A-D OK** (diff hash `e8acbeb748a17a2db1e25e544265e5429114b7ce`; timing fast path 16-bit; kick/DTR/diag/halt fast paths; flash 7444/RAM 393; portable 9630/0; HAL 3986/0; python 251; full image flash verified 7444 + EEPROM + bootloader preserved; power cycle awaited for E06 retest). — after T28 (TX 62 cyc, RX 58=75% ISR) bench run: tx 500k verified 99.969/100.146 kB/s, rx 500k verified 99.836/99.998 kB/s, latency mean 1.00ms; duplex 4k/8k/16k verified ~99.9 device kB/s but 32k loses ~126-267 bytes (host got 32501 vs 32768; 2560 DONE got=32768 sum16=49215 elapsed 327.8ms all counters 0), full 500k duplex fails. 16U2 RX ring overflow/drop during full-duplex; suspected hot-path main overhead: `usb_cdc_in_plan` partial-wait path does 2x 32-bit `elapsed_ticks` multiplies per poll + large prologue; `uart_tx_kick` cli every loop; `update_dtr_pin` writes every loop; sample_ms_tick; optimize timing to compact 16-bit tick math/precomputed thresholds and skip no-op hot-loop work, preserve T19 semantics/tests, reflash/retest E06. Scope: `usb_cdc_proto.c/.h`, `main.c`, `avr_usb.c/.h` if needed, `avr_uart.c/.h` kick only, host/HAL tests, docs size/cycles.

- [x] **T28 — Optimize full-duplex 16U2 CPU path (TX ISR 92 cycles/byte + RX 58 = 150/160 cycles -> main starved)** — **ACCEPTED A-D OK** (diff hash `629b8ea0ecd558ad1cb26c45e2cc882e8bc8340a`; TX ISR naked asm 62 cycles/byte, RX 58, total 120/160=75%; flash 7502/RAM 392; portable 9606/0; HAL 3971/0; python 251; flashed full image 7502 verified + EEPROM/BOOTLOADER preserved; power-cycle awaited for E06 retest).
  - Bench finding: tx/rx one-way 100k verified ~100kB/s; latency ~0.95ms; duplex >128B lost bytes/timeouts; optimized TX ISR from 92 to 62 cycles/byte; reflash done verified; at acceptance E06 retest awaited power cycle (subsequently completed through T29-T31).

- [x] **T27 — Optimize/repair 2560 benchmark peer sketch for 1 Mbaud full-duplex (found on bench T24/E06)** — **ACCEPTED A-D OK after R-D** (sketch build flash 9128/RAM 1792; RX ISR 53 cyc/TX 43 cyc; ring-wrap F1/O1 fixed; host 251 OK; sketch SHA-256 `E6494AB5...6CA7`). Hardware reupload done (9128 bytes verified via pass-through); first retest hit COM8 write timeout/stuck port -> power-cycle needed and isolate. Follow-up: T31 final sketch (10934/1792, `F124FEB1…`) supersedes T27 for final E06 records.
- [x] **T26 — Fix bootloader pass-through DTR pulse compatibility (A20)** — **ACCEPTED A-D OK** (diff hash `3beea20a5277a705220df1a9f8b9f7b0b656c8f4`; portable 9606/0; HAL 3404/0; flash 7520/RAM 392) — implement mode-selector change so standard avrdude/Arduino DTR pulse (assert ~100us then release) resets 2560 and keeps pass-through at selected baud for upload until ineligible line coding or 5 s idle timeout; update tests/docs; I-D -> A-D -> R-D/same A-D; reflash and retest E07. **Follow-up: T30 image reflash + E07 retest PASS (A20 closed).**
  - Focus: bench log/evidence files as appropriate; no code edits unless a defect is found (then open a new bounded repair/implementation slice).
  - Outcome: validated P0 fixes, overflow behavior, HWB/fuse/reset, resonator/USB/1M tolerance, bootloader pass-through, 1 Mbaud full-duplex benchmark; status docs updated from pending only with evidence.
  - Acceptance: completed validation report; any failure routes to the appropriate slice/auditor.

- [x] **T25 — Final comprehensive DeepSeek audit (historical software/docs snapshot; superseded by T33)** — **ACCEPTED A-D OK** (tracked diff `105df8239535a74a45e7e10db0486457ffceefd8` + untracked candidate; host 9464/0; HAL 3404/0; python 251; flash 7428/RAM 392; LTO=0 7916/392; software/docs accepted; at that time T24/E01-E09 hardware gate remained HELD — subsequently executed under T24/T27-T31 with final E06/E07 evidence).
  - Covers: **all software/documentation slices T01-T23 and locked 1 Mbaud contract** plus all accepted slice findings/closures; at the T25 snapshot T24/E01-E09 were explicitly HELD pending physical bench and had to be reported as unverified hardware limitations (not fabricated/claimed). Historical only: physical bench validation was later executed (T24/T27-T31) with final E06/E07 evidence.
  - Scope note (historical): the T25 verdict covered the integrated software/documentation candidate; the held hardware gate was later executed on the bench and is superseded by T33 final audit.
  - Focus: independent A-D audit like the initial audit; verify exact final candidate and evidence; no GPT.
  - Outcome: final A-D `VERDICT: OK` or `CHANGES REQUIRED`/`BLOCKED`; if changes required, route to R-D and return to same final A-D.
  - Acceptance: A-D `OK` on exact final candidate; task complete (no A-G).

---

## Deferred / Decision-Only Items — Current Dispositions (updated 2026-12-24)

- **B09** endpoint/DPRAM layout changes — **CLOSED / NOT APPLICABLE for current contract**: T21 evaluation accepted; measured bench traffic is symmetric (tx/rx ~100 kB/s each way) and double-banking both 64 B bulk endpoints is structurally impossible in 176 B DPRAM; keep current EP0 16 + EP1 16 + EP2 64 OUT + EP3 64 IN single-bank layout. Revisit only for a future measured strongly asymmetric workload with explicit owner approval.
- **B10** 2560-side flow control/pacing — **DEFERRED / OUT OF REPOSITORY SCOPE**: T21 recommendation documented in `docs/flow_control_and_usb_interrupt_evaluation.md`; no wired RTS/CTS on Mega 2560; requires owner approval and separate MSP430Prog/2560 protocol task. Final E06/T31 records show zero loss at 500k/1M full-duplex under the tested Windows 10 22H2 build 19045 host with no flow control, so this remains a future-guarantee option rather than a current loss fix; do not modify sibling repositories; revisit only with explicit owner authorization and measured need.
- **B11** USB interrupt/SOF — **DEFERRED / KEEP POLLED**: T21 evaluation accepted; final E06 bench latency mean 0.973 ms (T30-only 0.917 ms), near-line-rate 500k/1M one-way/independent full-duplex verified zero counters; does not justify interrupt/SOF complexity/stack risk. Revisit only if future measurements prove polled USB scheduling is the limiting bottleneck.
- **A19** suspend/resume — **CLOSED / ACCEPTED NON-COMPLIANCE**: T22 policy note `docs/suspend_and_hwb_policy.md`; bus-powered Mega 2560 bridge keeps clock/PLL running, no sleep, no remote wakeup; E08 recorded as accepted limitation, not an open implementation task.
- **E05** clock/tolerance — **OPEN / HARDWARE-DEPENDENT**: USB enumeration/1 Mbaud stability at temperature/power cycles and ideally second board/resonator; cannot close with one bench board yet. Do not change fuses casually; document ceramic-resonator caveat.
- **E06** benchmark 1 Mbaud full-duplex — **CLOSED (validated, with documented ECHO clock-drift limitation)** — records under `docs/hardware/bench-2026-12-24/`; T30 accepted/flashed/readback-verified (7642/RAM 393); T31 independent full-duplex peer/harness mode accepted and 2560 sketch uploaded/verified (10934/1792): `benchmark-20261224-191634.json` all_verified=true — tx 500k verified (host 99.972/dev 100.142 kB/s), rx 500k verified (99.838/99.998), duplex-independent 500k verified (host 99.815/agg 199.629/dev 99.98 kB/s), latency mean 0.973 ms, warmup 50k OK, all counters 0; `benchmark-20261224-191725.json` independent full-duplex 1,000,000 B verified (host 99.825/agg 199.649/dev 99.98 kB/s, zero counters); only the saved records are cited as evidence (no unrecorded repeat-run numbers). ECHO loopback verified zero counters through 300k B; >300k ECHO overflows 2560 peer rings only because of ~0.15-0.17% 16U2-vs-2560 clock mismatch (B15; not 16U2 loss; host receives every echoed byte). `measured_failed` status reflects strict decimal host target (99.8<100.0) while all verifications and device line rate pass.
- **E07** bootloader pass-through — **PASS (hardware validated 2026-12-24)**: 115200 uploads repeatedly verified; 57600 and 250000 pass-through bidirectional echo verified with temporary 2560 echo sketches; 1200-baud touch deassert path stays probe and DTR assert enters bootloader at 115200 + resets 2560 followed by verified avrdude upload; 5 s idle timeout verified behaviorally (57600 echo stops after 5.5 s idle; fresh upload re-arms); virtual coding 460800/1M/2M and non-8N1 57600-even with DTR toggles stay probe with continuous 2560 uptime/no reset; T31 sketch restored/verified (10934 B) and 100k independent full-duplex re-verified.
- **E08** optional USB compliance — **CLOSED AS ACCEPTED NON-COMPLIANCE** per A19/T22 (no suspend implementation).
- **E01/E02/E03/E04/E09** — **PARTIAL (residuals honest; E09 done by T32 + T33 A-D OK)**: E01 backup (`backups\16u2-backup-20261224-143702\`, gitignored, flash SHA `1850cf5e…`), fuses LFUSE `0xFF`/HFUSE `0xD9`/EFUSE `0xF4`/LOCK `0xFF`, bootloader SHA `e441d3c0…`, T30/T31 image hashes done; physical board-revision/resonator marking to record. E02 flash/verify/enumeration/boot path/PING/throughput done (historical pre-rebrand T30 image: `2341:0042` `MSP430Prog USB Bridge`, COM13 usbser.sys; current default strings neutral `ATmega16U2` / `ATmega16U2 USB Bridge`); scope-level P0 register stress (SET_ADDRESS abort/halt queue/bus-reset race) still open. E03 overflow behavior software-tested/observed indirectly in bench runs; controlled hardware saturation + `SERIAL_STATE`/driver-level check still open. E04 EFUSE `0xF4`/HWBE confirmed, stock DFU present (`0x3000-0x3FFF`), ISP reset -> `03EB:2FEF` and power-cycle -> app `2341:0042` observed; external/WDT formal reset check and DFU tool flashing (not installed) open. E09 final docs/status/bench-log sync **delivered by T32 and confirmed by T33 A-D OK** (post-audit status closeout only). D06 pass-through throughput table absent (functional E07 validation only).

### Post-T30 Closeout (T31/E06/E07 hardware done; T32 docs sync delivered; T33 final audit accepted)

- [x] **T32 — Final documentation/README/HANDOFF/bench-log sync** — **DELIVERED**: updated `README.md`, `HANDOFF.md`, `BRIDGE_FIRMWARE.md`, `docs/updating-16u2.md`, `docs/hardware/atmega16u2_reflash.md`, `host/README.md` and stale decision-note baselines to the final T30/T31 state (flash 7642/12288, RAM 393/400/7 B under/119 B raw, LTO=0 8170/393, IN_FLUSH_MS=2 7816/393; portable 15200/0, HAL 3986/0, Python 266 (206+60), benchmark self-check 8/8); added `docs/hardware/bench-2026-12-24/README.md` summary/table with E06 final records (500k/1M verified zero loss, host ~99.8/device ~99.98-100.14 kB/s, latency mean 0.973 ms, strict-target `measured_failed` caveat, ECHO B15 clock-drift limitation); recorded E07 PASS evidence and E01-E05/D06 honest partial/open dispositions; fixed T31 README nits (combined `mismatch_count` wording; `~6.25 KiB (~6.4 kB decimal)` stack headroom); synced `AUDIT_CHECKLIST.md`/this plan statuses. No code/tests/firmware/bench-record edits and no commit.
- [x] **T33 — Final comprehensive DeepSeek A-D re-audit** of integrated final candidate after T26-T32 + hardware evidence/docs (supersedes T25 snapshot) — **ACCEPTED A-D OK** after one R-D docs-only repair round (M1 Windows 10 host OS metadata note, M2 HWB/DFU/RAM-stack stale wording fixed, M3 personal/local paths removed, M4 unrecorded repeat-run numbers removed; O1/O3/O4 docs clarifications folded in; raw records/code/sketch/harness untouched). Audited candidate canonical tracked diff `398203baa460e70d56cdadc34bf2a77978ca4586`; independent rebuild/tests exact (7642/393, 15200/0, 3986/0, 266 Python, 8/8 self-check, peer 10934/1792); publish-readiness verified (no ignored build/backup artefacts staged, LICENSE consistent, links OK). Post-audit edits limited to status/closeout lines; standalone repo ready for owner commit/push.

### Post-T33 identity rebrand

- [x] **T34 — Neutral default USB identity, per-project build-time USB identity profiles, and neutral artifact name** — **ACCEPTED A-D OK** (tracked diff `08c2f17d92a5d15f771ae03839b07f0389f472db`; profiles `msp430prog.h` SHA `72686E67…`, `atmegaprog.h` SHA `BC938A03…`). Hardware: neutral default hex SHA `7248f3aa…` flashed/readback-verified (16,384 B full image + 512 B EEPROM; bootloader preserved); Windows COM13 `BusReportedDeviceDesc = ATmega16U2 USB Bridge`; smoke `benchmark-20261224-222956.json` independent 500k full-duplex verified host 99.814 / aggregate 199.628 / device 99.98 kB/s zero counters. User issue: default manufacturer/product `MSP430Prog` / `MSP430Prog USB Bridge` and build output `msp430prog_16u2.hex` were leftover MSP430Prog seed branding; the standalone bridge must be reusable for ATmegaProg, SWD and other projects without identifying as MSP430Prog (no ATmegaProg identity profile existed yet).
  - Scope: update `firmware/src/board_profile.h` defaults to neutral `ATmega16U2` (10 chars / 22-byte descriptor) and `ATmega16U2 USB Bridge` (21 chars / 44-byte descriptor), keeping the USB identity macro names (now `BRIDGE_USB_*` after the T35 namespace rename), VID `0x2341`, PID `0x0042`, bcdDevice `0x0100`, interface protocol `0x01`, LANGID `0x0409`, `iSerialNumber=0`; update descriptor comments/byte lists in `board_profile.h`/`descriptors.c`/`descriptors.h` to standalone ATmega16U2 bridge wording. Add force-include-compatible, per-macro `#ifndef`-guarded `firmware/profiles/msp430prog.h` (`MSP430Prog` / `MSP430Prog USB Bridge`) and `firmware/profiles/atmegaprog.h` (`ATmegaProg` / `ATmegaProg USB Bridge`) with matching counts/UTF-16LE bytes. Update `firmware/Makefile`: `USB_PROFILE ?=` convenience force-including `profiles/$(USB_PROFILE).h` before `src/board_profile.h` with profile header dependency and clear missing-file error, keeping `BOARD_PROFILE`/`CPPFLAGS`/`EXTRA_CFLAGS`; rename target/output to `firmware/build/atmega16u2_bridge.elf/.hex/.map`. Update `host-tests/test_usb_cdc.c` default strings and `host-tests/test_descriptors_static.py` default strings + focused consistency checks for both profile headers; no logic/ISR changes. Update docs/commands (`README.md`, `HANDOFF.md`, `BRIDGE_FIRMWARE.md`, `host/README.md`, `docs/updating-16u2.md`, `docs/hardware/atmega16u2_reflash.md`, `docs/suspend_and_hwb_policy.md`, demo bench README reproduce commands, `AUDIT_CHECKLIST.md`, this plan) to neutral defaults/profiles and label historical raw records accurately without editing raw `docs/hardware/bench-2026-12-24/benchmark-*` files, `bench_2560.ino`, `benchmark_bridge.py`, or `host/tests/*.py`.
  - Verification evidence: clean default build (avr-gcc 7.3) flash 7642/12288 B, static RAM 393/400 B guard; `.hex` SHA-256 `7248f3aa…`; default HEX contains only `ATmega16U2` / `ATmega16U2 USB Bridge` UTF-16LE strings (no `MSP430Prog`/`ATmegaProg`). Clean `USB_PROFILE=msp430prog` build 7642/393, SHA-256 `6a2f339f…` (byte-identical to the historical T30 bench image, confirming only descriptor strings changed), contains legacy `MSP430Prog` / `MSP430Prog USB Bridge`. Clean `USB_PROFILE=atmegaprog` build 7642/393, SHA-256 `91678459…`, contains `ATmegaProg` / `ATmegaProg USB Bridge`. LTO=0 build 8170/393 B and `EXTRA_CFLAGS="-DBRIDGE_IN_FLUSH_MS=2u"` build 7816/393 B both pass cleanly. Host tests: static descriptor check OK (now verifies both profiles' guards/counts/UTF-16LE bytes), portable 15200/0, HAL 3986/0, Python host suite 266 OK, `git diff --check` clean. Missing-profile build (`USB_PROFILE=doesnotexist`) fails with clear message (`available profiles: atmegaprog msp430prog`).
  - Next (completed): independent T34 A-D audit `OK`; flash/power-cycle/enumeration check and quick bench/smoke passed on the neutral-default image; status/docs synced for owner commit/push.

### Post-T34 neutral namespace cleanup

- [x] **T35 — Rename internal compile-time macro namespace `MSP430PROG_*` -> neutral `BRIDGE_*`, neutralize seed attribution comments, sync active docs** — **ACCEPTED A-D OK** (tracked diff `49c71052a21119ce28b1cd67fd79501f2a801474`; default/profile hex hashes identical to pre-T35: `7248F3AA…` / `6A2F339F…` / `91678459…`; no reflash/power-cycle needed). User issue: internal compile-time macros (`MSP430PROG_*`) and remaining seed attribution comments/files still carried MSP430Prog branding; the standalone bridge should be neutral for reuse by ATmegaProg/SWD/other projects. Scope: rename all bridge-owned macros to `BRIDGE_*` (USB identity/profile `BRIDGE_USB_*`, packetizer `BRIDGE_IN_FLUSH_MS`/`BRIDGE_IN_IDLE_BYTES`/`BRIDGE_IN_ZLP_GRACE_MS`, rings `BRIDGE_RX_RING_SIZE`/`BRIDGE_TX_RING_SIZE`, clock/baud/pin/boot/endpoint/DPRAM macros, header guards `BRIDGE_*_H`) across `firmware/src/*`, `firmware/profiles/msp430prog.h` + `atmegaprog.h`, `firmware/Makefile`, `firmware/tools/check_size.py`, `host-tests/**` (sources/stubs/static parser symbol lists/Makefile comments), and active docs; replace `"Part of MSP430Prog, GPL-3.0-or-later."` and seed file-header wording with standalone ATmega16U2 bridge project wording; update `host/benchmark_bridge.py` docstrings only (3 mentions: `MSP430PROG_IN_FLUSH_MS` -> `BRIDGE_IN_FLUSH_MS`, neutral application wording; functional code unchanged). Keep legitimate downstream-consumer references (`MSP430Prog` name/profile/2560 firmware's own `MSP430PROG_HOST_BAUD`, historical `MSP430Prog-0001` serial guard) labelled; legacy MSP430Prog USB identity is only the build-time `USB_PROFILE=msp430prog` profile, not the default. Touch no raw preserved bench records `docs/hardware/bench-2026-12-24/benchmark-*`, no `host/bench_2560/bench_2560.ino`, no `host/tests/*.py`, no functional/codegen changes. Bench summary README notes historical `MSP430PROG_IN_FLUSH_MS` mentions renamed `BRIDGE_IN_FLUSH_MS` (behavior unchanged) and updates the harness SHA-256 to `92E4375B51956D800B10B86812A9A4965DA4E75384A3C7DB9C884F367CC90FEE` with pre-T35 hash `E0BD8B18…DCDB` noted as historical (raw records only store tool name/version `0.1.0`, not harness hash). Files changed (41): `AUDIT_CHECKLIST.md`, `BRIDGE_FIRMWARE.md`, `DEEPSEEK_DISPATCH_PLAN.md`, `HANDOFF.md`, `README.md`, `docs/endpoint_dpram_evaluation.md`, `docs/flow_control_and_usb_interrupt_evaluation.md`, `docs/hardware/atmega16u2_reflash.md`, `docs/hardware/bench-2026-12-24/README.md`, `docs/ring_repartition_evaluation.md`, `firmware/Makefile`, `firmware/profiles/{atmegaprog,msp430prog}.h`, `firmware/tools/check_size.py`, `firmware/src/*` (app.h, avr_uart.c/.h, avr_usb.c/.h, board_profile.h, descriptors.c/.h, fw_config.h, main.c, mode_sel.c/.h, ring.c/.h, usb_cdc_proto.c/.h), `host-tests/Makefile`, `host-tests/{avr_sim.c,avr_sim.h,test_avr_hal.c,test_descriptors_static.py,test_usb_cdc.c}`, `host-tests/stubs/avr/{interrupt.h,io.h}`, `host-tests/stubs/util/delay.h`, `host/README.md`, `host/benchmark_bridge.py`. Verification evidence: clean default build (avr-gcc 7.3) 7642/12288 flash, 393/400 static RAM guard, hex SHA-256 `7248F3AA592A38700194BAFC20D0934903EAB57EABE549629AE53DAD67016D22` (byte-identical); clean `USB_PROFILE=msp430prog` 7642/393 hex SHA-256 `6A2F339FF6BB9FF98174EC7248C6ADF8A967F1E84B0492859FB8E765DD01A877`; clean `USB_PROFILE=atmegaprog` 7642/393 hex SHA-256 `91678459E96AD480E0CC9CC7CBBDF11FA69B017F2E860A34E8572D7008DD78BC`; LTO=0 8170/393, `EXTRA_CFLAGS="-DBRIDGE_IN_FLUSH_MS=2u"` 7816/393 both pass; final default rebuilt clean with same hash; descriptor static check OK, portable 15200/0, HAL 3986/0, Python suite 266 OK, benchmark self-check 8/8, update16u2 self-test 12/12; `git diff --check` clean; no `BRIDGE_BRIDGE_` double prefix; protected `host/bench_2560/bench_2560.ino` SHA-256 `F124FEB1…D08A120` and raw records unchanged. Next (completed): independent T35 A-D audit returned OK on tracked diff `49c71052…`; binaries byte-identical, no reflash/power-cycle needed; owner commit/push of the branding/profile/namespace cleanup is the remaining mechanical closeout.

---

## Suggested Next Action

T35 accepted A-D OK; T34 hardware-verified neutral identity; both are ready for owner commit/push (no reflash/power-cycle needed; default identity image on the board is byte-identical). Remaining E01-E05/D06 items are optional future bench residuals documented honestly; B05/B09/B10/B11/A19 policies remain as recorded in deferred items.
