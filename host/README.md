<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# ATmega16U2 update tooling (`host/`)

GPL-3.0-or-later. Host-side, dependency-free (Python 3.13, standard library
only) tooling to **back up, flash, verify, restore, fuse and DFU-recover** the
ATmega16U2 USB-to-UART bridge on an Arduino Mega 2560 R3, using an AVRISP mkII
(`avrdude`) on the 16U2's 6-pin ICSP1 header or the stock DFU bootloader
(`dfu-programmer` / Atmel FLIP).

The complete bench procedure, wiring, fuse tables, sources and remaining
partial/open hardware-check status are in
[`../docs/updating-16u2.md`](../docs/updating-16u2.md); final bench summary
and records are in
[`../docs/hardware/bench-2026-12-24/README.md`](../docs/hardware/bench-2026-12-24/README.md).

```
host/
  update16u2.py            importable module + CLI (stdlib only)
  tests/test_update16u2.py unittest suite, hardware-free (fake avrdude runner)
  run_tests.py             convenience runner for the test suite
```

## Verified tool facts (this environment)

These were read from the installed tools and the device datasheet, not guessed:

| Fact | Value | Source |
|---|---|---|
| `avrdude` on PATH | `avrdude.exe` via the Scoop shim -> `scoop\apps\avrdude\8.3\avrdude.exe` | `avrdude --version` |
| Part id | `m16u2` (`ATmega16U2`) | `avrdude.conf` (`part parent "m8u2" # m16u2`) and `avrdude -p ?` |
| Chip signature | `0x1e 0x94 0x89` | `avrdude.conf` `signature = 0x1e 0x94 0x89`; datasheet 7799D Table 25-6 |
| Flash | 16384 bytes (`0x4000`), 128-byte pages, 128 pages | `avrdude.conf`; datasheet |
| EEPROM | 512 bytes, 4-byte pages | `avrdude.conf` |
| Fuse defaults in avrdude | lfuse `0x5e`, hfuse `0xd9`, efuse `0xf4` | `avrdude.conf` `initval` |
| Programmer | `avrispmkII` (alias `avrisp2`), USB `03eb:2104`, `stk500v2` driver | `avrdude.conf` programmer block; `avrdude -c ?` |
| DFU programmer entry | `flip1` (USB DFU v1 for 8-bit AVR, VID `03eb`; part `usbpid = 0x2fef`) | `avrdude.conf`; `flip2` is the XMEGA/AVR32 variant |
| DFU target | `atmega16u2`, VID `0x03EB`, PID `0x2FEF`, flash `0x4000`, boot `0x1000` at top | `dfu-programmer` `arguments.c` target table |
| Boot region | `BOOTSZ` hfuse[2:1] `00` -> 4096 B @ `0x3000`; `01` -> 2048 B @ `0x3800`; `10` -> 1024 B @ `0x3C00`; `11` -> 512 B @ `0x3E00` | datasheet 7799D Table 23-11; matches avrdude `bootstart = 0x4000 - 4096` |
| Responsiveness without hardware | `probe` on this machine (no mkII attached) reports `programmer not found` cleanly (exit 1) after real avrdude 8.3 prints `did not find any USB device usb (03eb:2104)` | verified |

`dfu-programmer` is **not installed** in this environment; the DFU commands
detect that and exit with code 4 plus install guidance. No test or self-test
requires it.

## Quick start

PowerShell (from the repository root):

```powershell
# 0) Read-only pre-flight: programmer, signature, fuses, regions
python host/update16u2.py probe

# 1) MANDATORY FIRST WRITE: preserve the stock firmware + EEPROM + fuses
python host/update16u2.py backup

# 2) See exactly what would run, without touching the chip
python host/update16u2.py flash build\firmware.hex --dry-run

# 3) Flash an application image (bootloader + EEPROM preserved, read-back verified)
python host/update16u2.py flash build\firmware.hex

# 4) Independent read-back verification
python host/update16u2.py verify build\firmware.hex

# 5) Restore the stock image from the backup (fuses untouched)
python host/update16u2.py restore backups\16u2-backup-YYYYMMDD-HHMMSS
```

`python host/update16u2.py self-test` runs the whole workflow against a
simulated ATmega16U2 and needs no hardware or avrdude.

## Safety model (read this before flashing)

* **Back up first.** `backup` reads the complete 16 KiB flash (application *and*
  DFU bootloader), the 512 B EEPROM, signature, fuses and lock bits into
  `backups/16u2-backup-<UTC timestamp>/` with a JSON manifest
  (`manifest.json`) containing SHA-256 hashes, sizes, decoded fuses and the
  exact avrdude command/stdout/stderr. Keep that directory.
