#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 ATmega16U2 bridge project contributors
#
# update16u2.py - host-side backup / flash / verify / restore / fuse / DFU
# tooling for the ATmega16U2 USB<->UART bridge on Arduino Mega 2560 R3 boards.
#
# This program is free software: you can redistribute it and/or modify it under
# the terms of the GNU General Public License as published by the Free Software
# Foundation, either version 3 of the License, or (at your option) any later
# version. It is distributed WITHOUT ANY WARRANTY; see the LICENSE file.

"""ATmega16U2 update tooling (stdlib only, Python 3.13).

The module is both an importable library and a command line tool.  It wraps
``avrdude`` (tested with avrdude 8.3, ``avrispmkII`` on ``usb``, part
``m16u2``) and optionally ``dfu-programmer`` (Atmel DFU bootloader).

Hardware facts used by this file (verified against avrdude 8.3's
``avrdude.conf`` and the ATmega8U2/16U2/32U2 datasheet 7799D):

* part id ``m16u2``, signature ``0x1E 0x94 0x89`` (Table 25-6)
* 16 KiB flash (0x4000 bytes, 128-byte pages), 512 B EEPROM
* AVRISP mkII programmer id ``avrispmkII`` (alias ``avrisp2``), USB 03eb:2104
* BOOTSZ fuse bits hfuse[2:1] select the boot section (Table 23-11):
    00 -> 2048 words = 4096 bytes @ 0x3000, app 0x0000-0x2FFF
    01 -> 1024 words = 2048 bytes @ 0x3800, app 0x0000-0x37FF
    10 ->  512 words = 1024 bytes @ 0x3C00, app 0x0000-0x3BFF
    11 ->  256 words =  512 bytes @ 0x3E00, app 0x0000-0x3DFF
* factory default fuses lfuse=0x5E hfuse=0xD9 efuse=0xF4; Arduino R3 boards
  ship with lfuse=0xEF (or 0xFF, SUT0 differs), hfuse=0xD9, efuse=0xF4.

Exit codes: 0 ok, 1 error, 2 usage, 3 safety refusal / integrity failure,
4 required tool missing, 5 timeout.
"""

from __future__ import annotations

import argparse
import dataclasses
import datetime as _dt
import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Callable, Iterable, Iterator, Mapping, Sequence

# ---------------------------------------------------------------------------
# Constants / verified device facts
# ---------------------------------------------------------------------------

TOOL_NAME = "update16u2.py"
TOOL_VERSION = "0.1.0"
PROJECT_NAME = "atmega16u2-bridge"
MANIFEST_SCHEMA = "atmega16u2-update-manifest/1"
BACKUP_SCHEMA = "atmega16u2-backup/1"

PART_ID = "m16u2"
PART_DESCRIPTION = "ATmega16U2"
SIGNATURE_BYTES = bytes((0x1E, 0x94, 0x89))
SIGNATURE_HEX = "1e9489"

FLASH_SIZE = 16384
FLASH_PAGE_SIZE = 128
EEPROM_SIZE = 512
EEPROM_PAGE_SIZE = 4
SRAM_SIZE = 512

DEFAULT_PROGRAMMER = "avrispmkII"
DEFAULT_PORT = "usb"
DEFAULT_AVRDUDE = "avrdude"
DEFAULT_DFU_PROGRAMMER = "dfu-programmer"
DFU_TARGET = "atmega16u2"
DFU_VID = 0x03EB
DFU_PID = 0x2FEF

# BOOTSZ1..0 (hfuse bits 2..1) -> boot section size in bytes (datasheet
# Table 23-11, word addresses; 1 word = 2 bytes) and boot start byte address.
BOOTSZ_BOOT_BYTES = {0: 4096, 1: 2048, 2: 1024, 3: 512}
BOOTSZ_WORDS = {0: 2048, 1: 1024, 2: 512, 3: 256}
STOCK_BOOT_START = 0x3000  # BOOTSZ=00, used for --dry-run bounds checks

# Factory defaults from avrdude.conf (lfuse/hfuse/efuse initval) and the
# datasheet Tables 25-3..25-5.
FACTORY_LFUSE = 0x5E
FACTORY_HFUSE = 0xD9
FACTORY_EFUSE = 0xF4
STOCK_ARDUINO_HFUSE = 0xD9
STOCK_ARDUINO_EFUSE = 0xF4
STOCK_ARDUINO_LFUSE_VALUES = (0xEF, 0xFF)  # SUT1:0 = 10 or 11, 16 MHz crystal

# Datasheet Table 26-4 (BODLEVEL fuse coding, ATmega8U2/16U2/32U2).
BODLEVEL_DESCRIPTIONS = {
    0b000: "4.3 V",
    0b001: "4.0 V",
    0b010: "reserved",
    0b011: "3.5 V",
    0b100: "3.0 V",
    0b101: "reserved",
    0b110: "2.7 V",
    0b111: "disabled",
}

# Exit codes
EXIT_OK = 0
EXIT_ERROR = 1
EXIT_USAGE = 2
EXIT_SAFETY = 3
EXIT_TOOL_MISSING = 4
EXIT_TIMEOUT = 5


# ---------------------------------------------------------------------------
# Exceptions
# ---------------------------------------------------------------------------


class Update16U2Error(Exception):
    """Base error with a stable CLI exit code and machine-readable kind."""

    exit_code = EXIT_ERROR
    kind = "error"

    def __init__(self, message: str, *, kind: str | None = None, details: Mapping[str, Any] | None = None):
        super().__init__(message)
        self.message = message
        if kind is not None:
            self.kind = kind
        self.details = dict(details or {})

    def to_dict(self) -> dict[str, Any]:
        return {"kind": self.kind, "message": self.message, "details": self.details}


class UsageError(Update16U2Error):
    exit_code = EXIT_USAGE
    kind = "usage"


class SafetyError(Update16U2Error):
    exit_code = EXIT_SAFETY
    kind = "safety"


class ImageError(SafetyError):
    kind = "image_error"


class ToolMissingError(Update16U2Error):
    exit_code = EXIT_TOOL_MISSING
    kind = "tool_missing"


class TimeoutError16U2(Update16U2Error):
    exit_code = EXIT_TIMEOUT
    kind = "timeout"


class AvrdudeError(Update16U2Error):
    kind = "avrdude_error"


class IntelHexError(ImageError):
    kind = "intel_hex_error"


# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------


def utc_now_iso() -> str:
    return _dt.datetime.now(_dt.timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: os.PathLike[str] | str) -> str:
    return sha256_bytes(Path(path).read_bytes())


def parse_int(text: str | int, name: str = "value") -> int:
    """Parse a decimal or 0x-prefixed integer, accepting leading zeros."""
    if isinstance(text, int):
        return text
    s = str(text).strip()
    try:
        return int(s, 0)
    except ValueError:
        pass
    try:
        return int(s, 10)
    except ValueError:
        raise UsageError(f"invalid {name}: {text!r} (expected a decimal or 0x-prefixed integer)") from None


def format_command(args: Sequence[str]) -> str:
    """Render an argv list as a copy/paste-able command line."""
    if os.name == "nt":
        return subprocess.list2cmdline(list(args))
    return shlex.join(list(args))


def _decode(data: bytes | str | None) -> str:
    if data is None:
        return ""
    if isinstance(data, bytes):
        return data.decode("utf-8", errors="replace")
    return data


def _write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)


# ---------------------------------------------------------------------------
# Runner abstraction around subprocess
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class RunResult:
    args: list[str]
    returncode: int | None = None
    stdout: str = ""
    stderr: str = ""
    timed_out: bool = False
    error: str | None = None

    @property
    def ok(self) -> bool:
        return self.returncode == 0 and not self.timed_out and self.error is None

    def to_dict(self) -> dict[str, Any]:
        return {
            "command": list(self.args),
            "returncode": self.returncode,
            "timed_out": self.timed_out,
            "error": self.error,
            "stdout": self.stdout,
            "stderr": self.stderr,
        }


class Runner:
    """Minimal runner protocol: run(argv, timeout=...) -> RunResult."""

    def run(self, args: Sequence[str], *, timeout: float | None = None) -> RunResult:  # pragma: no cover
        raise NotImplementedError


class SubprocessRunner(Runner):
    """Real runner: subprocess.run with captured stdout/stderr and timeouts."""

    def run(self, args: Sequence[str], *, timeout: float | None = None) -> RunResult:
        argv = [str(a) for a in args]
        try:
            cp = subprocess.run(
                argv,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=timeout,
                text=True,
                encoding="utf-8",
                errors="replace",
                check=False,
            )
            return RunResult(argv, cp.returncode, cp.stdout or "", cp.stderr or "")
        except subprocess.TimeoutExpired as exc:
            return RunResult(argv, None, _decode(exc.stdout), _decode(exc.stderr), timed_out=True)
        except FileNotFoundError:
            return RunResult(argv, None, "", "", error="not_found")
        except OSError as exc:
            return RunResult(argv, None, "", "", error=str(exc))


# ---------------------------------------------------------------------------
# Intel HEX and firmware images
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class HexImage:
    segments: list[tuple[int, bytes]]
    records: int
    data_bytes: int

    @property
    def min_address(self) -> int | None:
        return self.segments[0][0] if self.segments else None

    @property
    def max_address(self) -> int | None:
        if not self.segments:
            return None
        base, data = self.segments[-1]
        return base + len(data) - 1

    def iter_bytes(self) -> Iterator[tuple[int, int]]:
        for base, data in self.segments:
            for offset, value in enumerate(data):
                yield base + offset, value

    def apply_to(self, buf: bytearray) -> None:
        for base, data in self.segments:
            if base < 0 or base + len(data) > len(buf):
                raise SafetyError(
                    f"image data 0x{base:04X}-0x{base + len(data) - 1:04X} does not fit into "
                    f"0x0000-0x{len(buf) - 1:04X}"
                )
            buf[base : base + len(data)] = data


def _map_to_segments(data_map: Mapping[int, int]) -> list[tuple[int, bytes]]:
    if not data_map:
        return []
    segments: list[tuple[int, bytes]] = []
    start = None
    prev = None
    chunk = bytearray()
    for addr in sorted(data_map):
        if start is None:
            start = prev = addr
            chunk = bytearray((data_map[addr],))
        elif addr == prev + 1:
            chunk.append(data_map[addr])
            prev = addr
        else:
            segments.append((start, bytes(chunk)))
            start = prev = addr
            chunk = bytearray((data_map[addr],))
    if start is not None:
        segments.append((start, bytes(chunk)))
    return segments


def parse_intel_hex(text: str, *, source: str = "<hex>") -> HexImage:
    """Strictly parse Intel HEX (I8HEX/I16HEX/I32HEX) with checksum validation."""
    data_map: dict[int, int] = {}
    upper = 0
    eof_seen = False
    records = 0
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line:
            continue
        if eof_seen:
            raise IntelHexError(f"{source}: line {lineno}: data after EOF record")
        if not line.startswith(":"):
            raise IntelHexError(f"{source}: line {lineno}: record does not start with ':'")
        body = line[1:]
        if len(body) < 10 or len(body) % 2 != 0:
            raise IntelHexError(f"{source}: line {lineno}: malformed record length")
        try:
            raw_bytes = bytes.fromhex(body)
        except ValueError:
            raise IntelHexError(f"{source}: line {lineno}: non-hex characters in record") from None
        count = raw_bytes[0]
        addr = (raw_bytes[1] << 8) | raw_bytes[2]
        rtype = raw_bytes[3]
        if len(raw_bytes) != count + 5:
            raise IntelHexError(
                f"{source}: line {lineno}: record has {len(raw_bytes)} bytes but byte count field says {count}"
            )
        expected_sum = sum(raw_bytes[:-1]) & 0xFF
        checksum = raw_bytes[-1]
        if ((expected_sum + checksum) & 0xFF) != 0:
            computed = (-expected_sum) & 0xFF
            raise IntelHexError(
                f"{source}: line {lineno}: checksum mismatch (checksum=0x{checksum:02X}, computed=0x{computed:02X})"
            )
        payload = raw_bytes[4 : 4 + count]
        if rtype == 0x00:  # data
            for i, value in enumerate(payload):
                full = upper + addr + i
                if full > 0xFFFFFFFF:
                    raise IntelHexError(f"{source}: line {lineno}: address overflow")
                if full in data_map:
                    raise IntelHexError(f"{source}: line {lineno}: overlapping data at address 0x{full:04X}")
                data_map[full] = value
        elif rtype == 0x01:  # end of file
            if count != 0:
                raise IntelHexError(f"{source}: line {lineno}: EOF record must have zero data bytes")
            eof_seen = True
        elif rtype == 0x02:  # extended segment address
            if count != 2:
                raise IntelHexError(f"{source}: line {lineno}: extended segment address record must have 2 data bytes")
            upper = (((payload[0] << 8) | payload[1]) << 4) & 0xFFFFFFFF
        elif rtype == 0x04:  # extended linear address
            if count != 2:
                raise IntelHexError(f"{source}: line {lineno}: extended linear address record must have 2 data bytes")
            upper = (((payload[0] << 8) | payload[1]) << 16) & 0xFFFFFFFF
        elif rtype in (0x03, 0x05):  # start segment / start linear address (ignored)
            if count != 4:
                raise IntelHexError(f"{source}: line {lineno}: start address record must have 4 data bytes")
        else:
            raise IntelHexError(f"{source}: line {lineno}: unsupported record type 0x{rtype:02X}")
        records += 1
    if not eof_seen:
        raise IntelHexError(f"{source}: missing EOF record (:00000001FF)")
    return HexImage(segments=_map_to_segments(data_map), records=records, data_bytes=len(data_map))


def _ihex_record(rtype: int, addr: int, payload: bytes) -> str:
    raw = bytes((len(payload), (addr >> 8) & 0xFF, addr & 0xFF, rtype)) + bytes(payload)
    checksum = (-sum(raw)) & 0xFF
    return ":" + raw.hex().upper() + f"{checksum:02X}"


def write_intel_hex(data_or_segments: bytes | Iterable[tuple[int, bytes]], base_address: int = 0, line_length: int = 16) -> str:
    """Build Intel HEX text (type 04 records at 64 KiB boundaries)."""
    if isinstance(data_or_segments, (bytes, bytearray, memoryview)):
        segments = [(base_address, bytes(data_or_segments))] if len(data_or_segments) else []
    else:
        segments = [(int(a), bytes(d)) for a, d in data_or_segments if len(d)]
    if line_length <= 0 or line_length > 255:
        raise ValueError("line_length must be 1..255")
    upper = 0
    lines: list[str] = []
    for base, data in segments:
        if base < 0:
            raise ValueError("negative address")
        offset = 0
        while offset < len(data):
            addr = base + offset
            if (addr >> 16) != upper:
                upper = addr >> 16
                if upper > 0xFFFF:
                    raise ValueError("address beyond 32-bit Intel HEX range")
                lines.append(_ihex_record(0x04, 0, bytes(((upper >> 8) & 0xFF, upper & 0xFF))))
            # Do not cross a 64 KiB boundary or the configured line length.
            max_len = min(line_length, 0x10000 - (addr & 0xFFFF), len(data) - offset)
            lines.append(_ihex_record(0x00, addr & 0xFFFF, data[offset : offset + max_len]))
            offset += max_len
    lines.append(":00000001FF")
    return "\n".join(lines) + "\n"


@dataclasses.dataclass
class FirmwareImage:
    path: Path
    format: str  # "ihex" or "bin"
    offset: int
    segments: list[tuple[int, bytes]]
    file_size: int
    data_bytes: int
    sha256: str
    records: int = 0

    @property
    def min_address(self) -> int:
        return self.segments[0][0] if self.segments else 0

    @property
    def max_address(self) -> int:
        if not self.segments:
            return -1
        base, data = self.segments[-1]
        return base + len(data) - 1

    @property
    def end_address_exclusive(self) -> int:
        return self.max_address + 1

    def iter_bytes(self) -> Iterator[tuple[int, int]]:
        for base, data in self.segments:
            for i, value in enumerate(data):
                yield base + i, value

    def overlaps(self, start: int, end: int) -> bool:
        if start >= end:
            return False
        return any(base < end and base + len(data) > start for base, data in self.segments)

    def apply_to(self, buf: bytearray) -> None:
        for base, data in self.segments:
            if base < 0 or base + len(data) > len(buf):
                raise SafetyError(
                    f"image data 0x{base:04X}-0x{base + len(data) - 1:04X} does not fit into 0x0000-0x{len(buf) - 1:04X}",
                    kind="image_too_large",
                )
            buf[base : base + len(data)] = data

    def to_intel_hex(self) -> str:
        return write_intel_hex(self.segments)

    def info(self) -> dict[str, Any]:
        return {
            "file": self.path.name,
            "format": self.format,
            "offset": self.offset,
            "file_size": self.file_size,
            "data_bytes": self.data_bytes,
            "sha256": self.sha256,
            "start_address": self.min_address if self.segments else None,
            "end_address": self.max_address if self.segments else None,
            "end_address_exclusive": self.end_address_exclusive if self.segments else None,
            "records": self.records,
        }


IHEX_EXTENSIONS = {".hex", ".ihx", ".ihex"}
BIN_EXTENSIONS = {".bin", ".raw"}


def resolve_image_format(path: Path, fmt: str | None = None) -> str:
    if fmt is not None:
        key = fmt.strip().lower()
        if key in ("hex", "ihex", "ihx", "i"):
            return "ihex"
        if key in ("bin", "raw", "binary", "r"):
            return "bin"
        raise UsageError(f"unsupported --format {fmt!r} (use 'hex' or 'bin')")
    ext = path.suffix.lower()
    if ext in IHEX_EXTENSIONS:
        return "ihex"
    if ext in BIN_EXTENSIONS:
        return "bin"
    raise ImageError(
        f"unsupported or missing image file extension {ext or '(none)'!r} for {path}: "
        f"expected .hex/.ihx/.ihex (Intel HEX) or .bin/.raw (raw binary); "
        f"rename the file or pass --format hex|bin explicitly"
    )


def load_image(path: os.PathLike[str] | str, *, offset: int | None = None, fmt: str | None = None) -> FirmwareImage:
    """Load and validate an image file (.hex Intel HEX or .bin raw binary)."""
    p = Path(path)
    if not p.exists():
        raise Update16U2Error(f"image file not found: {p}")
    if not p.is_file():
        raise Update16U2Error(f"image path is not a regular file: {p}")
    raw = p.read_bytes()
    file_format = resolve_image_format(p, fmt)
    if file_format == "ihex":
        if offset is not None:
            raise ImageError(
                "--offset is only valid for raw .bin images; Intel HEX files carry their own load addresses"
            )
        try:
            text = raw.decode("ascii")
        except UnicodeDecodeError:
            raise IntelHexError(f"{p.name}: not valid Intel HEX (file is not ASCII text; wrong file extension?)") from None
        heximg = parse_intel_hex(text, source=p.name)
        if heximg.data_bytes == 0:
            raise ImageError(f"{p.name}: Intel HEX image contains no data records")
        return FirmwareImage(
            path=p,
            format="ihex",
            offset=0,
            segments=heximg.segments,
            file_size=len(raw),
            data_bytes=heximg.data_bytes,
            sha256=sha256_bytes(raw),
            records=heximg.records,
        )
    # raw binary
    base = 0 if offset is None else int(offset)
    if base < 0:
        raise ImageError(f"--offset must not be negative (got {base})")
    if base > 0xFFFFFFFF:
        raise ImageError(f"--offset 0x{base:X} is out of range")
    if len(raw) == 0:
        raise ImageError(f"{p.name}: binary image is empty")
    return FirmwareImage(
        path=p,
        format="bin",
        offset=base,
        segments=[(base, raw)],
        file_size=len(raw),
        data_bytes=len(raw),
        sha256=sha256_bytes(raw),
        records=1,
    )


