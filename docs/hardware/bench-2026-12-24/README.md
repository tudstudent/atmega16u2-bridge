# Hardware bench records — 2026-12-24

Summary of the recorded 1 Mbaud bench runs for the ATmega16U2 bridge
(T30 16U2 firmware + T31 reference ATmega2560 benchmark peer). The raw
`.json`/`.csv`/`.md` files in this directory are the primary evidence; they
are preserved as generated and are not hand-edited.

## Setup and metadata

- Board: Arduino Mega 2560 R3 (second-hand); stock 4 KiB DFU bootloader
  preserved at `0x3000-0x3FFF` (SHA-256 `e441d3c0…`); stock flash/EEPROM/
  fuses backed up under `backups\16u2-backup-20261224-143702\` (gitignored;
  flash SHA-256 `1850cf5e…`), fuses LFUSE `0xFF`, HFUSE `0xD9`, EFUSE `0xF4`
  (HWBE programmed), LOCK `0xFF`.
- 16U2 firmware: T30 build, flash **7642/12288 B** (16384 total), static RAM
  **393/512 B** (guard 400 -> 7 B under; 119 B raw headroom), image SHA-256
  `6a2f339ff6bb9ff98174ec7248c6adf8a967f1e84b0492859fb8e765dd01a877`.
  T30 tracked diff at acceptance `6d307a4f7143b88fa63da0464ece90ba8fc065e3`.
- **Rebrand note (T34):** the pre-rebrand records in this directory (including
  all raw `.json`/`.csv`/`.md` records, preserved as generated) used the
  historical `firmware/build/msp430prog_16u2.hex` artifact path and the legacy
  MSP430Prog USB strings (`MSP430Prog` / `MSP430Prog USB Bridge`). The current
  default build output is `firmware/build/atmega16u2_bridge.hex` with neutral
  strings `ATmega16U2` / `ATmega16U2 USB Bridge`; only descriptor string bytes
  changed (same 7642/393 build), and `make USB_PROFILE=msp430prog` reproduces
  the legacy T30 image byte-for-byte with the SHA-256 above. Raw records are
  not edited. The neutral default image hex SHA-256 `7248f3aa…` was also
  flashed/readback-verified and enumerated on Windows as
  `ATmega16U2 USB Bridge`; its post-rebrand 500,000 B independent full-duplex
  smoke record is `benchmark-20261224-222956` (verified, zero counters).
- 2560 peer: `host/bench_2560/bench_2560.ino` T31 (DUPLEX independent
  full-duplex mode), flash **10934 B**, RAM **1792 B**, SHA-256
  `F124FEB1E1172E2F81FBBDADAA325FFB85E6E256A9A940A1987CB85D7D08A120`.
- Host: Windows 10 22H2 build 19045 (auto-captured
  `host.os = Windows-10-10.0.19045-SP0`), USB 3.0 xHCI, COM13, Microsoft
  `usbser.sys`, Python 3.13.7, pyserial 3.5; host baud/link baud 1,000,000
  8N1.
- **Host OS metadata note:** the raw preserved records' operator-supplied
  `host.host_notes` field (and the recorded invocation `--host-notes`
  string) say "Windows 11" erroneously; the auto-captured
  `host.os = Windows-10-10.0.19045-SP0` is authoritative (host is Windows 10
  22H2 build 19045). Raw records are preserved as generated and are not
  hand-edited.
- **Namespace note (T35):** the raw preserved records mention the historical
  compile-time macro name `MSP430PROG_IN_FLUSH_MS` in their generated
  limitations text; T35 renamed the internal macro namespace to neutral
  `BRIDGE_*`, so the current name is `BRIDGE_IN_FLUSH_MS`. Functional
  behavior is unchanged and the default/profile firmware images remain
  byte-identical; raw records are not edited.
- Harness: `host/benchmark_bridge.py` SHA-256
  `92E4375B51956D800B10B86812A9A4965DA4E75384A3C7DB9C884F367CC90FEE`
  (T35 docstring-only rename of `MSP430PROG_IN_FLUSH_MS` ->
  `BRIDGE_IN_FLUSH_MS` and neutral application wording; pre-T35 hash
  `E0BD8B18CD7BD209F8317E6325B9AA75530E1BE699544471F3C5D7B7F253DCDB`,
  T31 acceptance tracked diff `8bd4091c0d9d9e5a76d2b82390009199c80f04f1`;
  raw records only store tool name/version `0.1.0`, not the harness hash).
- Fixed link contract: 1,000,000 baud 8N1 full duplex, target 100 kB/s
  decimal each direction / 200 kB/s aggregate.

## Key records

| UTC file (`.json`/`.csv`/`.md`) | Label | Result |
| --- | --- | --- |
| `benchmark-20261224-185046` | T30 unrolled bulk copies + T27 2560 sketch | T30 one-way/latency record: tx 500,000 B verified host 99.969/device 100.142 kB/s; rx 500,000 B verified host 99.842/device 99.998 kB/s; latency min 0.8217 / mean 0.917 / median 0.9043 / p95 0.9832 / max 1.4557 ms; counters 0; `all_verified=true`, `status=measured_failed` only due strict 100.0 host target. |
| `benchmark-20261224-191634` | T30 16U2 + T31 2560 independent full-duplex peer | `all_verified=true`, `status=measured_failed` only due strict decimal 100.0 host target. tx 500,000 B verified host 99.972/device 100.142 kB/s; rx 500,000 B verified host 99.838/device 99.998 kB/s; `duplex-independent` 500,000 B each direction verified host 99.815 kB/s (aggregate 199.629 kB/s), device 99.98 kB/s per direction; latency min 0.8414 / mean 0.9732 / median 0.9549 / p95 1.0551 / max 1.8842 ms; warm-up 50k full-duplex/sink/source passed; all counters 0. |
| `benchmark-20261224-191725` | T30 16U2 + T31 2560 independent full-duplex 1 MB stability | `all_verified=true`, `status=measured_failed` only due strict decimal 100.0 host target. `duplex-independent` **1,000,000 B each direction** verified host 99.825 kB/s (aggregate 199.649 kB/s), device 99.98 kB/s per direction; mismatch/counter fields 0. Only the saved records in this directory are cited as evidence (no unrecorded repeat-run numbers). |
| `benchmark-20261224-222956` | T34 neutral identity ATmega16U2 USB Bridge smoke | Post-rebrand neutral-default image (`firmware/build/atmega16u2_bridge.hex`, hex SHA `7248f3aa…`; same 7642/393 code, descriptor strings only) `duplex-independent` 500,000 B each direction verified host 99.814 kB/s (aggregate 199.628 kB/s), device 99.98 kB/s, counters 0; `status=measured_failed` only due strict decimal host target. |

Earlier records in this directory are development history, kept for audit
traceability and not final evidence: `151555` initial baseline (stock/custom
with old peer, pre-T28 fails), `160210`/`160304`/`162655` post-replug/ping
smokes, `160221`/`160250`/`160252` T27 4 KiB tx/rx/duplex smokes,
`162413` T28 full-duplex (500k one-way verified, echo duplex fails),
`173910` T29 full-duplex (500k one-way verified, echo duplex fails).

## Caveats

- **Strict target `measured_failed`:** the harness marks a run failed when
  the host-side rate is below the strict decimal 100.0 kB/s target. Host
  USB/driver overhead yields ~99.8 kB/s while every transfer is count- and
  checksum-verified and the device reports ~99.98-100.14 kB/s per direction
  (line rate); zero overflow/framing/parity/overrun/mismatch counters.
- **ECHO `duplex` clock-drift limitation (B15):** explicit ECHO loopback
  verified zero counters through 300,000 B (16k/32k/100k/250k/300k). Above
  ~300k the 2560 peer's 255+255 B rings overflow because the 16U2 ceramic
  resonator runs ~0.15-0.17% faster than the 2560 clock (16U2 TX ~100.145
  kB/s vs 2560 TX ~100.000 kB/s measured by 2560 `micros()`): 350k loses
  70 B, 400k 149 B, 500k ~325 B linearly after ~3.06 s; the host receives
  every byte the 2560 echoed. This is a loopback clock-lockstep limit, not
  16U2 loss; use `duplex-independent` for sustained full-duplex evidence.
- Device-line-rate evidence comes from the 2560 peer's own elapsed/count/
  sum16 reports; host rates include USB scheduling and driver overhead.
  Analytical cycle counts (RX ISR 58 cycles/byte, TX ISR 62 cycles/byte,
  T30 unrolled copies 4.625 cycles/byte, EP2/EP3 service pair 1489 -> 738
  cycles) are disassembly figures, not bench throughput measurements. No
  scope/USB-analyzer per-frame transaction counts were recorded.
- Results characterize the bridge link with the reference benchmark sketch,
  not application-level behavior; bootloader pass-through is validated
  separately (E07: uploads and 57600/250000 echo/1200 touch/timeout/virtual
  coding safety; the 1 Mbaud harness intentionally rejects non-1M host line
  coding and records no pass-through throughput table).
- CPU/main-loop timing and UART TX scope checks need external instrumentation
  and are not measured by this serial harness.

## Reproduce

Build and flash the current neutral-default 16U2 image and the T31 2560
sketch per `docs/updating-16u2.md` and `host/README.md` (for byte-exact
reproduction of the historical T30 legacy-identity records, build with
`make -C firmware clean all USB_PROFILE=msp430prog`; only descriptor string
bytes differ from the neutral default), close serial monitors, then from the
repository root (adjust COM port/metadata for the bench host):

```powershell
python host/benchmark_bridge.py self-check