* **Signature check before every write.** `avrdude` is invoked with
  `-p m16u2` (never `-F`), and the tool additionally checks the signature file
  is `0x1e 0x94 0x89`. A different chip (e.g. ATmega8U2 `0x1e 0x93 0x89`) is
  refused with exit code 3 before anything is written.
* **The bootloader is preserved, not wiped.** A plain
  `avrdude -U flash:w:app.hex` performs a chip erase that erases the whole
  flash (including the 4 KiB DFU bootloader at `0x3000`) and, with stock
  `EESAVE=1`, the EEPROM too. `flash` therefore:
  1. probes signature and fuses and derives the bootloader region from the
     current `BOOTSZ` bits (default `00`: `0x3000-0x3FFF`),
  2. refuses images that exceed flash or overlap the bootloader region
     (override with `--allow-bootloader-overlap` only for a complete
     app+bootloader image),
  3. reads the current flash and EEPROM,
  4. builds a full 16 KiB image: `0xFF` across the application region, the
     new image overlaid, and the existing bootloader bytes at the top,
  5. runs `avrdude ... -e -U flash:w:<full 16 KiB>.hex:i` (plus
     `-U eeprom:w:<eeprom>.hex:i` when the EEPROM was not blank),
  6. reads flash (and EEPROM) back and compares every byte.
  Fuses and lock bits are never written by `flash`, `verify`, `erase` or
  `restore` (unless `restore --fuses --yes`).
* **Fuses are read-only by default.** `fuses` only reads. Writing requires
  *all* of `--set-fuses`, at least one of `--lfuse/--hfuse/--efuse`, and
  `--yes`. Values are validated before writing; see below. `--dry-run` still
  validates and prints the exact commands but executes nothing.
* **Destructive `erase` needs `--yes`.** Chip erase removes the bootloader
  (and the EEPROM unless `EESAVE` is programmed); the tool says so.
* **Never uses `-F`.** `-F` is not emitted by any command.

### Fuse validation rules

`validate_fuses()` combines the requested values with the current chip values
and refuses:

* **Hard refusal (always, even with `--yes --allow-risky-fuses`)**:
  * values outside `0..255`;
  * efuse bits 7..4 not all `1` (reserved, datasheet default `0xF4`);
  * `SPIEN` unprogrammed (hfuse bit 5 = 1): ISP would be disabled;
  * `RSTDISBL` programmed (hfuse bit 6 = 0): external reset disabled, needs
    HVPP/parallel programming to recover (AVRISP mkII cannot);
  * `DWEN` programmed (hfuse bit 7 = 0): debugWIRE enabled / reset disabled.
* **Risky (refused unless `--allow-risky-fuses`)**:
  * `WDTON` programmed (hfuse bit 4 = 0): watchdog always on;
  * `BOOTRST` programmed (hfuse bit 0 = 0): reset always enters the boot
    loader;
  * `CKDIV8` programmed (lfuse bit 7 = 0): clock divided by 8;
  * `CKSEL != 1111`: not the external 16 MHz clock/resonator setting used by
    Arduino 16U2 boards (the Mega 2560 Rev3 uses a 16 MHz ceramic resonator);
  * `BOOTSZ` differs from the current chip: the bootloader region moves.
* **Warnings only**: `CKOUT` programmed, `EESAVE` programmed.

## Commands

Common options (accepted after the subcommand): `--avrdude PATH` (default
`avrdude`), `--conf PATH` (passed as `-C`), `--programmer/-c` (default
`avrispmkII`), `--port/-P` (default `usb`), `--bitclock/-B VALUE` (omitted by
default; passed as `-B VALUE`), `--timeout SECONDS` (default 120),
`--dry-run`, `--json`.

The avrdude prefix order is stable:
`avrdude -c <programmer> -p m16u2 -P <port> [-B <bitclock>] [-C <conf>] [-v] [-A] [-e] -U ...`