def hexify_file(path: os.PathLike[str] | str, output: os.PathLike[str] | str, *, offset: int | None = None, fmt: str | None = None) -> dict[str, Any]:
    """Convert a .bin (at --offset) or normalize a .hex into Intel HEX for avrdude."""
    image = load_image(path, offset=offset, fmt=fmt)
    text = image.to_intel_hex()
    if str(output) == "-":
        sys.stdout.write(text)
    else:
        out = Path(output)
        out.parent.mkdir(parents=True, exist_ok=True)
        _write_text(out, text)
    return {
        "ok": True,
        "source": image.info(),
        "output": str(output),
        "output_sha256": sha256_bytes(text.encode("ascii")),
        "output_bytes": len(text),
    }


# ---------------------------------------------------------------------------
# Fuses
# ---------------------------------------------------------------------------


def boot_region_from_hfuse(hfuse: int) -> tuple[int, int, int]:
    """Return (boot_start, boot_size, bootsz) derived from hfuse BOOTSZ bits."""
    bootsz = (hfuse >> 1) & 0x03
    boot_size = BOOTSZ_BOOT_BYTES[bootsz]
    return FLASH_SIZE - boot_size, boot_size, bootsz


def decode_fuses(lfuse: int, hfuse: int, efuse: int) -> dict[str, Any]:
    boot_start, boot_size, bootsz = boot_region_from_hfuse(hfuse)
    cksel = lfuse & 0x0F
    if cksel == 0x0F:
        cksel_hint = "external crystal/ceramic resonator (16 MHz on Arduino Mega 2560 R3)"
    elif cksel == 0b0010:
        cksel_hint = "calibrated internal RC oscillator"
    elif cksel == 0b0000:
        cksel_hint = "external clock"
    else:
        cksel_hint = "other/reserved clock selection (not the 16 MHz crystal setting 1111)"
    return {
        "lfuse": {
            "value": lfuse,
            "hex": f"0x{lfuse:02X}",
            "bin": f"0b{lfuse:08b}",
            "CKDIV8_programmed": not bool(lfuse & 0x80),
            "CKOUT_programmed": not bool(lfuse & 0x40),
            "SUT": f"{(lfuse >> 4) & 0x03:02b}",
            "CKSEL": f"{cksel:04b}",
            "CKSEL_hint": cksel_hint,
        },
        "hfuse": {
            "value": hfuse,
            "hex": f"0x{hfuse:02X}",
            "bin": f"0b{hfuse:08b}",
            "DWEN_programmed": not bool(hfuse & 0x80),
            "RSTDISBL_programmed": not bool(hfuse & 0x40),
            "SPIEN_programmed": not bool(hfuse & 0x20),
            "WDTON_programmed": not bool(hfuse & 0x10),
            "EESAVE_programmed": not bool(hfuse & 0x08),
            "BOOTSZ": f"{bootsz:02b}",
            "BOOTRST_programmed": not bool(hfuse & 0x01),
        },
        "efuse": {
            "value": efuse,
            "hex": f"0x{efuse:02X}",
            "bin": f"0b{efuse:08b}",
            "reserved_bits_7_4": f"{(efuse >> 4) & 0x0F:04b}",
            "HWBE_programmed": not bool(efuse & 0x08),
            "HWBE_note": "PD7/HWB low at reset forces boot loader when HWBE is programmed (0)"
            if not bool(efuse & 0x08)
            else "PD7/HWB cannot force boot loader when HWBE is unprogrammed (1)",
            "BODLEVEL": f"{efuse & 0x07:03b}",
            "BODLEVEL_voltage": BODLEVEL_DESCRIPTIONS[efuse & 0x07],
        },
        "bootloader": {
            "bootsz": f"{bootsz:02b}",
            "boot_words": BOOTSZ_WORDS[bootsz],
            "boot_size": boot_size,
            "boot_start": boot_start,
            "boot_end": FLASH_SIZE,
            "app_size": boot_start,
        },
    }


def describe_fuses(lfuse: int, hfuse: int, efuse: int, lock: int | None = None) -> list[str]:
    f = decode_fuses(lfuse, hfuse, efuse)
    l, h, e, b = f["lfuse"], f["hfuse"], f["efuse"], f["bootloader"]

    def prog(flag: bool) -> str:
        return "programmed (0)" if flag else "unprogrammed (1)"

    lines = [
        f"lfuse 0x{lfuse:02X} ({l['bin']}): CKDIV8={prog(l['CKDIV8_programmed'])}, "
        f"CKOUT={prog(l['CKOUT_programmed'])}, SUT={l['SUT']}, CKSEL={l['CKSEL']} ({l['CKSEL_hint']})",
        f"hfuse 0x{hfuse:02X} ({h['bin']}): BOOTSZ={h['BOOTSZ']} -> boot {b['boot_size']} bytes "
        f"@ 0x{b['boot_start']:04X}-0x{b['boot_end'] - 1:04X} (app 0x0000-0x{b['app_size'] - 1:04X}), "
        f"BOOTRST={prog(h['BOOTRST_programmed'])}, EESAVE={prog(h['EESAVE_programmed'])}, "
        f"WDTON={prog(h['WDTON_programmed'])}, SPIEN={prog(h['SPIEN_programmed'])}, "
        f"RSTDISBL={prog(h['RSTDISBL_programmed'])}, DWEN={prog(h['DWEN_programmed'])}",
        f"efuse 0x{efuse:02X} ({e['bin']}): HWBE={prog(e['HWBE_programmed'])} ({e['HWBE_note']}), "
        f"BODLEVEL={e['BODLEVEL']} ({e['BODLEVEL_voltage']}), reserved bits 7..4={e['reserved_bits_7_4']}",
    ]
    if lock is not None:
        lines.append(f"lock  0x{lock:02X} (0b{lock:08b})")
    return lines


@dataclasses.dataclass
class FuseValidation:
    errors: list[str]
    risky: list[str]
    warnings: list[str]

    @property
    def ok(self) -> bool:
        return not self.errors and not self.risky


def validate_fuses(lfuse: int, hfuse: int, efuse: int, *, current_hfuse: int | None = None) -> FuseValidation:
    """Validate a full set of ATmega16U2 fuse bytes before writing.

    Hard errors are always refused.  "risky" findings are refused unless the
    caller explicitly opts in (--allow-risky-fuses).
    """
    errors: list[str] = []
    risky: list[str] = []
    warnings: list[str] = []
    for name, value in (("lfuse", lfuse), ("hfuse", hfuse), ("efuse", efuse)):
        if not isinstance(value, int) or isinstance(value, bool) or not 0 <= value <= 0xFF:
            errors.append(f"{name} value {value!r} is not an 8-bit byte (0..255)")
    if errors:
        return FuseValidation(errors, risky, warnings)

    if (efuse & 0xF0) != 0xF0:
        errors.append(
            f"efuse 0x{efuse:02X}: bits 7..4 are reserved and must stay unprogrammed (1); "
            f"expected 0xF0-0xFF (datasheet default 0xF4)"
        )
    if hfuse & 0x20:
        errors.append(
            f"hfuse 0x{hfuse:02X}: SPIEN is unprogrammed (bit 5 = 1) -> serial/ISP programming would be disabled"
        )
    if not (hfuse & 0x40):
        errors.append(
            f"hfuse 0x{hfuse:02X}: RSTDISBL is programmed (bit 6 = 0) -> external RESET would be disabled; "
            f"an AVRISP mkII cannot recover this (requires HVPP/parallel programming)"
        )
    if not (hfuse & 0x80):
        errors.append(
            f"hfuse 0x{hfuse:02X}: DWEN is programmed (bit 7 = 0) -> debugWIRE enabled and RESET capability "
            f"disabled (needs debugWIRE/HVPP to recover)"
        )
    if not (hfuse & 0x10):
        risky.append(f"hfuse 0x{hfuse:02X}: WDTON is programmed (bit 4 = 0) -> watchdog timer is always on")
    if not (hfuse & 0x01):
        risky.append(
            f"hfuse 0x{hfuse:02X}: BOOTRST is programmed (bit 0 = 0) -> reset vector always enters the boot loader"
        )
    if not (lfuse & 0x80):
        risky.append(
            f"lfuse 0x{lfuse:02X}: CKDIV8 is programmed (bit 7 = 0) -> system clock is divided by 8 "
            f"(2 MHz with a 16 MHz crystal; USB will likely not enumerate)"
        )
    cksel = lfuse & 0x0F
    if cksel != 0x0F:
        risky.append(
            f"lfuse 0x{lfuse:02X}: CKSEL=0b{cksel:04b} is not 1111 (external crystal/ceramic resonator used on "
            f"ATmega16U2 Arduino boards)"
        )
    if not (lfuse & 0x40):
        warnings.append(f"lfuse 0x{lfuse:02X}: CKOUT is programmed (bit 6 = 0) -> clock output enabled on PC7")
    if not (hfuse & 0x08):
        warnings.append(f"hfuse 0x{hfuse:02X}: EESAVE is programmed (bit 3 = 0) -> EEPROM preserved through chip erase")
    if current_hfuse is not None:
        old_bootsz = (current_hfuse >> 1) & 0x03
        new_bootsz = (hfuse >> 1) & 0x03
        if old_bootsz != new_bootsz:
            old_start = boot_region_from_hfuse(current_hfuse)[0]
            new_start = boot_region_from_hfuse(hfuse)[0]
            risky.append(
                f"hfuse BOOTSZ changes from {old_bootsz:02b} (boot at 0x{old_start:04X}) to "
                f"{new_bootsz:02b} (boot at 0x{new_start:04X}): the bootloader region moves"
            )
    return FuseValidation(errors, risky, warnings)


def raise_for_fuse_validation(v: FuseValidation, *, allow_risky: bool) -> None:
    if v.errors:
        raise SafetyError("refusing fuse values: " + "; ".join(v.errors), kind="unsafe_fuses", details={"errors": v.errors})
    if v.risky and not allow_risky:
        raise SafetyError(
            "refusing risky fuse values without --allow-risky-fuses: " + "; ".join(v.risky),
            kind="risky_fuses",
            details={"risky": v.risky, "warnings": v.warnings},
        )


def parse_hex_values(text: str, *, what: str = "hex value") -> bytes:
    """Parse avrdude ':h' output such as '0x5e' or '0x1e,0x94,0x89'."""
    tokens = re.findall(r"0[xX]([0-9A-Fa-f]{1,2})", text)
    if not tokens:
        raise AvrdudeError(f"could not parse {what} from avrdude output {text!r}")
    return bytes(int(tok, 16) for tok in tokens)


def parse_avrdude_version(text: str) -> str | None:
    m = re.search(r"Avrdude version\s+([^\s]+)", text, re.IGNORECASE) or re.search(r"avrdude version\s+([^\s]+)", text, re.IGNORECASE)
    return m.group(1) if m else None


# ---------------------------------------------------------------------------
# avrdude output parsing
# ---------------------------------------------------------------------------

_SIG_RE = re.compile(
    r"(?:Device|device)\s+signature\s*=\s*(?:0[xX])?([0-9A-Fa-f]{2})[ ,]*(?:0[xX])?([0-9A-Fa-f]{2})[ ,]*(?:0[xX])?([0-9A-Fa-f]{2})(?![0-9A-Fa-f])"
)
_EXPECTED_SIG_RE = re.compile(
    r"expected\s+signature\s+for\s+.+?\s+is\s*(?:0[xX])?([0-9A-Fa-f]{2})[ ,]*(?:0[xX])?([0-9A-Fa-f]{2})[ ,]*(?:0[xX])?([0-9A-Fa-f]{2})(?![0-9A-Fa-f])",
    re.IGNORECASE,
)
_FUSES_OK_RE = re.compile(
    r"Fuses\s+OK\s*\(\s*E\s*:\s*([0-9A-Fa-f]{2})\s*,\s*H\s*:\s*([0-9A-Fa-f]{2})\s*,\s*L\s*:\s*([0-9A-Fa-f]{2})\s*\)",
    re.IGNORECASE,
)
_FUSE_READS_RE = re.compile(r"\b(lfuse|hfuse|efuse)\s+reads\s+as\s+(?:0[xX])?([0-9A-Fa-f]{2})\b", re.IGNORECASE)
_VERIFIED_RE = re.compile(r"(\d+)\s+bytes?\s+(?:of\s+)?([A-Za-z_][A-Za-z0-9_-]*)\s+verified\b")
_WRITTEN_RE = re.compile(r"(\d+)\s+bytes?\s+(?:of\s+)?([A-Za-z_][A-Za-z0-9_-]*)\s+written\b")
_AVR_PART_RE = re.compile(r"AVR part\s*:\s*(\S+)")
_USING_PROG_RE = re.compile(r"Using programmer\s*:\s*(\S+)")
_VTARGET_RE = re.compile(r"Vtarget\s*:\s*([0-9.]+)\s*V")


@dataclasses.dataclass
class AvrdudeParse:
    signature: str | None = None
    detected_part: str | None = None
    expected_signature: str | None = None
    avr_part: str | None = None
    using_programmer: str | None = None
    vtarget: str | None = None
    fuses: dict[str, int] = dataclasses.field(default_factory=dict)
    written: list[tuple[str, int]] = dataclasses.field(default_factory=list)
    verified: list[tuple[str, int]] = dataclasses.field(default_factory=list)
    init_ok: bool = False
    erased: bool = False
    programmer_not_found: bool = False
    device_not_responding: bool = False
    signature_mismatch: bool = False
    invalid_signature: bool = False
    verification_mismatch: bool = False
    timeout: bool = False
    errors: list[str] = dataclasses.field(default_factory=list)

    @property
    def signature_ok(self) -> bool | None:
        if self.signature is None:
            return None
        return self.signature == SIGNATURE_HEX

    def to_dict(self) -> dict[str, Any]:
        return dataclasses.asdict(self)


def parse_avrdude_output(text: str) -> AvrdudeParse:
    """Parse avrdude (6.x, 7.x and 8.x) stdout/stderr text."""
    out = AvrdudeParse()
    if not text:
        return out
    for line in text.splitlines():
        m = _SIG_RE.search(line)
        if m:
            out.signature = (m.group(1) + m.group(2) + m.group(3)).lower()
            rest = line[m.end() :]
            pm = re.match(r"\s*\(([^)]*)\)", rest)
            if pm:
                name = pm.group(1).strip()
                name = re.sub(r"^probably\s+", "", name, flags=re.IGNORECASE).strip()
                if name and name.lower() != "retrying":
                    out.detected_part = name
        em = _EXPECTED_SIG_RE.search(line)
        if em:
            out.expected_signature = (em.group(1) + em.group(2) + em.group(3)).lower()
        fm = _FUSES_OK_RE.search(line)
        if fm:
            out.fuses["efuse"] = int(fm.group(1), 16)
            out.fuses["hfuse"] = int(fm.group(2), 16)
            out.fuses["lfuse"] = int(fm.group(3), 16)
        fr = _FUSE_READS_RE.search(line)
        if fr:
            out.fuses[fr.group(1).lower()] = int(fr.group(2), 16)
        vm = _VERIFIED_RE.search(line)
        if vm:
            out.verified.append((vm.group(2).lower(), int(vm.group(1))))
        wm = _WRITTEN_RE.search(line)
        if wm:
            out.written.append((wm.group(2).lower(), int(wm.group(1))))
        ap = _AVR_PART_RE.search(line)
        if ap:
            out.avr_part = ap.group(1)
        up = _USING_PROG_RE.search(line)
        if up:
            out.using_programmer = up.group(1)
        vt = _VTARGET_RE.search(line)
        if vt:
            out.vtarget = vt.group(1)
        low = line.lower()
        if "initialized and ready" in low:
            out.init_ok = True
        if "erased chip" in low or ("chip erase" in low and "failed" not in low and "not " not in low):
            out.erased = True
        if (
            "did not find any usb device" in low
            or "unable to open port" in low
            or "cannot find usb device" in low
            or "could not find usb device" in low
            or "cannot open usb device" in low
            or "can't open device" in low
            or "cannot open device" in low
            or "no programmer" in low
            or "programmer not found" in low
            or "did not find any usb" in low
        ):
            out.programmer_not_found = True
        if (
            "not responding" in low
            or "initialization failed" in low
            or "device is not responding" in low
            or "target voltage" in low
            or "cannot set target voltage" in low
        ):
            out.device_not_responding = True
        if "expected signature for" in low or "invalid device signature" in low or "double check chip" in low:
            out.signature_mismatch = True
            if "invalid device signature" in low:
                out.invalid_signature = True
        if "verification mismatch" in low or "verification error" in low or "mismatch at" in low or "verification failed" in low:
            out.verification_mismatch = True
        if "timed out" in low or "timeout" in low:
            out.timeout = True
        if "error" in low or "failed" in low:
            out.errors.append(line.strip())
    if out.signature is not None and out.signature != SIGNATURE_HEX:
        out.signature_mismatch = True
    return out


def _tail(text: str, limit: int = 4000) -> str:
    return text if len(text) <= limit else "..." + text[-limit:]


# ---------------------------------------------------------------------------
# Probe info
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class ProbeInfo:
    signature: bytes
    detected_part: str | None
    lfuse: int
    hfuse: int
    efuse: int
    lock: int | None
    avrdude_version: str | None
    vtarget: str | None
    programmer: str
    port: str
    bitclock: str | None
    raw: AvrdudeParse
    boot_start: int = 0
    boot_size: int = 0

    def __post_init__(self) -> None:
        self.boot_start, self.boot_size, _ = boot_region_from_hfuse(self.hfuse)

    @property
    def signature_hex(self) -> str:
        return self.signature.hex()

    @property
    def app_size(self) -> int:
        return self.boot_start

    def to_dict(self) -> dict[str, Any]:
        return {
            "ok": True,
            "part": PART_ID,
            "description": PART_DESCRIPTION,
            "signature": self.signature_hex,
            "signature_bytes": " ".join(f"0x{b:02X}" for b in self.signature),
            "detected_part": self.detected_part,
            "programmer": self.programmer,
            "port": self.port,
            "bitclock": self.bitclock,
            "avrdude_version": self.avrdude_version,
            "vtarget": self.vtarget,
            "fuses": {
                "lfuse": self.lfuse,
                "hfuse": self.hfuse,
                "efuse": self.efuse,
                "lock": self.lock,
            },
            "decoded": decode_fuses(self.lfuse, self.hfuse, self.efuse),
            "bootloader": {
                "bootsz": decode_fuses(self.lfuse, self.hfuse, self.efuse)["bootloader"]["bootsz"],
                "boot_start": self.boot_start,
                "boot_size": self.boot_size,
                "app_size": self.app_size,
            },
        }


# ---------------------------------------------------------------------------
# Avrdude configuration and base argument construction
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class AvrdudeConfig:
    executable: str = DEFAULT_AVRDUDE
    programmer: str = DEFAULT_PROGRAMMER
    part: str = PART_ID
    port: str = DEFAULT_PORT
    bitclock: str | None = None
    conf: str | None = None
    timeout: float = 120.0


def avrdude_base_args(
    cfg: AvrdudeConfig,
    *,
    verbose: bool = False,
    keep_ff: bool = False,
    erase: bool = False,
    no_erase: bool = False,
    no_verify: bool = False,
) -> list[str]:
    """Build the common avrdude command line prefix.

    Order is stable and documented: [avrdude] -c <programmer> -p m16u2 -P <port>
    [-B <bitclock>] [-C <conf>] [-v] [-A] [-e|-D] [-V] -U ...
    """
    args: list[str] = [cfg.executable, "-c", cfg.programmer, "-p", cfg.part, "-P", cfg.port]
    if cfg.bitclock not in (None, ""):
        args += ["-B", str(cfg.bitclock)]
    if cfg.conf:
        args += ["-C", cfg.conf]
    if verbose:
        args += ["-v"]
    if keep_ff:
        args += ["-A"]
    if erase:
        args += ["-e"]
    if no_erase:
        args += ["-D"]
    if no_verify:
        args += ["-V"]
    return args


# ---------------------------------------------------------------------------
# Stateful fake runner (hardware-free self-test and tests)
# ---------------------------------------------------------------------------


