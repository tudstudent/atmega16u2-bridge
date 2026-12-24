<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Updating, backing up and recovering the ATmega16U2 on an Arduino Mega 2560 R3

GPL-3.0-or-later. This is the bench guide for the `host/update16u2.py` tool:
what to connect where, how to preserve the stock firmware before the first
write, how to flash and verify the custom ATmega16U2 bridge firmware, how to
use or avoid the DFU bootloader, how to restore the stock board, and how to
recover from mistakes.

Everything below is labelled as either **verified** (primary source, official
document, installed tool output or recorded bench evidence) or **to confirm
on the bench** (not yet exercised on the physical board). Bench validation
was performed on 2026-12-24 on an Arduino Mega 2560 R3 (second-hand):
stock backup/fuses read (LFUSE `0xFF`, HFUSE `0xD9`, EFUSE `0xF4`, LOCK
`0xFF`), custom T30 firmware flashed/readback-verified with the stock DFU
bootloader preserved, 2341:0042 enumeration, 1 Mbaud benchmark (E06 closed)
and bootloader pass-through (E07 PASS) validated. Summary and records:
[hardware/bench-2026-12-24/README.md](hardware/bench-2026-12-24/README.md).
See [Verified vs. pending](#verified-vs-pending-hardware-validation) at the
end for the current remaining partial/open checks (E01-E05).

---

## 1. Scope and board identification

* Target board: **Arduino Mega 2560 Rev3**, USB bridge **ATmega16U2-MU**
  (IC4 on the official `MEGA2560_Rev3e_sch.pdf` schematic, sheet 2). Earlier
  Mega 2560 revisions used an ATmega8U2 instead.
* Target chip (verified from `avrdude.conf` 8.3 and datasheet 7799D
  Table 25-6):
  * part id **`m16u2`**, signature **`0x1E 0x94 0x89`**,
  * 16 KiB flash (`0x0000-0x3FFF`, 128-byte pages), 512 B EEPROM, 512 B SRAM,
  * 16 MHz ceramic resonator `Y2` `CSTCE16M0V53-R0` (schematic sheet 2; not a
    quartz crystal). Its tolerance versus the crystal/external-clock USB
    ±0.25% requirement is a documented hardware limitation (S06) to validate
    on the bench (E05).
* An ATmega8U2 answers with signature `0x1E 0x93 0x89` (datasheet Table 25-6).
  `update16u2.py` refuses to write to any other signature; do not use `-F`.
* Two programming paths exist:
  1. **ISP (recommended, always works while ISP is enabled):** AVRISP mkII on
     the 16U2's own 6-pin **ICSP1** header, driven by `avrdude`.
  2. **DFU (stock bootloader only):** the stock DFU bootloader in the top
     4 KiB of flash, driven over USB by `dfu-programmer` or Atmel FLIP. It
     cannot change fuses and cannot repair a wiped bootloader.

Host tool: `host/update16u2.py` (Python 3.13, standard library only, Windows
PowerShell 5.1 friendly). Verified with the installed **avrdude 8.3**
(`avrdude.exe` on PATH via the Scoop shim -> `scoop\apps\avrdude\8.3\avrdude.exe`,
`avrdude.conf` next to it). `dfu-programmer` is not installed on the build
machine; the DFU commands detect that cleanly.

---

## 2. Wiring: AVRISP mkII to the 16U2 ICSP1 header

### 2.1 Which header

The Mega 2560 Rev3 has **two** 2x3 ICSP headers:

* **ICSP1** - next to the USB-B connector, wired to the **ATmega16U2**
  (this is the one to use). The official Mega 2560 Rev3 datasheet lists it as
  "ATMEGA16U2 ICSP1" (section 5.4).
* The main **ICSP** header in the middle of the board - wired to the
  **ATmega2560** (do not connect the programmer there for 16U2 work).

The Mega 2560 R3 also has a 2x2 `JP5` header (PB4, PB6, PB5, PB7 of the 16U2;
datasheet section 5.3). It is **not** the ISP header and is not needed here.

### 2.2 ICSP1 pinout

Verified from the official **Arduino Mega 2560 Rev3 datasheet (A000067),
section 5.4 "ATMEGA16U2 ICSP1"**, the official **Mega 2560 Rev3 pinout
diagram**, and the **MEGA2560_Rev3e schematic** (sheet 2, IC4/ICSP1 nets):

| ICSP1 pin | Signal | ATmega16U2 pin | Notes |
|---|---|---|---|
| 1 | **CIPO (MISO)** | PB3, pin 17 | data from 16U2 to programmer |
| 2 | **+5V** | board +5 V rail (VCC/AVCC) | voltage **sense** for the mkII; do not inject power |
| 3 | **SCK** | PB1, pin 15 | ISP clock |
| 4 | **COPI (MOSI)** | PB2, pin 16 | data from programmer to 16U2 |
| 5 | **RESET** | PC1/RESET, pin 24 | 16U2 reset (10 kohm pull-up RN5B + diode D2 on schematic) |
| 6 | **GND** | ground | |

The 2x3 header uses the standard AVR ISP layout (same connector pinout as the
AVRISP mkII User Guide 42093B, Figure 2-3). Drawn the same way as that figure:

```
        pin 1   pin 2
       +-------+-------+
       | 1 CIPO| 2 +5V |     CIPO = MISO, COPI = MOSI
       +-------+-------+
       | 3 SCK | 4 COPI|
       +-------+-------+
       | 5 RST | 6 GND |
       +-------+-------+
```

Orientation notes:

* Pins **1, 3, 5** form one row/column of three and pins **2, 4, 6** the
  other; 1 is next to 2, 3 next to 4, and 5 next to 6.
* On the Mega 2560 Rev3 the ICSP1 header sits between the ATmega16U2 and the
  16 MHz ceramic resonator, next to the USB-B connector. The schematic symbol and the
  official pinout diagram are drawn in different rotations, so do not infer
  the physical orientation from a drawing alone: identify **pin 1 (CIPO)**
  from the board's pin-1 marking / the official pinout, then follow the
  numbering above.
* The Arduino Help Center describes RESET (pin 5) and GND (pin 6) as "the
  innermost two pins of the six located close to the USB port". That is the
  pair to bridge for DFU mode; confirm which physical pair that is on the
  board from its marking before shorting anything.
* The AVRISP mkII User Guide (42093B, section 2.5) states: **pin 1 on the
  connector is on the RED side of the target cable**, and mating it with the
  wrong pin 1 gives a "reversed target cable connection" (orange blinking
  status LED, Table 2-1).
* The ICSP1 header is unshrouded, so the keyed connector can still be placed
  180 degrees wrong. **Before applying power, confirm the board's pin-1
  marking / silkscreen against the pinout above** and align the red stripe of
  the cable with pin 1 (CIPO). The exact location of the pin-1 marker on this
  particular board revision is **to confirm on the bench**.

### 2.3 AVRISP mkII 6-pin ISP connector (verified, User Guide 42093B)

Figure 2-3 of the AVRISP mkII User Guide and section 1.2 / 2.6:

```
              1 (MISO)   2 (VCC / VTARGET)
              3 (SCK)    4 (MOSI)
              5 (RST)    6 (GND)
   Pin 1 is on the RED side of the flat cable.
```

* The AVRISP mkII **does not supply power** on VCC. It uses pin 2 only to
  sense the target voltage (User Guide 42093B note in section 1.2 and 2.6).
  The board must be powered externally for the programmer to work.
* Status LED (User Guide Table 2-1):
  * **Red** - idle, no target power;
  * **Green** - idle, target power detected (ready);
  * **Orange** - busy programming;
  * **Orange blinking** - reversed target cable or wrong pull-up on reset;
  * **Red blinking** - short circuit on target.
* Connect the AVRISP mkII to the PC **before** connecting it to the target
  board (User Guide section 1.2).

### 2.4 Safe bench procedure

1. Unplug the Mega 2560's USB cable and any external power (VIN/barrel jack).
2. Plug the AVRISP mkII into the PC. Its LED is red (no target power yet).
3. Locate **ICSP1** next to the USB-B connector (not the main ICSP header).
   Confirm pin 1 (CIPO) and pin 6 (GND) using the board silkscreen / official
   pinout before plugging anything in.
4. Plug the mkII's 6-pin ISP connector onto ICSP1 with the **red stripe on
   pin 1 (CIPO)**. Do not use force; check for a one-pin offset.
5. Power the board **only through its USB-B cable** (to the PC or a USB
   charger). The 16U2 and 2560 both receive 5 V from the board's regulator.
   The mkII LED should turn **green** (target power detected). AVRISP mkII
   confirms target power itself; `probe` output also reports `Vtarget` when
   avrdude prints it.
6. Do **not** connect an external supply to VIN or inject 5 V into ICSP1 pin 2
   while USB is connected: pin 2 is tied to the board's +5 V rail and is only
   a voltage-sense input for the mkII. Keep the board on a non-conductive
   surface.
7. Run the read-only probe (section 5.1). Only continue if the signature is
   `0x1e9489`.
8. Run `backup` before any write (section 5.2).
9. When finished, unplug USB power first, then remove the ISP cable.

Notes:

* The Mega's onboard RESET button resets the **ATmega2560**, not the 16U2.
  The 16U2 has its own reset circuit (ICSP1 pin 5, RN5B pull-up, diode D2 on
  the schematic). To reset the 16U2 by hand, briefly short ICSP1 pin 5
  (RESET) to pin 6 (GND) - see section 7 - or power-cycle the board.
* While the AVRISP mkII programs the 16U2, the ATmega2560 keeps running
  whatever sketch is on it. That is harmless for programming the 16U2, but do
  not run a sketch that drives the 2560's SPI pins in a way that could fight
  the 2560's own ICSP header (the 16U2's ISP pins PB1/PB2/PB3 are separate
  from the 2560's and are only shared with the 16U2-side circuitry).
* If the mkII is not detected by avrdude on Windows (`did not find any USB
  device usb (03eb:2104)`), it is a programmer/driver problem, not a target
  problem. The mkII is a USB `03eb:2104` device (verified in `avrdude.conf`).
  On Windows, avrdude 8.3 uses its libusb backend; the mkII may need a
  libusb-compatible driver bound to it (for example via Zadig or the Atmel
  driver) - **to confirm on the bench** with the actual programmer.

---

## 3. Fuse reference (ATmega8U2/16U2/32U2, ATmega16U2)

Sources: datasheet **Atmel 7799D-AVR-11/10** (ATmega8U2/16U2/32U2) Tables
25-3, 25-4, 25-5, 23-4, 23-5, 23-11, 26-4 and section 23.6.3; installed
**avrdude 8.3 `avrdude.conf`** (`m8u2`/`m16u2` part, `initval`, `bitmask`) and
`avrdude -p m16u2/c` configuration bit fields.

A fuse bit is **programmed when 0** and **unprogrammed when 1**.

### 3.1 Low fuse byte (default `0x5E`)

| Bit | Name | Meaning when programmed (0) | Factory default |
|---|---|---|---|
| 7 | CKDIV8 | system clock divided by 8 | 0 (programmed) |
| 6 | CKOUT | clock output on PC7 | 1 (unprogrammed) |
| 5 | SUT1 | start-up time select | 0 (programmed) |
| 4 | SUT0 | start-up time select | 1 (unprogrammed) |
| 3..0 | CKSEL3..0 | clock source select | 1110 |

Factory default `0x5E` = `0101 1110` has CKDIV8 programmed and CKSEL `1110`
(selected for the internal/8 MHz default bring-up per datasheet Table 25-5
note 2). It is **not** the 16 MHz external clock/resonator configuration used
on Arduino boards. Stock Arduino 16U2 boards are reported to use **`0xEF`**
(`CKDIV8` unprogrammed, `CKOUT` unprogrammed, `SUT` = `10`, `CKSEL` = `1111`,
external crystal/resonator input) or **`0xFF`** (`SUT` = `11`); both are
16 MHz external clock/resonator settings and differ only in start-up time.
The Mega 2560 Rev3 board part `Y2` is a 16 MHz ceramic resonator
(`CSTCE16M0V53-R0`). Verify the actual board with `probe`.

### 3.2 High fuse byte (default `0xD9`)

| Bit | Name | Meaning when programmed (0) | Factory default |
|---|---|---|---|
| 7 | DWEN | enable debugWIRE (disables reset capability) | 1 (unprogrammed) |
| 6 | RSTDSBL (avrdude: RSTDISBL) | disable external reset (pin becomes I/O) | 1 (unprogrammed) |
| 5 | SPIEN | enable serial programming/downloading (ISP) | 0 (programmed) |
| 4 | WDTON | watchdog timer always on | 1 (unprogrammed) |
| 3 | EESAVE | preserve EEPROM through chip erase | 1 (unprogrammed) |
| 2 | BOOTSZ1 | boot size select | 0 (programmed) |
| 1 | BOOTSZ0 | boot size select | 0 (programmed) |
| 0 | BOOTRST | reset vector = boot loader reset address | 1 (unprogrammed, reset at `0x0000`) |

Factory default `0xD9` = `1101 1001`: SPIEN enabled, BOOTSZ = `00` (maximum
boot section), reset vector at `0x0000` (application), EEPROM not preserved
through chip erase. This is also the value reported on stock Arduino 16U2
boards.

### 3.3 Extended fuse byte (default `0xF4`)

| Bit | Name | Meaning | Factory default |
|---|---|---|---|
| 7..4 | reserved | read as 1; must stay unprogrammed | 1111 |
| 3 | HWBE | 0 (programmed): PD7/HWB low at reset forces boot loader execution; 1 (unprogrammed): HWB cannot force boot loader | 0 (programmed) |
| 2..0 | BODLEVEL2..0 | brown-out detector trigger level (see 3.5) | 100 (3.0 V) |

Factory default `0xF4` = `1111 0100`: HWBE enabled (programmed), BODLEVEL
`100` = 3.0 V. `avrdude.conf` marks the efuse memory with `bitmask = 0x0F`, so
avrdude only writes bits 3..0. Stock Arduino 16U2 boards are reported to use
`0xF4`.

### 3.4 BOOTSZ - boot loader size and application region

Datasheet Table 23-11 (ATmega16U2, word addresses; 1 word = 2 bytes), with
byte addresses used by the tool:

| BOOTSZ1..0 (hfuse bits 2..1) | Boot size (words) | Boot size (bytes) | Boot loader byte range | Application region (bytes) | App limit |
|---|---|---|---|---|---|
| `00` (default/stock) | 2048 | **4096** | `0x3000-0x3FFF` | `0x0000-0x2FFF` (12288) | 12 KiB |
| `01` | 1024 | 2048 | `0x3800-0x3FFF` | `0x0000-0x37FF` (14336) | 14 KiB |
| `10` | 512 | 1024 | `0x3C00-0x3FFF` | `0x0000-0x3BFF` (15360) | 15 KiB |
| `11` | 256 | 512 | `0x3E00-0x3FFF` | `0x0000-0x3DFF` (15872) | 15.5 KiB |

* `update16u2.py` derives the reserved bootloader region from the chip's
  **current** `hfuse` on every write (it does not assume the stock value).
* `BOOTRST` (hfuse bit 0) decides where reset starts (`1` = `0x0000`
  application, `0` = boot loader reset address) but does not move the region
  boundaries.
* avrdude's own cache code computes the same maximum boot region for `m16u2`:
  `bootstart = 0x4000 - (512 << 3) = 0x3000` (from `n_boot_sections = 4`,
  `boot_section_size = 512` in `avrdude.conf`).
* The official Arduino combined Mega 2560 Rev3 firmware hex (parsed from
  `ArduinoCore-avr/firmwares/atmegaxxu2/Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex`)
  has data at `0x0000-0x0FC1` (USB-serial application) and `0x3000-0x3D33`
  (DFU bootloader), confirming the stock 4 KiB bootloader at `0x3000`.
* **Chip erase does not change fuse bits** (datasheet section 25.2: "The
  status of the Fuse bits is not affected by Chip Erase"). It does erase all
  flash, including the boot loader section, and erases EEPROM unless `EESAVE`
  is programmed.

### 3.5 BODLEVEL (efuse bits 2..0)

Datasheet Table 26-4:

| BODLEVEL | Meaning |
|---|---|
| `111` | BOD disabled |
| `110` | 2.7 V |
| `101` | reserved |
| `100` | 3.0 V (factory default with `0xF4`) |
| `011` | 3.5 V |
| `010` | reserved |
| `001` | 4.0 V |
| `000` | 4.3 V |

### 3.6 What `update16u2.py fuses` refuses

`fuses` is read-only unless **all** of `--set-fuses`, at least one of
`--lfuse/--hfuse/--efuse`, and `--yes` are given. Even then the combined
target value set is validated:

* Always refused: out-of-range values; reserved efuse bits not all 1; `SPIEN`
  unprogrammed (would disable ISP); `RSTDISBL` programmed (reset disabled,
  needs HVPP); `DWEN` programmed (debugWIRE/reset disabled).
* Refused unless `--allow-risky-fuses`: `WDTON` programmed; `BOOTRST`
  programmed; `CKDIV8` programmed; `CKSEL != 1111`; `BOOTSZ` different from
  the current chip (bootloader region moves).
* Warnings: `CKOUT` programmed; `EESAVE` programmed.

Every write is read back and compared. `flash`, `verify`, `erase` and
`restore` never write fuses (the only exception is `restore --fuses --yes`,
which writes the fuse bytes recorded in the backup after the same hard checks
and read-back).

---

## 4. Tool quick reference

Run from the repository root; see `host/README.md` for all options.

```powershell
python host/update16u2.py probe
python host/update16u2.py backup
python host/update16u2.py flash build\firmware.hex --dry-run
python host/update16u2.py flash build\firmware.hex
python host/update16u2.py verify build\firmware.hex
python host/update16u2.py restore backups\16u2-backup-YYYYMMDD-HHMMSS
python host/update16u2.py erase --yes
python host/update16u2.py fuses
python host/update16u2.py dfu-detect
python host/update16u2.py dfu-flash build\firmware.hex
python host/update16u2.py manifest build build\firmware.hex --version 0.2.0
python host/update16u2.py manifest verify build\firmware.manifest.json
python host/update16u2.py recover
python host/update16u2.py self-test
```

Defaults: `--programmer avrispmkII`, `--port usb`, part fixed to `m16u2`.
`-B/--bitclock` is optional and passed to avrdude as `-B <value>`; if omitted
avrdude/mkII use their default ISP clock. If you see sync/response problems, try
a slower clock: `-B 2` (500 kHz period 2 us), `-B 8` (125 kHz) or
`-B 125kHz`. (AVR ISP requires the ISP clock to be well below the target
system clock; a 16 MHz target allows up to a few MHz, a CKDIV8-divided 2 MHz
target only a few hundred kHz.) Bench runs on 2026-12-24 completed
backup/flash/verify against the real Mega 2560 R3; exact execution timings
were not recorded as evidence.

---

## 5. Pre-flight: probe and BACKUP (do this first)

### 5.1 Probe (read-only)

```powershell
python host/update16u2.py probe
python host/update16u2.py probe -B 1 --json
```

This runs:

```
avrdude -c avrispmkII -p m16u2 -P usb [-B <bitclock>] -v -A \
  -U signature:r:<tmp>\signature.txt:h \
  -U lfuse:r:<tmp>\lfuse.txt:h -U hfuse:r:<tmp>\hfuse.txt:h \
  -U efuse:r:<tmp>\efuse.txt:h -U lock:r:<tmp>\lock.txt:h
```

Example output (simulated/stock fixture values used by the updater tests;
illustrative only — always confirm the actual bytes on your board). The
2026-12-24 bench Mega 2560 R3 read LFUSE `0xFF`, HFUSE `0xD9`, EFUSE `0xF4`
(HWBE programmed), LOCK `0xFF` (the example below shows lfuse `0xEF` and
lock `0xCF`, which are other reported stock values):

```
Chip       : ATmega16U2 (m16u2), signature 0x1e9489  [OK]
Fuses      : lfuse=0xEF  hfuse=0xD9  efuse=0xF4  lock=0xCF
lfuse 0xEF (0b11101111): CKDIV8=unprogrammed (1), CKOUT=unprogrammed (1), SUT=10, CKSEL=1111 (external crystal/ceramic resonator (16 MHz on Arduino Mega 2560 R3))
hfuse 0xD9 (0b11011001): BOOTSZ=00 -> boot 4096 bytes @ 0x3000-0x3FFF (app 0x0000-0x2FFF), ...
efuse 0xF4 (0b11110100): HWBE=programmed (0) (PD7/HWB low at reset forces boot loader when HWBE is programmed (0)), BODLEVEL=100 (3.0 V), ...
App region : 0x0000-0x2FFF (12288 bytes); reserved bootloader region 0x3000-0x3FFF (4096 bytes)
```

Failure cases are reported cleanly with non-zero exit codes:

* `programmer not found` (exit 1): avrdude printed `did not find any USB
  device usb (03eb:2104)` / `unable to open port usb for programmer
  avrispmkII` - check the mkII USB connection and driver.
* `target did not respond` (exit 1): check board power, cable orientation,
  header, and try `-B 8`.
* `chip signature check failed` (exit 3): the chip is not an ATmega16U2 or
  the ISP wiring is bad. Nothing is written.

### 5.2 Backup (mandatory before the first write)

```powershell
python host/update16u2.py backup
# or to a fixed directory:
python host/update16u2.py backup --out backups\mega2560-r3-stock
```

This runs one read-only avrdude invocation:

```
avrdude -c avrispmkII -p m16u2 -P usb [-B <bitclock>] -v -A \
  -U flash:r:<dir>\flash.hex:i -U eeprom:r:<dir>\eeprom.hex:i \
  -U signature:r:<dir>\signature.txt:h \
  -U lfuse:r:<dir>\lfuse.txt:h -U hfuse:r:<dir>\hfuse.txt:h \
  -U efuse:r:<dir>\efuse.txt:h -U lock:r:<dir>\lock.txt:h
```

`-A` keeps trailing `0xFF` bytes so `flash.hex` covers the complete 16 KiB
(application + bootloader). The directory
`backups/16u2-backup-YYYYMMDD-HHMMSS/` receives:

* `flash.hex` - full 16 KiB flash (stock USB-serial app + DFU bootloader),
* `eeprom.hex` - 512 B EEPROM,
* `signature.txt`, `lfuse.txt`, `hfuse.txt`, `efuse.txt`, `lock.txt`,
* `manifest.json` - status, target, programmer, fuses and decoded fuses,
  bootloader region, per-file SHA-256 and size, full-flash/full-EEPROM
  SHA-256, the exact avrdude command and raw stdout/stderr, and a manifest
  self-checksum.

Check the output and copy the directory somewhere safe (it is the restore
point). Record the printed flash/EEPROM SHA-256 values in your lab notes.

If the backup fails, a `manifest.json` with `"status": "failed"` and the raw
avrdude output is kept for diagnosis; `restore` refuses such a backup.

---

## 6. Flashing the custom application firmware

The custom firmware source and build live in this repository under
`firmware/` (`make -C firmware TOOLCHAIN_DIR=... all` produces
`firmware/build/atmega16u2_bridge.hex` with the neutral `ATmega16U2` /
`ATmega16U2 USB Bridge` identity; build-time profiles are selected with
`make ... USB_PROFILE=msp430prog` or `USB_PROFILE=atmegaprog`; the size guard
enforces the 12 KiB
application region `0x0000-0x2FFF`). This guide assumes you have an Intel HEX
image (or a raw `.bin` placed with `--offset`, normally `0x0`) whose data fits
that application region. Use `manifest build` / `manifest verify` to bind an
image to its hash and target metadata.

### 6.1 Dry run first

```powershell
python host/update16u2.py flash build\firmware.hex --dry-run -B 1
```

Prints the exact four avrdude command lines (probe, read current state, chip
erase + full write, read-back verify) without touching the board. Dry-run
bounds checks assume the stock bootloader region `0x3000-0x3FFF`; the real run
uses the fuse-derived region.

### 6.2 Flash

```powershell
python host/update16u2.py flash build\firmware.hex -B 1
```

What happens:

1. **Probe**: signature must be `0x1e9489`; fuses are read; the bootloader
   region is computed from `hfuse` `BOOTSZ`.
2. **Bounds check**: image data must end below the bootloader start (stock:
   `0x2FFF`) and below `0x4000`. An image that reaches into the bootloader
   region is refused (exit 3) unless `--allow-bootloader-overlap` is given for
   a complete app+bootloader image.
3. **Snapshot**: current flash (16 KiB) and EEPROM (512 B) are read.
4. **Assemble**: a full 16 KiB image is built: `0xFF` across the whole flash,
   the existing bootloader region copied back byte-for-byte, then the new
   image overlaid at its addresses. Bytes in the app region not covered by
   the image are therefore `0xFF` (erased).
5. **Write**:
   `avrdude -c avrispmkII -p m16u2 -P usb -B 1 -e -U flash:w:<tmp>\full_flash.hex:i`
   plus `-U eeprom:w:<tmp>\eeprom_restore.hex:i` when the EEPROM snapshot was
   not blank and `--erase-eeprom` was not given. `-e` performs the required
   chip erase; the bootloader and EEPROM contents are written back in the
   same session. No fuse or lock write is issued.
6. **Read-back verify** (default; skip with `--no-verify`): flash is read back
   and compared with the assembled 16 KiB image; EEPROM is read back if it
   was restored. Any difference is an error (exit 1).

Why not just `avrdude -U flash:w:app.hex`? Because avrdude's automatic chip
erase would erase the whole flash including the DFU bootloader (and the EEPROM
with stock `EESAVE`), leaving a board with no DFU recovery. The tool's
read-modify-write keeps both.

Options:

* `--erase-eeprom`: do not restore the EEPROM snapshot; it stays erased
  (`0xFF`) after the chip erase.
* `--allow-bootloader-overlap`: for a complete combined image (e.g. the stock
  `Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex`). Image bytes
  in the bootloader region are overlaid on the preserved bytes.
* `--manifest FILE`: verify the image against the manifest first; a mismatch
  aborts before any hardware access.
* Raw `.bin`: `flash build\firmware.bin --offset 0x0` (the tool converts it to
  Intel HEX internally).

### 6.3 Verify independently

```powershell
python host/update16u2.py verify build\firmware.hex -B 1
```

Reads the 16 KiB flash and compares every image byte with the chip. Exit 0 and
`Verify : OK` when identical; exit 1 lists the first mismatching addresses
(and counts all mismatches) otherwise. `verify` is read-only and also accepts
`.bin --offset`.

### 6.4 Post-flash USB check

Expected after a successful flash and a fresh USB connection (unplug/replug):

* **Custom firmware:** a USB CDC-ACM device with current source defaults
  VID/PID `2341:0042`, bcdDevice `0x0100`, neutral manufacturer/product strings
  "ATmega16U2" / "ATmega16U2 USB Bridge", `iSerialNumber=0` (no serial string;
  3 string descriptors total), and the fixed 1 Mbaud 8N1 full-duplex 16U2 <->
  2560 probe link (virtual host line coding; bootloader pass-through is the
  separate legacy compatibility path). Build-time profiles select the legacy
  "MSP430Prog" / "MSP430Prog USB Bridge" strings (`USB_PROFILE=msp430prog`) or
  "ATmegaProg" / "ATmegaProg USB Bridge" (`USB_PROFILE=atmegaprog`); there is
  no runtime selection. The VID/PID/bcdDevice/protocol values
  are intentional Arduino-compatibility defaults with documented
  trademark/host-probing risk (see `BRIDGE_FIRMWARE.md` section 4 and
  `firmware/src/board_profile.h`; overridable via build flags). Verified on
  the bench 2026-12-24: the historical pre-rebrand T30 image enumerated as
  `2341:0042` "MSP430Prog USB Bridge" (no serial string) on COM13 with
  Windows 10 22H2 build 19045 `usbser.sys`; the current default differs only
  in descriptor string bytes and `USB_PROFILE=msp430prog` reproduces that
  legacy image (SHA-256 `6a2f339f…`); see
  [hardware/bench-2026-12-24/README.md](hardware/bench-2026-12-24/README.md).
* **Stock firmware** (Mega 2560 R3): Arduino USB-serial CDC device, reported
  USB ID `2341:0042` ("Arduino SA Mega 2560 R3 (CDC ACM)" in community
  `lsusb` output; the exact PID depends on the Arduino firmware revision).
* **DFU mode:** `03eb:2fef` "ATmega16U2 DFU" (section 7).

If the board does not enumerate: check `verify`, re-check the image fits the
app region, and remember the board's USB-serial port disappearing is expected
if the firmware failed to start; the stock bootloader is still intact if a
warm reset enters DFU mode (section 7) or you can always re-flash/restore over
ISP.

---

## 7. DFU bootloader path

### 7.1 What is verified about the stock bootloader

* Stock Mega 2560 R3 ATmega16U2 flash contains the DFU bootloader in the top
  4 KiB: the official combined hex has bootloader data at `0x3000-0x3D33`
  (parsed from `ArduinoCore-avr` master;
  `Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex`), consistent
  with a sketch/DFU application at `0x0000-0x0FC1`.
* `dfu-programmer`'s `atmega16u2` table: VID `0x03eb`, PID `0x2fef`, flash
  size `0x4000`, boot size `0x1000` at top of flash, 128-byte flash pages,
  128-byte EEPROM pages, 512-byte EEPROM. `avrdude.conf` lists the same part
  `usbpid = 0x2fef`.
* `dfu-programmer --targets` lists `atmega16u2` (source `arguments.c`;
  `--targets` in the installed version would show it, but the tool is not
  installed on the build machine).
* In DFU mode, the device enumerates as USB `03eb:2fef` (`ATmega16U2 DFU` in
  community `lsusb`/kernel logs; `dfu-programmer` selects the device by the
  target's VID:PID).
* Arduino Help Center ("Set the Atmega16U2/8U2 chip on UNO (Rev3 or earlier)
  and Mega boards to DFU mode"): connect the board by USB, find the RESET and
  GND pins of the USB-serial processor - "the innermost two pins of the six
  located close to the USB port" - and briefly short them. The board resets
  into DFU mode. Only Rev1 boards additionally need the HWB pads held.
* Mega 2560 Rev3 schematic sheet 2: 16U2 PD7 (pin 13, CTS/HWB) is net "USB
  boot En", pulled to GND through 1 kohm resistor RN3D (part of the RN3
  resistor network), and is also connected to the DTR net that drives the
  2560 reset capacitor C7.
* Datasheet 7799D section 23.6.3 / Table 23-5 / Table 25-3: with the HWBE
  fuse programmed (extended fuse bit 3 = 0, factory default `0xF4` has it
  programmed), PD7/HWB is **configured as input during reset and sampled at
  the reset rising edge**; if it is 0, the boot loader reset address is used.
  With the stock `BOOTSZ=00` that address is `0x3000`. The datasheet also
  states (section 2.2.6 p.5, section 12.2.1 p.68) that Port D pins are
  **tri-stated when a reset condition becomes active**, even if the clock is
  not running.
* **Firmware cannot hold HWB high through reset.** A prior `DDRD`/`PORTD`
  output-high setting is not maintained through reset, and the 1 kohm RN3D
  pulldown holds PD7 low while it is input/tri-stated. The application
  starts only after the reset rising edge has already selected the reset
  vector, so this firmware's probe-idle PD7 high cannot prevent HWB from
  forcing the bootloader on a later 16U2 reset and there is no firmware fix
  for the reset sample. If the bootloader path is selected, this firmware
  never runs to drive PD7 high; PD7 remains pulled low by RN3D.
* Therefore an **external reset** of the 16U2 (briefly shorting ICSP1 pin 5
  RESET to pin 6 GND while USB is connected and the 1 kohm pulldown holds
  HWB low) is **expected**, under the manual/schematic model, to start the
  DFU bootloader and enumerate as `03eb:2fef` "ATmega16U2 DFU". Community
  reports (Arduino Stack Exchange, Nick Gammon) confirm resetting the 16U2
  via its reset pin enters DFU, while a normal USB power-on runs the
  application.
* **Power-on vs external/watchdog reset:** by the literal wiring model RN3D
  would also pull PD7 low during power-on, yet vendor/community reports say
  power-on runs the application. Bench 2026-12-24 observed EFUSE `0xF4`
  (HWBE programmed, bit 3 = 0) readback, ISP reset -> stock DFU `03EB:2FEF`,
  and power cycle -> custom application `2341:0042`; the reset-source
  explanation for the power-on difference is still not proven and
  external/watchdog/brown-out reset formal verification remains open (E04).
  Do not unprogram HWBE casually (it disables hardware boot forcing and the
  expected ICSP1-pin-short DFU recovery path). See
  `docs/suspend_and_hwb_policy.md` (A18). **Exact behaviour of your board
  should still be confirmed on the bench.**

### 7.2 Entering DFU mode on the Mega 2560 R3

1. Keep the board connected to the PC through its USB-B cable. No programmer
   is needed for this path.
2. Find ICSP1 (2x3 header next to the USB-B connector, between the 16U2 and
   the 16 MHz ceramic resonator). Identify **pin 5 (RESET)** and **pin 6 (GND)** - per
   the Arduino Help Center the "innermost two pins of the six located close
   to the USB port" (verify with the pinout in section 2.2 and the board's
   pin-1 marking).
3. Briefly bridge pin 5 and pin 6 with a jumper wire or tweezers and release.
   Do not bend pins or touch other pins.
4. The serial port of the board disappears and the device re-enumerates on
   USB as `03eb:2fef` ("ATmega16U2 DFU"). On Windows check Device Manager
   (View -> Show hidden devices / Other devices or Universal Serial Bus
   devices) or run `python host/update16u2.py dfu-detect`.
5. To leave DFU mode without flashing, unplug and replug USB, or run
   `dfu-programmer atmega16u2 reset` (the tool does this after a DFU flash).

Do not keep pin 5 shorted to pin 6 while the AVRISP mkII is connected and
programming. To return to normal firmware, either reset the 16U2 (power-cycle
or DFU `reset`) after the DFU session.

### 7.3 Installing `dfu-programmer` (or FLIP)

`dfu-programmer` is **not installed** on the build machine. `dfu-detect` and
`dfu-flash` check for it and exit with code 4 and this guidance if missing;
nothing is required for the ISP path.

* `dfu-programmer` is an open-source project
  (https://github.com/dfu-programmer/dfu-programmer). Official builds are
  published on its GitHub Releases page for Windows, Linux and macOS; it is
  also commonly packaged by Linux distributions and Homebrew. Its README
  states that on Windows "Windows's built-in WinUSB driver should work out of
  the box"; Atmel FLIP uses libusb-win32 drivers, and Zadig can install
  libusb-win32, libusbK or WinUSB for the device. (Installation commands and
  driver binding were not exercised on the build machine - **to confirm on
  the bench**.)
* Atmel/Microchip **FLIP** is a Windows GUI alternative (Atmel's DFU tool;
  download from Microchip's FLIP page). The stock Arduino bootloader uses
  Atmel's VID/PID (`03eb:2fef`) specifically for compatibility with FLIP.
* The tool does not download or install anything.

### 7.4 Flashing via DFU

```powershell
python host/update16u2.py dfu-detect
python host/update16u2.py dfu-flash build\firmware.hex --dry-run
python host/update16u2.py dfu-flash build\firmware.hex
```

`dfu-flash` validates the image first (must be within the application region
`0x0000-0x2FFF` unless `--allow-bootloader-overlap`, and within flash), then
runs exactly:

```
dfu-programmer atmega16u2 erase
dfu-programmer atmega16u2 flash <image>.hex
dfu-programmer atmega16u2 reset
```

(`--no-reset` omits the last step. `--allow-bootloader-overlap` inserts
`--suppress-bootloader-mem` before the file name so dfu-programmer ignores the
bootloader-region bytes of a combined image instead of refusing the overlap
with "Bootloader and code overlap". A `.bin` image is converted to a
temporary Intel HEX at `--offset` before flashing.)

Equivalent manual commands if you use FLIP or prefer the CLI directly:

```
dfu-programmer atmega16u2 erase
dfu-programmer atmega16u2 flash C:\path\to\firmware.hex
dfu-programmer atmega16u2 reset
```

or, for the stock combined hex, with `--suppress-bootloader-mem`.

Limits of the DFU path (verified from the bootloader/dfu-programmer design):

* It writes flash only (application region; bootloader region is protected by
  dfu-programmer's overlap check). It cannot change fuses or lock bits.
* It cannot repair a corrupted or erased DFU bootloader. If the bootloader
  is gone (for example after `erase` or a plain full-chip avrdude write of an
  app-only image), the board will not enter DFU mode; use ISP (section 8).
* If the application image is invalid, the bootloader still works as long as
  it was not overwritten; re-enter DFU (warm reset) and flash again, or use
  ISP.

---

## 8. Restoring the stock board

### 8.1 From your backup (preferred)

```powershell
python host/update16u2.py restore backups\16u2-backup-YYYYMMDD-HHMMSS
python host/update16u2.py restore backups\16u2-backup-YYYYMMDD-HHMMSS --fuses --yes
```

* `restore` first checks the backup manifest self-checksum, status and the
  SHA-256/size of `flash.hex` and `eeprom.hex`. Any mismatch refuses (exit 3)
  before touching the chip.
* It probes the chip signature, then runs
  `avrdude ... -e -U flash:w:<backup>\flash.hex:i -U eeprom:w:<backup>\eeprom.hex:i`
  and reads both back for comparison. The backup flash is the full 16 KiB
  (stock application + DFU bootloader), so this restores the complete stock
  flash. Fuses and lock bits are **not** written unless `--fuses --yes` is
  given.
* With `--fuses --yes` the fuse bytes recorded in the backup are written
  (only the ones that differ, without `-e`) and read back. Hard-unsafe values
  are still refused; `BOOTSZ` changes are allowed here because the backup's
  values come from the board itself.
* When fuses are not requested and the current fuses differ from the backup,
  the tool reports the difference and leaves them alone.
* Lock bits are recorded in the backup manifest but are **not** written by
  this tool (out of scope); stock boards are reported to have lock `0xCF`
  (the 2026-12-24 bench board read lock `0xFF`). If a tool changed the lock
  bits, use an ISP programmer/avrdude manually.

### 8.2 Without a backup: official stock firmware over ISP

Download the official combined image for the Mega 2560 Rev3 from Arduino's
firmware repository:
`firmwares/atmegaxxu2/Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex`
in https://github.com/arduino/ArduinoCore-avr (also shipped inside the
Arduino IDE's `hardware/arduino/avr/firmwares/atmegaxxu2/` directory, or
through the Arduino Help Center article "Flash the USB-to-serial firmware for
UNO (Rev3 and earlier) and Mega boards").

```powershell
python host/update16u2.py flash Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex --allow-bootloader-overlap -B 1
python host/update16u2.py verify Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex -B 1
```

The combined hex includes the bootloader region, hence
`--allow-bootloader-overlap` is required. The tool still erases the chip,
writes the full 16 KiB image (app + new bootloader, with untouched bytes
preserved/0xFF as described in section 6.2) and verifies the read-back. It
does not change fuses.

If the fuses were changed, restore the stock values explicitly (after
checking with `fuses`):

```powershell
python host/update16u2.py fuses --set-fuses --lfuse 0xEF --hfuse 0xD9 --efuse 0xF4 --yes --dry-run
python host/update16u2.py fuses --set-fuses --lfuse 0xEF --hfuse 0xD9 --efuse 0xF4 --yes
```

Reported stock fuse values (community readings of Uno R3 / Mega 2560 R3
boards; **confirm yours with `probe` and your backup**): lfuse `0xEF` (some
boards read `0xFF`; both are 16 MHz external clock/resonator settings, SUT0
differs), hfuse `0xD9`, efuse `0xF4`, lock `0xCF`. These are exactly the stock values the validator
accepts without `--allow-risky-fuses`. The 2026-12-24 bench board read
lfuse `0xFF`, hfuse `0xD9`, efuse `0xF4`, lock `0xFF`.

### 8.3 Stock restore via DFU (only if the DFU bootloader is intact)

Enter DFU mode (section 7.2) and run:

```powershell
python host/update16u2.py dfu-detect
python host/update16u2.py dfu-flash Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex --allow-bootloader-overlap
```

dfu-programmer erases and writes the application region and ignores the
bootloader-region bytes (`--suppress-bootloader-mem`). This cannot fix fuses
or a corrupted bootloader.

---

## 9. Troubleshooting and error recovery

| Symptom / message | likely cause | action |
|---|---|---|
| `did not find any USB device usb (03eb:2104)` / `unable to open port usb` (exit 1, `programmer_not_found`) | AVRISP mkII not connected, USB cable/hub problem, or Windows driver not bound to the mkII | Replug the mkII directly; check Device Manager; on Windows ensure a libusb-compatible driver is bound to `03eb:2104` (Zadig / Atmel driver) - **to confirm on bench**. The target is not involved. |
| mkII LED red | No target power seen on pin 2 | Power the board via its USB-B cable; check the 6-pin cable is seated on ICSP1 and pin 2 is on +5V. The mkII never powers the target. |
| mkII LED orange blinking | Reversed cable or reset-line problem (User Guide Table 2-1) | Power off, rotate/re-seat the connector so the red stripe is on pin 1 (CIPO), check continuity/header, retry. |
| `AVR device not responding` / `initialization failed, rc=-1` | Board unpowered, cable reversed, wrong header (main ICSP), ISP clock too fast, or SPIEN/RSTDISBL/DWEN changed | Check power and wiring first; retry `probe -B 8` (125 kHz) or `-B 2`; verify you are on ICSP1. If still dead after a confirmed fuse change, see the next row. |
| Chip does not respond at any `-B`, even 125 kHz | `SPIEN` unprogrammed (ISP disabled), `RSTDISBL` programmed (reset pin disabled), or `DWEN` programmed | AVRISP mkII cannot recover this (no HVPP/12 V). Use a parallel/HVPP programmer (e.g. suitable high-voltage programmer) or replace the 16U2. `update16u2.py fuses` refuses these values; never use `-F` to force. |
| `chip signature check failed` (exit 3) | Board is an older ATmega8U2 (`0x1e9389`), wiring noise, or wrong header | Confirm the chip marking/signature. Do not use `-F`. This tool only supports ATmega16U2. |
| `verification error` / read-back mismatch | ISP clock too fast or unstable power/cable; a partial write may leave the app invalid | Retry with `-B 2` or `-B 8`, short USB cable, no external power conflicts. Re-run `flash` (it rebuilds the complete 16 KiB image) or `restore`. |
| Image refused: `overlapping the reserved bootloader region` (exit 3) | App-only image contains data at/above `0x3000` (BOOTSZ=00) | If it is a genuine app image it is too big (app max 12 KiB with stock fuses) or linked for the wrong address; fix the build. Use `--allow-bootloader-overlap` only for a complete app+bootloader hex. |
| Image refused: `beyond the ATmega16U2 flash end` (exit 3) | Image data at/above `0x4000` or `--offset` mis-set | Fix the image/linker script or offset; the 16U2 has 16 KiB flash. |
| `unsupported or missing image file extension` / Intel HEX checksum error | Wrong file type or corrupted hex | Use `.hex` (Intel HEX) or `.bin` (raw, with `--offset`); re-export the image; `hexify` can convert a `.bin`. |
| `refusing ... without --yes` / `--set-fuses` usage error (exit 2/3) | Safety gate | Fuse writes need `--set-fuses`, a value, and `--yes`; `erase` needs `--yes`; `restore --fuses` needs `--yes`. |
| `refusing fuse values ...` (exit 3) | Unsafe (`SPIEN`, `RSTDISBL`, `DWEN`, reserved efuse) or risky (`CKDIV8`, non-1111 `CKSEL`, `WDTON`, `BOOTRST`, `BOOTSZ` change) values | Re-check the datasheet table in section 3. Only pass `--allow-risky-fuses` when you truly intend the change. |
| Board not enumerating after custom flash | Custom firmware did not start, wrong image, or custom VID/PID not recognized | Run `verify`; check Device Manager/`lsusb`; warm-reset the 16U2 (short ICSP1 pin 5-6 briefly) to enter DFU if the stock bootloader is intact; otherwise `restore` over ISP. |
| DFU device `03eb:2fef` does not appear after shorting pin 5-6 | Wrong pins shorted, HWB/bootloader missing (wiped), or USB driver issue | Confirm pins 5 (RESET) and 6 (GND) on ICSP1; keep USB connected and only pulse the short; try a full power cycle after; if bootloader was overwritten, use the ISP restore. |
| `dfu-programmer was not found on PATH` (exit 4) | Tool not installed | Install dfu-programmer or FLIP (section 7.3), or use the ISP path. |
| `dfu-programmer could not find the ATmega16U2 in DFU mode` | Device not in DFU mode, or Windows driver not bound | Re-enter DFU (section 7.2); bind WinUSB/libusb driver to `03eb:2fef`; run `dfu-detect`. |
| `backup integrity check failed` / `manifest integrity check FAILED` (exit 3) | Backup or manifest files changed/corrupted | Do not use that backup/manifest. Re-take a backup or use the official stock hex. |
| `avrdude` not found (exit 4) | Not installed / not on PATH | Install avrdude or pass `--avrdude <path>`; optionally `--conf <avrdude.conf>`. |

Guided runbook with exact commands for the current options:
`python host/update16u2.py recover [--backup DIR] [--image FILE] [--stock-hex FILE]`.

---

## 10. Verified vs. pending hardware validation

### Verified from primary sources, installed tools, or repository data

* avrdude 8.3 installed facts: `m16u2` part, signature `0x1e 0x94 0x89`,
  16 KiB flash (128-byte pages, 128 pages), 512 B EEPROM, default fuses
  `0x5E/0xD9/0xF4`, `avrispmkII` (`avrisp2`, USB `03eb:2104`), `flip1`/`flip2`
  entries, part `usbpid 0x2fef`.
* Real avrdude 8.3 output formats via its `dryrun` programmer and the real
  "no programmer" error on this machine; `avrdude -p m16u2/c` fuse bit list.
* Datasheet 7799D: signature (Table 25-6), fuse bit definitions and defaults
  (Tables 25-3/25-4/25-5), BOOTSZ boot sizes (Table 23-11), BOOTRST (Table
  23-4), HWBE/HWB behavior (Table 23-5, section 23.6.3), BODLEVEL (Table
  26-4), chip erase does not affect fuses (section 25.2).
* Arduino Mega 2560 Rev3 datasheet (A000067): ICSP1 pinout section 5.4, JP5
  section 5.3. Official pinout diagram: ICSP1 location next to USB and
  PB3/PB1/PB2/PC1 pin mapping. Schematic `MEGA2560_Rev3e_sch.pdf` sheet 2:
  ATmega16U2-MU, 16 MHz ceramic resonator `Y2` `CSTCE16M0V53-R0` (not a
  quartz crystal), ICSP1 nets (MISO2/MOSI2/SCK2/RESET2, +5V,
  GND), 16U2 RESET pull-up/diode, PD7 "USB boot En" with RN3D 1 kohm to GND
  and DTR coupling to the 2560 reset via C7.
* AVRISP mkII User Guide 42093B: connector pinout (Figure 2-3), pin 1 on the
  red side of the cable, does not provide power on VCC (sense only), status
  LED meanings (Table 2-1).
* Arduino Help Center: DFU entry by briefly shorting the 16U2 RESET and GND
  (innermost two pins of the six near the USB port); stock firmware file
  names; dfu-programmer steps (erase, flash, reconnect).
* ArduinoCore-avr data: combined Mega 2560 Rev3 hex address ranges
  (`0x0000-0x0FC1` and `0x3000-0x3D33`, 7414 data bytes, 467 records at the
  time of checking); DFU descriptor VID `0x03EB` and "Arduino Mega 2560 DFU"
  string; Arduino makefile's dfu-programmer command sequence.
* dfu-programmer source: `atmega16u2` target row (VID `0x03eb`, PID `0x2fef`,
  flash `0x4000`, boot `0x1000` top), commands (`erase`, `flash`, `reset`,
  `launch`, `--targets`, `--version`), `--suppress-bootloader-mem`; README
  notes on Windows drivers (WinUSB / libusb-win32 / Zadig).
* Community reports (not primary): stock Arduino 16U2 fuses `0xEF` or `0xFF`,
  `0xD9`, `0xF4`, lock `0xCF` (the 2026-12-24 bench board read lfuse `0xFF`,
  hfuse `0xD9`, efuse `0xF4`, lock `0xFF`; see the bench baseline below);
  USB ID
  `03eb:2fef` "ATmega16U2 DFU" in DFU
  mode and `2341:0042` for the stock Mega 2560 R3 serial firmware; warm reset
  entering DFU while power-on runs the application.
* Firmware final T30 baseline: flash **7642/12288 B** application limit
  (16384 total; `.text` ends 0x1DDA), static RAM **393/400 B** guard limit
  (512 total; 7 B under guard; 119 B raw stack headroom; LTO=0 8170/393,
  non-default `IN_FLUSH_MS=2` 7816/393), descriptor static check OK (3
  strings, no serial, DPRAM 160/176 B), portable host tests **15200/0**, AVR
  HAL simulation tests **3986/0**.
* Host tool: **266 Python tests** (206 `update16u2` unit tests plus 60
  benchmark-harness tests), 12-case hardware-free `self-test` pass and
  `benchmark_bridge.py self-check` 8/8; real `avrdude` dry-run command lines
  printed correctly. The benchmark harness `template` is `pending_hardware`
  and `self-check` is simulated only, not hardware evidence.
* Bench hardware baseline/backup (2026-12-24): stock flash/EEPROM/fuses
  backed up under `backups\16u2-backup-20261224-143702\` (gitignored; flash
  SHA-256 `1850cf5e…`), stock fuses read **LFUSE `0xFF`, HFUSE `0xD9`,
  EFUSE `0xF4` (HWBE programmed), LOCK `0xFF`**; stock 4 KiB DFU bootloader
  preserved (`0x3000-0x3FFF`, SHA-256 `e441d3c0…`); custom T30 image
  flashed and readback-verified repeatedly; historical pre-rebrand T30 custom
  app enumerated as `2341:0042` "MSP430Prog USB Bridge" (no serial string) on
  COM13/Windows 10 22H2 build 19045 `usbser.sys` (current default identity is
  neutral "ATmega16U2" / "ATmega16U2 USB Bridge"; only descriptor string bytes
  changed; `USB_PROFILE=msp430prog` reproduces the legacy image).
* Firmware hardware validation (2026-12-24): **E06 CLOSED** —
  `benchmark-20261224-191634.json` `all_verified=true` (tx 500k host
  99.972/device 100.142 kB/s; rx 500k 99.838/99.998; independent full-duplex
  500k each way host 99.815/aggregate 199.629/device 99.98 kB/s; latency
  mean 0.973 ms; counters 0), `benchmark-20261224-191725.json` 1,000,000 B
  each way host 99.825/aggregate 199.649/device 99.98 kB/s, counters 0;
  `measured_failed` is only the strict 100.0 host target. ECHO `duplex`
  verified through 300k B and clock-drift-limited above ~300k (B15). **E07
  PASS** — repeated 115200 avrdude `-c wiring` uploads, 57600/250000
  pass-through echo with temporary 2560 sketches, 1200-baud touch
  deassert/assert paths, 5 s idle timeout, virtual/OpenOCD-style coding
  safety; `dfu-programmer`/FLIP not installed on bench host so the DFU-flash
  tool path was not exercised. See
  [hardware/bench-2026-12-24/README.md](hardware/bench-2026-12-24/README.md).

### Remaining pending/partial hardware items

* E01 partial: physical board-revision/resonator marking not recorded (bench
  record says second-hand Mega 2560 R3; fuse readback done).
* E02 partial: enumeration/boot path/PING/throughput verified; scope-level
  P0 register stress (SET_ADDRESS abort, halt queue, bus-reset race) not run.
* E03 partial/open: overflow behavior software-tested/observed indirectly;
  controlled hardware saturation and `SERIAL_STATE` driver-level check not
  run.
* E04 partial: EFUSE `0xF4`/HWBE read, stock DFU present at `0x3000-0x3FFF`,
  ISP reset -> `03eb:2fef`, power cycle -> app observed; external/WDT reset
  formal check and `dfu-programmer`/FLIP bench flashing open.
* E05 open/hardware-dependent: 1 Mbaud link stable on one bench board;
  temperature/second board/ceramic resonator tolerance (±0.25% manual
  requirement) not tested.
* D06 partial: 1 Mbaud full-duplex measured table recorded; bootloader
  pass-through functionally validated (E07) but no pass-through throughput
  table (harness rejects non-1M host line coding by design).
* Physical pin-1 marking/orientation of ICSP1 on the actual board revision
  not recorded; restoring the stock board from the backup not recorded.
* Behavior after intentionally wrong fuses is documented but **not** tested on
  hardware (do not try SPIEN/RSTDISBL/DWEN mistakes on a board you care
  about). Suspend is accepted non-compliant (E08 closed) unless the owner
  later authorizes implementation. See `docs/hardware/atmega16u2_reflash.md`.

---

## 11. Bench checklist

Print or copy this and tick each item.

**Preparation**

- [ ] Board identified as Arduino Mega 2560 **Rev3** with **ATmega16U2**
      (not an older 8U2 board).
- [ ] `python host/update16u2.py self-test` passes on the bench PC (no
      hardware needed).
- [ ] Host Python is 3.13+; `avrdude --version` shows 8.3 (or another recent
      version) and `avrdude.conf` is next to it (or `--conf` is provided).
- [ ] `dfu-programmer` installed if the DFU path will be used (`dfu-detect`);
      otherwise ISP path only.

**Wiring and power**

- [ ] Board unpowered while connecting cables.
- [ ] AVRISP mkII plugged into the PC first (LED red).
- [ ] 6-pin ISP cable on **ICSP1** (next to USB-B, near the 16U2), **not** the
      main ATmega2560 ICSP header.
- [ ] Red stripe / mkII pin 1 on ICSP1 **pin 1 (CIPO/MISO)**; pin 2 +5V,
      pin 3 SCK, pin 4 COPI, pin 5 RESET, pin 6 GND confirmed against the
      board silkscreen/pinout.
- [ ] Board powered only through its USB-B cable; no external supply on VIN
      or 5 V injected into pin 2; mkII LED is **green** (target power seen).

**Read-only pre-flight**

- [ ] `python host/update16u2.py probe` reports chip `ATmega16U2 (m16u2)`,
      signature `0x1e9489`, and plausible fuses/Vtarget.
- [ ] `python host/update16u2.py backup --out backups\mega2560-r3-stock`
      succeeds; `manifest.json` has `"status": "ok"`, all seven files exist
      and their hashes match; flash is 16384 data bytes and EEPROM 512 bytes.
- [ ] Backup directory copied off the bench PC / archived; SHA-256 values
      recorded.

**Flash and verify**

- [ ] `manifest build` / `manifest verify` done for the custom image (or its
      SHA-256 recorded).
- [ ] `flash <image> --dry-run -B <clock>` reviewed (bounds vs current fuses).
- [ ] `flash <image> -B <clock>` succeeds; output shows bootloader preserved,
      read-back OK, "fuses and lock bits were not modified".
- [ ] `verify <image> -B <clock>` reports all bytes match.
- [ ] `probe` still shows the same fuses/lock as the backup.
- [ ] Unplug/replug USB: custom device enumerates as CDC ACM `2341:0042`
      with default manufacturer "ATmega16U2", product "ATmega16U2 USB Bridge"
      (or the selected `USB_PROFILE=msp430prog`/`atmegaprog` strings), no
      serial string (`iSerialNumber=0`, 3 strings); firmware-specific checks
      (1 Mbaud link, host-MCU passthrough) performed per firmware docs.

**DFU (optional)**

- [ ] Warm-reset the 16U2 by briefly shorting ICSP1 pin 5 (RESET) to pin 6
      (GND) with USB connected; serial port disappears.
- [ ] `dfu-detect` sees `03eb:2fef`; driver bound if on Windows.
- [ ] `dfu-flash` (or FLIP) succeeds; `dfu-programmer atmega16u2 reset` returns
      to the application.
- [ ] Note: DFU cannot change fuses or repair a wiped bootloader.

**Restore test (recommended at least once)**

- [ ] `restore backups\mega2560-r3-stock` succeeds and read-back is OK.
- [ ] `restore ... --fuses --yes` only if fuses had been changed.
- [ ] USB enumeration of the stock Arduino serial port confirmed.
- [ ] All cables removed with power off.

**Record**

- [ ] Recorded: avrdude version, board serial, stock fuses/lock, backup
      SHA-256s, working `-B` value, timings, any deviations from this guide.