| Command | Purpose |
|---|---|
| `probe` | Read-only: programmer, signature, part name, `lfuse/hfuse/efuse/lock`, decoded bits, bootloader region. |
| `backup [--out DIR] [--backup-root DIR]` | Read flash + EEPROM + signature + fuses + lock into a timestamped directory with `manifest.json`. |
| `flash IMAGE [--offset N] [--format hex\|bin] [--no-verify] [--erase-eeprom] [--allow-bootloader-overlap] [--manifest FILE]` | Write an application image; preserves bootloader and EEPROM; verifies read-back. |
| `verify IMAGE [--offset N] [--format hex\|bin] [--manifest FILE]` | Read flash and compare byte-for-byte with the image. Exit 1 on mismatch. |
| `restore BACKUP_DIR [--fuses --yes] [--no-eeprom] [--no-verify]` | Verify backup integrity, then write flash + EEPROM back (full 16 KiB). Fuses only with `--fuses --yes`. |
| `erase --yes` | Chip erase (`avrdude -e`), then read back to confirm the flash is blank. |
| `fuses [--set-fuses --lfuse V --hfuse V --efuse V --yes [--allow-risky-fuses]]` | Read fuses (default) or explicitly write validated fuse bytes and read them back. |
| `dfu-detect [--dfu-programmer PATH]` | Check `dfu-programmer`, its `atmega16u2` support, and whether a `03eb:2fef` DFU device is visible. |
| `dfu-flash IMAGE [--offset N] [--allow-bootloader-overlap] [--no-reset] [--manifest FILE]` | `dfu-programmer atmega16u2 erase` -> `flash <hex>` -> `reset`. |
| `manifest build IMAGE [-o FILE] [--offset N] [--version V] [--notes TEXT] [--allow-bootloader-overlap]` | Build a JSON manifest (image SHA-256/size/addresses, target part/signature, project version, `git describe`). |
| `manifest verify MANIFEST [--image FILE]` | Verify manifest self-checksum, target fields, and image SHA-256/size/address metadata. |
| `recover [--backup DIR] [--image FILE] [--stock-hex FILE]` | Print a guided recovery runbook with exact commands (ISP and DFU paths). |
| `hexify IMAGE [-o OUT.hex] [--offset N]` | Convert a `.bin` at `--offset` (or normalize a `.hex`) to Intel HEX. |
| `self-test` | Run the hardware-free workflow checks against `FakeAvrdudeRunner`. |

### Examples

```powershell
# Probe with an explicit ISP clock (1 MHz SCK period 1 us) and JSON output
python host/update16u2.py probe -B 1 --json

# Backup to an explicit directory
python host/update16u2.py backup --out backups\mega2560-stock

# Flash a raw binary image placed at address 0x0000
python host/update16u2.py flash build\firmware.bin --offset 0x0

# Refuse overlapping the bootloader; opt in only for a combined app+bootloader hex
python host/update16u2.py flash Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex --allow-bootloader-overlap

# Leave the EEPROM erased instead of restoring the snapshot
python host/update16u2.py flash build\firmware.hex --erase-eeprom

# Build and verify a release manifest; pass it to flash for a pre-write check
python host/update16u2.py manifest build build\firmware.hex --version 0.2.0 -o build\firmware.manifest.json
python host/update16u2.py manifest verify build\firmware.manifest.json
python host/update16u2.py flash build\firmware.hex --manifest build\firmware.manifest.json

# Fuses: read only (default). Writing is explicit and gated:
python host/update16u2.py fuses --set-fuses --lfuse 0xEF --hfuse 0xD9 --efuse 0xF4 --yes --dry-run
python host/update16u2.py fuses --set-fuses --lfuse 0xEF --hfuse 0xD9 --efuse 0xF4 --yes

# Restore stock flash + EEPROM; if fuses were also changed, restore them too
python host/update16u2.py restore backups\mega2560-stock
python host/update16u2.py restore backups\mega2560-stock --fuses --yes

# DFU path (needs dfu-programmer installed)
python host/update16u2.py dfu-detect
python host/update16u2.py dfu-flash build\firmware.hex
```

### Image formats and addresses

* `.hex` / `.ihx` / `.ihex` are parsed strictly as Intel HEX: checksums,
  record lengths, EOF record, no data after EOF, no overlapping data records,
  types 00/01/02/03/04/05 only. Addresses are taken from the file; `--offset`
  is refused for HEX files.
* `.bin` / `.raw` are raw bytes loaded at `--offset` (default `0`, e.g.
  `--offset 0x0`); the tool converts them to Intel HEX internally.
* Any other extension is refused unless `--format hex|bin` is given. A `.hex`
  file with binary content fails the Intel HEX parser; a `.bin` file is always
  treated as raw bytes.
* `avrdude` syntax used: `-U flash:w:<file>.hex:i` (Intel HEX) and
  `-U flash:r:<file>.hex:i`; raw binaries would be `:r` in avrdude, but this
  tool always writes Intel HEX because the full 16 KiB image is assembled in
  memory. Reads use `-A` so trailing `0xFF` bytes are not truncated.
* For `flash`, data bytes outside the image but inside the application region
  are written as `0xFF` (erased). Data may not reach the bootloader region
  unless `--allow-bootloader-overlap` is given; with that flag, image bytes in
  the bootloader region are overlaid on top of the preserved bootloader bytes
  (a complete combined image covers everything).