class FakeAvrdudeRunner(Runner):
    """Simulated avrdude + ATmega16U2 + AVRISP mkII for hardware-free tests.

    It understands the subset of avrdude 8.3 command lines this tool emits:
    -c/-p/-P/-B/-C, -U mem:r|w:file[:fmt] with :i, :h, :m, :r, -e, -D, -A, -v.
    It models the ATmega16U2 flash/EEPROM/fuse state, signature checks, chip
    erase (with EESAVE semantics) and verification.
    """

    def __init__(
        self,
        *,
        signature: bytes = SIGNATURE_BYTES,
        lfuse: int = STOCK_ARDUINO_LFUSE_VALUES[0],
        hfuse: int = STOCK_ARDUINO_HFUSE,
        efuse: int = STOCK_ARDUINO_EFUSE,
        lock: int = 0xCF,
        present: bool = True,
        flash: bytes | bytearray | None = None,
        eeprom: bytes | bytearray | None = None,
        hang: bool = False,
        missing: bool = False,
        version: str = "8.3",
    ) -> None:
        self.signature = bytes(signature)
        self.flash = bytearray(flash if flash is not None else self._default_flash())
        self.eeprom = bytearray(eeprom if eeprom is not None else self._default_eeprom())
        if len(self.flash) != FLASH_SIZE or len(self.eeprom) != EEPROM_SIZE:
            raise ValueError("fake memories must match ATmega16U2 sizes")
        self.fuses = {"lfuse": lfuse, "hfuse": hfuse, "efuse": efuse}
        self.lock = lock
        self.present = present
        self.hang = hang
        self.missing = missing
        self.version = version
        self.calls: list[list[str]] = []
        self.results: list[RunResult] = []

    @staticmethod
    def _default_flash() -> bytes:
        app = bytes(((i * 37 + 0x11) & 0xFF) for i in range(STOCK_BOOT_START))
        boot = bytes(((i * 13 + 0xA5) & 0xFF) for i in range(FLASH_SIZE - STOCK_BOOT_START))
        return app + boot

    @staticmethod
    def _default_eeprom() -> bytes:
        return bytes(((i * 5 + 0x42) & 0xFF) for i in range(EEPROM_SIZE))

    # -- helpers ---------------------------------------------------------

    def _finish(self, args: list[str], rc: int, stdout: list[str], stderr: list[str]) -> RunResult:
        stderr.append("Avrdude done.  Thank you.")
        res = RunResult(args, rc, "\n".join(stdout) + ("\n" if stdout else ""), "\n".join(stderr) + "\n")
        self.results.append(res)
        return res

    def _mem_bytes(self, mem: str) -> bytes | None:
        if mem == "signature":
            return self.signature
        if mem == "flash":
            return bytes(self.flash)
        if mem == "eeprom":
            return bytes(self.eeprom)
        if mem in self.fuses:
            return bytes((self.fuses[mem],))
        if mem == "lock":
            return bytes((self.lock,))
        return None

    @staticmethod
    def _parse_u(spec: str) -> tuple[str, str, str, str]:
        parts = spec.split(":", 2)
        if len(parts) != 3:
            raise ValueError(f"invalid -U spec: {spec!r}")
        mem, op, rest = parts
        fmt = ""
        m = re.match(r"^(.*):([A-Za-z])$", rest)
        if m:
            rest, fmt = m.group(1), m.group(2).lower()
        return mem, op, rest, fmt

    def _write_read_output(self, mem: str, op: str, path: str, fmt: str, opts: dict[str, Any], stdout: list[str], stderr: list[str]) -> bool:
        data = self._mem_bytes(mem)
        if data is None:
            stderr.append(f"Error: memory {mem} not defined for part ATmega16U2")
            return False
        if mem == "flash" and not opts["A"]:
            data = data.rstrip(b"\xff")  # avrdude 8.x drops trailing 0xff unless -A
        if op == "r":
            if fmt == "i":
                text = write_intel_hex(data)
                nbytes = len(data)
            elif fmt == "h":
                if len(data) == 1:
                    text = f"0x{data[0]:02x}\n"
                else:
                    text = ",".join(f"0x{b:02x}" for b in data) + "\n"
                nbytes = len(data)
            elif fmt in ("r", "b"):
                text = None
                nbytes = len(data)
            else:
                stderr.append(f"Error: unsupported output format {fmt!r} in simulation")
                return False
            stderr.append(f"Reading {mem} memory ...")
            if path == "-":
                if text is None:
                    stdout.append(data.decode("latin-1"))
                else:
                    stdout.append(text.rstrip("\n"))
            else:
                if text is None:
                    Path(path).write_bytes(data)
                else:
                    with open(path, "w", encoding="ascii", newline="\r\n") as fh:
                        fh.write(text)
                stderr.append(f"Writing {nbytes} byte{'s' if nbytes != 1 else ''} to output file {Path(path).name}")
            return True
        # verify op
        if fmt == "i" and path != "-":
            src = parse_intel_hex(Path(path).read_text(encoding="ascii"), source=Path(path).name)
            src_map = dict(src.iter_bytes())
        else:
            stderr.append("Error: simulated verify supports Intel HEX files only")
            return False
        for addr, val in src_map.items():
            if addr >= len(data) or data[addr] != val:
                stderr.append(f"Error: verification error, first mismatch at byte 0x{addr:04x}")
                stderr.append(f"Error: 0x{val:02x} != 0x{data[addr] if addr < len(data) else 0:02x}")
                return False
        stderr.append(f"{len(src_map)} byte{'s' if len(src_map) != 1 else ''} of {mem} verified")
        return True

    def _apply_write(self, mem: str, data_map: Mapping[int, int], stderr: list[str]) -> bool:
        if mem == "flash":
            size = FLASH_SIZE
            target = self.flash
        elif mem == "eeprom":
            size = EEPROM_SIZE
            target = self.eeprom
        else:
            stderr.append(f"Error: simulation cannot write memory {mem} from a file")
            return False
        for addr in data_map:
            if addr < 0 or addr >= size:
                stderr.append(f"Error: address 0x{addr:04x} is out of range for {mem}")
                return False
        # NOR flash can only be programmed 1 -> 0 unless the page was erased.
        if mem == "flash":
            bad = [a for a, v in data_map.items() if (target[a] & v) != v]
            if bad:
                bad.sort()
                stderr.append(f"Error: verification error, first mismatch at byte 0x{bad[0]:04x}")
                stderr.append(f"Error: 0x{data_map[bad[0]]:02x} != 0x{target[bad[0]]:02x}")
                return False
        for addr, val in data_map.items():
            target[addr] = val
        n = len(data_map)
        stderr.append(f"Writing {n} byte{'s' if n != 1 else ''} ...")
        stderr.append(f"{n} byte{'s' if n != 1 else ''} of {mem} written, {n} verified")
        return True

    # -- Runner interface ------------------------------------------------

    def run(self, args: Sequence[str], *, timeout: float | None = None) -> RunResult:
        argv = [str(a) for a in args]
        self.calls.append(argv)
        if self.missing:
            res = RunResult(argv, None, "", "", error="not_found")
            self.results.append(res)
            return res
        if self.hang:
            res = RunResult(argv, None, "", "", timed_out=True)
            self.results.append(res)
            return res
        stdout: list[str] = []
        stderr: list[str] = [f"Avrdude version {self.version}"]
        opts: dict[str, Any] = {"U": [], "e": False, "D": False, "A": False, "v": False, "c": None, "p": None, "P": None, "B": None, "C": None, "V": False}
        i = 1
        while i < len(argv):
            a = argv[i]
            if a in ("-c", "-p", "-P", "-B", "-C", "-U", "-x"):
                if i + 1 >= len(argv):
                    stderr.append(f"Error: option {a} requires an argument")
                    return self._finish(argv, 1, stdout, stderr)
                if a == "-U":
                    opts["U"].append(argv[i + 1])
                else:
                    opts[a[1:]] = argv[i + 1]
                i += 2
            elif a in ("-e", "-D", "-A", "-v", "-V"):
                opts[a[1:]] = True
                i += 1
            elif a in ("-q", "-qq"):
                i += 1
            else:
                stderr.append(f"Error: unknown option {a} in simulation")
                return self._finish(argv, 1, stdout, stderr)
        if opts["c"] not in ("avrispmkII", "avrisp2"):
            stderr.append(f"Error: cannot find programmer id {opts['c']}")
            return self._finish(argv, 1, stdout, stderr)
        if opts["p"] != PART_ID:
            stderr.append(f"Error: cannot find part id {opts['p']}")
            return self._finish(argv, 1, stdout, stderr)
        stderr.append(f"Using port            : {opts['P'] or 'usb'}")
        stderr.append(f"Using programmer      : {opts['c']}")
        if not self.present:
            stderr.append(f"Error: did not find any USB device {opts['P'] or 'usb'} (03eb:2104)")
            stderr.append(f"Error: unable to open port {opts['P'] or 'usb'} for programmer {opts['c']}")
            return self._finish(argv, 1, stdout, stderr)
        stderr.append("AVR device initialized and ready to accept instructions")
        if self.signature != SIGNATURE_BYTES:
            stderr.append("Device signature = " + " ".join(f"{b:02X}" for b in self.signature) + " (probably other)")
            stderr.append(f"avrdude: expected signature for {PART_DESCRIPTION} is 1E 94 89")
            stderr.append("avrdude: double check chip or use -F to carry on regardless")
            return self._finish(argv, 1, stdout, stderr)
        stderr.append("Device signature = " + " ".join(f"{b:02X}" for b in self.signature) + f" ({PART_DESCRIPTION})")

        parsed_ops = []
        for spec in opts["U"]:
            try:
                parsed_ops.append(self._parse_u(spec))
            except ValueError as exc:
                stderr.append(f"Error: {exc}")
                return self._finish(argv, 1, stdout, stderr)

        # avrdude 8.x auto-erases the chip before a flash write unless -D/-e.
        wrote_flash = any(op == "w" and mem == "flash" for mem, op, _, _ in parsed_ops)
        auto_erase = wrote_flash and not opts["D"] and not opts["e"]
        if opts["e"] or auto_erase:
            if auto_erase:
                stderr.append("avrdude: auto-erasing chip as flash memory needs programming")
            self.flash[:] = b"\xff" * FLASH_SIZE
            if self.fuses["hfuse"] & 0x08:  # EESAVE unprogrammed -> EEPROM erased
                self.eeprom[:] = b"\xff" * EEPROM_SIZE
            stderr.append("avrdude: erased chip")

        for mem, op, path, fmt in parsed_ops:
            if op in ("r", "v"):
                if not self._write_read_output(mem, op, path, fmt, opts, stdout, stderr):
                    return self._finish(argv, 1, stdout, stderr)
            elif op == "w":
                if fmt == "m":
                    # immediate mode, e.g. 0xEF for a fuse
                    try:
                        val = int(path, 0) & 0xFF
                    except ValueError:
                        stderr.append(f"Error: invalid immediate value {path!r}")
                        return self._finish(argv, 1, stdout, stderr)
                    if mem in self.fuses:
                        self.fuses[mem] = val
                    elif mem == "lock":
                        self.lock = val
                    else:
                        stderr.append(f"Error: simulation cannot write immediate value to {mem}")
                        return self._finish(argv, 1, stdout, stderr)
                    stderr.append(f"Writing 1 byte (0x{val:02X}) to {mem}, 1 byte written, 1 verified")
                else:
                    try:
                        if fmt == "i":
                            text = Path(path).read_text(encoding="ascii")
                            himg = parse_intel_hex(text, source=Path(path).name)
                            data_map = dict(himg.iter_bytes())
                        elif fmt in ("r", "b", ""):
                            raw = Path(path).read_bytes()
                            data_map = {a: b for a, b in enumerate(raw)}
                        else:
                            stderr.append(f"Error: simulation does not support write format {fmt!r}")
                            return self._finish(argv, 1, stdout, stderr)
                    except (OSError, ImageError) as exc:
                        stderr.append(f"Error: {exc}")
                        return self._finish(argv, 1, stdout, stderr)
                    if not self._apply_write(mem, data_map, stderr):
                        return self._finish(argv, 1, stdout, stderr)
                    if not opts["V"]:
                        # auto-verify
                        ok = all(self._mem_bytes(mem)[a] == b for a, b in data_map.items()) if self._mem_bytes(mem) else False
                        if not ok:
                            stderr.append(f"Error: verification error for {mem}")
                            return self._finish(argv, 1, stdout, stderr)
            else:
                stderr.append(f"Error: unsupported operation {op!r} in simulation")
                return self._finish(argv, 1, stdout, stderr)
        return self._finish(argv, 0, stdout, stderr)


# ---------------------------------------------------------------------------
# Tool implementation
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class Outcome:
    data: dict[str, Any]
    lines: list[str]
    exit_code: int = EXIT_OK


def _build_state_from_probe(info: ProbeInfo) -> dict[str, Any]:
    return {
        "signature": info.signature_hex,
        "fuses": {"lfuse": info.lfuse, "hfuse": info.hfuse, "efuse": info.efuse, "lock": info.lock},
        "boot_start": info.boot_start,
        "boot_size": info.boot_size,
        "app_size": info.app_size,
    }


