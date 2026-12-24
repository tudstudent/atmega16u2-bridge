# A18/A19 / T22 — HWB/PD7 Reset Behavior and USB Suspend Policy

Status: **decision/documentation note (T22); no production firmware, test,
descriptor or build change**. T23 (and T32 final sync) integrated the
corrected wording and the suspend decision into the user documentation.
Hardware bench 2026-12-24 observed EFUSE `0xF4` (HWBE programmed), ISP reset
-> stock DFU `03EB:2FEF`, and power cycle -> custom application `2341:0042`;
external/WDT reset formal verification remains open (E04 partial). Suspend
accepted non-compliance is closed as E08 (no suspend current or host-resume
instrumentation claimed); see `docs/hardware/bench-2026-12-24/README.md` and
`AUDIT_CHECKLIST.md` section 4.

* **A18 — HWB/PD7 reset:** PD7/HWB is an input sampled at the reset rising
  edge when the HWBE fuse is programmed (extended fuse default `0xF4`, bit 3 =
  0). The board's RN3D 1 kohm pulldown holds PD7 low whenever the pin is
  tri-stated, including reset. Firmware can only drive PD7 high after reset,
  so it cannot make HWB high at a later reset. No firmware fix exists for the
  reset sample. The misleading claims in `BRIDGE_FIRMWARE.md` were corrected
  in T23/T32; bench 2026-12-24 read EFUSE `0xF4` (HWBE programmed), observed
  ISP reset -> DFU and power cycle -> app; external/WDT reset formal
  verification remains open (E04).
* **A19 — USB suspend:** Accept and document **non-compliant USB suspend
  behavior** for this bus-powered bridge. Keep the current firmware behavior:
  `SUSPI`/`WAKEUPI` are acknowledged and ignored, `FRZCLK` stays clear, the
  PLL/USB clock stay running, and the CPU never sleeps. No suspend/resume
  implementation is added in T22. Any future suspend implementation is a
  separate bounded task with its own tests and E08 bench evidence.

## Part A — A18: HWB/PD7 at reset

### Manual and schematic facts

Source: ATmega8U2/16U2/32U2 datasheet 7799D-AVR-11/10 (official manual text
`doc7799.pdf`), Mega 2560 Rev3 schematic facts already recorded in
`BRIDGE_FIRMWARE.md:89-99`.

* **Sampling rule.** Section 23.6.3 p.231: when the HWBE fuse is enabled, the
  PD7/HWB pin is configured as **input during reset and sampled during the
  reset rising edge**. If PD7/HWB is `0` at that edge, the reset vector is set
  to the Boot Loader Reset address and the Boot Loader executes (Figure 23-3,
  p.232). Table 23-5 p.231: HWBE = 0 (programmed) means PD7/HWB is used
  during reset to force bootloader execution; HWBE = 1 (unprogrammed) means
  PD7/HWB cannot be used to force bootloader execution.
* **Default fuse.** Table 25-3 p.247, Extended Fuse Byte: default value
  `0xF4`; bit 3 HWBE default is `0 (programmed)` (note: fuses read logical
  `0` when programmed).
* **PD7 during reset.** Section 2.2.6 p.5 and section 12.2.1 p.68: Port D pins
  are **tri-stated when a reset condition becomes active**, even if the clock
  is not running. A prior `DDRD`/`PORTD` output-high setting is therefore not
  maintained through reset.
* **Board wiring.** Mega 2560 Rev3: 16U2 PD7 (pin 13, HWB/CTS/DTR) is pulled
  to GND through RN3D (1 kohm) and AC-coupled through C7 (100 nF) to the 2560
  RESET path (`BRIDGE_FIRMWARE.md:98`, `docs/updating-16u2.md:536-539`). While
  PD7 is input/tri-stated, RN3D holds it low. The PD7-to-2560 RESET coupling
  through C7 is AC-coupled only; a 2560 reset pulse does not reset the 16U2.