### Manifests

`manifest build` writes:

```json
{
  "schema": "atmega16u2-update-manifest/1",
  "created_utc": "2026-12-21T12:00:00Z",
  "tool": {"name": "update16u2.py", "version": "0.1.0"},
  "project": {"name": "atmega16u2-bridge", "version": "0.2.0", "git_describe": "v0.2.0-5-gdeadbee"},
  "image": {"file": "firmware.hex", "format": "ihex", "offset": 0, "sha256": "...", "size_bytes": 1234,
            "data_bytes": 600, "start_address": 0, "end_address": 599, "end_address_exclusive": 600, "records": 39},
  "target": {"part": "m16u2", "description": "ATmega16U2", "signature": "1e9489",
             "flash_size": 16384, "eeprom_size": 512, "sram_size": 512,
             "bootloader": {"region_start": 12288, "region_end": 16384, "size": 4096, "...": "..."}},
  "notes": "",
  "manifest_sha256": "<sha256 of canonical JSON without this field>"
}
```

* The image file path is stored relative to the manifest directory.
* `manifest verify` recomputes the manifest self-checksum, checks that the
  target is `m16u2` / signature `1e9489` / flash 16384, and re-hashes/re-parses
  the image (size, data bytes, start/end addresses, format). Any mismatch is a
  safety error (exit 3). `flash/verify/dfu-flash --manifest` run the same check
  before any hardware access.
* The checksum detects accidental corruption and naive tampering; it is **not
  a cryptographic signature**. For supply-chain integrity, publish the
  manifest SHA-256 or sign it separately.

### Backup layout

```
backups/16u2-backup-YYYYMMDD-HHMMSS/
  manifest.json     status, target, programmer, fuses, decoded fuses, bootloader region,
                    files{name: sha256,size,...}, flash_full_sha256, eeprom_full_sha256,
                    avrdude_runs[{command,returncode,stdout,stderr}], manifest_sha256
  flash.hex         full 16 KiB flash read with -A (application + bootloader)
  eeprom.hex        512 B EEPROM
  signature.txt     avrdude ':h' output, e.g. 0x1e,0x94,0x89
  lfuse.txt hfuse.txt efuse.txt lock.txt
```

`restore` refuses a backup whose manifest self-checksum or file hashes do not
match, or whose status is not `ok`. `restore` never writes fuses unless both
`--fuses` and `--yes` are given; fuse values from the backup still undergo the
hard safety checks.

### DFU path

`dfu-detect`/`dfu-flash` wrap `dfu-programmer` for the ATmega16U2 DFU
bootloader (USB `03eb:2fef`, bootloader in the top 4 KiB `0x3000-0x3FFF`):

```
dfu-programmer atmega16u2 erase
dfu-programmer atmega16u2 flash <image.hex>
dfu-programmer atmega16u2 reset
```

`--allow-bootloader-overlap` adds `--suppress-bootloader-mem` so a combined
image's bootloader-region bytes are ignored by dfu-programmer. A `.bin` image
is converted to a temporary Intel HEX at `--offset` first.

If `dfu-programmer` is not installed, the tool prints an install message
(GitHub releases / distribution package / Atmel FLIP on Windows) and exits with
code 4. It never attempts to install anything.

Entering DFU mode on an Arduino Mega 2560 R3 (Arduino Help Center): keep the
board connected by USB and briefly short the 16U2's RESET and GND pins on
ICSP1 - pin 5 (RESET) and pin 6 (GND), described by Arduino as the innermost
two pins of the six-pin header next to the USB port. The board should
re-enumerate as `03eb:2fef` "ATmega16U2 DFU". Per datasheet 7799D sections
23.6.3 / Table 23-5 / Table 25-3, with the HWBE fuse programmed (extended
fuse default `0xF4`, bit 3 = 0), PD7/HWB is configured as input during reset
and sampled at the reset rising edge; low selects the bootloader reset
vector. Port D is tri-stated when reset becomes active (manual 2.2.6 p.5,
12.2.1 p.68) and the on-board 1 kohm pulldown (RN3D on the Mega 2560 Rev3
schematic) holds PD7/HWB low during reset. Firmware can drive PD7 high only
after reset and cannot hold HWB high through reset. An external/ICSP reset is
therefore expected to enter the DFU bootloader under the manual/schematic
model. Bench 2026-12-24 observed EFUSE `0xF4` (HWBE programmed), ISP reset ->
stock DFU `03EB:2FEF`, and power cycle -> app `2341:0042`; external/watchdog/
brown-out reset formal behavior remains open (E04) - do not assume untested
reset sources enter DFU. See the bench guide and
`../docs/suspend_and_hwb_policy.md`.