class Tool:
    """High-level operations; every hardware access goes through self.runner."""

    def __init__(
        self,
        cfg: AvrdudeConfig | None = None,
        *,
        runner: Runner | None = None,
        which: Callable[[str], str | None] | None = None,
        usb_probe: Callable[["Tool"], tuple[bool | None, str]] | None = None,
        git_runner: Runner | None = None,
        dfu_programmer: str = DEFAULT_DFU_PROGRAMMER,
        dry_run: bool = False,
        repo_root: os.PathLike[str] | str | None = None,
    ) -> None:
        self.cfg = cfg or AvrdudeConfig()
        self.runner = runner or SubprocessRunner()
        self.which = which or shutil.which
        self._usb_probe = usb_probe
        self.git_runner = git_runner or SubprocessRunner()
        self.dfu_programmer = dfu_programmer
        self.dry_run = dry_run
        self.repo_root = Path(repo_root) if repo_root else Path(__file__).resolve().parent.parent

    # -- low level -------------------------------------------------------

    def base_args(self, **kwargs: Any) -> list[str]:
        return avrdude_base_args(self.cfg, **kwargs)

    def _run(self, args: Sequence[str]) -> RunResult:
        return self.runner.run(list(args), timeout=self.cfg.timeout)

    def _failure_exception(self, res: RunResult, parsed: AvrdudeParse, action: str) -> Update16U2Error:
        details = {"action": action, "returncode": res.returncode, "command": list(res.args), "stderr_tail": _tail(res.stderr), "stdout_tail": _tail(res.stdout)}
        if res.error == "not_found":
            return ToolMissingError(
                f"'{res.args[0] if res.args else self.cfg.executable}' was not found (install avrdude or pass --avrdude PATH); while trying to {action}",
                details=details,
            )
        if res.timed_out:
            return TimeoutError16U2(f"avrdude timed out during {action}: {format_command(res.args)}", details=details)
        if parsed.signature_mismatch or parsed.invalid_signature:
            det = parsed.signature
            msg = f"chip signature check failed during {action}"
            if det:
                msg += f": detected 0x{det} ({parsed.detected_part or 'unknown part'}), expected 0x{SIGNATURE_HEX} ({PART_DESCRIPTION})"
            elif parsed.expected_signature:
                msg += f": avrdude expected 0x{parsed.expected_signature}"
            msg += "; refusing to continue"
            details.update({"detected_signature": det, "expected_signature": SIGNATURE_HEX, "detected_part": parsed.detected_part})
            return SafetyError(msg, kind="signature_mismatch", details=details)
        if parsed.programmer_not_found:
            return Update16U2Error(
                f"programmer not found during {action}: check that the AVRISP mkII is plugged in with a working USB driver, "
                f"and that --programmer {self.cfg.programmer} / --port {self.cfg.port} are correct",
                kind="programmer_not_found",
                details=details,
            )
        if parsed.device_not_responding:
            return Update16U2Error(
                f"target did not respond during {action}: check that the board is powered (AVRISP mkII does not supply VCC), "
                f"that the 6-pin cable is on the ATmega16U2 ICSP1 header with pin 1 on CIPO, and try a slower clock with -B 8",
                kind="device_not_responding",
                details=details,
            )
        if parsed.timeout:
            return TimeoutError16U2(f"avrdude reported a timeout during {action}: {format_command(res.args)}", kind="timeout", details=details)
        if parsed.verification_mismatch:
            return Update16U2Error(f"verification failed during {action}", kind="verification_mismatch", details=details)
        summary = ""
        for line in reversed((res.stderr or "").splitlines()):
            if line.strip():
                summary = line.strip()
                break
        return AvrdudeError(f"avrdude failed during {action} (exit code {res.returncode}): {summary}", details=details)

    def _check_ok(self, res: RunResult, action: str) -> AvrdudeParse:
        parsed = parse_avrdude_output(res.stdout + "\n" + res.stderr)
        if not res.ok:
            raise self._failure_exception(res, parsed, action)
        return parsed

    def _probe_args(self, work_dir: Path) -> tuple[list[str], dict[str, Path]]:
        args = self.base_args(verbose=True, keep_ff=True)
        files: dict[str, Path] = {}
        for mem in ("signature", "lfuse", "hfuse", "efuse", "lock"):
            path = work_dir / f"{mem}.txt"
            files[mem] = path
            args += ["-U", f"{mem}:r:{path}:h"]
        return args, files

    def _parse_probe_files(self, files: Mapping[str, Path], parsed: AvrdudeParse) -> tuple[bytes, int, int, int, int | None]:
        try:
            sig = parse_hex_values(files["signature"].read_text(encoding="utf-8", errors="replace"), what="signature")
            lfuse = parse_hex_values(files["lfuse"].read_text(encoding="utf-8", errors="replace"), what="lfuse")[0]
            hfuse = parse_hex_values(files["hfuse"].read_text(encoding="utf-8", errors="replace"), what="hfuse")[0]
            efuse = parse_hex_values(files["efuse"].read_text(encoding="utf-8", errors="replace"), what="efuse")[0]
            lock = None
            if files["lock"].exists():
                vals = parse_hex_values(files["lock"].read_text(encoding="utf-8", errors="replace"), what="lock")
                lock = vals[0]
        except OSError as exc:
            raise AvrdudeError(f"avrdude did not produce the expected fuse/signature files: {exc}") from None
        if len(sig) != 3:
            raise AvrdudeError("could not parse the 3 signature bytes read from the chip", details={"parsed": sig.hex()})
        return sig, lfuse, hfuse, efuse, lock

    # -- probe -----------------------------------------------------------

    def probe(self) -> ProbeInfo:
        tmp = Path(tempfile.mkdtemp(prefix="update16u2-probe-"))
        try:
            args, files = self._probe_args(tmp)
            res = self._run(args)
            parsed = parse_avrdude_output(res.stdout + "\n" + res.stderr)
            if not res.ok:
                raise self._failure_exception(res, parsed, "probe")
            sig, lfuse, hfuse, efuse, lock = self._parse_probe_files(files, parsed)
            if sig != SIGNATURE_BYTES:
                raise SafetyError(
                    f"chip signature 0x{sig.hex()} is not {PART_DESCRIPTION} (expected 0x{SIGNATURE_HEX}); refusing to continue",
                    kind="signature_mismatch",
                    details={"detected_signature": sig.hex(), "expected_signature": SIGNATURE_HEX},
                )
            ver = parse_avrdude_version(res.stderr) or parse_avrdude_version(res.stdout)
            return ProbeInfo(
                signature=sig,
                detected_part=parsed.detected_part,
                lfuse=lfuse,
                hfuse=hfuse,
                efuse=efuse,
                lock=lock,
                avrdude_version=ver,
                vtarget=parsed.vtarget,
                programmer=self.cfg.programmer,
                port=self.cfg.port,
                bitclock=self.cfg.bitclock,
                raw=parsed,
            )
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def cmd_probe(self) -> Outcome:
        if self.dry_run:
            tmp = Path(tempfile.mkdtemp(prefix="update16u2-probe-"))
            try:
                args, _ = self._probe_args(tmp)
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
            cmd = format_command(args)
            return Outcome(
                data={"ok": True, "dry_run": True, "commands": [args], "command_lines": [cmd]},
                lines=[f"[dry-run] {cmd}"],
            )
        info = self.probe()
        data = info.to_dict()
        lines = [
            f"Programmer : {info.programmer} on {info.port}" + (f" (bitclock -B {info.bitclock})" if info.bitclock else "")
            + (f", avrdude {info.avrdude_version}" if info.avrdude_version else "")
            + (f", Vtarget {info.vtarget} V" if info.vtarget else ""),
            f"Chip       : {PART_DESCRIPTION} ({PART_ID}), signature 0x{info.signature_hex}  [OK]",
            f"Fuses      : lfuse=0x{info.lfuse:02X}  hfuse=0x{info.hfuse:02X}  efuse=0x{info.efuse:02X}"
            + (f"  lock=0x{info.lock:02X}" if info.lock is not None else ""),
        ]
        lines += describe_fuses(info.lfuse, info.hfuse, info.efuse, info.lock)
        lines.append(
            f"App region : 0x0000-0x{info.boot_start - 1:04X} ({info.app_size} bytes); "
            f"reserved bootloader region 0x{info.boot_start:04X}-0x{FLASH_SIZE - 1:04X} ({info.boot_size} bytes)"
        )
        return Outcome(data=data, lines=lines)

    # -- backup ----------------------------------------------------------

    def _backup_dir(self, out: str | None, backup_root: str) -> Path:
        if out:
            return Path(out)
        stamp = _dt.datetime.now().strftime("%Y%m%d-%H%M%S")
        root = Path(backup_root)
        candidate = root / f"16u2-backup-{stamp}"
        n = 2
        while candidate.exists():
            candidate = root / f"16u2-backup-{stamp}-{n}"
            n += 1
        return candidate

    def _backup_args(self, target: Path) -> tuple[list[str], dict[str, Path]]:
        files: dict[str, Path] = {}
        args = self.base_args(verbose=True, keep_ff=True)
        for mem, name, fmt in (
            ("flash", "flash.hex", "i"),
            ("eeprom", "eeprom.hex", "i"),
            ("signature", "signature.txt", "h"),
            ("lfuse", "lfuse.txt", "h"),
            ("hfuse", "hfuse.txt", "h"),
            ("efuse", "efuse.txt", "h"),
            ("lock", "lock.txt", "h"),
        ):
            path = target / name
            files[mem] = path
            args += ["-U", f"{mem}:r:{path}:{fmt}"]
        return args, files

    def cmd_backup(self, *, out: str | None = None, backup_root: str = "backups") -> Outcome:
        target = self._backup_dir(out, backup_root)
        args, files = self._backup_args(target)
        if self.dry_run:
            cmd = format_command(args)
            return Outcome(
                data={"ok": True, "dry_run": True, "directory": str(target), "commands": [args], "command_lines": [cmd]},
                lines=[f"[dry-run] {cmd}", f"[dry-run] backup directory would be: {target}"],
            )
        target.mkdir(parents=True, exist_ok=True)
        res = self._run(args)
        parsed = parse_avrdude_output(res.stdout + "\n" + res.stderr)
        manifest: dict[str, Any] = {
            "schema": BACKUP_SCHEMA,
            "tool": {"name": TOOL_NAME, "version": TOOL_VERSION},
            "created_utc": utc_now_iso(),
            "status": "ok",
            "target": {
                "part": PART_ID,
                "description": PART_DESCRIPTION,
                "signature": SIGNATURE_HEX,
                "flash_size": FLASH_SIZE,
                "eeprom_size": EEPROM_SIZE,
                "eeprom_page_size": EEPROM_PAGE_SIZE,
            },
            "programmer": {
                "name": self.cfg.programmer,
                "port": self.cfg.port,
                "bitclock": self.cfg.bitclock,
                "avrdude": self.cfg.executable,
                "avrdude_conf": self.cfg.conf,
                "avrdude_version": parse_avrdude_version(res.stderr) or parse_avrdude_version(res.stdout),
            },
            "avrdude_runs": [res.to_dict()],
        }
        error: Update16U2Error | None = None
        if not res.ok:
            error = self._failure_exception(res, parsed, "backup")
            manifest["status"] = "failed"
            manifest["error"] = error.to_dict()
        else:
            try:
                sig, lfuse, hfuse, efuse, lock = self._parse_probe_files(files, parsed)
                if sig != SIGNATURE_BYTES:
                    raise SafetyError(
                        f"chip signature 0x{sig.hex()} is not {PART_DESCRIPTION} (expected 0x{SIGNATURE_HEX}); refusing to continue",
                        kind="signature_mismatch",
                        details={"detected_signature": sig.hex(), "expected_signature": SIGNATURE_HEX},
                    )
                # Validate that flash/eeprom files are parseable before claiming success.
                fimg = parse_intel_hex(files["flash"].read_text(encoding="ascii"), source="flash.hex")
                eimg = parse_intel_hex(files["eeprom"].read_text(encoding="ascii"), source="eeprom.hex")
                if fimg.max_address is not None and fimg.max_address >= FLASH_SIZE:
                    raise AvrdudeError(f"backup flash data extends to 0x{fimg.max_address:04X}, beyond {FLASH_SIZE} bytes")
                if eimg.max_address is not None and eimg.max_address >= EEPROM_SIZE:
                    raise AvrdudeError(f"backup EEPROM data extends to 0x{eimg.max_address:04X}, beyond {EEPROM_SIZE} bytes")
                decoded = decode_fuses(lfuse, hfuse, efuse)
                manifest["fuses"] = {"lfuse": lfuse, "hfuse": hfuse, "efuse": efuse, "lock": lock}
                manifest["signature"] = sig.hex()
                manifest["detected_part"] = parsed.detected_part
                manifest["bootloader"] = decoded["bootloader"]
                manifest["decoded_fuses"] = decoded
                file_entries: dict[str, Any] = {}
                for mem, path in files.items():
                    if not path.exists():
                        raise AvrdudeError(f"avrdude did not create expected backup file {path.name}")
                    entry: dict[str, Any] = {"sha256": sha256_file(path), "size": path.stat().st_size}
                    if path.suffix == ".hex":
                        himg = parse_intel_hex(path.read_text(encoding="ascii"), source=path.name)
                        entry.update(
                            {
                                "format": "ihex",
                                "data_bytes": himg.data_bytes,
                                "start_address": himg.min_address,
                                "end_address": himg.max_address,
                            }
                        )
                    else:
                        entry["format"] = "avrdude-hex-text"
                    file_entries[path.name] = entry
                manifest["files"] = file_entries
                manifest["flash_full_sha256"] = sha256_bytes(_ihex_to_buffer(fimg, FLASH_SIZE, "flash.hex"))
                manifest["eeprom_full_sha256"] = sha256_bytes(_ihex_to_buffer(eimg, EEPROM_SIZE, "eeprom.hex"))
                # Self-checksum over the canonical JSON so a later edit to the
                # recorded fuses or hashes is detected by 'restore'.
                manifest["manifest_sha256"] = manifest_checksum(manifest)
            except Update16U2Error as exc:
                error = exc
                manifest["status"] = "failed"
                manifest["error"] = exc.to_dict()
        manifest_path = target / "manifest.json"
        _write_text(manifest_path, json.dumps(manifest, indent=2) + "\n")
        if error is not None:
            error.details.setdefault("backup_directory", str(target))
            error.details.setdefault("manifest", str(manifest_path))
            raise error
        data = {"ok": True, "dry_run": False, "directory": str(target), "manifest": str(manifest_path), "backup": manifest}
        lines = [
            f"Backup written to: {target}",
            f"Manifest         : {manifest_path}",
            f"Chip signature   : 0x{manifest['signature']} ({PART_DESCRIPTION})",
            f"Fuses            : lfuse=0x{manifest['fuses']['lfuse']:02X}  hfuse=0x{manifest['fuses']['hfuse']:02X}  "
            f"efuse=0x{manifest['fuses']['efuse']:02X}  lock={('0x%02X' % manifest['fuses']['lock']) if manifest['fuses']['lock'] is not None else 'n/a'}",
            f"Bootloader region: 0x{manifest['bootloader']['boot_start']:04X}-0x{manifest['bootloader']['boot_end'] - 1:04X} "
            f"({manifest['bootloader']['boot_size']} bytes, BOOTSZ={manifest['bootloader']['bootsz']})",
        ]
        for name in ("flash.hex", "eeprom.hex"):
            e = manifest["files"][name]
            lines.append(f"{name:17}: {e['size']} bytes on disk, sha256 {e['sha256']}")
        lines.append("Keep this directory safe: it is the stock restore point (flash + EEPROM + fuses).")
        return Outcome(data=data, lines=lines)

    # -- image bounds ----------------------------------------------------

    @staticmethod
    def check_image_bounds(
        image: FirmwareImage,
        *,
        boot_start: int,
        boot_size: int,
        allow_bootloader: bool = False,
        action: str = "flash",
        assumed_stock: bool = False,
    ) -> None:
        if image.max_address >= FLASH_SIZE:
            raise SafetyError(
                f"refusing to {action}: image data ends at 0x{image.max_address:04X} "
                f"({image.data_bytes} data bytes), beyond the ATmega16U2 flash end 0x{FLASH_SIZE - 1:04X} ({FLASH_SIZE} bytes)",
                kind="image_too_large",
                details={"max_address": image.max_address, "flash_size": FLASH_SIZE},
            )
        if image.min_address < 0:
            raise SafetyError(f"refusing to {action}: image has a negative load address", kind="image_too_large")
        if not allow_bootloader and image.max_address >= boot_start:
            origin = "assumed stock " if assumed_stock else ""
            raise SafetyError(
                f"refusing to {action}: image data reaches 0x{image.max_address:04X}, overlapping the {origin}reserved "
                f"bootloader region 0x{boot_start:04X}-0x{FLASH_SIZE - 1:04X} ({boot_size} bytes); the application region is "
                f"0x0000-0x{boot_start - 1:04X} ({boot_start} bytes). Use --allow-bootloader-overlap only for a complete "
                f"app+bootloader image (e.g. Arduino-COMBINED-dfu-usbserial-atmega16u2-*.hex).",
                kind="bootloader_overlap",
                details={"max_address": image.max_address, "boot_start": boot_start, "boot_size": boot_size},
            )

    def _verify_manifest_against_image(self, manifest_path: str, image: FirmwareImage) -> dict[str, Any]:
        result = verify_manifest(manifest_path, image_path=image.path, git_runner=self.git_runner)
        if result["image"]["sha256"] != image.sha256:
            raise SafetyError(
                f"image {image.path.name} (sha256 {image.sha256}) does not match the manifest {manifest_path} "
                f"(sha256 {result['image']['sha256']}); refusing to continue",
                kind="manifest_mismatch",
            )
        return result

    # -- flash -----------------------------------------------------------

    def _read_flash_eeprom(self, tmp: Path, action: str) -> tuple[bytes, bytes]:
        flash_hex = tmp / "current_flash.hex"
        eeprom_hex = tmp / "current_eeprom.hex"
        args = self.base_args(keep_ff=True)
        args += ["-U", f"flash:r:{flash_hex}:i", "-U", f"eeprom:r:{eeprom_hex}:i"]
        res = self._run(args)
        self._check_ok(res, action)
        flash = _parse_ihex_file_to_buffer(flash_hex, FLASH_SIZE, "flash read from chip")
        eeprom = _parse_ihex_file_to_buffer(eeprom_hex, EEPROM_SIZE, "EEPROM read from chip")
        return flash, eeprom

    def _read_flash(self, tmp: Path, name: str, action: str) -> bytes:
        flash_hex = tmp / name
        args = self.base_args(keep_ff=True)
        args += ["-U", f"flash:r:{flash_hex}:i"]
        res = self._run(args)
        self._check_ok(res, action)
        return _parse_ihex_file_to_buffer(flash_hex, FLASH_SIZE, "flash read from chip")

    def _build_flash_command(self, tmp: Path, full_flash: bytes, eeprom_restore: bytes | None, *, eeprom_name: str = "eeprom_restore.hex") -> tuple[list[str], Path]:
        full_hex = tmp / "full_flash.hex"
        _write_text(full_hex, write_intel_hex(full_flash))
        args = self.base_args(erase=True)
        args += ["-U", f"flash:w:{full_hex}:i"]
        if eeprom_restore is not None:
            eeprom_hex = tmp / eeprom_name
            _write_text(eeprom_hex, write_intel_hex(eeprom_restore))
            args += ["-U", f"eeprom:w:{eeprom_hex}:i"]
        return args, full_hex

    def cmd_flash(
        self,
        image_path: str,
        *,
        offset: int | None = None,
        verify: bool = True,
        erase_eeprom: bool = False,
        allow_bootloader_overlap: bool = False,
        manifest_path: str | None = None,
        fmt: str | None = None,
    ) -> Outcome:
        image = load_image(image_path, offset=offset, fmt=fmt)
        if manifest_path:
            self._verify_manifest_against_image(manifest_path, image)

        if self.dry_run:
            # No hardware access in dry-run: assume the stock 4 KiB bootloader region.
            self.check_image_bounds(
                image,
                boot_start=STOCK_BOOT_START,
                boot_size=FLASH_SIZE - STOCK_BOOT_START,
                allow_bootloader=allow_bootloader_overlap,
                action="flash",
                assumed_stock=True,
            )
            tmp = Path(tempfile.mkdtemp(prefix="update16u2-dryrun-"))
            try:
                probe_args, _ = self._probe_args(tmp)
                read_args = self.base_args(keep_ff=True)
                read_args += ["-U", f"flash:r:{tmp / 'current_flash.hex'}:i", "-U", f"eeprom:r:{tmp / 'current_eeprom.hex'}:i"]
                write_args = self.base_args(erase=True)
                write_args += ["-U", f"flash:w:{tmp / 'full_flash.hex'}:i"]
                if not erase_eeprom:
                    write_args += ["-U", f"eeprom:w:{tmp / 'eeprom_restore.hex'}:i"]
                verify_args = self.base_args(keep_ff=True)
                verify_args += ["-U", f"flash:r:{tmp / 'verify_flash.hex'}:i", "-U", f"eeprom:r:{tmp / 'verify_eeprom.hex'}:i"]
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
            commands = [probe_args, read_args, write_args] + ([verify_args] if verify else [])
            note = (
                "[dry-run] flash pre-flight (probe, read current flash/EEPROM, build combined image) is not executed; "
                f"bounds were checked against the stock bootloader region 0x{STOCK_BOOT_START:04X}-0x{FLASH_SIZE - 1:04X} "
                "(BOOTSZ=00, hfuse=0xD9)."
            )
            lines = [note, "[dry-run] 1) probe chip signature and fuses: " + format_command(probe_args),
                     "[dry-run] 2) read current flash + EEPROM (bootloader and EEPROM preservation): " + format_command(read_args),
                     "[dry-run] 3) chip erase + write full flash (app + preserved bootloader)"
                     + (" + restore EEPROM" if not erase_eeprom else " (EEPROM left erased)") + ": " + format_command(write_args)]
            if verify:
                lines.append("[dry-run] 4) read back flash (+ EEPROM) and verify: " + format_command(verify_args))
            data = {
                "ok": True,
                "dry_run": True,
                "image": image.info(),
                "allow_bootloader_overlap": allow_bootloader_overlap,
                "erase_eeprom": erase_eeprom,
                "verify": verify,
                "commands": commands,
                "command_lines": [format_command(c) for c in commands],
                "assumed_stock_boot_start": STOCK_BOOT_START,
            }
            return Outcome(data=data, lines=lines)

        tmp = Path(tempfile.mkdtemp(prefix="update16u2-flash-"))
        try:
            # 1) Probe: signature + fuse-derived bootloader region.
            info = self.probe()
            self.check_image_bounds(
                image,
                boot_start=info.boot_start,
                boot_size=info.boot_size,
                allow_bootloader=allow_bootloader_overlap,
                action="flash",
            )
            # 2) Preserve current bootloader region and EEPROM.
            snapshot_flash, snapshot_eeprom = self._read_flash_eeprom(tmp, "read current flash/EEPROM before flashing")
            full_flash = bytearray(b"\xFF" * FLASH_SIZE)
            preserved_boot = bytes(snapshot_flash[info.boot_start : FLASH_SIZE])
            full_flash[info.boot_start : FLASH_SIZE] = preserved_boot
            image.apply_to(full_flash)
            full_flash_bytes = bytes(full_flash)

            eeprom_restore: bytes | None = None
            if not erase_eeprom and any(b != 0xFF for b in snapshot_eeprom):
                eeprom_restore = snapshot_eeprom

            # 3) Chip erase + write full flash (+ preserved EEPROM) in one avrdude run.
            write_args, full_hex = self._build_flash_command(tmp, full_flash_bytes, eeprom_restore)
            res_write = self._run(write_args)
            parsed_write = self._check_ok(res_write, "flash write")

            runs = [res_write.to_dict()]
            verification: dict[str, Any] = {"performed": False}
            verify_ok = True
            if verify:
                check_flash = self._read_flash(tmp, "verify_flash.hex", "verify flash after writing")
                flash_ok = check_flash == full_flash_bytes
                eeprom_ok = True
                if eeprom_restore is not None:
                    eeprom_read = self._read_eeprom(tmp, "verify_eeprom.hex", "verify EEPROM after writing")
                    eeprom_ok = eeprom_read == eeprom_restore
                verify_ok = flash_ok and eeprom_ok
                verification = {
                    "performed": True,
                    "flash_ok": flash_ok,
                    "eeprom_ok": eeprom_ok,
                    "bootloader_unchanged": check_flash[info.boot_start : FLASH_SIZE] == preserved_boot,
                    "app_matches_image": all(check_flash[a] == v for a, v in image.iter_bytes()),
                    "flash_sha256": sha256_bytes(check_flash),
                    "expected_flash_sha256": sha256_bytes(full_flash_bytes),
                }
                if not verify_ok:
                    raise Update16U2Error(
                        "read-back verification failed after flashing"
                        + ("" if verification["flash_ok"] else ": flash contents differ from the written image")
                        + ("" if verification["eeprom_ok"] else ": EEPROM contents differ from the preserved EEPROM"),
                        kind="verify_failed",
                        details=verification,
                    )

            data = {
                "ok": True,
                "dry_run": False,
                "image": image.info(),
                "chip": _build_state_from_probe(info),
                "allow_bootloader_overlap": allow_bootloader_overlap,
                "erase_eeprom": erase_eeprom,
                "eeprom_preserved": eeprom_restore is not None,
                "preserved_bootloader": {
                    "region_start": info.boot_start,
                    "region_end": FLASH_SIZE,
                    "size": len(preserved_boot),
                    "sha256": sha256_bytes(preserved_boot),
                    "all_erased": all(b == 0xFF for b in preserved_boot),
                },
                "full_flash_sha256": sha256_bytes(full_flash_bytes),
                "write_command": write_args,
                "verification": verification,
                "avrdude_runs": runs,
            }
            flash_written = sum(n for m, n in parsed_write.written if m == "flash")
            flash_verified = sum(n for m, n in parsed_write.verified if m == "flash")
            avr_counts = []
            if flash_written:
                avr_counts.append(f"{flash_written} bytes written")
            if flash_verified:
                avr_counts.append(f"{flash_verified} bytes verified by avrdude")
            lines = [
                f"Chip            : {PART_DESCRIPTION} signature 0x{info.signature_hex}  [OK]",
                f"Fuses           : lfuse=0x{info.lfuse:02X} hfuse=0x{info.hfuse:02X} efuse=0x{info.efuse:02X} "
                f"-> bootloader 0x{info.boot_start:04X}-0x{FLASH_SIZE - 1:04X} ({info.boot_size} bytes), app limit 0x{info.boot_start - 1:04X}",
                f"Image           : {image.path.name} ({image.format}), {image.data_bytes} data bytes, "
                f"addresses 0x{image.min_address:04X}-0x{image.max_address:04X}, sha256 {image.sha256[:16]}...",
                f"Bootloader      : preserved {len(preserved_boot)} bytes from 0x{info.boot_start:04X} (sha256 {sha256_bytes(preserved_boot)[:16]}...)",
                f"Write           : chip erase + full 16 KiB flash write" + (" + EEPROM restore" if eeprom_restore is not None else " (EEPROM left erased)")
                + (" + overlay of image bytes in bootloader region (--allow-bootloader-overlap)" if allow_bootloader_overlap and image.overlaps(info.boot_start, FLASH_SIZE) else ""),
                "avrdude         : exit 0" + (" (" + ", ".join(avr_counts) + ")" if avr_counts else ""),
            ]
            if verify:
                boot_ok_text = (
                    "bootloader region matches preserved bytes + image overlay"
                    if allow_bootloader_overlap and image.overlaps(info.boot_start, FLASH_SIZE)
                    else "bootloader unchanged"
                )
                lines.append(
                    "Read-back check : OK (flash matches, app matches image, " + boot_ok_text + ", "
                    + ("EEPROM matches)" if eeprom_restore is not None else "EEPROM not rewritten)")
                )
            if image.min_address > 0:
                lines.append(
                    f"Warning         : image has no data below 0x{image.min_address:04X}; bytes 0x0000-0x{image.min_address - 1:04X} "
                    f"in the application region are left erased (0xFF). Check that this is intended (reset vector at 0x0000)."
                )
            lines.append("Note            : fuses and lock bits were not modified.")
            return Outcome(data=data, lines=lines)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def _read_eeprom(self, tmp: Path, name: str, action: str) -> bytes:
        eeprom_hex = tmp / name
        args = self.base_args(keep_ff=True)
        args += ["-U", f"eeprom:r:{eeprom_hex}:i"]
        res = self._run(args)
        self._check_ok(res, action)
        return _parse_ihex_file_to_buffer(eeprom_hex, EEPROM_SIZE, "EEPROM read from chip")

    # -- verify ----------------------------------------------------------

    def cmd_verify(self, image_path: str, *, offset: int | None = None, manifest_path: str | None = None, fmt: str | None = None) -> Outcome:
        image = load_image(image_path, offset=offset, fmt=fmt)
        if manifest_path:
            self._verify_manifest_against_image(manifest_path, image)
        if image.max_address >= FLASH_SIZE:
            raise SafetyError(
                f"refusing to verify: image data ends at 0x{image.max_address:04X}, beyond the ATmega16U2 flash end 0x{FLASH_SIZE - 1:04X}",
                kind="image_too_large",
            )
        if self.dry_run:
            tmp = Path(tempfile.mkdtemp(prefix="update16u2-dryrun-"))
            try:
                probe_args, _ = self._probe_args(tmp)
                read_args = self.base_args(keep_ff=True) + ["-U", f"flash:r:{tmp / 'verify_flash.hex'}:i"]
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
            commands = [probe_args, read_args]
            return Outcome(
                data={"ok": True, "dry_run": True, "image": image.info(), "commands": commands, "command_lines": [format_command(c) for c in commands]},
                lines=[f"[dry-run] 1) probe: {format_command(probe_args)}", f"[dry-run] 2) read flash and compare: {format_command(read_args)}"],
            )
        tmp = Path(tempfile.mkdtemp(prefix="update16u2-verify-"))
        try:
            info = self.probe()
            chip_flash = self._read_flash(tmp, "verify_flash.hex", "verify")
            mismatches: list[dict[str, Any]] = []
            compared = 0
            for addr, expected in image.iter_bytes():
                compared += 1
                actual = chip_flash[addr]
                if actual != expected:
                    if len(mismatches) < 20:
                        mismatches.append({"address": addr, "expected": expected, "actual": actual})
            mismatch_count = 0
            if mismatches:
                # Count all mismatches for an accurate report.
                mismatch_count = sum(1 for addr, expected in image.iter_bytes() if chip_flash[addr] != expected)
            ok = mismatch_count == 0
            data = {
                "ok": ok,
                "image": image.info(),
                "chip": _build_state_from_probe(info),
                "bytes_compared": compared,
                "mismatch_count": mismatch_count,
                "mismatches": mismatches,
                "chip_flash_sha256": sha256_bytes(chip_flash),
            }
            lines = [
                f"Image  : {image.path.name} ({image.format}), {compared} bytes at 0x{image.min_address:04X}-0x{image.max_address:04X}, sha256 {image.sha256[:16]}...",
                f"Chip   : {PART_DESCRIPTION} signature 0x{info.signature_hex}  [OK]",
            ]
            if ok:
                lines.append(f"Verify : OK - all {compared} image bytes match the flash contents on the chip.")
                return Outcome(data=data, lines=lines)
            lines.append(f"Verify : MISMATCH - {mismatch_count} of {compared} bytes differ from the chip flash.")
            for mm in mismatches[:10]:
                lines.append(f"  0x{mm['address']:04X}: image 0x{mm['expected']:02X}, chip 0x{mm['actual']:02X}")
            if mismatch_count > len(mismatches[:10]):
                lines.append(f"  ... and {mismatch_count - len(mismatches[:10])} more")
            return Outcome(data=data, lines=lines, exit_code=EXIT_ERROR)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    # -- restore ---------------------------------------------------------

    @staticmethod
    def _load_backup(backup_dir: str) -> tuple[Path, dict[str, Any]]:
        d = Path(backup_dir)
        if not d.exists():
            raise Update16U2Error(f"backup directory not found: {d}")
        manifest_path = d / "manifest.json"
        if not manifest_path.is_file():
            raise SafetyError(f"backup {d} has no manifest.json; refusing to restore from an unverified backup", kind="backup_invalid")
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            raise SafetyError(f"cannot read backup manifest {manifest_path}: {exc}", kind="backup_invalid") from None
        if not isinstance(manifest, dict) or manifest.get("schema") != BACKUP_SCHEMA:
            raise SafetyError(f"{manifest_path}: not a {BACKUP_SCHEMA} manifest", kind="backup_invalid")
        if manifest.get("status") != "ok":
            raise SafetyError(f"backup {d} is marked status={manifest.get('status')!r}; refusing to restore from a failed backup", kind="backup_invalid")
        stored = manifest.get("manifest_sha256")
        if not isinstance(stored, str) or len(stored) != 64:
            raise SafetyError(f"backup {manifest_path} has no valid manifest_sha256; refusing to restore from an unverified backup", kind="backup_invalid")
        computed = manifest_checksum(manifest)
        if computed != stored:
            raise SafetyError(
                f"backup manifest integrity check FAILED for {manifest_path}: manifest_sha256 {stored} does not match "
                f"computed {computed}; the manifest was modified or corrupted",
                kind="backup_tampered",
                details={"stored": stored, "computed": computed},
            )
        target = manifest.get("target") or {}
        if target.get("part") != PART_ID or target.get("signature") != SIGNATURE_HEX:
            raise SafetyError(
                f"backup target mismatch: manifest says part={target.get('part')!r} signature={target.get('signature')!r}, "
                f"expected {PART_ID}/{SIGNATURE_HEX}",
                kind="backup_invalid",
            )
        files = manifest.get("files")
        if not isinstance(files, dict):
            raise SafetyError(f"{manifest_path}: missing file hash table", kind="backup_invalid")
        for required in ("flash.hex", "eeprom.hex"):
            entry = files.get(required)
            if not isinstance(entry, dict) or not isinstance(entry.get("sha256"), str):
                raise SafetyError(f"{manifest_path}: missing {required} hash entry", kind="backup_invalid")
            fp = d / required
            if not fp.is_file():
                raise SafetyError(f"backup file missing: {fp}", kind="backup_invalid")
            actual_sha = sha256_file(fp)
            if actual_sha != entry["sha256"]:
                raise SafetyError(
                    f"backup integrity check failed for {required}: sha256 {actual_sha} does not match manifest {entry['sha256']}; "
                    f"the backup was modified or corrupted",
                    kind="backup_tampered",
                    details={"file": required, "expected": entry["sha256"], "actual": actual_sha},
                )
            if isinstance(entry.get("size"), int) and fp.stat().st_size != entry["size"]:
                raise SafetyError(f"backup integrity check failed for {required}: size differs from manifest", kind="backup_tampered")
        return d, manifest

    def cmd_restore(
        self,
        backup_dir: str,
        *,
        fuses: bool = False,
        yes: bool = False,
        eeprom: bool = True,
        verify: bool = True,
    ) -> Outcome:
        d, manifest = self._load_backup(backup_dir)
        flash_hex = d / "flash.hex"
        eeprom_hex = d / "eeprom.hex"
        flash_text = flash_hex.read_text(encoding="ascii")
        flash_img = parse_intel_hex(flash_text, source="flash.hex")
        if flash_img.data_bytes == 0:
            raise SafetyError("backup flash.hex contains no data", kind="backup_invalid")
        if flash_img.max_address is not None and flash_img.max_address >= FLASH_SIZE:
            raise SafetyError(
                f"backup flash data extends to 0x{flash_img.max_address:04X}, beyond {FLASH_SIZE} bytes; refusing to restore",
                kind="backup_invalid",
            )
        eeprom_img = parse_intel_hex(eeprom_hex.read_text(encoding="ascii"), source="eeprom.hex")
        if eeprom_img.max_address is not None and eeprom_img.max_address >= EEPROM_SIZE:
            raise SafetyError("backup eeprom.hex is larger than 512 bytes; refusing to restore", kind="backup_invalid")
        backup_flash = _ihex_to_buffer(flash_img, FLASH_SIZE, "flash.hex")
        backup_eeprom = _ihex_to_buffer(eeprom_img, EEPROM_SIZE, "eeprom.hex")
        bfuses = manifest.get("fuses") or {}
        try:
            lfuse, hfuse, efuse = int(bfuses["lfuse"]), int(bfuses["hfuse"]), int(bfuses["efuse"])
        except (KeyError, TypeError, ValueError):
            raise SafetyError("backup manifest has no valid fuse values; refusing to restore", kind="backup_invalid") from None

        if fuses and not yes and not self.dry_run:
            raise SafetyError(
                "restore --fuses would write fuse bytes; re-run with --yes to confirm (fuses are never changed without --yes)",
                kind="confirmation_required",
            )

        if self.dry_run:
            tmp = Path(tempfile.mkdtemp(prefix="update16u2-dryrun-"))
            try:
                probe_args, _ = self._probe_args(tmp)
                write_args = self.base_args(erase=True) + ["-U", f"flash:w:{flash_hex}:i"]
                if eeprom:
                    write_args += ["-U", f"eeprom:w:{eeprom_hex}:i"]
                cmd_list = [probe_args, write_args]
                if fuses:
                    cmd_list.append(self.base_args() + _fuse_write_ops({"lfuse": lfuse, "hfuse": hfuse, "efuse": efuse}))
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
            return Outcome(
                data={"ok": True, "dry_run": True, "backup": str(d), "commands": cmd_list, "command_lines": [format_command(c) for c in cmd_list]},
                lines=[f"[dry-run] {format_command(c)}" for c in cmd_list],
            )

        tmp = Path(tempfile.mkdtemp(prefix="update16u2-restore-"))
        try:
            info = self.probe()
            # Validate backup fuse values before any write when --fuses is used,
            # so a refused fuse restore does not happen after flash/EEPROM writes.
            if fuses:
                validation = validate_fuses(lfuse, hfuse, efuse, current_hfuse=info.hfuse)
                raise_for_fuse_validation(validation, allow_risky=True)
            # Write flash + EEPROM from the backup using a chip erase.
            write_args = self.base_args(erase=True)
            write_args += ["-U", f"flash:w:{flash_hex}:i"]
            if eeprom:
                write_args += ["-U", f"eeprom:w:{eeprom_hex}:i"]
            res = self._run(write_args)
            self._check_ok(res, "restore flash/EEPROM")
            runs = [res.to_dict()]

            verification: dict[str, Any] = {"performed": False}
            if verify:
                check_flash = self._read_flash(tmp, "restored_flash.hex", "verify restored flash")
                flash_ok = check_flash == backup_flash
                eeprom_ok = True
                if eeprom:
                    check_ee = self._read_eeprom(tmp, "restored_eeprom.hex", "verify restored EEPROM")
                    eeprom_ok = check_ee == backup_eeprom
                verification = {"performed": True, "flash_ok": flash_ok, "eeprom_ok": eeprom_ok}
                if not (flash_ok and eeprom_ok):
                    raise Update16U2Error(
                        "read-back verification failed after restore"
                        + ("" if flash_ok else ": flash differs from backup")
                        + ("" if eeprom_ok else ": EEPROM differs from backup"),
                        kind="verify_failed",
                        details=verification,
                    )

            fuse_report: dict[str, Any] | None = None
            if fuses:
                # Restore the fuse bytes recorded in the backup (validated above).
                changed = {}
                if lfuse != info.lfuse:
                    changed["lfuse"] = lfuse
                if hfuse != info.hfuse:
                    changed["hfuse"] = hfuse
                if efuse != info.efuse:
                    changed["efuse"] = efuse
                fuse_cmd = self.base_args() + _fuse_write_ops(changed)
                if changed:
                    res_f = self._run(fuse_cmd)
                    self._check_ok(res_f, "restore fuses")
                    runs.append(res_f.to_dict())
                    after = self.probe()
                    if (after.lfuse, after.hfuse, after.efuse) != (lfuse, hfuse, efuse):
                        raise Update16U2Error(
                            f"fuse read-back mismatch after restore: read lfuse=0x{after.lfuse:02X} hfuse=0x{after.hfuse:02X} "
                            f"efuse=0x{after.efuse:02X}, backup has lfuse=0x{lfuse:02X} hfuse=0x{hfuse:02X} efuse=0x{efuse:02X}",
                            kind="verify_failed",
                        )
                fuse_report = {
                    "requested": {"lfuse": lfuse, "hfuse": hfuse, "efuse": efuse},
                    "before": {"lfuse": info.lfuse, "hfuse": info.hfuse, "efuse": info.efuse},
                    "changed": changed,
                    "written": bool(changed),
                }
            data = {
                "ok": True,
                "dry_run": False,
                "backup": str(d),
                "chip": _build_state_from_probe(info),
                "flash_sha256": sha256_bytes(backup_flash),
                "eeprom_sha256": sha256_bytes(backup_eeprom),
                "eeprom_restored": bool(eeprom),
                "verification": verification,
                "fuses": fuse_report,
                "avrdude_runs": runs,
            }
            lines = [
                f"Backup        : {d} (manifest integrity OK, sha256 verified)",
                f"Chip          : {PART_DESCRIPTION} signature 0x{info.signature_hex}  [OK]",
                "Restore       : chip erase + full 16 KiB flash write" + (" + EEPROM write" if eeprom else " (EEPROM not restored)"),
                f"Flash sha256  : {sha256_bytes(backup_flash)}",
            ]
            if verify:
                lines.append("Read-back     : OK" + (" (flash + EEPROM match the backup)" if eeprom else " (flash matches the backup)"))
            if fuse_report is not None:
                if fuse_report["written"]:
                    lines.append(
                        "Fuses         : restored to backup values "
                        + ", ".join(f"{k}=0x{v:02X}" for k, v in fuse_report["requested"].items())
                        + " (read-back OK)"
                    )
                else:
                    lines.append("Fuses         : already identical to the backup fuses; nothing written")
            else:
                if (info.lfuse, info.hfuse, info.efuse) != (lfuse, hfuse, efuse):
                    lines.append(
                        f"Fuses         : current 0x{info.lfuse:02X}/0x{info.hfuse:02X}/0x{info.efuse:02X} differ from backup "
                        f"0x{lfuse:02X}/0x{hfuse:02X}/0x{efuse:02X}; NOT modified (use --fuses --yes to restore fuses too)"
                    )
                else:
                    lines.append("Fuses         : unchanged (match backup)")
            return Outcome(data=data, lines=lines)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    # -- erase -----------------------------------------------------------

    def cmd_erase(self, *, yes: bool = False, verify: bool = True) -> Outcome:
        args = self.base_args(erase=True)
        if self.dry_run:
            return Outcome(
                data={"ok": True, "dry_run": True, "commands": [args], "command_lines": [format_command(args)]},
                lines=[f"[dry-run] {format_command(args)}", "[dry-run] chip erase wipes flash (including the bootloader) and, unless EESAVE is programmed, EEPROM; fuses are unchanged."],
            )
        if not yes:
            raise SafetyError(
                "erase performs a full chip erase (flash including the bootloader, and EEPROM unless EESAVE is programmed); "
                "re-run with --yes to confirm",
                kind="confirmation_required",
            )
        info = self.probe()
        res = self._run(args)
        parsed = self._check_ok(res, "erase")
        runs = [res.to_dict()]
        verification: dict[str, Any] = {"performed": False}
        if verify:
            tmp = Path(tempfile.mkdtemp(prefix="update16u2-erase-"))
            try:
                blank = self._read_flash(tmp, "blank_flash.hex", "verify blank flash after erase")
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
            blank_ok = all(b == 0xFF for b in blank)
            verification = {"performed": True, "flash_blank": blank_ok}
            if not blank_ok:
                raise Update16U2Error("erase read-back verification failed: flash is not blank", kind="verify_failed", details=verification)
        data = {
            "ok": True,
            "dry_run": False,
            "chip": _build_state_from_probe(info),
            "eeprom_note": "chip erase clears EEPROM unless EESAVE (hfuse bit 3) is programmed (0)",
            "verification": verification,
            "avrdude_runs": runs,
        }
        lines = [
            f"Chip    : {PART_DESCRIPTION} signature 0x{info.signature_hex}  [OK]",
            "Erase   : chip erase command completed (flash and, unless EESAVE is programmed, EEPROM are erased; fuses unchanged)",
        ]
        if verify:
            lines.append("Read-back: OK (flash reads back all 0xFF / blank)")
        lines.append("Warning : the DFU bootloader in the boot section was erased unless the backup is restored afterwards.")
        return Outcome(data=data, lines=lines)

    # -- fuses -----------------------------------------------------------

    def cmd_fuses(
        self,
        *,
        set_fuses: bool = False,
        lfuse: int | None = None,
        hfuse: int | None = None,
        efuse: int | None = None,
        yes: bool = False,
        allow_risky: bool = False,
    ) -> Outcome:
        requested = {k: v for k, v in (("lfuse", lfuse), ("hfuse", hfuse), ("efuse", efuse)) if v is not None}
        if (lfuse is not None or hfuse is not None or efuse is not None) and not set_fuses:
            raise UsageError("--lfuse/--hfuse/--efuse only take effect together with --set-fuses; fuses are read-only by default")
        if self.dry_run and not set_fuses:
            if requested:
                raise UsageError("--lfuse/--hfuse/--efuse only take effect together with --set-fuses; fuses are read-only by default")
            tmp = Path(tempfile.mkdtemp(prefix="update16u2-dryrun-"))
            try:
                probe_args, _ = self._probe_args(tmp)
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
            cmd = format_command(probe_args)
            return Outcome(
                data={"ok": True, "dry_run": True, "mode": "read-only", "commands": [probe_args], "command_lines": [cmd], "fuses_modified": False},
                lines=[f"[dry-run] read fuses (read-only): {cmd}"],
            )
        if self.dry_run and set_fuses:
            if not requested:
                raise UsageError("--set-fuses requires at least one of --lfuse, --hfuse, --efuse")
            # Fuse write args do not depend on current fuses (except validation).
            tmp = Path(tempfile.mkdtemp(prefix="update16u2-dryrun-"))
            try:
                probe_args, _ = self._probe_args(tmp)
            finally:
                shutil.rmtree(tmp, ignore_errors=True)
            # Assume stock fuses for validation in dry-run; report that assumption.
            base = {"lfuse": STOCK_ARDUINO_LFUSE_VALUES[0], "hfuse": STOCK_ARDUINO_HFUSE, "efuse": STOCK_ARDUINO_EFUSE}
            merged = dict(base)
            merged.update(requested)
            validation = validate_fuses(merged["lfuse"], merged["hfuse"], merged["efuse"], current_hfuse=base["hfuse"])
            raise_for_fuse_validation(validation, allow_risky=allow_risky)
            write_args = self.base_args() + _fuse_write_ops(requested)
            commands = [probe_args, write_args]
            lines = [
                "[dry-run] fuse write requires ALL of: --set-fuses, explicit values, --yes (and --allow-risky-fuses for risky values).",
                f"[dry-run] 1) read current fuses: {format_command(probe_args)}",
                f"[dry-run] 2) write fuses: {format_command(write_args)}",
                "[dry-run] Validation above assumed stock current fuses lfuse=0xEF hfuse=0xD9 efuse=0xF4; the real run reads the chip first.",
            ]
            for w in validation.warnings:
                lines.append(f"[dry-run] warning: {w}")
            return Outcome(
                data={"ok": True, "dry_run": True, "requested": requested, "commands": commands, "command_lines": [format_command(c) for c in commands], "validation": dataclasses.asdict(validation)},
                lines=lines,
            )
        if not set_fuses:
            info = self.probe()
            decoded = decode_fuses(info.lfuse, info.hfuse, info.efuse)
            data = {
                "ok": True,
                "mode": "read-only",
                "chip": _build_state_from_probe(info),
                "decoded": decoded,
                "fuses_modified": False,
                "note": "fuses are read-only unless --set-fuses (plus --yes) is given",
            }
            lines = [
                f"Chip   : {PART_DESCRIPTION} signature 0x{info.signature_hex}  [OK]",
                f"Fuses  : lfuse=0x{info.lfuse:02X}  hfuse=0x{info.hfuse:02X}  efuse=0x{info.efuse:02X}"
                + (f"  lock=0x{info.lock:02X}" if info.lock is not None else ""),
            ]
            lines += describe_fuses(info.lfuse, info.hfuse, info.efuse, info.lock)
            lines.append(f"Region : app 0x0000-0x{info.boot_start - 1:04X} ({info.app_size} bytes), bootloader 0x{info.boot_start:04X}-0x{FLASH_SIZE - 1:04X} ({info.boot_size} bytes)")
            lines.append("Fuses were NOT modified (read-only). Writing requires --set-fuses, values and --yes.")
            return Outcome(data=data, lines=lines)

        # Explicit fuse write path.
        if not requested:
            raise UsageError("--set-fuses requires at least one of --lfuse, --hfuse, --efuse")
        if not yes:
            raise SafetyError(
                "refusing to write fuse bytes without --yes: fuse changes are persistent and a wrong value can lock out ISP "
                "(SPIEN/RSTDISBL/DWEN); re-run with --set-fuses --yes once you have verified the values",
                kind="confirmation_required",
            )
        info = self.probe()
        target = {"lfuse": info.lfuse, "hfuse": info.hfuse, "efuse": info.efuse}
        target.update(requested)
        validation = validate_fuses(target["lfuse"], target["hfuse"], target["efuse"], current_hfuse=info.hfuse)
        raise_for_fuse_validation(validation, allow_risky=allow_risky)
        write_args = self.base_args() + _fuse_write_ops(requested)
        res = self._run(write_args)
        self._check_ok(res, "fuse write")
        runs = [res.to_dict()]
        after = self.probe()
        mismatch = [k for k in requested if getattr(after, k) != requested[k]]
        if mismatch:
            raise Update16U2Error(
                "fuse read-back mismatch after writing "
                + ", ".join(f"{k}: wrote 0x{requested[k]:02X} read 0x{getattr(after, k):02X}" for k in mismatch),
                kind="verify_failed",
            )
        data = {
            "ok": True,
            "mode": "write",
            "fuses_modified": True,
            "requested": requested,
            "before": {"lfuse": info.lfuse, "hfuse": info.hfuse, "efuse": info.efuse},
            "after": {"lfuse": after.lfuse, "hfuse": after.hfuse, "efuse": after.efuse},
            "validation": dataclasses.asdict(validation),
            "chip_before": _build_state_from_probe(info),
            "chip_after": _build_state_from_probe(after),
            "write_command": write_args,
            "avrdude_runs": runs,
        }
        lines = [
            "WARNING: fuse bytes are being changed explicitly (--set-fuses --yes).",
            f"Before : lfuse=0x{info.lfuse:02X} hfuse=0x{info.hfuse:02X} efuse=0x{info.efuse:02X} "
            f"(boot 0x{info.boot_start:04X}-0x{FLASH_SIZE - 1:04X}, app limit 0x{info.boot_start - 1:04X})",
            f"After  : lfuse=0x{after.lfuse:02X} hfuse=0x{after.hfuse:02X} efuse=0x{after.efuse:02X} "
            f"(boot 0x{after.boot_start:04X}-0x{FLASH_SIZE - 1:04X}, app limit 0x{after.boot_start - 1:04X})  [read-back OK]",
        ]
        for w in validation.warnings:
            lines.append(f"Warning: {w}")
        for r in validation.risky:
            lines.append(f"Accepted risk (--allow-risky-fuses): {r}")
        lines += describe_fuses(after.lfuse, after.hfuse, after.efuse, after.lock)
        return Outcome(data=data, lines=lines)

    # -- manifest --------------------------------------------------------

    def cmd_manifest_build(
        self,
        image_path: str,
        *,
        output: str | None = None,
        offset: int | None = None,
        version: str | None = None,
        notes: str | None = None,
        allow_bootloader_overlap: bool = False,
        fmt: str | None = None,
    ) -> Outcome:
        image = load_image(image_path, offset=offset, fmt=fmt)
        self.check_image_bounds(
            image,
            boot_start=STOCK_BOOT_START,
            boot_size=FLASH_SIZE - STOCK_BOOT_START,
            allow_bootloader=allow_bootloader_overlap,
            action="include in a manifest",
            assumed_stock=True,
        )
        git_desc = git_describe(self.repo_root, self.git_runner)
        out_path = Path(output) if output else image.path.with_suffix(".manifest.json")
        # Reference the image relative to the manifest so that verify works
        # even when -o points to another directory.
        try:
            image_ref = os.path.relpath(image.path.resolve(), out_path.parent.resolve())
        except ValueError:  # different drive on Windows
            image_ref = str(image.path.resolve())
        manifest = make_manifest(
            image,
            version=version,
            notes=notes,
            git_describe_value=git_desc,
            allow_bootloader_overlap=allow_bootloader_overlap,
            image_file=image_ref,
        )
        if self.dry_run:
            return Outcome(
                data={"ok": True, "dry_run": True, "manifest": manifest, "output": str(out_path)},
                lines=[f"[dry-run] would write manifest to {out_path}", json.dumps(manifest, indent=2)],
            )
        _write_text(out_path, json.dumps(manifest, indent=2) + "\n")
        data = {"ok": True, "dry_run": False, "manifest": manifest, "output": str(out_path), "manifest_sha256": manifest["manifest_sha256"]}
        lines = [
            f"Manifest written: {out_path}",
            f"Image           : {image.path.name} ({image.format}), {image.data_bytes} data bytes, "
            f"0x{image.min_address:04X}-0x{image.max_address:04X}, sha256 {image.sha256}",
            f"Target          : {PART_DESCRIPTION} ({PART_ID}), signature 0x{SIGNATURE_HEX}, flash {FLASH_SIZE} bytes",
            f"Version         : {manifest['project']['version']} (git describe: {manifest['project']['git_describe']})",
            f"Manifest sha256 : {manifest['manifest_sha256']}",
        ]
        return Outcome(data=data, lines=lines)

    def cmd_manifest_verify(self, manifest_path: str, *, image_path: str | None = None) -> Outcome:
        result = verify_manifest(manifest_path, image_path=image_path, git_runner=self.git_runner)
        data = {"ok": True, **result}
        lines = [
            f"Manifest  : {manifest_path}  [integrity OK]",
            f"Image     : {result['image']['path']}  sha256 matches ({result['image']['sha256']})",
            f"Target    : {result['manifest']['target']['description']} ({result['manifest']['target']['part']}), "
            f"signature 0x{result['manifest']['target']['signature']}",
        ]
        return Outcome(data=data, lines=lines)

    # -- DFU -------------------------------------------------------------

    def _dfu_path(self) -> str | None:
        name = self.dfu_programmer
        p = Path(name)
        if (p.is_absolute() or os.sep in name or (os.altsep and os.altsep in name)) and p.exists():
            return str(p)
        return self.which(name)

    def _dfu_missing_message(self) -> str:
        return (
            f"'{self.dfu_programmer}' was not found on PATH. DFU flashing needs dfu-programmer (or Atmel FLIP on Windows); "
            "the AVRISP mkII + ICSP1 path (probe/backup/flash/verify/restore) does not need it. "
            "Install: download a dfu-programmer release for Windows/Linux/macOS from "
            "https://github.com/dfu-programmer/dfu-programmer/releases (or install your distribution's dfu-programmer "
            "package), or use Atmel/Microchip FLIP (Windows GUI) to erase/flash/reset the ATmega16U2 DFU device "
            f"({DFU_VID:04x}:{DFU_PID:04x}). On Windows dfu-programmer uses WinUSB; if the DFU device is not found, "
            "install a libusb/WinUSB driver for 03eb:2fef with Zadig."
        )

    def _usb_dfu_probe(self) -> tuple[bool | None, str]:
        if self._usb_probe is not None:
            return self._usb_probe(self)
        return probe_dfu_usb(self.runner)

    def cmd_dfu_detect(self) -> Outcome:
        path = self._dfu_path()
        if path is None:
            raise ToolMissingError(self._dfu_missing_message(), details={"tool": self.dfu_programmer, "vid": f"{DFU_VID:04x}", "pid": f"{DFU_PID:04x}"})
        calls: list[dict[str, Any]] = []
        r_ver = self.runner.run([path, "--version"], timeout=15.0)
        calls.append(r_ver.to_dict())
        version_text = (r_ver.stdout + "\n" + r_ver.stderr).strip()
        version_line = next((ln.strip() for ln in version_text.splitlines() if ln.strip()), "")
        r_targets = self.runner.run([path, "--targets"], timeout=15.0)
        calls.append(r_targets.to_dict())
        targets_text = (r_targets.stdout + "\n" + r_targets.stderr).lower()
        if r_targets.returncode not in (0, None) or not targets_text.strip():
            raise Update16U2Error(
                f"dfu-programmer was found at {path} but '--targets' failed (exit {r_targets.returncode}); output: {_tail(r_targets.stderr or r_targets.stdout, 500)}",
                kind="dfu_programmer_error",
                details={"path": path, "calls": calls},
            )
        supported = DFU_TARGET in targets_text
        usb_present, usb_detail = self._usb_dfu_probe()
        data = {
            "ok": bool(supported),
            "tool": {"name": self.dfu_programmer, "path": path, "version": version_line, "target_supported": supported},
            "dfu_device": {"vid": f"0x{DFU_VID:04x}", "pid": f"0x{DFU_PID:04x}", "target": DFU_TARGET, "present": usb_present, "detail": usb_detail},
            "calls": calls,
        }
        lines = [
            f"dfu-programmer : {path}",
            f"Version        : {version_line or '(no version output)'}",
            f"Target {DFU_TARGET}: {'supported' if supported else 'NOT listed by --targets'}",
            f"DFU device {DFU_VID:04x}:{DFU_PID:04x}: "
            + ("present" if usb_present is True else "not detected" if usb_present is False else "unknown")
            + (f" ({usb_detail})" if usb_detail else ""),
        ]
        if not supported:
            lines.append("dfu-programmer is installed but does not list atmega16u2; update to a newer release.")
            return Outcome(data=data, lines=lines, exit_code=EXIT_ERROR)
        if usb_present is False:
            lines.append(
                "To enter DFU mode on a Mega 2560 R3: keep USB connected, briefly short ICSP1 pin 5 (RESET, 16U2) to "
                "ICSP1 pin 6 (GND), then release. The board should enumerate as 03eb:2fef 'ATmega16U2 DFU'."
            )
        return Outcome(data=data, lines=lines)

    def cmd_dfu_flash(
        self,
        image_path: str,
        *,
        offset: int | None = None,
        manifest_path: str | None = None,
        allow_bootloader_overlap: bool = False,
        no_reset: bool = False,
        fmt: str | None = None,
    ) -> Outcome:
        image = load_image(image_path, offset=offset, fmt=fmt)
        if manifest_path:
            self._verify_manifest_against_image(manifest_path, image)
        # The ATmega16U2 DFU bootloader occupies the top 4 KiB (0x3000-0x3FFF),
        # matching dfu-programmer's atmega16u2 table (BootSz 0x1000, top).
        self.check_image_bounds(
            image,
            boot_start=STOCK_BOOT_START,
            boot_size=FLASH_SIZE - STOCK_BOOT_START,
            allow_bootloader=allow_bootloader_overlap,
            action="DFU-flash",
            assumed_stock=True,
        )
        resolved = self._dfu_path()
        if resolved is None and not self.dry_run:
            raise ToolMissingError(self._dfu_missing_message(), details={"tool": self.dfu_programmer, "image": image.info()})
        path = resolved or self.dfu_programmer
        tmp = Path(tempfile.mkdtemp(prefix="update16u2-dfu-"))
        try:
            hex_path = tmp / (image.path.stem + ".hex")
            _write_text(hex_path, image.to_intel_hex())
            erase_cmd = [path, DFU_TARGET, "erase"]
            flash_cmd = [path, DFU_TARGET, "flash"]
            if allow_bootloader_overlap:
                flash_cmd.append("--suppress-bootloader-mem")
            flash_cmd.append(str(hex_path))
            reset_cmd = [path, DFU_TARGET, "reset"]
            commands = [erase_cmd, flash_cmd] + ([] if no_reset else [reset_cmd])
            if self.dry_run:
                lines = [f"[dry-run] {format_command(c)}" for c in commands]
                if resolved is None:
                    lines.append(
                        f"[dry-run] note: '{self.dfu_programmer}' is not installed on PATH; the real run would exit with code 4 "
                        "and print installation guidance."
                    )
                return Outcome(
                    data={"ok": True, "dry_run": True, "image": image.info(), "dfu_tool_found": resolved is not None, "commands": commands, "command_lines": [format_command(c) for c in commands]},
                    lines=lines,
                )
            calls: list[dict[str, Any]] = []
            for c in commands:
                res = self.runner.run(c, timeout=self.cfg.timeout)
                calls.append(res.to_dict())
                parsed = parse_avrdude_output(res.stdout + "\n" + res.stderr)
                if not res.ok:
                    if res.error == "not_found":
                        raise ToolMissingError(self._dfu_missing_message(), details={"calls": calls})
                    if res.timed_out:
                        raise TimeoutError16U2(f"dfu-programmer timed out: {format_command(c)}", details={"calls": calls})
                    text = (res.stdout + "\n" + res.stderr).lower()
                    if "no device" in text or "could not find" in text or "not found" in text or "no such device" in text:
                        raise Update16U2Error(
                            "dfu-programmer could not find the ATmega16U2 in DFU mode (03eb:2fef): put the board into DFU mode "
                            "by briefly shorting ICSP1 pin 5 (RESET) to pin 6 (GND) with USB connected, check the USB driver "
                            "(WinUSB/libusb) and re-run dfu-detect",
                            kind="dfu_device_not_found",
                            details={"calls": calls},
                        )
                    raise Update16U2Error(
                        f"dfu-programmer failed (exit {res.returncode}) during '{' '.join(c[1:3])}': {_tail(res.stderr or res.stdout, 600)}",
                        kind="dfu_programmer_error",
                        details={"calls": calls},
                    )
            data = {
                "ok": True,
                "dry_run": False,
                "image": image.info(),
                "allow_bootloader_overlap": allow_bootloader_overlap,
                "commands": commands,
                "calls": calls,
            }
            lines = [
                f"DFU target : {DFU_TARGET} ({DFU_VID:04x}:{DFU_PID:04x}) via {path}",
                f"Image      : {image.path.name} ({image.format}), {image.data_bytes} data bytes at 0x{image.min_address:04X}-0x{image.max_address:04X}",
            ]
            for c, r in zip(commands, calls):
                lines.append(f"Ran        : {format_command(c)}  -> exit {r['returncode']}")
            lines.append("Done. If the board does not re-enumerate, unplug and replug the USB cable.")
            return Outcome(data=data, lines=lines)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    # -- recover ---------------------------------------------------------

    def _self_cmd(self, *args: str) -> list[str]:
        common: list[str] = []
        if self.cfg.programmer != DEFAULT_PROGRAMMER:
            common += ["--programmer", self.cfg.programmer]
        if self.cfg.port != DEFAULT_PORT:
            common += ["--port", self.cfg.port]
        if self.cfg.bitclock not in (None, ""):
            common += ["-B", str(self.cfg.bitclock)]
        if self.cfg.conf:
            common += ["--conf", self.cfg.conf]
        if self.cfg.executable != DEFAULT_AVRDUDE:
            common += ["--avrdude", self.cfg.executable]
        return [sys.executable, str(Path(__file__).resolve()), *args, *common]

    def cmd_recover(self, *, backup: str | None = None, image: str | None = None, stock_hex: str | None = None) -> Outcome:
        backup_placeholder = backup or "backups\\16u2-backup-YYYYMMDD-HHMMSS"
        stock_placeholder = stock_hex or "Arduino-COMBINED-dfu-usbserial-atmega16u2-Mega2560-Rev3.hex"
        image_placeholder = image or "firmware.hex"
        slow_common = list(self._self_cmd("probe"))
        # replace bitclock in the slow probe command
        try:
            bi = slow_common.index("-B")
            slow_common[bi + 1] = "8"
        except ValueError:
            slow_common += ["-B", "8"]
        steps: list[dict[str, Any]] = [
            {
                "title": "1. Bench check (16U2 ISP wiring and power)",
                "notes": (
                    "Connect the AVRISP mkII 6-pin cable to ICSP1 (the 2x3 header next to the USB-B connector), not the "
                    "ATmega2560 ICSP header. Pin 1 (CIPO/MISO) is marked by the red stripe on the AVRISP mkII cable and "
                    "must match pin 1 of ICSP1: 1=CIPO, 2=+5V, 3=SCK, 4=COPI, 5=RESET, 6=GND. Power the board through its "
                    "USB cable (the AVRISP mkII senses VCC but does not supply power); the mkII LED should be green. "
                    "Do not short ICSP1 RESET to GND while the programmer is connected."
                ),
                "commands": [],
            },
            {
                "title": "2. Probe the chip (read-only)",
                "notes": "Expect signature 0x1e9489 (ATmega16U2). If this fails, see step 3 before touching anything.",
                "commands": [self._self_cmd("probe")],
            },
            {
                "title": "3. If the probe fails: power, wiring, clock",
                "notes": (
                    "Check target power (USB cable), cable orientation (pin 1), and try a slower ISP clock. A wrong clock "
                    "fuse (e.g. CKDIV8 programmed) is still accessible at a slow bitclock. If avrdude reports "
                    "'did not find any USB device', it is the programmer/driver, not the target. If the chip does not "
                    "answer even at -B 8, fuses SPIEN/RSTDISBL/DWEN may have been changed: the AVRISP mkII cannot "
                    "recover that (it cannot do HVPP/12V); use a parallel/HVPP programmer or replace the 16U2."
                ),
                "commands": [slow_common],
            },
            {
                "title": "4. Restore the stock backup over ISP (keeps fuses untouched)",
                "notes": (
                    f"Use the backup directory created by 'backup'. This writes the full 16 KiB flash (application + DFU "
                    f"bootloader) and the 512 B EEPROM from the backup. Fuses are only restored if they differ and you add "
                    f"--fuses --yes."
                ),
                "commands": [self._self_cmd("restore", backup_placeholder)],
            },
            {
                "title": "5. Or re-flash the stock combined firmware over ISP",
                "notes": (
                    "Alternative if the backup directory is lost: the official Arduino combined app+bootloader hex "
                    "(covers 0x0000-0x0FC1 and 0x3000-0x3D33). Because it includes the bootloader it needs "
                    "--allow-bootloader-overlap. After this, USB should enumerate as an Arduino serial port again."
                ),
                "commands": [self._self_cmd("flash", stock_placeholder, "--allow-bootloader-overlap")],
            },
            {
                "title": "6. DFU recovery path (only if the DFU bootloader still responds)",
                "notes": (
                    "With USB connected, briefly short ICSP1 pin 5 (RESET) to pin 6 (GND) and release; the 16U2 should "
                    "re-enumerate as 03eb:2fef 'ATmega16U2 DFU'. This path needs dfu-programmer (or FLIP); it cannot "
                    "change fuses and cannot repair a wiped DFU bootloader (use ISP steps 4/5 for that)."
                ),
                "commands": [
                    self._self_cmd("dfu-detect"),
                    self._self_cmd("dfu-flash", stock_placeholder, "--allow-bootloader-overlap"),
                ],
            },
            {
                "title": "7. Flash a custom application image over ISP (bootloader/EEPROM preserved)",
                "notes": "Only if steps 1-2 succeed and you intentionally want the custom firmware back.",
                "commands": [self._self_cmd("flash", image_placeholder), self._self_cmd("verify", image_placeholder)],
            },
            {
                "title": "8. Final check",
                "notes": (
                    "Unplug and replug USB. The board should enumerate with the custom CDC identity after a custom "
                    "flash, or as an Arduino serial port after stock restore. If you had to change fuses, re-run "
                    "'fuses' and confirm lfuse/hfuse/efuse match the backup."
                ),
                "commands": [self._self_cmd("probe"), self._self_cmd("fuses")],
            },
        ]
        data = {"ok": True, "steps": steps}
        lines: list[str] = ["ATmega16U2 recovery runbook (exact commands for the current options)", ""]
        for st in steps:
            lines.append(st["title"])
            if st["notes"]:
                lines.append("  " + st["notes"])
            for c in st["commands"]:
                lines.append("  $ " + format_command(c))
            lines.append("")
        lines.append("Hardware facts behind this runbook: see docs/updating-16u2.md (sources and pending bench checks).")
        return Outcome(data=data, lines=lines)

    # -- self-test -------------------------------------------------------

    def cmd_self_test(self) -> Outcome:
        results = run_self_test()
        failed = [r for r in results if not r[1]]
        data = {
            "ok": not failed,
            "passed": len(results) - len(failed),
            "failed": len(failed),
            "tests": [{"name": n, "ok": ok, "detail": d} for n, ok, d in results],
        }
        lines = [f"self-test (hardware-free, simulated avrdude): {len(results) - len(failed)}/{len(results)} passed"]
        for name, ok, detail in results:
            lines.append(f"  [{'PASS' if ok else 'FAIL'}] {name}" + (f" - {detail}" if detail and not ok else ""))
        return Outcome(data=data, lines=lines, exit_code=EXIT_OK if not failed else EXIT_ERROR)