* **Firmware action.** `main.c:119-127` (`gpio_init`, called at `main.c:199`)
  sets PD7's output latch high and then enables the output driver. In probe
  mode PD7 idles high; in bootloader pass-through the DTR assertion drives it
  low to pulse the 2560 RESET. This happens only after the 16U2 has completed
  reset and started the application; it cannot affect the reset-edge sample.
* **Reset timing table caveat.** Table 26-8 p.270 ("Hardware Boot Timings",
  generic `ALE/HWB` figure label) lists `tSHRH` HWB low setup before Reset
  High min `0`, and `tHHRH` HWB low hold after Reset High min
  `StartUpTime(SUT) + Time Out Delay(TOUT)`. On the bootloader path the
  application never runs, so PD7 remains input/low (tri-stated by reset and
  held by RN3D; bench 2026-12-24 read EFUSE `0xF4` (HWBE programmed) and
  observed ISP reset -> stock DFU `03EB:2FEF`, consistent with this model)
  and the hold condition is expected to be met. The exact timing of this
  table against the section 23.6.3 rising-edge sampling wording was not
  instrumented; treat it as an expected model, not a firmware requirement.

### Decision and consequences

1. **Expected external/ICSP reset behavior.** On the Mega 2560 Rev3, with
   EFUSE `0xF4` (HWBE programmed) and the stock bootloader present, briefly
   shorting ICSP1 pin 5 (RESET) to pin 6 (GND) makes the 16U2 reset; during
   reset PD7 is tri-stated and RN3D pulls it low, so the reset rising edge
   samples `0` and selects the bootloader reset vector. This matches the
   Arduino DFU procedure and the manual/schematic model; bench 2026-12-24
   read EFUSE `0xF4` (HWBE programmed) and observed ISP reset -> stock DFU
   `03EB:2FEF` with the stock 4 KiB bootloader preserved. Formal external/
   WDT/brown-out reset-source verification remains open (E04).
2. **Power-on vs external/WDT reset (recorded bench facts and residual).**
   The manual text read for sections 23.6.3, Table 23-5 and Table 25-3 does
   not state a power-on-reset exception. Vendor/community reports say a
   normal USB power-on runs the application
   (`docs/updating-16u2.md:546-550`), and the 2026-12-24 bench recorded
   EFUSE `0xF4` (HWBE programmed, bit 3 = 0), ISP reset -> stock DFU
   `03EB:2FEF`, power cycle -> custom application `2341:0042`, and the stock
   4 KiB DFU bootloader preserved. The reset-source explanation for why
   power-on runs the application is not proven, and formal verification of
   external/WDT/brown-out reset sources remains open (E04): do not claim
   untested reset sources enter or skip DFU. The firmware disables the
   watchdog at startup (`main.c:193`) and never enables it.
3. **No firmware fix.** Firmware cannot control the state of PD7 at the reset
   rising edge because reset tri-states Port D and the application is not
   running before the reset vector is selected. Driving PD7 high as soon as
   `gpio_init()` runs does not prevent HWB from forcing the bootloader on a
   later 16U2 reset; the pin is tri-stated again when that reset asserts.
   Conversely, if the bootloader path is selected, this firmware never runs
   to drive PD7 high; PD7 remains pulled low by RN3D. No firmware change is
   made or proposed for A18.
4. **Fuse caution.** Do not change HWBE to "fix" power-on behavior. Writing
   HWBE = 1 (unprogrammed) disables hardware-boot forcing and would remove the
   expected ICSP1-pin-short DFU recovery path while the bootloader remains the
   only non-ISP recovery route. Fuses can only be changed through the serial
   or parallel programming interface; the firmware Makefile never writes
   fuses (`BRIDGE_FIRMWARE.md:636-643`), and the shipped default `0xF4` must
   be preserved unless the owner explicitly approves a fuse change with a
   recovery plan and bench readback. Firmware cannot read or change the fuse;
   the 2026-12-24 bench read EFUSE `0xF4` (bit 3 = 0, HWBE programmed);
   confirm the actual value on your board.