## Exit codes

| Code | Meaning |
|---|---|
| 0 | Success (or dry-run / verification passed) |
| 1 | General error: avrdude failed, programmer not found, target not responding, read-back verification mismatch, missing image/manifest |
| 2 | Usage error (bad arguments, fuse value options without `--set-fuses`) |
| 3 | Safety refusal: signature mismatch, bootloader overlap, oversize image, bad/risky fuses, missing `--yes`, tampered backup/manifest |
| 4 | Required tool not found (`avrdude` or `dfu-programmer`) |
| 5 | Timeout |

With `--json`, the result is printed to stdout as JSON; errors are
`{"ok": false, "exit_code": N, "error": {"kind": ..., "message": ..., "details": ...}}`.
Errors never print Python tracebacks.

PowerShell 5.1 note: `>` redirection writes UTF-16LE, which is not UTF-8 JSON.
To save `--json` output from Windows PowerShell 5.1 use
`python host/update16u2.py probe --json | Out-File -Encoding utf8 out.json`
(or redirect with `cmd /c`), or consume the text directly.

## Tests

```powershell
python -m unittest discover -s host/tests -p "test_*.py" -v
python host/run_tests.py
python host/update16u2.py self-test
```

The host Python suite (**266 tests**: 206 `test_update16u2.py` updater tests
plus 60 `test_benchmark_bridge.py` benchmark-harness tests) uses only the
standard library and a stateful `FakeAvrdudeRunner` that simulates an
ATmega16U2 + AVRISP mkII (signature, flash/EEPROM/fuses, chip erase incl.
`EESAVE`, NOR write semantics, verification) plus small scripted runners for
failure paths, DFU, benchmark framing/statistics/target evaluation and CLI
tests. No hardware, no network and no `dfu-programmer` are needed. Real
`SubprocessRunner` behavior (missing executable, separated stdout/stderr,
non-zero exit, timeout) is tested with the Python interpreter.

## Benchmark harness (B08 / D06 / B15)

`host/benchmark_bridge.py` is the reproducible throughput/latency harness and
recording framework for the locked **fixed 1,000,000 baud 8N1 full-duplex**
link (B08 harness, D06 measurement/recording definition, B15 independent
full-duplex mode). It was run on hardware 2026-12-24 (T30 16U2 + T31 2560
peer, Windows 10 22H2 build 19045 xHCI COM13 `usbser.sys`): **E06 closed** with
`benchmark-20261224-191634.json` (`all_verified=true`: tx/rx 500k verified,
independent full-duplex 500k each way host 99.815 / aggregate 199.629 /
device 99.98 kB/s, latency mean 0.973 ms, counters 0) and
`benchmark-20261224-191725.json` (independent full-duplex 1,000,000 B each
way host 99.825 / aggregate 199.649 / device 99.98 kB/s, counters 0). The
harness `status: measured_failed` reflects only the strict decimal 100.0
host-side target (host overhead gives ~99.8 kB/s); all transfers verify.
Final records, caveats and reproduction commands are summarized in
`docs/hardware/bench-2026-12-24/README.md`; raw records remain in that
directory. The reference Mega 2560 peer sketch is
`host/bench_2560/bench_2560.ino` (T31 DUPLEX mode, SHA-256
`F124FEB1E1172E2F81FBBDADAA325FFB85E6E256A9A940A1987CB85D7D08A120`);
the host-only tests are `host/tests/test_benchmark_bridge.py`.

The host-side core (pattern/checksum math, statistics, target evaluation,
JSON/CSV/Markdown rendering, `template`, `self-check`, CLI) uses only the
Python standard library. `run` opens a real serial port with the optional
`pyserial` package (installed in this environment as 3.5); if it is absent,
`run` exits with code 4 and install guidance (the tool never installs
packages). `template` and `self-check` work without `pyserial` and without a
board.

### Modes, statuses and evidence rules

| Command | What it does | Status written | Evidence? |
|---|---|---|---|
| `template` | Writes a recording template with every achieved field blank (`null`/empty) | `pending_hardware` | No - pending only |
| `self-check` | Validates framing/checksum, latency stats, target math, fake-device pipeline, rendering | `self_check_simulated` | No - in-memory fake (`simulated: true`) |
| `run` | Talks to the reference 2560 sketch on a real port and records actual measurements | `measured` or `measured_failed` | Yes, only with recorded board/host metadata |