# ---------------------------------------------------------------------------
# Helper functions used by Tool
# ---------------------------------------------------------------------------


def _ihex_to_buffer(img: HexImage, size: int, what: str) -> bytes:
    buf = bytearray(b"\xFF" * size)
    try:
        img.apply_to(buf)
    except SafetyError:
        raise SafetyError(
            f"{what}: data extends beyond the {size}-byte memory (max address 0x{(img.max_address or 0):04X})",
            kind="image_too_large",
        ) from None
    return bytes(buf)


def _parse_ihex_file_to_buffer(path: Path, size: int, what: str) -> bytes:
    if not path.exists():
        raise AvrdudeError(f"avrdude did not create {path.name} while reading {what}")
    text = path.read_text(encoding="ascii", errors="strict")
    img = parse_intel_hex(text, source=path.name)
    return _ihex_to_buffer(img, size, what)


def _fuse_write_ops(values: Mapping[str, int]) -> list[str]:
    ops: list[str] = []
    for name in ("lfuse", "hfuse", "efuse"):
        if name in values:
            ops += ["-U", f"{name}:w:0x{int(values[name]):02X}:m"]
    return ops


def git_describe(repo_root: Path, runner: Runner | None = None) -> str | None:
    """Return `git describe --tags --always --dirty` (or short hash) if git works."""
    r = runner or SubprocessRunner()

    def _try(args: list[str]) -> str | None:
        try:
            res = r.run(args, timeout=10.0)
        except Exception:
            return None
        if res.ok and res.stdout.strip():
            return res.stdout.strip().splitlines()[0].strip()
        return None

    return _try(["git", "-C", str(repo_root), "describe", "--tags", "--always", "--dirty"]) or _try(
        ["git", "-C", str(repo_root), "rev-parse", "--short", "HEAD"]
    )