### Documentation corrections for T23 (A18)

Existing docs are protected for T22; T23 should make these changes (do not do
the whole T23 sweep here):

| Location | Current issue | Required correction |
| --- | --- | --- |
| `BRIDGE_FIRMWARE.md:106-118` | Lines 115-116 say firmware drives PD7 high "so HWB is high for any later warm reset caused by the 2560 reset pulse, watchdog, etc." This is false: reset tri-states PD7 and RN3D pulls it low, so firmware cannot hold HWB high through any 16U2 reset. | Replace with: PD7/HWB is input during reset and sampled at the reset rising edge when HWBE is programmed (default EFUSE `0xF4` bit 3 = 0); Port D is tri-stated during reset (manual 2.2.6 p.5, 12.2.1 p.68) and RN3D pulls PD7 low; firmware drives PD7 high only after reset and cannot change the sample. State that external reset is expected to enter DFU and that power-on vs external/WDT behavior still needs E01/E04 bench confirmation (bench 2026-12-24 subsequently recorded EFUSE `0xF4`, ISP reset -> stock DFU `03EB:2FEF`, power cycle -> app `2341:0042`, stock 4 KiB bootloader preserved; formal external/WDT/brown-out verification remains open as E04). |
| `BRIDGE_FIRMWARE.md:91` | Fact row says HWB is sampled "during reset" without the input/rising-edge and firmware-limitation detail. | State "configured as input and sampled at reset rising edge; low selects bootloader reset vector; firmware cannot hold it high through reset"; keep the 23.6.3 / Table 23-5 / Table 25-3 citations. |
| `BRIDGE_FIRMWARE.md:650-655` | DFU step 1 says the 16U2 "resets with PD7/HWB pulled low by RN3D and enters the stock 4 KiB DFU bootloader" as an unconditional fact. | Qualify: expected when HWBE is programmed (EFUSE `0xF4`) and PD7 is low at the reset rising edge; preserve the bench-verification caveat; note no firmware can force HWB high across reset. |
| `BRIDGE_FIRMWARE.md:636-643` | Fuse note says "HWBE enabled" without the bit definition or caution against unprogramming it. | Add EFUSE `0xF4` bit 3 = 0 programmed, and that unprogramming HWBE disables hardware boot/DFU entry forcing; keep the "do not change fuses casually" rule. |
| `docs/updating-16u2.md:536-550` | Already mostly accurate (rising-edge sampling, community reports, general bench caveat at lines 549-550); does not state that Port D is tri-stated during reset / firmware high drive cannot survive reset, and does not frame the power-on-vs-external/WDT difference as an expected-model bench question. | Add the tri-state/firmware limitation (manual 2.2.6 p.5, 12.2.1 p.68) and make the power-on vs external/WDT distinction explicit as expected per manual model while preserving the bench-verification caveat (bench 2026-12-24 recorded EFUSE `0xF4`, ISP reset -> stock DFU `03EB:2FEF`, power cycle -> app `2341:0042`, stock 4 KiB bootloader preserved; formal external/WDT/brown-out check remains open E04). Keep EFUSE `0xF4` HWBE=0 verified by readback requirement. |
| `host/README.md:279-286` | Says RN3D pulls HWB low "so a warm reset enters the DFU bootloader" without the HWBE condition or rising-edge sampling; already notes bench unconfirmed. | Add the HWBE-programmed/default `0xF4` condition, PD7 tri-state/rising-edge sampling, and firmware-cannot-hold-high limitation; keep the bench-verification caveat (now recorded 2026-12-24; see bench verification below). |
| `docs/hardware/atmega16u2_reflash.md:17` | Describes PD7 only as "output to C7 ..."; no HWB reset-sampling note. | Optional cross-reference to the corrected HWB note/policy; do not imply firmware controls HWB at reset. |
| `firmware/src/board_profile.h:44-48`, `firmware/src/main.c:34-37,119-127` | Source comments call PD7 "DTR/HWB output" without distinguishing the reset-time HWB input sample from the post-reset DTR output. | Optional comment clarification: "PD7 = DTR output after reset; HWB input sampled at reset when HWBE programmed; firmware cannot control reset sample". No code/behavior change. |