`template` prints its `PENDING HARDWARE (T24 / E06)` warning (tool message
unchanged), and `self-check` prints `SELF-CHECK SIMULATION ONLY` / `NOT
hardware evidence` warnings;
`self-check` deliberately simulates 80 kB/s so a simulated run cannot look
like a passing hardware result. Never copy a template or self-check value into
a results table as a measurement.

### Bench setup and exact invocation

1. Flash the custom 16U2 image under test (record its SHA-256 with `--image` or
   `--image-hash`; see `../docs/updating-16u2.md` for the flashing procedure).
2. Flash `host/bench_2560/bench_2560.ino` to the ATmega2560. The sketch is a
   benchmark test peer, not application firmware: it configures
   USART0 for exact 1,000,000 8N1 (`U2X0=1`, `UBRR0=1`), implements the
   line/binary protocol (`PING`/`RESET`/`STATS`/`SINK`/`SOURCE`/`ECHO`/
   `DUPLEX`) documented in the script/sketch headers, and reports its own RX
   ring overflow and USART framing/parity/data-overrun counters. The
   PlatformIO `megaatmega2560` build of this sketch uses 10,934 B flash and
   1,792 B static RAM (8 KiB SRAM, ~6.25 KiB (~6.4 kB decimal) stack
   headroom); hardware runs record the sketch SHA-256 in the JSON/Markdown
   record. T31 adds the `DUPLEX` command; the T31 sketch was uploaded,
   verified (10934 B) and used for the final E06 records.
3. Close serial monitors/IDE terminals using the Mega's port. The bridge's
   internal link is fixed at 1 Mbaud; host line coding is virtual metadata.
   Open the port at **1,000,000 8N1** only - `115200` is the bootloader
   pass-through rate and would reset/enter the 2560 bootloader, and the tool
   rejects any `--baud` other than `1000000`.
4. Run the harness from the repository root (PowerShell examples):

```powershell
# Host-only validation and pending recording template (no hardware)
python host/benchmark_bridge.py self-check
python host/benchmark_bridge.py template --out-dir bench-results --board-revision "Mega 2560 R3"

# Real bench run: adjust the port and metadata for the bench PC
python host/benchmark_bridge.py run --port COM7 --mode all `
  --duration 10 --warmup 1 --payload-size 1024 --latency-samples 200 `
  --out-dir bench-results `
  --label "1M full-duplex bench" `
  --board-revision "Mega 2560 R3" `
  --image firmware/build/atmega16u2_bridge.hex `
  --sketch host/bench_2560/bench_2560.ino `
  --device-notes "resonator marking, board revision, wiring" `
  --host-notes "CPU, power plan, USB topology, background load" `
  --usb-notes "driver, USB2/3 port, transactions per 1 ms frame" `
  --driver-notes "usbser.sys vX / usb serial driver version"
```

Useful options: `--mode` (repeatable: `tx`, `rx`, `duplex-independent`,
`duplex`, `latency`, `all`; default `all` = `tx`, `rx`,
`duplex-independent`, `latency`; ECHO `duplex` is explicit-only),
`--duration SECONDS` (nominal throughput window at the 100,000 B/s line
rate), `--size BYTES` (exact payload bytes per direction, e.g. a short-burst
run; overrides the duration-derived size), `--warmup SECONDS` (default 0.5 s;
warm-up transfer(s) for the selected mode(s) plus pings, then counters reset),
`--payload-size BYTES` (host chunk), `--latency-samples N` (default 200),
`--timeout SECONDS`, `--seed 0..255`, `--out-dir DIR` (writes
`benchmark-<UTC>.json`, `.csv`, `.md`), and individual `--json-out`,
`--csv-out`, `--markdown-out` paths. `run --help` and the module docstring
contain the full protocol and option list.

Modes measured against the sketch: `tx` = PC -> 2560 `SINK` (reverse direction
idle except command/response), `rx` = 2560 -> PC `SOURCE`,
`duplex-independent` = independent full-duplex `DUPLEX` streams (host writes
`pattern(rx_seed)` while the 2560 independently generates/sends
`pattern(tx_seed)`; per-direction rate = payload / elapsed, aggregate =
2 x payload / elapsed), `duplex` = full-duplex `ECHO` loopback (explicit-only;
same 100/200 kB/s aggregate target, see B15 limitation below), `latency` =
host round-trip `PING`/`PONG`. Every transfer is count- and checksum-verified;
`duplex-independent` additionally requires all 2560 RX error/overflow
counters, device rx/tx counts and sums, host received pattern and mismatch
count to be clean. Seeds are deterministic from `--seed`:
`duplex_independent_rx_seed = seed`, `duplex_independent_tx_seed =
(seed + 1) & 0xFF` (recorded in the run config).

