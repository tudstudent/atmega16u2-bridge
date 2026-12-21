<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# ATmega16U2 update tooling (`host/`)

GPL-3.0-or-later. Host-side, dependency-free (Python 3.13, standard library
only) tooling to **back up, flash, verify, restore, fuse and DFU-recover** the
ATmega16U2 USB-to-UART bridge on an Arduino Mega 2560 R3, using an AVRISP mkII
(`avrdude`) on the 16U2's 6-pin ICSP1 header or the stock DFU bootloader
(`dfu-programmer` / Atmel FLIP).

The complete bench procedure, wiring, fuse tables, sources and open
hardware-validation items are in [`../docs/updating-16u2.md`](../docs/updating-16u2.md).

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
| `avrdude` on PATH | `C:\Users\jschl\scoop\shims\avrdude.exe` -> `scoop\apps\avrdude\8.3\avrdude.exe` | `avrdude --version` |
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
  * `CKSEL != 1111`: not the external 16 MHz crystal setting used by Arduino
    16U2 boards;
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
re-enumerate as `03eb:2fef` "ATmega16U2 DFU". The on-board 1 kohm pulldown
(RN3D on the Mega 2560 Rev3 schematic) pulls the 16U2 HWB/PD7 line low, so a
warm reset enters the DFU bootloader. This has not yet been confirmed on the
bench board (see the bench guide).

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

The suite (206 tests) uses only the standard library and a stateful
`FakeAvrdudeRunner` that simulates an ATmega16U2 + AVRISP mkII (signature,
flash/EEPROM/fuses, chip erase incl. `EESAVE`, NOR write semantics,
verification) plus small scripted runners for failure paths, DFU, and CLI
tests. No hardware, no network and no `dfu-programmer` are needed. Real
`SubprocessRunner` behavior (missing executable, separated stdout/stderr,
non-zero exit, timeout) is tested with the Python interpreter.

## What is verified vs. pending

Verified here (tool output, `avrdude.conf`, datasheets, official Arduino
documents and source):

* avrdude part/programmer ids, signature, memory sizes, default fuses, boot
  region formula, `-U` syntax, dryrun output formats and no-programmer error.
* Datasheet fuse bit meanings and boot size table, BODLEVEL table.
* Mega 2560 Rev3 ICSP1 pinout and schematic nets, AVRISP mkII power sense and
  cable pin 1 marking, DFU VID/PID and dfu-programmer command set.

Pending real-hardware validation (no board or programmer was attached while
building this tool):

* Actual AVRISP mkII detection and USB driver behaviour on this Windows host.
* Stock fuses of the specific board (community reports: lfuse `0xEF` or `0xFF`,
  hfuse `0xD9`, efuse `0xF4`, lock `0xCF`) - confirm with the first `probe`.
* Working ISP bitclock without `-B`; try `-B 1` (1 MHz) or slower if needed.
* Full backup/flash/restore run against the physical 16U2 and USB re-enumeration
  of the custom firmware.
* DFU entry by shorting ICSP1 pin 5-6, enumeration as `03eb:2fef`, and
  dfu-programmer/FLIP operation on Windows.

See `../docs/updating-16u2.md` for the complete bench guide and checklist.