python host/benchmark_bridge.py run --port COM13 --mode all --duration 5 --warmup 0.5 `
  --out-dir docs\hardware\bench-2026-12-24 `
  --label "T30 16U2 + T31 2560 independent full-duplex peer" `
  --board-revision "Arduino Mega 2560 R3 (second-hand)" `
  --image firmware/build/atmega16u2_bridge.hex `
  --sketch host/bench_2560/bench_2560.ino `
  --device-notes "16U2 stock 4KiB DFU bootloader preserved; 16MHz board resonator" `
  --host-notes "Windows 10 22H2 build 19045; USB 3.0 xHCI; COM13; usbser.sys" `
  --usb-notes "usbser.sys; exact 1M host serial" `
  --driver-notes "Microsoft usbser.sys"

python host/benchmark_bridge.py run --port COM13 --mode duplex-independent --size 1000000 `
  --warmup 0 --timeout 8 --out-dir docs\hardware\bench-2026-12-24 `
  --label "T30 16U2 + T31 2560 independent full-duplex 1 MB stability" `
  --board-revision "Arduino Mega 2560 R3 (second-hand)" `
  --image firmware/build/atmega16u2_bridge.hex `
  --sketch host/bench_2560/bench_2560.ino `
  --host-notes "Windows 10 22H2 build 19045; USB 3.0 xHCI; COM13; usbser.sys" `
  --usb-notes "usbser.sys; exact 1M host serial" `
  --driver-notes "Microsoft usbser.sys"
```

`template` (`pending_hardware`) and `self-check` (simulated) are host-only
and never evidence; never copy their values into results. See
`AUDIT_CHECKLIST.md` section 4 for remaining partial/open E-items (E01-E05).