### ECHO clock-drift limitation and independent full-duplex mode (B15)

The 16U2 ceramic resonator runs ~0.15-0.17% faster than the 2560 clock. In
`ECHO` loopback (`duplex`), the 2560 echoes the 16U2 TX stream back; measured
by the 2560 `micros()`, 16U2 TX delivers ~100.145 kB/s while 2560 TX sends
~100.000 kB/s. After ~3 s the 2560's 255-byte RX and TX rings saturate, so
echo transfers of 350k/400k/500k lose ~70/149/~325 bytes (`rx_overflow`
equals the lost bytes). This is a clock-lockstep limitation of loopback, not
16U2 loss (T30/E06 records under `docs/hardware/bench-2026-12-24/`). The fixed
1 Mbaud bridge cannot lockstep the two board clocks, and a 16U2 firmware fix
cannot change hardware line rates. Use `duplex-independent` for sustained
>300 kB (e.g. 500 kB) full-duplex evidence: both directions run simultaneously
at the fixed 1 Mbaud line rate with independent payload streams and no peer
RX/TX ring coupling. `ECHO` `duplex` remains available explicitly for shorter
loopback checks.

### What a record contains

JSON is the full schema (`atmega16u2-benchmark/1`); CSV has one row per mode;
Markdown is the human-readable report. A hardware record includes:

* board revision, board hash, 16U2 image SHA-256/path, 2560 sketch SHA-256/path,
  device notes;
* host OS, Python/pyserial version, serial port + port metadata, host baud /
  link baud / framing, `--host-notes`, `--usb-notes`, `--driver-notes`;
* payload sizes, warm-up settings, duration/size/timeout/payload chunk/seed;
* per-mode payload bytes, sent/received bytes, host elapsed seconds,
  device-reported elapsed ms, achieved kB/s each direction and aggregate,
  device-side kB/s, target (100 kB/s each way, 200 kB/s aggregate) and target
  pass/fail, verification result, simulated flag; for `duplex-independent`
  the record and Markdown report include one combined `mismatch_count` per
  mode plus per-direction counts and sums (host TX bytes, device RX
  got/sum16, device TX sent/sum16, host RX got/sum16 and host RX sum16);
* latency samples (raw RTT + min/mean/median/p95/max/stdev, nearest-rank p95);
* overflow/error counters reported by the 2560 (RX ring overflow, framing,
  parity, data overrun), host read/write errors, checksum/count mismatches;
* limitations and reproduction command.

### Acceptance target and host scheduling caveat

* Locked link: **1,000,000 baud 8N1, full duplex**, target **100 kB/s
  (100,000 B/s) each direction / 200 kB/s aggregate**; kB/s is decimal.
* **USB full-speed 64 B/frame model:** one 64-byte bulk packet per 1 ms frame
  is only **64 kB/s**, below the 100 kB/s UART rate. Sustaining 1 Mbaud each
  way requires the host to schedule multiple bulk transactions per frame. The
  record therefore includes host OS/driver/USB scheduling notes; do not infer
  host scheduling from a single run or report a target pass without it.
* **Latency** is host round-trip time. It includes T19 bulk-IN framing:
  adaptive idle-gap partial flush (`BRIDGE_IN_IDLE_BYTES` = 3 UART byte
  times -> ~36 us threshold at 1 Mbaud, worst-case `BRIDGE_IN_FLUSH_MS`
  = 1 ms) and deferred-ZLP grace (`BRIDGE_IN_ZLP_GRACE_MS` = 1 ms) when
  a ZLP is owed, plus USB frame scheduling; one-way latency is not measured
  without synchronized clocks. These are expected bounds, not measured
  hardware results.
* **SERIAL_STATE/OverRun:** pyserial does not expose CDC `SERIAL_STATE`
  notifications. The 2560 sketch reports its own counters and the harness
  verifies counts/checksums; use a USB analyzer or host driver counters to
  record the 16U2 OverRun bit separately.
* Results characterize the bridge link with the reference test sketch, not
  application-level behaviour. Internal firmware/test/tool configuration
  macros use the neutral `BRIDGE_*` namespace; the legacy MSP430Prog USB
  identity is only a build-time `USB_PROFILE=msp430prog` profile, not the
  default. CPU/main-loop timing and TX scope checks
  require external bench instrumentation; record them in the notes rather
  than inferring them from serial throughput.