### Bench verification for A18 (T24/E01/E04 — partial results recorded)

No hardware was used for T22. Bench results recorded on 2026-12-24
(second-hand Arduino Mega 2560 R3, T30/T31 images; see
`docs/hardware/bench-2026-12-24/README.md`):

1. **E01 fuse readback:** observed LFUSE `0xFF`, HFUSE `0xD9`, EFUSE `0xF4`
   (bit 3 = 0, HWBE programmed), LOCK `0xFF`; backup at
   `backups\16u2-backup-20261224-143702\` (gitignored; flash SHA-256
   `1850cf5e…`); stock 4 KiB DFU bootloader preserved at `0x3000-0x3FFF`
   (SHA-256 `e441d3c0…`); no fuse writes.
2. **Power-on (POR):** bench power cycle -> custom application `2341:0042`
   observed; the historical pre-rebrand T30 image enumerated as "MSP430Prog
   USB Bridge" (current default strings are neutral "ATmega16U2" /
   "ATmega16U2 USB Bridge"; `USB_PROFILE=msp430prog` rebuilds the legacy
   identity image with the same SHA-256 `6a2f339f…`).
3. **External/ISP reset:** bench ISP reset -> stock DFU `03EB:2FEF` observed;
   recovery/flash path works (custom app flashed/readback-verified).
   `dfu-programmer`/FLIP flashing was not exercised (`dfu-programmer` not
   installed on the bench host). Whether a 2560 reset/DTR event resets the
   16U2 was not separately instrumented; C7 AC-couples the 16U2 PD7 output
   to the 2560 RESET, and probe DTR toggles in E07 did not reset the 2560
   (continuous 2560 uptime).
4. **Watchdog/brown-out reset:** not run; external/WDT formal reset check
   remains open (E04). Do not leave WDT enabled in production.
5. **ICSP recovery:** ISP path remained usable after tests; no fuse or
   lock-bit changes. Physical board-revision/resonator marking was not
   recorded (E01 partial).

## Part B — A19: USB suspend/resume policy

### Decision

**Accepted non-compliance (documented limitation S08).** For this bus-powered
Mega 2560 bridge, the firmware intentionally does not implement USB suspend
power management: it keeps the PLL and USB controller clock running, keeps
polling and acknowledging `SUSPI`/`WAKEUPI` in `UDINT`, and never enters idle
or power-down sleep. There is no remote-wakeup capability. This is a
deliberate compatibility/simplicity choice for the fixed 1 Mbaud bridge, not
an implementation of USB suspend compliance. No code change is made in T22;
`usb_cdc_suspend()` and the `suspended` field remain as documented portable
API/test coverage only.

### Current implementation (verified from source)

* `firmware/src/avr_usb.c:89-93`: `UDINT_FLAG_MASK = 0x7D` covers UPRSMI,
  EORSMI, WAKEUPI, EORSTI, SOFI and SUSPI; reserved bits 7 and 1 are written
  zero.
* `firmware/src/avr_usb.c:729-772`: `usb_hw_init()` enables and locks the
  PLL, enables USB (`USBE`), clears `FRZCLK`, sets `UDIEN = 0` and
  `UEIENX = 0` (polled design, no USB interrupts), sets up EP0 and its
  state (757-767), and attaches (`UDCON = 0`, `s_usb_ready = 1`) at 769-771.
* `firmware/src/avr_usb.c:782-807`: `usb_hw_poll_control()` reads `UDINT`,
  clears only observed flags by writing zero (preserves newly arriving
  `EORSTI` per A08/T07), handles `EORSTI` bus reset, and acknowledges the
  other flags by clearing them. `SUSPI` and `WAKEUPI` cause no state change.
  The comment at `avr_usb.c:792-794` already says suspend/resume flags are
  acknowledged but otherwise ignored (bus-powered board, no sleep).
* `FRZCLK` is set only in `usb_fail_safe_detach()` (`avr_usb.c:202-211`,
  PLL/EP0 failure path) and transiently during `usb_hw_init()`; normal
  runtime keeps `FRZCLK = 0` and the PLL enabled. After initialization
  `PLLCSR` is touched only by `usb_fail_safe_detach()`, never on suspend.
* `firmware/src/main.c:189-213` and the main loop: no `sleep_cpu`,
  `sleep_mode` or idle-mode call; the CPU continuously polls USB/UART and
  Timer0 keeps generating the 1 ms tick. `main.c` has no suspend branch.
* `firmware/src/descriptors.c:77-78`: configuration `bmAttributes = 0x80`
  (bus powered, no remote wakeup), `bMaxPower = 0x64` (200 mA).
  `firmware/src/usb_cdc_proto.c:201-203` returns device `GET_STATUS` remote
  wakeup/self-powered bits as zero, and `usb_cdc_proto.c:277-279` stalls
  device remote-wakeup feature requests. No `RMWKUP` write or remote-wakeup
  path exists.
* `firmware/src/usb_cdc_proto.h:166,204-208` and `usb_cdc_proto.c:485-488`:
  `usb_cdc_suspend()` only writes `u->suspended`; it is **not called by the
  firmware**. `usb_cdc_bus_reset()` clears the structure with `memset`
  (`usb_cdc_proto.c:473-483`), so `suspended` is always 0 in production.
  Host test `host-tests/test_usb_cdc.c:3766-3770` exercises the setter;
  `--gc-sections` drops the unused helper from the firmware image (already
  documented as retained API/test coverage in T16/B12).
* `host-tests/test_avr_hal.c:511-522` verifies that `SOFI`/`SUSPI` are
  acknowledged by writing zero to only the observed bits, with no bus reset
  or data-flush side effect. There is no suspend-state test because no
  suspend state exists in the HAL.

### Manual requirements and behavior not implemented

Source: manual sections 20.5.3 p.192, 20.7 p.193, 20.9 p.194-195, 20.4.3
p.190, 21.8 p.200, 21.10 p.201, 21.18.2 p.210-211.

* Section 21.8 p.200: after 3 ms of bus inactivity (J state) the controller
  sets `SUSPI`; firmware may set `FRZCLK`, may disable the PLL and/or enter
  idle mode to save power (especially in a bus-powered application). Resume
  is either clearing `FRZCLK` (CPU not idle) or enabling `WAKEUPI`
  (`WAKEUPE`), waking on a non-idle signal, then clearing `FRZCLK` to
  restart transfers. `SUSPI` and `WAKEUPI` are independent flags and
  hardware clears the opposite flag when one is triggered.
* Section 20.5.3 p.192: setting `FRZCLK` freezes the USB controller clock;
  only the asynchronous `WAKEUPI` interrupt remains available while frozen.
  Section 20.7 p.193: `SUSPI` automatically puts the USB pad in Idle/power
  down; a non-idle event sets `WAKEUPI` and wakes the pad. The pad is also
  idle while `DETACH` is set.
* Section 20.9 p.194-195 suspend sequence: clear the suspend bit, set
  `FRZCLK` (suspend clock), disable the PLL, enable `WAKEUPE` if using sleep,
  then put the MCU in sleep. Resume: enable PLL, wait for `PLOCK`, clear
  `FRZCLK`, clear resume information. The firmware implements none of that
  clock/PLL/sleep sequence on `SUSPI`.
* Section 20.4.3 p.190: `WAKEUPI` is the asynchronous interrupt source; the
  other USB interrupts are synchronous and need the USB clock. Section
  21.18.2 p.210-211: flags are write-zero-to-clear (and some require USB
  clocks enabled before clearing). Current code keeps USB clocks enabled, so
  its write-zero acknowledgements remain valid.
* Section 21.10 p.201: remote wakeup requires the controller to be suspended
  (`SUSPI` set) and a host `DEVICE_REMOTE_WAKEUP` feature; this device does
  not advertise or accept that feature, so host-initiated resume only.

### Why accepted non-compliance is the right decision here

1. **Bus-powered target.** The Mega 2560 Rev3 16U2 is powered from USB VBUS
   (`descriptors.c:77-78`, board schematic); there is no battery or standby
   domain to protect. Host suspend power limits are a USB compliance
   requirement, not a functional requirement of this bench/probe bridge.
   Keeping the bridge alive while VBUS is present is the desired behavior
   for a probe link.
2. **Substantial implementation and regression risk.** A compliant suspend
   path would need a real state machine across `SUSPI`/`WAKEUPI`, `FRZCLK`,
   PLL disable/re-lock (`PLLP0` prescaler, `PLOCK` wait/retry and failure
   handling from A12), `UDIEN.WAKEUPE`/USB general interrupt wake, and
   idle/power-down sleep. It interacts with the accepted T13/T14 UART ISRs
   and 1 Mbaud RX timing, T19's Timer0/TCNT0 coherent sub-ms timebase (which
   assumes Timer0 keeps running), the polled USB architecture (B11 deferred;
   USB endpoint register/UENUM ownership), A08's write-zero `UDINT` rule,
   ring/packetizer/EP state across resume, DTR/PD7 state to the 2560, and
   bootloader pass-through timing. The final T30 budget has only 7 B of
   static RAM guard headroom (393/400 B; 119 B raw stack, ~45 B worst-case
   stack estimate -> ~74 B raw margin); adding wake state/ISRs needs a full
   size/stack proof.
3. **No suspend-current/resume instrumentation.** E08 records the accepted
   non-compliance decision (closed). A partial implementation without
   measured current savings would add risk without establishing compliance;
   a full implementation belongs in its own bounded task, not this
   decision-only slice. No suspend-current measurement is claimed.

### Consequences and limitations (accepted)

* **USB compliance:** the device does **not** meet USB suspend-current /
  low-power suspend requirements. PLL, USB clock, CPU, Timer0, USART and the
  16 MHz resonator remain active during host suspend; no sleep mode is
  entered; current is not reduced to USB suspend limits (no bench current
  measurement is claimed). The firmware also does not advertise or support
  remote wakeup. This is accepted as structural limitation **S08**; E08
  should record accepted non-compliance unless the owner later authorizes
  implementation.
* **Functional resume:** on host-initiated resume, non-idle bus activity
  wakes the pad (`WAKEUPI`), the controller is still clocked, and the
  firmware acknowledges the flags and continues normal polling. Device
  address, configuration, line coding, mode, DTR/RTS and endpoint state are
  not reset (no `EORSTI` bus reset); normal USB transfers continue without
  re-enumeration. This is derived from the source/manual; E08 is closed as
  accepted non-compliance and no suspend-current or host-resume instrumented
  measurement is claimed.
* **Bridge/data behavior during suspend:** the UART and main loop keep
  running while the host is not issuing USB transactions. 2560->PC bytes
  continue into the RX ring and follow the existing deterministic overflow
  rule (drop, `OverRun`, flush RX path per T02/T19/T21); PC->2560 bytes
  already in the TX ring continue draining via the TX ISR. There is no USB
  delivery during suspend and no guarantee of lossless data across a host
  suspend; after resume the normal T02/T19/T21 loss/backpressure model
  applies.
* **Timer0/USART/pass-through:** Timer0 keeps ticking, so T19's coherent
  `ms`/`TCNT0` sampling is unaffected and T13/T14 UART ISRs keep servicing
  the link. In bootloader pass-through the 5 s idle timeout and DTR/PD7
  behavior continue during host suspend, so a suspend longer than the idle
  timeout can still return the bridge to probe mode.
* **Tests:** existing host/HAL tests already pin `SUSPI`/`SOFI`
  acknowledgement (`test_avr_hal.c:511-522`) and the `usb_cdc_suspend()`
  setter (`test_usb_cdc.c:3766-3770`); decision-only T22 adds no tests and
  changes no behavior. `usb_cdc_suspend()`/`suspended` are retained as
  portable API/test coverage (the setter is dead in the firmware image and
  documented as such), not as evidence of suspend support.

### If suspend compliance is required later (separate bounded task)

The orchestrator/owner must authorize a separate task; it must define the
desired behavior during suspend (whether the 16U2/2560 UART link continues
or pauses), then implement and prove at least: `SUSPI` -> `FRZCLK`/PLL
disable and low-power sleep, `WAKEUPE`/`WAKEUPI` wake, PLL re-lock/clock
restore, flag/state preservation, `EORSTI`/resume interplay, zero impact on
T19 Timer0 sampling and T13/T14 UART timing, ring/packetizer/EP state, DTR
and pass-through timeout behavior, host/HAL simulation tests, and E08
hardware suspend-current/resume data tests. Until then, the documented
accepted non-compliance above is the policy.

## T23 integration checklist (policy decisions only — applied T23/T32)

Status: the documentation integration below was applied in T23/T32; the
remaining hardware facts are dispositioned in `AUDIT_CHECKLIST.md` section 4
(E01/E04 partial, E08 closed accepted non-compliance).

* Apply the Part A table corrections to `BRIDGE_FIRMWARE.md` (HWB/DFU note,
  fuse note, fact row), `docs/updating-16u2.md`, `host/README.md` and
  optionally `docs/hardware/atmega16u2_reflash.md`.
* Update `BRIDGE_FIRMWARE.md:65` and `BRIDGE_FIRMWARE.md:752-754` to state
  accepted non-compliant suspend behavior (S08), no suspend current
  compliance, no sleep/clock freeze, no remote wakeup, bus-powered rationale,
  flags acknowledged/ignored, host-resume state preservation and the T21
  data-loss model during suspend; reference this note.
* Update checklist statuses as appropriate: A18 remains pending E01/E04
  bench facts after T23 wording; A19 decision documented and S08 accepted
  non-compliance documented; E08 records accepted non-compliance unless
  suspend implementation is later authorized.
* Optional source-comment alignment (no code change): change
  `usb_cdc_proto.h:166,204-208` from "pending suspend policy decision
  (A19/T22)" to the accepted non-compliant policy/retained test API wording;
  clarify `avr_usb.c:792-794`, `board_profile.h:44-48` and
  `main.c:34-37,119-127` as in the Part A table.
* Do not turn this note into a claim of bench-verified HWB/reset or
  suspend-current behavior. E08 was closed as accepted non-compliance;
  E01/E04 bench observations are recorded partially (EFUSE/DFU/power-cycle
  observed; external/WDT formal check open).

## T22 verification baseline (no behavior change — historical snapshot)

T22 added only this new note; no tracked source/test/docs file was modified.
Historical checks at T22 (final T30 baseline is flash 7642/12288 B, static
RAM 393/512 B/guard 400, portable 15200/0, HAL 3986/0, Python 266; see
`README.md`/`HANDOFF.md`):

* `make -C host-tests check`: descriptor static check OK (device 18 bytes,
  config 67 bytes, 2 interfaces, 3 strings, no serial, DPRAM 160/176 bytes);
  host portable **9464 checks, 0 failures**; AVR HAL simulation **3404
  checks, 0 failures**.
* `make -C firmware TOOLCHAIN_DIR=<path-to-platformio-toolchain-atmelavr>/bin size`:
  **flash 7428/16384 bytes** (application limit 12288), **static RAM
  392/512 bytes** (limit 400, stack headroom 120 B).
* `python -m unittest discover -s host/tests -p "test_*.py"`: **251 tests
  OK**.
* `git diff --check`: clean. Tracked diff hash remains
  `0a118b978839b166178a094390599fe0c124376d` (unchanged from the T21
  baseline); the only T22 file is this new untracked note under `docs/`.