# ---------------------------------------------------------------------------
# Manifest build / verify
# ---------------------------------------------------------------------------


def _canonical_json(obj: Any) -> bytes:
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")


def manifest_checksum(manifest_without_checksum: Mapping[str, Any]) -> str:
    body = {k: v for k, v in manifest_without_checksum.items() if k != "manifest_sha256"}
    return sha256_bytes(_canonical_json(body))


def make_manifest(
    image: FirmwareImage,
    *,
    version: str | None = None,
    notes: str | None = None,
    git_describe_value: str | None = None,
    allow_bootloader_overlap: bool = False,
    image_file: str | None = None,
) -> dict[str, Any]:
    decoded_boot = decode_fuses(STOCK_ARDUINO_LFUSE_VALUES[0], STOCK_ARDUINO_HFUSE, STOCK_ARDUINO_EFUSE)["bootloader"]
    manifest: dict[str, Any] = {
        "schema": MANIFEST_SCHEMA,
        "created_utc": utc_now_iso(),
        "tool": {"name": TOOL_NAME, "version": TOOL_VERSION},
        "project": {
            "name": PROJECT_NAME,
            "version": version or TOOL_VERSION,
            "git_describe": git_describe_value,
        },
        "image": {
            "file": image_file if image_file is not None else image.path.name,
            "format": image.format,
            "offset": image.offset,
            "sha256": image.sha256,
            "size_bytes": image.file_size,
            "data_bytes": image.data_bytes,
            "start_address": image.min_address,
            "end_address": image.max_address,
            "end_address_exclusive": image.end_address_exclusive,
            "records": image.records,
        },
        "target": {
            "part": PART_ID,
            "description": PART_DESCRIPTION,
            "signature": SIGNATURE_HEX,
            "flash_size": FLASH_SIZE,
            "flash_page_size": FLASH_PAGE_SIZE,
            "eeprom_size": EEPROM_SIZE,
            "sram_size": SRAM_SIZE,
            "bootloader": {
                "region_start": STOCK_BOOT_START,
                "region_end": FLASH_SIZE,
                "size": FLASH_SIZE - STOCK_BOOT_START,
                "assumption": "stock ATmega16U2 BOOTSZ=00 (hfuse=0xD9); confirmed at flash time from the chip's fuse read",
                "image_overlaps_bootloader_region": image.overlaps(STOCK_BOOT_START, FLASH_SIZE),
                "allow_bootloader_overlap": allow_bootloader_overlap,
            },
        },
        "notes": notes or "",
    }
    # Use the decoded stock bootloader facts (kept explicit for readers of the manifest).
    manifest["target"]["bootloader"]["boot_words"] = decoded_boot["boot_words"]
    manifest["manifest_sha256"] = manifest_checksum(manifest)
    return manifest