* Bootloader pass-through (D06's second acceptance row) is a separate bench
  path; the default 1 Mbaud probe-mode harness rejects non-1,000,000 baud
  and records no pass-through throughput table. Pass-through was functionally
  validated on 2026-12-24 (E07: repeated 115200 uploads, 57600/250000 echo
  with temporary 2560 echo sketches, 1200-baud touch, 5 s timeout,
  virtual-coding safety); no pass-through throughput numbers are claimed.

### Host-only tests

```powershell
python host/benchmark_bridge.py self-check
python -m unittest discover -s host/tests -p "test_benchmark_bridge.py" -v
python host/run_tests.py
```

The suite uses only the standard library and a deterministic
`FakeBenchDevice` plus scripted serial objects; it needs no hardware, no
network and no `pyserial` for its assertions. It checks pattern/checksum
framing, latency statistics, target math, protocol parsing, the concurrent
echo path, the independent `DUPLEX` concurrent path (success, corruption,
drop, counter, malformed READY/DONE and timeout cases), pending-template
honesty (no fabricated numbers), fault detection (dropped/corrupted transfers
never verify), CLI mode lists/behavior (`all` includes `duplex-independent`,
echo `duplex` explicit) and JSON/CSV/Markdown output.

## What is verified vs. pending

Verified (tool output, `avrdude.conf`, datasheets, official Arduino documents
and source, plus 2026-12-24 bench evidence):

* avrdude part/programmer ids, signature, memory sizes, default fuses, boot
  region formula, `-U` syntax, dryrun output formats and no-programmer error.
* Datasheet fuse bit meanings and boot size table, BODLEVEL table.
* Mega 2560 Rev3 ICSP1 pinout and schematic nets, AVRISP mkII power sense and
  cable pin 1 marking, DFU VID/PID and dfu-programmer command set.
* Bench 2026-12-24: physical 16U2 ISP backup/flash/readback-verify on this
  Windows 10 22H2 build 19045 host using `update16u2.py`/avrdude 8.3 with
  `-c jtag2isp` (JTAGICE mkII in ISP mode) at `-B 125kHz` (recorded in the
  backup manifest; the updater tool's documented/default guide path remains
  AVRISP mkII `avrispmkII`); stock fuses read LFUSE `0xFF`, HFUSE `0xD9`,
  EFUSE `0xF4` (HWBE programmed), LOCK `0xFF`; stock flash/EEPROM backed up under
  `backups\16u2-backup-20261224-143702\` (gitignored; flash SHA-256
  `1850cf5e…`); stock 4 KiB DFU bootloader preserved (`0x3000-0x3FFF`,
  SHA-256 `e441d3c0…`); historical pre-rebrand T30 image flashed/readback-
  verified and enumerated as `2341:0042` "MSP430Prog USB Bridge" (no serial
  string; current default strings are neutral "ATmega16U2" / "ATmega16U2 USB
  Bridge" and `USB_PROFILE=msp430prog` rebuilds the legacy image) on
  COM13/Windows 10 22H2 build 19045 `usbser.sys`; ISP reset -> `03eb:2fef`, power cycle ->
  app. Firmware E06 benchmark (500k one-way/full-duplex and 1M independent
  full-duplex verified zero counters; latency mean 0.973 ms) and E07
  bootloader pass-through PASS (115200 uploads, 57600/250000 echo, 1200
  touch, 5 s timeout, virtual-coding safety) recorded in
  `../docs/hardware/bench-2026-12-24/README.md`.

Remaining pending/partial hardware items (the tool's core backup/flash/
verify path was exercised on the bench; these relate to firmware validation
and specific tool sub-paths):

* E01 physical board-revision/resonator marking not recorded.
* E02 scope-level P0 register stress (SET_ADDRESS abort, halt queue, bus-reset
  race) not run.
* E03 controlled hardware overflow saturation and CDC `SERIAL_STATE`
  driver-level check not run (overflow behavior software-tested/observed
  indirectly).
* E04 external/watchdog/brown-out reset formal check open; DFU entry by
  shorting ICSP1 pin 5-6 was observed via ISP reset, but `dfu-programmer`/FLIP
  flashing on Windows was not exercised because `dfu-programmer` is not
  installed on the bench host.
* E05 temperature/second board/ceramic-resonator tolerance open.
* D06 pass-through throughput table absent (functional E07 validation only);
  stock restore from backup/restore workflow and explicit ISP `-B` bitclock
  sweeps were not recorded (bench programming used `-B 125kHz` per the
  backup manifest); physical ICSP1 pin-1 marking was not recorded;
  `dfu-detect`/`dfu-flash` CLI paths and the `restore` command were not run
  on hardware.
* Behavior after intentionally wrong fuses remains documented but not tested.

See `../docs/updating-16u2.md` for the complete bench guide and checklist and
`../AUDIT_CHECKLIST.md` section 4 for current dispositions.