def verify_manifest(manifest_path: os.PathLike[str] | str, *, image_path: os.PathLike[str] | str | None = None, git_runner: Runner | None = None) -> dict[str, Any]:
    mp = Path(manifest_path)
    if not mp.is_file():
        raise Update16U2Error(f"manifest file not found: {mp}")
    try:
        manifest = json.loads(mp.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise SafetyError(f"cannot parse manifest {mp}: {exc}", kind="manifest_invalid") from None
    if not isinstance(manifest, dict):
        raise SafetyError(f"{mp}: manifest is not a JSON object", kind="manifest_invalid")
    if manifest.get("schema") != MANIFEST_SCHEMA:
        raise SafetyError(f"{mp}: unsupported manifest schema {manifest.get('schema')!r} (expected {MANIFEST_SCHEMA})", kind="manifest_invalid")
    stored = manifest.get("manifest_sha256")
    if not isinstance(stored, str) or len(stored) != 64:
        raise SafetyError(f"{mp}: missing or malformed manifest_sha256", kind="manifest_invalid")
    computed = manifest_checksum(manifest)
    if computed != stored:
        raise SafetyError(
            f"manifest integrity check FAILED for {mp}: manifest_sha256 {stored} does not match computed {computed}; "
            f"the manifest was modified or corrupted",
            kind="manifest_tampered",
            details={"stored": stored, "computed": computed},
        )
    target = manifest.get("target") or {}
    image_meta = manifest.get("image") or {}
    for key, expected in (("part", PART_ID), ("signature", SIGNATURE_HEX), ("flash_size", FLASH_SIZE)):
        if target.get(key) != expected:
            raise SafetyError(
                f"{mp}: target.{key} is {target.get(key)!r}, expected {expected!r} for ATmega16U2",
                kind="manifest_target_mismatch",
            )
    if not isinstance(image_meta.get("file"), str) or not isinstance(image_meta.get("sha256"), str):
        raise SafetyError(f"{mp}: manifest is missing image.file/image.sha256", kind="manifest_invalid")
    ip = Path(image_path) if image_path is not None else (mp.parent / image_meta["file"])
    if not ip.is_file():
        raise SafetyError(f"{mp}: referenced image file not found: {ip}", kind="manifest_image_missing")
    raw = ip.read_bytes()
    actual_sha = sha256_bytes(raw)
    problems: list[str] = []
    if actual_sha != image_meta["sha256"]:
        problems.append(f"sha256 is {actual_sha}, manifest says {image_meta['sha256']}")
    if "size_bytes" in image_meta and len(raw) != image_meta["size_bytes"]:
        problems.append(f"file size is {len(raw)}, manifest says {image_meta['size_bytes']}")
    # Re-parse the image and compare the address coverage metadata as well.
    try:
        img = load_image(
            ip,
            offset=image_meta.get("offset") if image_meta.get("format") == "bin" else None,
            fmt=image_meta.get("format") if image_meta.get("format") in ("hex", "bin") else None,
        )
        if "data_bytes" in image_meta and img.data_bytes != image_meta["data_bytes"]:
            problems.append(f"data_bytes is {img.data_bytes}, manifest says {image_meta['data_bytes']}")
        if "start_address" in image_meta and img.min_address != image_meta["start_address"]:
            problems.append(f"start_address is {img.min_address}, manifest says {image_meta['start_address']}")
        if "end_address" in image_meta and img.max_address != image_meta["end_address"]:
            problems.append(f"end_address is {img.max_address}, manifest says {image_meta['end_address']}")
        if "format" in image_meta and img.format != image_meta["format"]:
            problems.append(f"format is {img.format}, manifest says {image_meta['format']}")
    except Update16U2Error as exc:
        problems.append(f"image cannot be parsed: {exc.message}")
    if problems:
        raise SafetyError(
            f"image verification FAILED against manifest {mp}: " + "; ".join(problems),
            kind="manifest_image_mismatch",
            details={"problems": problems, "image": str(ip)},
        )
    return {
        "manifest_path": str(mp),
        "manifest": manifest,
        "manifest_sha256": stored,
        "image": {"path": str(ip), "sha256": actual_sha, "size_bytes": len(raw)},
    }


# ---------------------------------------------------------------------------
# DFU USB presence probe (best effort, OS specific)
# ---------------------------------------------------------------------------


def probe_dfu_usb(runner: Runner) -> tuple[bool | None, str]:
    """Best-effort check for a USB device with VID 03eb / PID 2fef.

    Returns (True, detail) if present, (False, detail) if confirmed absent,
    (None, detail) if the platform probe is unavailable or failed.
    """
    try:
        if sys.platform.startswith("win"):
            ps = (
                "Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | "
                f"Where-Object {{ $_.InstanceId -like 'USB\\VID_{DFU_VID:04X}&PID_{DFU_PID:04X}*' }} | "
                "Select-Object -First 1 -ExpandProperty Status"
            )
            res = runner.run(["powershell", "-NoProfile", "-NonInteractive", "-Command", ps], timeout=20.0)
            if not res.ok:
                return None, f"powershell probe failed: {res.error or ('exit ' + str(res.returncode))}"
            text = res.stdout.strip()
            if text.upper().startswith("OK"):
                return True, "Windows PnP status OK"
            if text:
                return True, f"Windows PnP status {text}"
            return False, "no matching Windows PnP device"
        if sys.platform.startswith("linux"):
            base = Path("/sys/bus/usb/devices")
            if not base.is_dir():
                return None, "/sys/bus/usb/devices not available"
            for dev in base.iterdir():
                try:
                    vid = (dev / "idVendor").read_text().strip().lower()
                    pid = (dev / "idProduct").read_text().strip().lower()
                except OSError:
                    continue
                if vid == f"{DFU_VID:04x}" and pid == f"{DFU_PID:04x}":
                    return True, f"{dev.name} is {vid}:{pid}"
            return False, "no matching USB device in sysfs"
        if sys.platform == "darwin":
            res = runner.run(["system_profiler", "SPUSBDataType"], timeout=30.0)
            if not res.ok:
                return None, "system_profiler failed"
            low = res.stdout.lower()
            if (f"0x{DFU_VID:04x}" in low and f"0x{DFU_PID:04x}" in low) or "atmega16u2 dfu" in low:
                return True, "found in system_profiler output"
            return False, "not found in system_profiler output"
    except Exception as exc:  # pragma: no cover - platform dependent
        return None, f"probe error: {exc}"
    return None, "unsupported platform"


# ---------------------------------------------------------------------------
# Built-in hardware-free self-test
# ---------------------------------------------------------------------------


def run_self_test() -> list[tuple[str, bool, str]]:
    """Exercise the full workflow against the simulated avrdude device."""
    results: list[tuple[str, bool, str]] = []

    def case(name: str, fn: Callable[[], str | None]) -> None:
        try:
            detail = fn() or ""
            results.append((name, True, detail))
        except Exception as exc:  # noqa: BLE001 - self-test reports any failure
            results.append((name, False, f"{type(exc).__name__}: {exc}"))

    def expect_safety(fn: Callable[[], Any], what: str) -> None:
        try:
            fn()
        except SafetyError:
            return
        raise AssertionError(f"{what}: expected SafetyError")

    with tempfile.TemporaryDirectory(prefix="update16u2-selftest-") as td:
        root = Path(td)
        fake = FakeAvrdudeRunner()

        def mk_tool(runner: Runner = fake, **kwargs: Any) -> Tool:
            return Tool(AvrdudeConfig(bitclock="1"), runner=runner, which=lambda _n: None, usb_probe=lambda _t: (None, "not probed"), **kwargs)

        backup_dir = root / "backup"
        backup_files: dict[str, bytes] = {}

        def t_probe() -> str:
            t = mk_tool()
            info = t.probe()
            assert info.signature_hex == SIGNATURE_HEX, info.signature_hex
            assert (info.lfuse, info.hfuse, info.efuse) == (0xEF, 0xD9, 0xF4), info
            assert (info.boot_start, info.boot_size) == (0x3000, 4096), info
            assert "signature" in " ".join(fake.calls[-1]) or any("signature:r:" in a for a in fake.calls[-1])
            return "ATmega16U2, fuses 0xEF/0xD9/0xF4, boot 0x3000-0x3FFF"

        def t_backup() -> str:
            t = mk_tool()
            out = t.cmd_backup(out=str(backup_dir))
            assert out.exit_code == 0
            m = json.loads((backup_dir / "manifest.json").read_text(encoding="utf-8"))
            assert m["status"] == "ok"
            for name in ("flash.hex", "eeprom.hex", "signature.txt", "lfuse.txt", "hfuse.txt", "efuse.txt", "lock.txt"):
                p = backup_dir / name
                assert p.is_file(), name
                backup_files[name] = p.read_bytes()
                assert m["files"][name]["sha256"] == sha256_file(p), name
            assert m["fuses"] == {"lfuse": 0xEF, "hfuse": 0xD9, "efuse": 0xF4, "lock": 0xCF}, m["fuses"]
            assert m["avrdude_runs"][0]["stderr"], "raw avrdude output not recorded"
            return f"manifest + {len(backup_files)} files hashed"

        def t_flash() -> str:
            t = mk_tool()
            app = bytes(((i * 11 + 0x5A) & 0xFF) for i in range(1500))
            img = root / "selftest-app.hex"
            _write_text(img, write_intel_hex(app))
            boot_before = bytes(fake.flash[0x3000:])
            ee_before = bytes(fake.eeprom)
            out = t.cmd_flash(str(img))
            assert out.exit_code == 0
            assert bytes(fake.flash[:1500]) == app
            assert all(b == 0xFF for b in fake.flash[1500:0x3000]), "app region not cleared to 0xFF after image"
            assert bytes(fake.flash[0x3000:]) == boot_before, "bootloader region changed!"
            assert bytes(fake.eeprom) == ee_before, "EEPROM not preserved!"
            assert not any("lfuse:w" in a or "hfuse:w" in a or "efuse:w" in a or a == "-F" for c in fake.calls for a in c)
            return "app written, 0xFF fill, bootloader + EEPROM preserved, fuses untouched"

        def t_verify() -> str:
            t = mk_tool()
            img = root / "selftest-app.hex"
            out = t.cmd_verify(str(img))
            assert out.exit_code == 0
            # corrupt one app byte in the simulated chip
            fake.flash[0x10] ^= 0xFF
            try:
                bad = t.cmd_verify(str(img))
                assert bad.exit_code == EXIT_ERROR and bad.data["mismatch_count"] == 1
            finally:
                fake.flash[0x10] ^= 0xFF
            return "good image verifies; single corrupted byte detected"

        def t_restore() -> str:
            t = mk_tool()
            # scribble over app + EEPROM
            fake.flash[:0x3000] = b"\x00" * 0x3000
            fake.eeprom[:] = b"\x00" * EEPROM_SIZE
            out = t.cmd_restore(str(backup_dir))
            assert out.exit_code == 0
            restored_flash = _ihex_to_buffer(
                parse_intel_hex(backup_files["flash.hex"].decode("ascii"), source="flash.hex"), FLASH_SIZE, "backup flash"
            )
            restored_ee = _ihex_to_buffer(
                parse_intel_hex(backup_files["eeprom.hex"].decode("ascii"), source="eeprom.hex"), EEPROM_SIZE, "backup eeprom"
            )
            assert bytes(fake.flash) == restored_flash
            assert bytes(fake.eeprom) == restored_ee
            return "flash + EEPROM restored byte-exact"

        def t_manifest() -> str:
            img = root / "selftest-app.hex"
            t = mk_tool()
            out = t.cmd_manifest_build(str(img), output=str(root / "selftest.manifest.json"), version="selftest-1.0")
            assert out.exit_code == 0
            res = t.cmd_manifest_verify(str(root / "selftest.manifest.json"))
            assert res.exit_code == 0
            # tamper with the image file
            raw = img.read_bytes()
            img.write_bytes(raw + b"\n")  # trailing newline changes sha256 of the image file
            expect_safety(lambda: t.cmd_manifest_verify(str(root / "selftest.manifest.json")), "tampered image")
            img.write_bytes(raw)  # restore
            # tamper with a manifest field but keep manifest_sha256
            mp = root / "selftest.manifest.json"
            m = json.loads(mp.read_text(encoding="utf-8"))
            m["project"]["version"] = "tampered"
            mp.write_text(json.dumps(m), encoding="utf-8")
            expect_safety(lambda: t.cmd_manifest_verify(str(mp)), "tampered manifest field")
            return "build, verify, image tamper and manifest-field tamper detection"

        def t_fuses() -> str:
            f2 = FakeAvrdudeRunner()
            t = mk_tool(runner=f2)
            before = dict(f2.fuses)
            expect_safety(lambda: t.cmd_fuses(set_fuses=True, hfuse=0xC9, yes=False), "missing --yes")
            expect_safety(lambda: t.cmd_fuses(set_fuses=True, hfuse=0xF9, yes=True), "SPIEN unprogrammed")
            expect_safety(lambda: t.cmd_fuses(set_fuses=True, hfuse=0xC9, yes=True), "risky WDTON without opt-in")
            assert f2.fuses == before, "fuses changed on refused write"
            # BODLEVEL=100 (3.0 V) is already 4; efuse 0xFC keeps HWBE programmed and reserved bits 1 -> valid write
            out = t.cmd_fuses(set_fuses=True, efuse=0xFC, yes=True)
            assert out.exit_code == 0 and f2.fuses["efuse"] == 0xFC
            assert any(c == "-U" and i + 1 < len(call) and call[i + 1] == "efuse:w:0xFC:m" for call in f2.calls for i, c in enumerate(call))
            assert not any("-e" in call for call in f2.calls), "fuse write must not chip-erase"
            t.cmd_fuses(set_fuses=True, efuse=0xF4, yes=True)
            assert f2.fuses == before
            return "read-only default, --yes gate, hard/risky refusals, verified write"

        def t_signature() -> str:
            f2 = FakeAvrdudeRunner(signature=b"\x1e\x93\x89")
            t = mk_tool(runner=f2)
            expect_safety(lambda: t.probe(), "wrong signature probe")
            calls_before = len(f2.calls)
            expect_safety(lambda: t.cmd_flash(str(root / "selftest-app.hex")), "wrong signature flash")
            assert len(f2.calls) == calls_before + 1, "flash continued after signature mismatch"
            assert not any(a.startswith("flash:w:") for c in f2.calls for a in c)
            return "wrong chip signature (0x1e9389) refused before any write"

        def t_overlap() -> str:
            f2 = FakeAvrdudeRunner()
            t = mk_tool(runner=f2)
            # .bin at 0x2FF0 with 32 bytes overlaps 0x3000
            p = root / "overlap.bin"
            p.write_bytes(b"\xAA" * 32)
            expect_safety(lambda: t.cmd_flash(str(p), offset=0x2FF0), "bootloader overlap")
            assert not any(a.startswith("flash:w:") for c in f2.calls for a in c)
            # oversize image
            big = root / "big.hex"
            _write_text(big, write_intel_hex(bytes(FLASH_SIZE + 16)))
            expect_safety(lambda: t.cmd_flash(str(big)), "oversize image")
            # too big via .bin
            pb = root / "big.bin"
            pb.write_bytes(bytes(FLASH_SIZE + 1))
            expect_safety(lambda: t.cmd_flash(str(pb)), "oversize binary")
            return "bootloader overlap and >16 KiB images refused with no writes"

        def t_erase() -> str:
            f2 = FakeAvrdudeRunner()
            t = mk_tool(runner=f2)
            expect_safety(lambda: t.cmd_erase(yes=False), "erase without --yes")
            assert len(f2.calls) == 0
            out = t.cmd_erase(yes=True)
            assert out.exit_code == 0
            assert all(b == 0xFF for b in f2.flash) and all(b == 0xFF for b in f2.eeprom)
            return "erase gated by --yes; blank read-back confirmed"

        def t_dry_run() -> str:
            f2 = FakeAvrdudeRunner()
            t = Tool(AvrdudeConfig(bitclock="1"), runner=f2, dry_run=True, which=lambda _n: None, usb_probe=lambda _t: (None, ""))
            out = t.cmd_flash(str(root / "selftest-app.hex"))
            assert f2.calls == [], "dry-run executed avrdude"
            write_line = out.data["command_lines"][2]
            assert "-U flash:w:" in write_line and "-c avrispmkII -p m16u2 -P usb -B 1" in write_line, write_line
            assert "-e -U flash:w:" in write_line, write_line
            return "dry-run printed exact commands and executed nothing"

        def t_dfu_missing() -> str:
            t = Tool(AvrdudeConfig(), runner=SubprocessRunner(), which=lambda _n: None, usb_probe=lambda _t: (None, ""))
            try:
                t.cmd_dfu_detect()
            except ToolMissingError as exc:
                assert exc.exit_code == EXIT_TOOL_MISSING and "dfu-programmer" in exc.message and "ICSP" in exc.message
                return "missing dfu-programmer reported cleanly with install guidance"
            raise AssertionError("expected ToolMissingError")

        case("probe (simulated AVRISP mkII + ATmega16U2)", t_probe)
        case("backup + manifest hashes + raw output", t_backup)
        case("flash with bootloader/EEPROM preservation", t_flash)
        case("verify good and corrupted image", t_verify)
        case("restore from backup", t_restore)
        case("manifest build/verify + tamper detection", t_manifest)
        case("fuse safety gates", t_fuses)
        case("signature mismatch abort", t_signature)
        case("region/bounds protection", t_overlap)
        case("erase confirmation + blank check", t_erase)
        case("dry-run", t_dry_run)
        case("missing DFU tool handling", t_dfu_missing)
    return results


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--avrdude", default=DEFAULT_AVRDUDE, help=f"avrdude executable (default: {DEFAULT_AVRDUDE})")
    common.add_argument("--conf", default=None, help="avrdude.conf path passed as -C (default: avrdude's own lookup)")
    common.add_argument("--programmer", "-c", default=DEFAULT_PROGRAMMER, help=f"avrdude programmer id (default: {DEFAULT_PROGRAMMER})")
    common.add_argument("--port", "-P", default=DEFAULT_PORT, help=f"avrdude port (default: {DEFAULT_PORT})")
    common.add_argument("--bitclock", "-B", default=None, help="ISP bit clock period passed as -B (e.g. 1, 2, 8, 125kHz); default: avrdude default")
    common.add_argument("--timeout", type=float, default=120.0, help="per-avrdude-invocation timeout in seconds (default: 120)")
    common.add_argument("--dry-run", action="store_true", help="print exact commands without executing hardware access")
    common.add_argument("--json", action="store_true", help="print machine-readable JSON instead of text")

    parser = argparse.ArgumentParser(
        prog=TOOL_NAME,
        description="Backup, flash, verify, restore and recover the ATmega16U2 USB-UART bridge via AVRISP mkII (avrdude) or DFU.",
        epilog="Always run 'backup' before your first write. Fuses are never modified unless --set-fuses and --yes are given.",
    )
    parser.add_argument("--version", action="version", version=f"{TOOL_NAME} {TOOL_VERSION}")
    sub = parser.add_subparsers(dest="command", metavar="COMMAND")
    sub.required = True

    p = sub.add_parser("probe", parents=[common], help="read programmer, chip signature, fuses and bootloader region")
    p.set_defaults(func="probe")

    p = sub.add_parser("backup", parents=[common], help="read flash, EEPROM, fuses and lock bits into a timestamped backup + manifest")
    p.add_argument("--out", "-o", default=None, help="exact backup directory (default: backups/16u2-backup-<timestamp>)")
    p.add_argument("--backup-root", default="backups", help="parent directory for timestamped backups (default: backups)")
    p.set_defaults(func="backup")

    p = sub.add_parser("flash", parents=[common], help="flash an application image (.hex or .bin with --offset), preserving bootloader + EEPROM")
    p.add_argument("image", help="firmware image (.hex Intel HEX, or .bin raw binary with --offset)")
    p.add_argument("--offset", default=None, help="load address for raw .bin images (e.g. 0x0 or 0x100); not allowed for .hex")
    p.add_argument("--format", dest="fmt", choices=("hex", "bin"), default=None, help="override format detection (normally derived from the extension)")
    p.add_argument("--no-verify", action="store_true", help="skip the independent read-back verification (avrdude still verifies its write)")
    p.add_argument("--erase-eeprom", action="store_true", help="do not restore the EEPROM snapshot after the chip erase (leave it 0xFF)")
    p.add_argument("--allow-bootloader-overlap", action="store_true", help="allow image data in the bootloader region (complete app+bootloader image only)")
    p.add_argument("--manifest", default=None, help="verify the image against this manifest before flashing")
    p.set_defaults(func="flash")

    p = sub.add_parser("verify", parents=[common], help="read flash from the chip and compare it with an image")
    p.add_argument("image", help="firmware image (.hex, or .bin with --offset)")
    p.add_argument("--offset", default=None, help="load address for raw .bin images")
    p.add_argument("--format", dest="fmt", choices=("hex", "bin"), default=None, help="override format detection")
    p.add_argument("--manifest", default=None, help="also verify the image against this manifest")
    p.set_defaults(func="verify")

    p = sub.add_parser("restore", parents=[common], help="restore flash + EEPROM from a backup directory (optionally fuses with --fuses --yes)")
    p.add_argument("backup_dir", help="backup directory containing manifest.json, flash.hex, eeprom.hex")
    p.add_argument("--fuses", action="store_true", help="also restore fuse bytes from the backup (requires --yes)")
    p.add_argument("--yes", action="store_true", help="confirm writing fuses together with --fuses")
    p.add_argument("--no-eeprom", action="store_true", help="restore flash only, leave EEPROM erased")
    p.add_argument("--no-verify", action="store_true", help="skip the independent read-back verification")
    p.set_defaults(func="restore")

    p = sub.add_parser("erase", parents=[common], help="chip erase (flash + EEPROM; fuses untouched) - requires --yes")
    p.add_argument("--yes", action="store_true", help="confirm the destructive chip erase")
    p.set_defaults(func="erase")

    p = sub.add_parser("fuses", parents=[common], help="read fuses (default) or write them explicitly with --set-fuses ... --yes")
    p.add_argument("--set-fuses", action="store_true", help="explicitly allow writing fuses (also needs --yes and at least one value)")
    p.add_argument("--lfuse", default=None, help="new low fuse byte (e.g. 0xEF or 239)")
    p.add_argument("--hfuse", default=None, help="new high fuse byte (e.g. 0xD9)")
    p.add_argument("--efuse", default=None, help="new extended fuse byte (e.g. 0xF4)")
    p.add_argument("--yes", action="store_true", help="confirm writing fuses (mandatory with --set-fuses)")
    p.add_argument("--allow-risky-fuses", action="store_true", help="accept risky-but-recoverable settings (CKDIV8, non-crystal CKSEL, WDTON, BOOTRST, BOOTSZ change)")
    p.set_defaults(func="fuses")

    p = sub.add_parser("dfu-detect", help="detect dfu-programmer, its atmega16u2 support, and a DFU-mode device (03eb:2fef)")
    p.add_argument("--dfu-programmer", default=DEFAULT_DFU_PROGRAMMER, help=f"dfu-programmer executable (default: {DEFAULT_DFU_PROGRAMMER})")
    p.add_argument("--json", action="store_true", help="print JSON")
    p.add_argument("--dry-run", action="store_true", help="accepted for symmetry (dfu-detect is read-only)")
    p.set_defaults(func="dfu-detect")

    p = sub.add_parser("dfu-flash", help="flash an image through the ATmega16U2 DFU bootloader using dfu-programmer")
    p.add_argument("image", help="firmware image (.hex, or .bin with --offset); must fit the application region")
    p.add_argument("--offset", default=None, help="load address for raw .bin images")
    p.add_argument("--format", dest="fmt", choices=("hex", "bin"), default=None, help="override format detection")
    p.add_argument("--manifest", default=None, help="verify the image against this manifest before flashing")
    p.add_argument("--allow-bootloader-overlap", action="store_true", help="image includes bootloader-region data; pass --suppress-bootloader-mem to dfu-programmer")
    p.add_argument("--no-reset", action="store_true", help="do not run 'dfu-programmer atmega16u2 reset' after flashing")
    p.add_argument("--dfu-programmer", default=DEFAULT_DFU_PROGRAMMER, help=f"dfu-programmer executable (default: {DEFAULT_DFU_PROGRAMMER})")
    p.add_argument("--dry-run", action="store_true", help="print exact commands without executing")
    p.add_argument("--json", action="store_true", help="print JSON")
    p.set_defaults(func="dfu-flash")

    p = sub.add_parser("manifest", help="build or verify an image manifest")
    msub = p.add_subparsers(dest="manifest_command", metavar="ACTION")
    msub.required = True
    mb = msub.add_parser("build", help="create a JSON manifest for an image")
    mb.add_argument("image")
    mb.add_argument("--output", "-o", default=None, help="manifest output path (default: <image>.manifest.json)")
    mb.add_argument("--offset", default=None, help="load address for raw .bin images")
    mb.add_argument("--format", dest="fmt", choices=("hex", "bin"), default=None, help="override format detection")
    mb.add_argument("--version", default=None, help="project version string (default: tool version)")
    mb.add_argument("--notes", default=None, help="free-form notes stored in the manifest")
    mb.add_argument("--allow-bootloader-overlap", action="store_true", help="allow image data in the stock bootloader region (combined image)")
    mb.add_argument("--dry-run", action="store_true", help="print what would be written without writing")
    mb.add_argument("--json", action="store_true", help="print JSON")
    mb.set_defaults(func="manifest-build")
    mv = msub.add_parser("verify", help="verify a manifest and the referenced image")
    mv.add_argument("manifest")
    mv.add_argument("--image", default=None, help="image file to verify instead of the manifest's recorded path")
    mv.add_argument("--json", action="store_true", help="print JSON")
    mv.set_defaults(func="manifest-verify")

    p = sub.add_parser("recover", parents=[common], help="print a guided recovery runbook with exact commands")
    p.add_argument("--backup", default=None, help="backup directory to reference in the runbook")
    p.add_argument("--image", default=None, help="custom application image to reference in the runbook")
    p.add_argument("--stock-hex", default=None, help="stock combined firmware hex to reference in the runbook")
    p.set_defaults(func="recover")

    p = sub.add_parser("self-test", help="run hardware-free workflow tests against a simulated ATmega16U2")
    p.add_argument("--json", action="store_true", help="print JSON")
    p.set_defaults(func="self-test")

    p = sub.add_parser("hexify", help="convert a .bin (at --offset) or normalize a .hex into Intel HEX for avrdude")
    p.add_argument("image")
    p.add_argument("--offset", default=None, help="load address for raw .bin images")
    p.add_argument("--format", dest="fmt", choices=("hex", "bin"), default=None, help="override format detection")
    p.add_argument("--output", "-o", default=None, help="output .hex path (default: <image>.hex; '-' for stdout)")
    p.add_argument("--json", action="store_true", help="print JSON")
    p.set_defaults(func="hexify")
    return parser


def main(
    argv: Sequence[str] | None = None,
    *,
    runner: Runner | None = None,
    stdout: Any = None,
    stderr: Any = None,
    which: Callable[[str], str | None] | None = None,
    usb_probe: Callable[[Tool], tuple[bool | None, str]] | None = None,
    git_runner: Runner | None = None,
) -> int:
    out_stream = stdout if stdout is not None else sys.stdout
    err_stream = stderr if stderr is not None else sys.stderr
    parser = build_parser()
    args = parser.parse_args(list(argv) if argv is not None else None)
    json_mode = bool(getattr(args, "json", False))

    def emit(outcome: Outcome) -> int:
        if json_mode:
            print(json.dumps(outcome.data, indent=2), file=out_stream)
        else:
            for line in outcome.lines:
                print(line, file=out_stream)
        return outcome.exit_code

    try:
        func = args.func
        if func == "self-test":
            tool = Tool(AvrdudeConfig(), runner=runner or SubprocessRunner(), repo_root=None)
            return emit(tool.cmd_self_test())
        if func == "hexify":
            offset = parse_int(args.offset, "--offset") if args.offset is not None else None
            output = args.output if args.output is not None else str(Path(args.image).with_suffix(".hex"))
            if output == "-" and json_mode:
                raise UsageError("--json cannot be combined with -o - (both write to stdout)")
            data = hexify_file(args.image, output, offset=offset, fmt=args.fmt)
            if json_mode:
                print(json.dumps(data, indent=2), file=out_stream)
            elif output == "-":
                pass
            else:
                print(f"Intel HEX written: {output} ({data['output_bytes']} bytes)", file=out_stream)
                print(f"Source: {args.image} ({data['source']['data_bytes']} data bytes, "
                      f"0x{data['source']['start_address']:04X}-0x{data['source']['end_address']:04X})", file=out_stream)
            return EXIT_OK
        if func in ("dfu-detect", "dfu-flash"):
            tool = Tool(
                AvrdudeConfig(executable=getattr(args, "avrdude", DEFAULT_AVRDUDE), timeout=getattr(args, "timeout", 120.0)),
                runner=runner,
                which=which,
                usb_probe=usb_probe,
                git_runner=git_runner,
                dfu_programmer=args.dfu_programmer,
                dry_run=bool(getattr(args, "dry_run", False)),
            )
            if func == "dfu-detect":
                return emit(tool.cmd_dfu_detect())
            offset = parse_int(args.offset, "--offset") if args.offset is not None else None
            return emit(
                tool.cmd_dfu_flash(
                    args.image,
                    offset=offset,
                    manifest_path=args.manifest,
                    allow_bootloader_overlap=args.allow_bootloader_overlap,
                    no_reset=args.no_reset,
                    fmt=args.fmt,
                )
            )
        if func in ("manifest-build", "manifest-verify"):
            tool = Tool(
                AvrdudeConfig(),
                runner=runner,
                which=which,
                usb_probe=usb_probe,
                git_runner=git_runner,
                dry_run=bool(getattr(args, "dry_run", False)),
            )
            if func == "manifest-build":
                offset = parse_int(args.offset, "--offset") if args.offset is not None else None
                return emit(
                    tool.cmd_manifest_build(
                        args.image,
                        output=args.output,
                        offset=offset,
                        version=args.version,
                        notes=args.notes,
                        allow_bootloader_overlap=args.allow_bootloader_overlap,
                        fmt=args.fmt,
                    )
                )
            return emit(tool.cmd_manifest_verify(args.manifest, image_path=args.image))

        cfg = AvrdudeConfig(
            executable=args.avrdude,
            programmer=args.programmer,
            part=PART_ID,
            port=args.port,
            bitclock=args.bitclock,
            conf=args.conf,
            timeout=args.timeout,
        )
        tool = Tool(
            cfg,
            runner=runner,
            which=which,
            usb_probe=usb_probe,
            git_runner=git_runner,
            dry_run=args.dry_run,
        )
        if func == "probe":
            return emit(tool.cmd_probe())
        if func == "backup":
            return emit(tool.cmd_backup(out=args.out, backup_root=args.backup_root))
        if func == "flash":
            offset = parse_int(args.offset, "--offset") if args.offset is not None else None
            return emit(
                tool.cmd_flash(
                    args.image,
                    offset=offset,
                    verify=not args.no_verify,
                    erase_eeprom=args.erase_eeprom,
                    allow_bootloader_overlap=args.allow_bootloader_overlap,
                    manifest_path=args.manifest,
                    fmt=args.fmt,
                )
            )
        if func == "verify":
            offset = parse_int(args.offset, "--offset") if args.offset is not None else None
            return emit(tool.cmd_verify(args.image, offset=offset, manifest_path=args.manifest, fmt=args.fmt))
        if func == "restore":
            return emit(tool.cmd_restore(args.backup_dir, fuses=args.fuses, yes=args.yes, eeprom=not args.no_eeprom, verify=not args.no_verify))
        if func == "erase":
            return emit(tool.cmd_erase(yes=args.yes, verify=True))
        if func == "fuses":
            lf = parse_int(args.lfuse, "--lfuse") if args.lfuse is not None else None
            hf = parse_int(args.hfuse, "--hfuse") if args.hfuse is not None else None
            ef = parse_int(args.efuse, "--efuse") if args.efuse is not None else None
            return emit(tool.cmd_fuses(set_fuses=args.set_fuses, lfuse=lf, hfuse=hf, efuse=ef, yes=args.yes, allow_risky=args.allow_risky_fuses))
        if func == "recover":
            return emit(tool.cmd_recover(backup=args.backup, image=args.image, stock_hex=args.stock_hex))
        raise UsageError(f"unknown command {func!r}")
    except Update16U2Error as exc:
        if json_mode:
            payload = {"ok": False, "exit_code": exc.exit_code, "error": exc.to_dict()}
            print(json.dumps(payload, indent=2), file=out_stream)
        else:
            print(f"error: {exc.message}", file=err_stream)
            if exc.details.get("backup_directory"):
                print(f"       partial backup kept at: {exc.details['backup_directory']}", file=err_stream)
        return exc.exit_code


if __name__ == "__main__":
    sys.exit(main())
