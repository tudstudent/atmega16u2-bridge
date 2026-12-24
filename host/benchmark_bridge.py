#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 ATmega16U2 bridge project contributors
#
# benchmark_bridge.py - reproducible throughput / latency benchmark harness
# for the fixed 1 Mbaud 8N1 full-duplex ATmega16U2 <-> ATmega2560 link
# (B08 measurement harness, D06 measurement/recording framework).
#
# This program is free software: you can redistribute it and/or modify it under
# the terms of the GNU General Public License as published by the Free Software
# Foundation, either version 3 of the License, or (at your option) any later
# version. It is distributed WITHOUT ANY WARRANTY; see the LICENSE file.

"""Benchmark and measurement-recording harness for the 1 Mbaud bridge link.

The ATmega16U2 firmware in this repository implements a fixed 1,000,000 baud
8N1 full-duplex link to the ATmega2560 (100,000 B/s = 100 kB/s line rate each
direction, 200 kB/s aggregate).  This module measures the PC <-> 16U2 <-> 2560
path using a small reference sketch on the ATmega2560
(``host/bench_2560/bench_2560.ino``) that speaks the line/binary protocol below.

No hardware was attached while this harness was written.  Consequently:

* ``template`` emits a clearly marked ``pending_hardware`` recording template
  with no measured numbers;
* ``self-check`` exercises the complete pipeline against an in-memory fake
  device and marks its numbers ``self_check_simulated`` (not evidence);
* ``run`` requires a real serial port and records a ``measured`` result.

Hardware bench execution remains task T24 / checklist item E06.  Nothing in
this file is a performance claim about the firmware.

Reference 2560 protocol (all host commands and device responses are ASCII
lines terminated by ``\\n``; binary payloads are raw bytes with explicit
lengths; see host/bench_2560/bench_2560.ino):

  PING <seq>              -> PONG <seq> <uptime_ms>
  RESET                   -> OK RESET
  STATS                   -> STATS <uptime_ms> <rx_total> <tx_total>
                             <rx_overflow> <rx_framing> <rx_parity>
                             <rx_data_overrun>
  SINK <n>                -> READY SINK <n>
                             host sends exactly n raw bytes
                             -> DONE SINK <n> <got> <sum16> <elapsed_us>
                                <rx_overflow> <rx_framing> <rx_parity>
                                <rx_data_overrun>
  SOURCE <n> <seed>       -> READY SOURCE <n> <seed>
                             device sends n generated raw bytes
                             -> DONE SOURCE <n> <got> <sum16> <elapsed_us>
                                <ovf> <fe> <pe> <dor>
  ECHO <n>                -> READY ECHO <n>
                             device echoes n raw bytes (full duplex)
                             -> DONE ECHO <n> <got> <sum16> <elapsed_us>
                                <ovf> <fe> <pe> <dor>
  DUPLEX <n> <rx_seed> <tx_seed>
                          -> READY DUPLEX <n> <rx_seed> <tx_seed>
                             device simultaneously receives n bytes of
                             pattern(rx_seed) while independently generating
                             and sending n bytes of pattern(tx_seed) (full
                             duplex, no echo/clock lockstep)
                             -> DONE DUPLEX <n> <rx_got> <rx_sum16>
                                <tx_sent> <tx_sum16> <elapsed_us>
                                <ovf> <fe> <pe> <dor>

Payload pattern byte i (0-based) is ``(seed + 97 * (i + 1)) & 0xFF``.
``sum16`` is the byte sum folded to 16 bits.  ``SINK`` and ``SOURCE`` measure
the two directions separately.  There are two full-duplex modes:

* ``duplex`` (``ECHO`` loopback): the 2560 echoes the host's payload.  This
  requires the 2560 TX clock to lockstep the 16U2 TX clock; because the 16U2
  ceramic resonator runs ~0.15-0.17% faster than the 2560 clock, the 2560's
  255-byte RX and TX rings drift full after ~3 s and ECHO overflows the peer
  RX ring at 350 kB+ payloads (B15).  It remains useful for short loopback
  checks only.
* ``duplex-independent`` (``DUPLEX`` independent streams): the host writes
  pattern(rx_seed) to the 2560 RX side in the main thread while a reader
  thread receives the 2560's independent pattern(tx_seed) stream.  The two
  directions share the fixed 1 Mbaud line rate but not a payload or clock
  lockstep, so sustained >300 kB full-duplex runs validate the bridge without
  the ECHO drift artifact.  Seeds are derived deterministically from
  ``--seed``: rx_seed = seed and tx_seed = (seed + 1) & 0xFF.

The default/``all`` mode set is ``tx``, ``rx``, ``duplex-independent`` and
``latency``; the ECHO ``duplex`` mode stays explicitly selectable.

The harness avoids invented evidence: a missing serial port, missing
``pyserial``, a protocol timeout, or an unverified transfer never produces a
passing measurement.  The host-side core (pattern, statistics, result
rendering, template, self-check, CLI) uses only the Python standard library.
The optional ``pyserial`` package is used only by ``run`` for real serial-port
I/O; the tool never installs packages.
"""

from __future__ import annotations

import argparse
import csv
import dataclasses
import datetime as _dt
import hashlib
import io
import json
import math
import os
import platform
import shlex
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Any, Callable, Iterable, Mapping, Protocol, Sequence

# ---------------------------------------------------------------------------
# Constants: locked link contract and harness metadata
# ---------------------------------------------------------------------------

TOOL_NAME = "benchmark_bridge.py"
TOOL_VERSION = "0.1.0"
SCHEMA = "atmega16u2-benchmark/1"

LINK_BAUD = 1_000_000
LINK_FRAMING = "8N1"
LINK_BITS_PER_BYTE = 10  # 8 data + start + stop (no parity)
LINK_BYTES_PER_SEC = LINK_BAUD // LINK_BITS_PER_BYTE  # 100,000 B/s
TARGET_KBPS = LINK_BYTES_PER_SEC / 1000.0  # 100.0 kB/s (decimal)
TARGET_AGGREGATE_KBPS = 2.0 * TARGET_KBPS  # 200.0 kB/s
USB_FS_BULK_MPS = 64
USB_64B_PER_FRAME_BYTES_PER_SEC = USB_FS_BULK_MPS * 1000  # 64,000 B/s at 1 pkt/ms
USB_64B_PER_FRAME_KBPS = USB_64B_PER_FRAME_BYTES_PER_SEC / 1000.0

MODES = ("tx", "rx", "duplex-independent", "duplex", "latency")
ALL_MODES = ("tx", "rx", "duplex-independent", "latency")
THROUGHPUT_MODES = ("tx", "rx", "duplex-independent", "duplex")
FULL_DUPLEX_MODES = ("duplex", "duplex-independent")
COUNTER_KEYS = ("rx_overflow", "rx_framing", "rx_parity", "rx_data_overrun")

EXIT_OK = 0
EXIT_ERROR = 1
EXIT_USAGE = 2
EXIT_HARDWARE = 3
EXIT_TOOL_MISSING = 4

DEFAULT_DURATION_S = 5.0
DEFAULT_WARMUP_S = 0.5
DEFAULT_PAYLOAD_SIZE = 1024
DEFAULT_LATENCY_SAMPLES = 200
DEFAULT_TIMEOUT_S = 5.0
DEFAULT_SEED = 0xA5

LIMITATIONS_COMMON = (
    "Target is the locked fixed 1,000,000 baud 8N1 full-duplex link: "
    "100 kB/s (100,000 B/s) each direction, 200 kB/s aggregate. kB/s is "
    "decimal (1000 B/s).",
    "USB full-speed bulk 64-byte packet model: if the host services only one "
    "64-byte packet per 1 ms USB frame, one direction is limited to 64 kB/s "
    "(64,000 B/s), below the 100 kB/s UART line rate. Record host OS/driver/"
    "USB scheduling and whether multiple bulk transactions occur per frame.",
    "Latency is host round-trip time (RTT). It includes the 16U2's "
    "MSP430PROG_IN_FLUSH_MS partial-packet flush timer (default 1 ms) and USB "
    "frame scheduling; one-way latency is not measured without synchronized "
    "clocks.",
    "CDC SERIAL_STATE OverRun/error notifications are not exposed through "
    "pyserial. Overflow/framing/parity counters are recorded when the 2560 "
    "reference sketch reports them; protocol count/checksum verification "
    "detects loss/corruption. Use a USB analyzer or host driver counters to "
    "observe the 16U2 SERIAL_STATE OverRun bit separately.",
    "The benchmark uses the reference ATmega2560 sketch in "
    "host/bench_2560/bench_2560.ino; results characterize the bridge link with "
    "that test peer, not MSP430Prog application-level behaviour.",
    "CPU/main-loop timing and UART TX scope checks need external bench "
    "instrumentation (scope/logic analyzer) and are not measured by this "
    "serial harness; record such observations in the device/host notes.",
    "Bootloader pass-through (115200/other whitelisted baud, DTR reset) is a "
    "separate bench path. This harness deliberately rejects non-1,000,000 host "
    "line coding and records probe-mode 1 Mbaud results only; do not relabel a "
    "probe run as a pass-through measurement.",
    "ECHO loopback ('duplex') clock-drift limitation (B15): the 2560 echoes "
    "the 16U2 TX stream back, but the 16U2 ceramic resonator runs ~0.15-0.17% "
    "faster than the 2560 clock (16U2 TX ~100.145 kB/s vs 2560 TX ~100.000 kB/s "
    "measured by 2560 micros). After ~3 s the 2560's 255-byte RX and TX rings "
    "saturate; 350k/400k/500k echo transfers overflow the peer RX ring "
    "(~70/149/~325 bytes). This is loopback clock lockstep, not 16U2 loss. "
    "Use 'duplex-independent' for sustained >300 kB full-duplex evidence.",
)

LIMITATIONS_PENDING = (
    "NO HARDWARE MEASUREMENTS RECORDED: this is a pending recording template. "
    "Hardware bench execution remains T24 / checklist item E06; no throughput "
    "or latency numbers are claimed.",
)

LIMITATIONS_SIMULATED = (
    "SELF-CHECK SIMULATION ONLY: these numbers come from an in-memory fake "
    "device. They are not hardware measurements and cannot satisfy B08/D06/E06 "
    "acceptance or support any performance claim.",
)

# ---------------------------------------------------------------------------
# Errors
# ---------------------------------------------------------------------------


class BenchmarkError(Exception):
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


class UsageError(BenchmarkError):
    exit_code = EXIT_USAGE
    kind = "usage"


class HardwareError(BenchmarkError):
    exit_code = EXIT_HARDWARE
    kind = "hardware"


class ProtocolError(BenchmarkError):
    exit_code = EXIT_ERROR
    kind = "protocol"


class ToolMissingError(BenchmarkError):
    exit_code = EXIT_TOOL_MISSING
    kind = "tool_missing"


# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------


def utc_now_iso() -> str:
    return _dt.datetime.now(_dt.timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


def utc_stamp() -> str:
    return _dt.datetime.now(_dt.timezone.utc).strftime("%Y%m%d-%H%M%S")


def format_command(args: Sequence[str]) -> str:
    if os.name == "nt":
        return subprocess.list2cmdline([str(a) for a in args])
    return shlex.join([str(a) for a in args])


def sha256_file(path: os.PathLike[str] | str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for block in iter(lambda: fh.read(65536), b""):
            h.update(block)
    return h.hexdigest()


def _write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)


def _round_or_none(value: float | None, digits: int = 3) -> float | None:
    if value is None:
        return None
    return round(float(value), digits)


def resolve_modes(values: Sequence[str] | None) -> tuple[str, ...]:
    """Expand --mode values (including 'all') into a deduplicated order.

    Default and 'all' select every mode in ALL_MODES (tx, rx,
    duplex-independent, latency).  ECHO loopback 'duplex' is explicit-only
    because its clock-lockstep limitation makes it unsuitable for sustained
    >300 kB full-duplex measurements (B15).
    """
    if not values:
        return ALL_MODES
    out: list[str] = []
    for value in values:
        for token in str(value).split(","):
            token = token.strip().lower()
            if not token:
                continue
            if token == "all":
                candidates: Iterable[str] = ALL_MODES
            elif token in MODES:
                candidates = (token,)
            else:
                raise UsageError(f"unknown mode {token!r}; expected one of {', '.join(('all', *MODES))}")
            for mode in candidates:
                if mode not in out:
                    out.append(mode)
    if not out:
        raise UsageError("no benchmark mode selected")
    return tuple(out)


def independent_rx_seed(seed: int) -> int:
    """Host -> 2560 payload seed for independent full-duplex mode."""
    return int(seed) & 0xFF


def independent_tx_seed(seed: int) -> int:
    """2560 -> host payload seed (distinct from the RX seed)."""
    return (int(seed) + 1) & 0xFF


# ---------------------------------------------------------------------------
# Framing pattern and checksum (must match bench_2560.ino)
# ---------------------------------------------------------------------------


def pattern_cycle(seed: int = DEFAULT_SEED) -> bytes:
    seed &= 0xFF
    return bytes(((seed + 97 * (i + 1)) & 0xFF) for i in range(256))


def pattern_chunk(seed: int, start: int, length: int) -> bytes:
    """Return generated payload bytes for indices [start, start+length)."""
    if length <= 0:
        return b""
    cycle = pattern_cycle(seed)
    offset = start % 256
    rotated = cycle[offset:] + cycle[:offset]
    reps = (length + 255) // 256
    return (rotated * reps)[:length]


def pattern_sum(seed: int, length: int) -> int:
    """Return the raw byte sum of the first ``length`` generated bytes."""
    if length <= 0:
        return 0
    cycle = pattern_cycle(seed)
    full, rem = divmod(length, 256)
    return full * sum(cycle) + sum(cycle[:rem])


def fold_sum16(total: int) -> int:
    """Fold an integer byte sum into 16 bits (matches the sketch)."""
    value = int(total)
    while value >> 16:
        value = (value & 0xFFFF) + (value >> 16)
    return value & 0xFFFF


def pattern_sum16(seed: int, length: int) -> int:
    return fold_sum16(pattern_sum(seed, length))


# ---------------------------------------------------------------------------
# Statistics and target math
# ---------------------------------------------------------------------------


def nearest_rank_percentile(sorted_values: Sequence[float], percentile: float) -> float:
    """Nearest-rank percentile (same definition in docs and tests)."""
    if not sorted_values:
        raise ValueError("percentile of empty sequence")
    pct = min(100.0, max(0.0, float(percentile)))
    rank = int(math.ceil((pct / 100.0) * len(sorted_values)))
    index = min(len(sorted_values) - 1, max(0, rank - 1))
    return sorted_values[index]


def latency_stats(samples_ms: Sequence[float]) -> dict[str, float | None]:
    if not samples_ms:
        return {"min": None, "mean": None, "median": None, "p95": None, "max": None, "stdev": None}
    values = [float(v) for v in samples_ms]
    ordered = sorted(values)
    return {
        "min": round(ordered[0], 4),
        "mean": round(statistics.fmean(values), 4),
        "median": round(statistics.median(values), 4),
        "p95": round(nearest_rank_percentile(ordered, 95.0), 4),
        "max": round(ordered[-1], 4),
        "stdev": round(statistics.pstdev(values), 4),
    }


def kbps_from_bytes(payload_bytes: int, seconds: float | None) -> float | None:
    """Decimal kB/s: payload bytes / seconds / 1000."""
    if seconds is None or seconds <= 0:
        return None
    return payload_bytes / seconds / 1000.0


def device_kbps_from_ms(payload_bytes: int, elapsed_ms: float | None) -> float | None:
    if elapsed_ms is None or elapsed_ms <= 0:
        return None
    return payload_bytes / (elapsed_ms / 1000.0) / 1000.0


def evaluate_target(mode: str, verified: bool | None, kbps: float | None, aggregate_kbps: float | None) -> bool | None:
    """Return target pass/fail for a hardware result, or None if pending/simulated."""
    if verified is None or kbps is None:
        return None
    if not verified:
        return False
    # Tolerate binary floating-point noise on an exact boundary (e.g. 100.0).
    eps = 1e-9
    if mode in ("tx", "rx"):
        return kbps + eps >= TARGET_KBPS
    if mode in FULL_DUPLEX_MODES:
        return (
            kbps + eps >= TARGET_KBPS
            and aggregate_kbps is not None
            and aggregate_kbps + eps >= TARGET_AGGREGATE_KBPS
        )
    return None


# ---------------------------------------------------------------------------
# Configuration and metadata
# ---------------------------------------------------------------------------


@dataclasses.dataclass(frozen=True)
class BenchmarkConfig:
    modes: tuple[str, ...] = ALL_MODES
    duration_s: float = DEFAULT_DURATION_S
    size: int | None = None
    warmup_s: float = DEFAULT_WARMUP_S
    payload_size: int = DEFAULT_PAYLOAD_SIZE
    latency_samples: int = DEFAULT_LATENCY_SAMPLES
    timeout_s: float = DEFAULT_TIMEOUT_S
    seed: int = DEFAULT_SEED

    def target_bytes(self) -> int:
        """Payload bytes per direction for throughput modes.

        With --size N, exactly N bytes are transferred per direction.  Without
        --size the nominal link line rate (100,000 B/s) times --duration is
        used; the actual elapsed time is reported and may be longer if the
        link sustains less than line rate.
        """
        if self.size is not None:
            return int(self.size)
        return max(1, int(round(self.duration_s * LINK_BYTES_PER_SEC)))

    def warmup_bytes(self) -> int:
        return max(1, min(int(round(self.warmup_s * LINK_BYTES_PER_SEC)), 1_000_000))

    def to_dict(self) -> dict[str, Any]:
        return {
            "modes": list(self.modes),
            "duration_s": self.duration_s,
            "size_bytes": self.size,
            "target_bytes_per_direction": self.target_bytes(),
            "warmup_s": self.warmup_s,
            "warmup_bytes_per_transfer": self.warmup_bytes() if self.warmup_s > 0 else 0,
            "payload_size_bytes": self.payload_size,
            "latency_samples": self.latency_samples,
            "timeout_s": self.timeout_s,
            "seed": self.seed,
            "duplex_independent_rx_seed": independent_rx_seed(self.seed),
            "duplex_independent_tx_seed": independent_tx_seed(self.seed),
            "link_baud": LINK_BAUD,
            "framing": LINK_FRAMING,
        }


def validate_config(config: BenchmarkConfig) -> None:
    if not config.modes:
        raise UsageError("at least one mode is required")
    for mode in config.modes:
        if mode not in MODES:
            raise UsageError(f"unknown mode {mode!r}")
    for option, value in (
        ("--duration", config.duration_s),
        ("--warmup", config.warmup_s),
        ("--timeout", config.timeout_s),
    ):
        if not math.isfinite(value):
            raise UsageError(f"{option} must be a finite number (got {value!r})")
    if config.duration_s <= 0:
        raise UsageError("--duration must be > 0")
    if config.size is not None and config.size <= 0:
        raise UsageError("--size must be > 0")
    if config.warmup_s < 0:
        raise UsageError("--warmup must be >= 0")
    if config.payload_size <= 0 or config.payload_size > 65535:
        raise UsageError("--payload-size must be in 1..65535")
    if config.latency_samples <= 0:
        raise UsageError("--latency-samples must be > 0")
    if config.timeout_s <= 0:
        raise UsageError("--timeout must be > 0")
    if config.seed < 0 or config.seed > 255:
        raise UsageError("--seed must be in 0..255")


def _resolve_hash(label: str, path: str | None, explicit_hash: str | None) -> tuple[str | None, str | None]:
    if path and explicit_hash:
        raise UsageError(f"specify either --{label} PATH or --{label}-hash VALUE, not both")
    if not path:
        return None, explicit_hash
    p = Path(path)
    if not p.is_file():
        raise UsageError(f"--{label} file not found: {path}")
    try:
        digest = sha256_file(p)
    except OSError as exc:
        raise UsageError(f"could not hash --{label} file {path}: {exc}") from exc
    return str(p), digest


def build_device_info(args: argparse.Namespace) -> dict[str, Any]:
    image_path, image_sha = _resolve_hash("image", getattr(args, "image", None), getattr(args, "image_hash", None))
    sketch_path, sketch_sha = _resolve_hash("sketch", getattr(args, "sketch", None), getattr(args, "sketch_hash", None))
    return {
        "board_revision": getattr(args, "board_revision", None),
        "board_hash": getattr(args, "board_hash", None),
        "firmware_image_path": image_path,
        "image_sha256": image_sha,
        "sketch_path": sketch_path,
        "sketch_sha256": sketch_sha,
        "notes": getattr(args, "device_notes", None),
    }


def pyserial_status() -> tuple[bool, str | None]:
    try:
        import serial  # type: ignore[import-not-found]
    except Exception:
        return False, None
    return True, str(getattr(serial, "__version__", "unknown"))


def collect_host_info(
    *,
    port: str | None,
    port_info: Mapping[str, Any] | None = None,
    usb_notes: str | None = None,
    driver_notes: str | None = None,
    host_notes: str | None = None,
) -> dict[str, Any]:
    available, version = pyserial_status()
    return {
        "os": platform.platform(),
        "system": platform.system(),
        "release": platform.release(),
        "python": platform.python_version(),
        "pyserial_available": available,
        "pyserial_version": version,
        "port": port,
        "port_info": dict(port_info) if port_info else None,
        "operating_mode": "probe_fixed_1mbaud",
        "line_coding_note": (
            "CDC line coding is virtual metadata; the physical 16U2<->2560 link is "
            "fixed at 1,000,000 baud 8N1. Never open at 115200 (bootloader pass-through)."
        ),
        "host_baud": LINK_BAUD,
        "link_baud": LINK_BAUD,
        "framing": LINK_FRAMING,
        "serial_settings": {
            "baudrate": LINK_BAUD,
            "bytesize": 8,
            "parity": "N",
            "stopbits": 1,
            "flow_control": "none",
        },
        "usb_scheduling_notes": usb_notes,
        "driver_notes": driver_notes,
        "host_notes": host_notes,
    }


def serial_port_info(port: str) -> dict[str, Any] | None:
    """Best-effort pyserial list_ports metadata; never required."""
    try:
        from serial.tools import list_ports  # type: ignore[import-not-found]
    except Exception:
        return None
    try:
        target = port.replace("\\\\.\\", "").lower()
        for info in list_ports.comports():
            if str(info.device).lower() == target or str(info.device).lower() == port.lower():
                return {
                    "device": info.device,
                    "description": info.description,
                    "hwid": info.hwid,
                    "manufacturer": getattr(info, "manufacturer", None),
                    "product": getattr(info, "product", None),
                    "vid": getattr(info, "vid", None),
                    "pid": getattr(info, "pid", None),
                    "serial_number": getattr(info, "serial_number", None),
                    "location": getattr(info, "location", None),
                    "interface": getattr(info, "interface", None),
                }
    except Exception:
        return None
    return None


# ---------------------------------------------------------------------------
# Result dataclasses
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class TransferOutcome:
    payload_bytes: int
    sent_bytes: int
    received_bytes: int
    got: int
    expected_sum16: int | None
    device_sum16: int | None
    host_elapsed_s: float
    device_elapsed_ms: float | None
    verified: bool
    mismatch_count: int = 0
    host_read_errors: int = 0
    host_write_errors: int = 0
    counters: dict[str, int | None] = dataclasses.field(default_factory=dict)
    notes: list[str] = dataclasses.field(default_factory=list)
    # Independent full-duplex (DUPLEX) direction details; None for other modes.
    host_rx_sum16: int | None = None
    expected_tx_sum16: int | None = None
    device_tx_sent: int | None = None
    device_tx_sum16: int | None = None


# ---------------------------------------------------------------------------
# Serial port transport (pyserial imported lazily; no import at module load)
# ---------------------------------------------------------------------------


class SerialLine:
    """Buffered line/exact-read wrapper around an opened pyserial Serial."""

    def __init__(self, ser: Any, timeout_s: float):
        self.ser = ser
        self.timeout_s = timeout_s
        self._buf = bytearray()

    def reset_input(self) -> None:
        self._buf.clear()
        try:
            self.ser.reset_input_buffer()
        except Exception as exc:  # noqa: BLE001 - serial backend errors
            raise HardwareError(f"serial reset_input_buffer failed: {exc}") from exc

    def write(self, data: bytes | bytearray | memoryview) -> None:
        raw = bytes(data)
        offset = 0
        try:
            while offset < len(raw):
                written = self.ser.write(raw[offset:])
                if not written:
                    raise HardwareError("serial write returned 0 bytes")
                offset += int(written)
        except HardwareError:
            raise
        except Exception as exc:  # noqa: BLE001 - serial backend errors
            raise HardwareError(f"serial write failed: {exc}") from exc

    def flush(self) -> None:
        try:
            self.ser.flush()
        except Exception as exc:  # noqa: BLE001 - serial backend errors
            raise HardwareError(f"serial flush failed: {exc}") from exc

    def _read_some(self, want: int, deadline: float) -> bytes:
        now = time.perf_counter()
        if now >= deadline:
            raise ProtocolError("timeout waiting for serial data")
        try:
            data = self.ser.read(want)
        except Exception as exc:  # noqa: BLE001 - serial backend errors
            raise HardwareError(f"serial read failed: {exc}") from exc
        return bytes(data or b"")

    def read_line(self, deadline: float) -> str:
        while True:
            idx = self._buf.find(b"\n")
            if idx >= 0:
                raw = bytes(self._buf[: idx + 1])
                del self._buf[: idx + 1]
                return raw.decode("ascii", errors="replace").strip()
            if time.perf_counter() >= deadline:
                raise ProtocolError("timeout waiting for response line")
            try:
                waiting = int(getattr(self.ser, "in_waiting", 0) or 0)
            except Exception:  # noqa: BLE001 - some fake/OS serial objects may not expose it
                waiting = 0
            want = min(256, waiting) if waiting > 0 else 1
            chunk = self._read_some(max(1, want), deadline)
            if chunk:
                self._buf.extend(chunk)

    def read_exact(self, size: int, deadline: float) -> bytes:
        if size <= 0:
            return b""
        out = bytearray()
        if self._buf:
            take = min(size, len(self._buf))
            out.extend(self._buf[:take])
            del self._buf[:take]
        while len(out) < size:
            if time.perf_counter() >= deadline:
                raise ProtocolError(f"timeout waiting for {size} bytes (got {len(out)})")
            try:
                waiting = int(getattr(self.ser, "in_waiting", 0) or 0)
            except Exception:  # noqa: BLE001
                waiting = 0
            remaining = size - len(out)
            if waiting > 0:
                want = min(remaining, waiting)
            else:
                want = min(remaining, 64)
            chunk = self._read_some(max(1, want), deadline)
            if chunk:
                out.extend(chunk)
        return bytes(out)

    def close(self) -> None:
        try:
            self.ser.close()
        except Exception:  # noqa: BLE001 - best-effort close
            pass


class BenchDevice(Protocol):
    simulated: bool

    def reset(self) -> None: ...

    def ping(self, seq: int) -> int: ...

    def stats(self) -> dict[str, int | None]: ...

    def sink(self, n: int, seed: int, chunk_size: int, timeout_s: float) -> TransferOutcome: ...

    def source(self, n: int, seed: int, chunk_size: int, timeout_s: float) -> TransferOutcome: ...

    def echo(self, n: int, seed: int, chunk_size: int, timeout_s: float) -> TransferOutcome: ...

    def duplex_independent(
        self, n: int, rx_seed: int, tx_seed: int, chunk_size: int, timeout_s: float
    ) -> TransferOutcome: ...

    def close(self) -> None: ...


def parse_done_line(line: str) -> dict[str, Any]:
    parts = line.strip().split()
    if len(parts) < 2 or parts[0] != "DONE":
        raise ProtocolError(f"malformed DONE line: {line!r}")
    cmd = parts[1]
    if cmd == "DUPLEX":
        if len(parts) != 12:
            raise ProtocolError(f"malformed DONE DUPLEX line: {line!r}")
        try:
            return {
                "cmd": "DUPLEX",
                "n": int(parts[2]),
                "got": int(parts[3]),
                "rx_got": int(parts[3]),
                "sum16": int(parts[4]) & 0xFFFF,
                "rx_sum16": int(parts[4]) & 0xFFFF,
                "tx_sent": int(parts[5]),
                "tx_sum16": int(parts[6]) & 0xFFFF,
                "elapsed_us": int(parts[7]),
                "counters": {
                    "rx_overflow": int(parts[8]),
                    "rx_framing": int(parts[9]),
                    "rx_parity": int(parts[10]),
                    "rx_data_overrun": int(parts[11]),
                },
            }
        except ValueError as exc:
            raise ProtocolError(f"malformed numeric field in DONE DUPLEX line: {line!r}") from exc
    if len(parts) != 10:
        raise ProtocolError(f"malformed DONE line: {line!r}")
    try:
        return {
            "cmd": cmd,
            "n": int(parts[2]),
            "got": int(parts[3]),
            "sum16": int(parts[4]) & 0xFFFF,
            "elapsed_us": int(parts[5]),
            "counters": {
                "rx_overflow": int(parts[6]),
                "rx_framing": int(parts[7]),
                "rx_parity": int(parts[8]),
                "rx_data_overrun": int(parts[9]),
            },
        }
    except ValueError as exc:
        raise ProtocolError(f"malformed numeric field in DONE line: {line!r}") from exc


def parse_stats_line(line: str) -> dict[str, int | None]:
    parts = line.strip().split()
    if len(parts) != 8 or parts[0] != "STATS":
        raise ProtocolError(f"malformed STATS line: {line!r}")
    try:
        return {
            "uptime_ms": int(parts[1]),
            "rx_total": int(parts[2]),
            "tx_total": int(parts[3]),
            "rx_overflow": int(parts[4]),
            "rx_framing": int(parts[5]),
            "rx_parity": int(parts[6]),
            "rx_data_overrun": int(parts[7]),
        }
    except ValueError as exc:
        raise ProtocolError(f"malformed numeric field in STATS line: {line!r}") from exc


class SerialBenchDevice:
    """Real hardware peer speaking the reference 2560 protocol."""

    simulated = False

    def __init__(self, line: SerialLine, timeout_s: float = DEFAULT_TIMEOUT_S):
        self.line = line
        self.timeout_s = timeout_s

    # -- low-level command helpers ---------------------------------------

    def _send(self, text: str) -> None:
        self.line.write((text + "\n").encode("ascii"))

    def _deadline(self, extra: float = 0.0) -> float:
        return time.perf_counter() + self.timeout_s + extra

    def _expect_ready(
        self, cmd: str, n: int, seed: int | None = None, tx_seed: int | None = None
    ) -> None:
        if cmd == "SOURCE":
            self._send(f"SOURCE {n} {seed if seed is not None else 0}")
        elif cmd == "DUPLEX":
            self._send(f"DUPLEX {n} {seed if seed is not None else 0} {tx_seed if tx_seed is not None else 0}")
        else:
            self._send(f"{cmd} {n}")
        self.line.flush()
        line = self.line.read_line(self._deadline())
        parts = line.strip().split()
        if len(parts) < 3 or parts[0] != "READY" or parts[1] != cmd:
            raise ProtocolError(f"unexpected READY response for {cmd}: {line!r}")
        try:
            got_n = int(parts[2])
        except ValueError as exc:
            raise ProtocolError(f"malformed READY response for {cmd}: {line!r}") from exc
        if got_n != n:
            raise ProtocolError(f"READY {cmd} expected n={n}, device said {got_n}: {line!r}")
        if cmd == "SOURCE":
            if len(parts) < 4:
                raise ProtocolError(f"READY SOURCE response missing seed: {line!r}")
            try:
                got_seed = int(parts[3])
            except ValueError as exc:
                raise ProtocolError(f"malformed READY SOURCE seed: {line!r}") from exc
            expected_seed = seed if seed is not None else 0
            if got_seed != expected_seed:
                raise ProtocolError(f"READY SOURCE seed mismatch: {line!r}")
        elif cmd == "DUPLEX":
            if len(parts) < 5:
                raise ProtocolError(f"READY DUPLEX response missing seeds: {line!r}")
            try:
                got_rx_seed = int(parts[3])
                got_tx_seed = int(parts[4])
            except ValueError as exc:
                raise ProtocolError(f"malformed READY DUPLEX seeds: {line!r}") from exc
            expected_rx = seed if seed is not None else 0
            expected_tx = tx_seed if tx_seed is not None else 0
            if got_rx_seed != expected_rx or got_tx_seed != expected_tx:
                raise ProtocolError(f"READY DUPLEX seed mismatch: {line!r}")

    def _read_done(self, cmd: str, n: int, wait_from: float) -> dict[str, Any]:
        line = self.line.read_line(wait_from + self.timeout_s)
        done = parse_done_line(line)
        if done["cmd"] != cmd or done["n"] != n:
            raise ProtocolError(f"DONE mismatch: expected {cmd} n={n}, got {line!r}")
        return done

    # -- BenchDevice API --------------------------------------------------

    def reset(self) -> None:
        self.line.reset_input()
        self._send("RESET")
        self.line.flush()
        response = self.line.read_line(self._deadline())
        if response.strip() != "OK RESET":
            raise ProtocolError(f"unexpected RESET response: {response!r}")

    def stats(self) -> dict[str, int | None]:
        self._send("STATS")
        self.line.flush()
        return parse_stats_line(self.line.read_line(self._deadline()))

    def ping(self, seq: int) -> int:
        self._send(f"PING {seq}")
        self.line.flush()
        line = self.line.read_line(self._deadline())
        parts = line.strip().split()
        if len(parts) != 3 or parts[0] != "PONG":
            raise ProtocolError(f"unexpected PING response: {line!r}")
        try:
            if int(parts[1]) != seq:
                raise ProtocolError(f"PONG sequence mismatch: expected {seq}, got {line!r}")
            return int(parts[2])
        except ValueError as exc:
            raise ProtocolError(f"malformed PONG response: {line!r}") from exc

    def sink(self, n: int, seed: int, chunk_size: int, timeout_s: float) -> TransferOutcome:
        self._expect_ready("SINK", n)
        start = time.perf_counter()
        total = 0
        offset = 0
        while offset < n:
            chunk = pattern_chunk(seed, offset, min(chunk_size, n - offset))
            self.line.write(chunk)
            total += sum(chunk)
            offset += len(chunk)
        self.line.flush()
        write_end = time.perf_counter()
        done = self._read_done("SINK", n, write_end)
        end = time.perf_counter()
        expected = fold_sum16(total)
        verified = done["got"] == n and done["sum16"] == expected
        return TransferOutcome(
            payload_bytes=n,
            sent_bytes=n,
            received_bytes=0,
            got=done["got"],
            expected_sum16=expected,
            device_sum16=done["sum16"],
            host_elapsed_s=end - start,
            device_elapsed_ms=done["elapsed_us"] / 1000.0,
            verified=verified,
            mismatch_count=0 if verified else max(1, abs(n - done["got"])),
            counters=done["counters"],
        )

    def source(self, n: int, seed: int, chunk_size: int, timeout_s: float) -> TransferOutcome:
        self._expect_ready("SOURCE", n, seed)
        start = time.perf_counter()
        got = 0
        mismatch = 0
        host_sum = 0
        while got < n:
            want = min(chunk_size, n - got)
            chunk = self.line.read_exact(want, time.perf_counter() + timeout_s)
            expected_chunk = pattern_chunk(seed, got, len(chunk))
            if chunk != expected_chunk:
                mismatch += sum(1 for a, b in zip(chunk, expected_chunk) if a != b)
            host_sum += sum(chunk)
            got += len(chunk)
        done = self._read_done("SOURCE", n, time.perf_counter())
        end = time.perf_counter()
        expected = pattern_sum16(seed, n)
        verified = mismatch == 0 and got == n and done["got"] == n and done["sum16"] == expected
        return TransferOutcome(
            payload_bytes=n,
            sent_bytes=0,
            received_bytes=n,
            got=done["got"],
            expected_sum16=expected,
            device_sum16=done["sum16"],
            host_elapsed_s=end - start,
            device_elapsed_ms=done["elapsed_us"] / 1000.0,
            verified=verified,
            mismatch_count=mismatch,
            counters=done["counters"],
        )

    def echo(self, n: int, seed: int, chunk_size: int, timeout_s: float) -> TransferOutcome:
        self._expect_ready("ECHO", n)
        start = time.perf_counter()
        read_state: dict[str, Any] = {"got": 0, "mismatch": 0, "sum": 0, "error": None}

        def reader() -> None:
            try:
                got = 0
                while got < n:
                    want = min(chunk_size, n - got)
                    chunk = self.line.read_exact(want, time.perf_counter() + timeout_s)
                    expected_chunk = pattern_chunk(seed, got, len(chunk))
                    if chunk != expected_chunk:
                        read_state["mismatch"] += sum(1 for a, b in zip(chunk, expected_chunk) if a != b)
                    read_state["sum"] += sum(chunk)
                    got += len(chunk)
                read_state["got"] = got
            except Exception as exc:  # noqa: BLE001 - propagated to the caller below
                read_state["error"] = exc

        thread = threading.Thread(target=reader, name="benchmark-reader", daemon=True)
        thread.start()
        try:
            offset = 0
            while offset < n:
                chunk = pattern_chunk(seed, offset, min(chunk_size, n - offset))
                self.line.write(chunk)
                offset += len(chunk)
            self.line.flush()
        finally:
            thread.join(timeout=timeout_s + n / 20_000.0 + 2.0)
        if thread.is_alive():
            raise ProtocolError(f"echo reader did not finish within timeout (got {read_state['got']}/{n})")
        if read_state["error"] is not None:
            error = read_state["error"]
            if isinstance(error, BenchmarkError):
                raise error
            raise ProtocolError(f"echo read failed: {error}") from error
        done = self._read_done("ECHO", n, time.perf_counter())
        end = time.perf_counter()
        expected = pattern_sum16(seed, n)
        verified = (
            read_state["got"] == n
            and read_state["mismatch"] == 0
            and done["got"] == n
            and done["sum16"] == expected
            and fold_sum16(read_state["sum"]) == expected
        )
        return TransferOutcome(
            payload_bytes=n,
            sent_bytes=n,
            received_bytes=n,
            got=done["got"],
            expected_sum16=expected,
            device_sum16=done["sum16"],
            host_elapsed_s=end - start,
            device_elapsed_ms=done["elapsed_us"] / 1000.0,
            verified=verified,
            mismatch_count=int(read_state["mismatch"]),
            counters=done["counters"],
            notes=["Full-duplex loopback/echo; both directions carry payload simultaneously."],
        )

    def duplex_independent(
        self, n: int, rx_seed: int, tx_seed: int, chunk_size: int, timeout_s: float
    ) -> TransferOutcome:
        """Independent full-duplex DUPLEX transfer (no echo/clock lockstep)."""
        self._expect_ready("DUPLEX", n, rx_seed, tx_seed)
        start = time.perf_counter()
        read_state: dict[str, Any] = {"got": 0, "mismatch": 0, "sum": 0, "error": None}

        def reader() -> None:
            try:
                got = 0
                while got < n:
                    want = min(chunk_size, n - got)
                    chunk = self.line.read_exact(want, time.perf_counter() + timeout_s)
                    expected_chunk = pattern_chunk(tx_seed, got, len(chunk))
                    if chunk != expected_chunk:
                        read_state["mismatch"] += sum(1 for a, b in zip(chunk, expected_chunk) if a != b)
                    read_state["sum"] += sum(chunk)
                    got += len(chunk)
                read_state["got"] = got
            except Exception as exc:  # noqa: BLE001 - propagated to the caller below
                read_state["error"] = exc

        thread = threading.Thread(target=reader, name="benchmark-duplex-reader", daemon=True)
        thread.start()
        write_error: Exception | None = None
        try:
            offset = 0
            while offset < n:
                chunk = pattern_chunk(rx_seed, offset, min(chunk_size, n - offset))
                self.line.write(chunk)
                offset += len(chunk)
            self.line.flush()
        except Exception as exc:  # noqa: BLE001 - captured so the reader can be joined
            write_error = exc
        finally:
            thread.join(timeout=timeout_s + n / 20_000.0 + 1.0)
        if thread.is_alive():
            raise ProtocolError(
                f"duplex-independent reader did not finish within timeout (got {read_state['got']}/{n})"
            )
        if write_error is not None:
            if isinstance(write_error, BenchmarkError):
                raise write_error
            raise ProtocolError(f"duplex-independent write failed: {write_error}") from write_error
        if read_state["error"] is not None:
            error = read_state["error"]
            if isinstance(error, BenchmarkError):
                raise error
            raise ProtocolError(f"duplex-independent read failed: {error}") from error
        done = self._read_done("DUPLEX", n, time.perf_counter())
        end = time.perf_counter()
        rx_expected = pattern_sum16(rx_seed, n)
        tx_expected = pattern_sum16(tx_seed, n)
        host_rx_got = int(read_state["got"])
        host_rx_mismatch = int(read_state["mismatch"])
        host_rx_sum16 = fold_sum16(int(read_state["sum"]))
        device_rx_got = int(done["rx_got"])
        device_rx_sum16 = int(done["rx_sum16"])
        device_tx_sent = int(done["tx_sent"])
        device_tx_sum16 = int(done["tx_sum16"])
        counters_zero = all(int(done["counters"].get(key, 0) or 0) == 0 for key in COUNTER_KEYS)
        verified = (
            host_rx_got == n
            and host_rx_mismatch == 0
            and host_rx_sum16 == tx_expected
            and device_rx_got == n
            and device_rx_sum16 == rx_expected
            and device_tx_sent == n
            and device_tx_sum16 == tx_expected
            and counters_zero
        )
        mismatch_count = (
            host_rx_mismatch
            + max(0, n - host_rx_got)
            + max(0, n - device_rx_got)
            + max(0, n - device_tx_sent)
        )
        if not verified and mismatch_count == 0:
            mismatch_count = 1
        return TransferOutcome(
            payload_bytes=n,
            sent_bytes=n,
            received_bytes=host_rx_got,
            got=device_rx_got,
            expected_sum16=rx_expected,
            device_sum16=device_rx_sum16,
            host_elapsed_s=end - start,
            device_elapsed_ms=done["elapsed_us"] / 1000.0,
            verified=verified,
            mismatch_count=mismatch_count,
            counters=done["counters"],
            notes=[
                f"Independent full-duplex: host TX pattern(rx_seed={rx_seed}) -> 2560 RX; "
                f"2560 TX pattern(tx_seed={tx_seed}) -> host RX (no echo/clock lockstep).",
                "Aggregate is 2 x payload / host elapsed; per-direction rate is payload / host elapsed.",
            ],
            host_rx_sum16=host_rx_sum16,
            expected_tx_sum16=tx_expected,
            device_tx_sent=device_tx_sent,
            device_tx_sum16=device_tx_sum16,
        )

    def close(self) -> None:
        self.line.close()


def open_serial_device(port: str, timeout_s: float) -> tuple[SerialBenchDevice, dict[str, Any]]:
    """Open the real serial port (requires the optional pyserial package)."""
    try:
        import serial  # type: ignore[import-not-found]
    except Exception as exc:
        raise ToolMissingError(
            "pyserial is required for 'run' on a real serial port "
            "(use 'template' or 'self-check' without it). Install it separately "
            "if approved; this tool never installs packages.",
            details={"python": sys.version.split()[0], "port": port},
        ) from exc
    if port is None or not str(port).strip():
        raise UsageError("--port is required for 'run'")
    try:
        ser = serial.Serial()
        ser.port = port
        ser.baudrate = LINK_BAUD
        ser.bytesize = serial.EIGHTBITS
        ser.parity = serial.PARITY_NONE
        ser.stopbits = serial.STOPBITS_ONE
        ser.timeout = 0.02
        ser.write_timeout = max(1.0, timeout_s)
        ser.xonxoff = False
        ser.rtscts = False
        ser.dsrdtr = False
        ser.open()
        # 1,000,000 baud line coding is virtual metadata for the fixed link and
        # is not the 115200 bootloader pass-through coding; never open at 115200
        # for a benchmark run.
        try:
            ser.dtr = False
            ser.rts = False
            ser.reset_input_buffer()
        except Exception:
            pass
    except BenchmarkError:
        raise
    except Exception as exc:  # noqa: BLE001 - pyserial raises SerialException/OSError
        raise HardwareError(
            f"could not open serial port {port!r} at {LINK_BAUD} {LINK_FRAMING}: {exc}",
            details={"port": port, "baud": LINK_BAUD, "framing": LINK_FRAMING},
        ) from exc
    line = SerialLine(ser, timeout_s)
    device = SerialBenchDevice(line, timeout_s=timeout_s)
    available, version = pyserial_status()
    host_info = collect_host_info(port=port, port_info=serial_port_info(port))
    host_info["pyserial_available"] = available
    host_info["pyserial_version"] = version
    return device, host_info


# ---------------------------------------------------------------------------
# In-memory fake device (self-check / unit tests only; never hardware evidence)
# ---------------------------------------------------------------------------


class FakeBenchDevice:
    """Deterministic in-memory 2560 model for host-only validation.

    ``simulated`` is always True.  Its elapsed values are computed from a
    synthetic rate (default 80 kB/s, deliberately below target so a simulated
    run can never look like a passing hardware result).  Fault injection lets
    tests prove that dropped/corrupted transfers are detected.
    """

    simulated = True

    def __init__(self, sim_bps: float = 80_000.0, faults: Mapping[str, Any] | None = None, ping_sleep_s: float = 0.0002):
        self.sim_bps = float(sim_bps)
        self.faults = dict(faults or {})
        self.ping_sleep_s = float(ping_sleep_s)
        self.counters: dict[str, int] = {key: 0 for key in COUNTER_KEYS}
        self.reset_calls = 0
        self.closed = False

    def reset(self) -> None:
        if self.faults.get("fail_reset"):
            raise ProtocolError("simulated RESET failure")
        self.counters = {key: 0 for key in COUNTER_KEYS}
        self.reset_calls += 1

    def ping(self, seq: int) -> int:
        if self.faults.get("fail_ping"):
            raise ProtocolError("simulated PING timeout")
        if self.ping_sleep_s > 0:
            time.sleep(self.ping_sleep_s + (seq % 3) * 0.00002)
        return 10 + seq

    def stats(self) -> dict[str, int | None]:
        return {
            "uptime_ms": 0,
            "rx_total": 0,
            "tx_total": 0,
            "rx_overflow": self._counters()["rx_overflow"],
            "rx_framing": self._counters()["rx_framing"],
            "rx_parity": self._counters()["rx_parity"],
            "rx_data_overrun": self._counters()["rx_data_overrun"],
        }

    def _counters(self) -> dict[str, int]:
        out = dict(self.counters)
        for key in COUNTER_KEYS:
            if key in self.faults:
                out[key] = int(self.faults[key])
        return out

    def _elapsed(self, n: int) -> float:
        return n / self.sim_bps if self.sim_bps > 0 else 0.0

    def sink(self, n: int, seed: int, chunk_size: int, timeout_s: float) -> TransferOutcome:
        if self.faults.get("fail_tx"):
            raise ProtocolError("simulated SINK failure")
        dropped = int(self.faults.get("drop_tx", 0))
        got = max(0, n - dropped)
        expected = pattern_sum16(seed, n)
        if "corrupt_tx" in self.faults:
            device_sum = (expected ^ 0xFFFF) & 0xFFFF
        elif got == n:
            device_sum = expected
        else:
            device_sum = pattern_sum16(seed, got)
        elapsed = self._elapsed(n)
        verified = got == n and device_sum == expected
        return TransferOutcome(
            payload_bytes=n,
            sent_bytes=n,
            received_bytes=0,
            got=got,
            expected_sum16=expected,
            device_sum16=device_sum,
            host_elapsed_s=elapsed,
            device_elapsed_ms=elapsed * 1000.0,
            verified=verified,
            mismatch_count=0 if verified else max(1, n - got),
            counters=self._counters(),
        )

    def source(self, n: int, seed: int, chunk_size: int, timeout_s: float) -> TransferOutcome:
        if self.faults.get("fail_rx"):
            raise ProtocolError("simulated SOURCE failure")
        dropped = int(self.faults.get("drop_rx", 0))
        mismatch = int(self.faults.get("corrupt_rx", 0))
        got = max(0, n - dropped)
        expected = pattern_sum16(seed, n)
        device_sum = expected
        elapsed = self._elapsed(n)
        verified = got == n and mismatch == 0
        return TransferOutcome(
            payload_bytes=n,
            sent_bytes=0,
            received_bytes=got,
            got=n,
            expected_sum16=expected,
            device_sum16=device_sum,
            host_elapsed_s=elapsed,
            device_elapsed_ms=elapsed * 1000.0,
            verified=verified,
            mismatch_count=mismatch + (n - got),
            counters=self._counters(),
        )

    def echo(self, n: int, seed: int, chunk_size: int, timeout_s: float) -> TransferOutcome:
        if self.faults.get("fail_duplex"):
            raise ProtocolError("simulated ECHO failure")
        dropped = int(self.faults.get("drop_duplex", 0))
        mismatch = int(self.faults.get("corrupt_duplex", 0))
        got = max(0, n - dropped)
        expected = pattern_sum16(seed, n)
        elapsed = self._elapsed(n)
        verified = got == n and mismatch == 0
        return TransferOutcome(
            payload_bytes=n,
            sent_bytes=n,
            received_bytes=got,
            got=n,
            expected_sum16=expected,
            device_sum16=expected,
            host_elapsed_s=elapsed,
            device_elapsed_ms=elapsed * 1000.0,
            verified=verified,
            mismatch_count=mismatch + (n - got),
            counters=self._counters(),
            notes=["Full-duplex loopback/echo; both directions carry payload simultaneously."],
        )

    def duplex_independent(
        self, n: int, rx_seed: int, tx_seed: int, chunk_size: int, timeout_s: float
    ) -> TransferOutcome:
        if self.faults.get("fail_duplex_independent"):
            raise ProtocolError("simulated DUPLEX failure")
        drop_rx = int(
            self.faults.get("drop_duplex_independent_rx", self.faults.get("drop_duplex_independent", 0))
        )
        drop_tx = int(
            self.faults.get("drop_duplex_independent_tx", self.faults.get("drop_duplex_independent", 0))
        )
        corrupt_rx = int(
            self.faults.get("corrupt_duplex_independent_rx", self.faults.get("corrupt_duplex_independent", 0))
        )
        corrupt_tx = int(
            self.faults.get("corrupt_duplex_independent_tx", self.faults.get("corrupt_duplex_independent", 0))
        )
        short_tx = int(self.faults.get("short_duplex_independent_tx", 0))
        device_rx_got = max(0, n - drop_rx)
        host_rx_got = max(0, n - drop_tx)
        device_tx_sent = max(0, n - short_tx)
        rx_expected = pattern_sum16(rx_seed, n)
        tx_expected = pattern_sum16(tx_seed, n)
        if corrupt_rx:
            device_rx_sum = (rx_expected ^ 0xFFFF) & 0xFFFF
        elif device_rx_got == n:
            device_rx_sum = rx_expected
        else:
            device_rx_sum = pattern_sum16(rx_seed, device_rx_got)
        device_tx_sum = (tx_expected ^ 0xFFFF) & 0xFFFF if corrupt_tx else tx_expected
        host_rx_sum = (tx_expected ^ 0xFFFF) & 0xFFFF if corrupt_tx else tx_expected
        counters = self._counters()
        counters_zero = all(int(value or 0) == 0 for value in counters.values())
        verified = (
            device_rx_got == n
            and device_rx_sum == rx_expected
            and host_rx_got == n
            and corrupt_tx == 0
            and host_rx_sum == tx_expected
            and device_tx_sent == n
            and device_tx_sum == tx_expected
            and counters_zero
        )
        mismatch = (
            corrupt_rx
            + corrupt_tx
            + max(0, n - device_rx_got)
            + max(0, n - host_rx_got)
            + max(0, n - device_tx_sent)
        )
        if not verified and mismatch == 0:
            mismatch = 1
        elapsed = self._elapsed(n)
        return TransferOutcome(
            payload_bytes=n,
            sent_bytes=n,
            received_bytes=host_rx_got,
            got=device_rx_got,
            expected_sum16=rx_expected,
            device_sum16=device_rx_sum,
            host_elapsed_s=elapsed,
            device_elapsed_ms=elapsed * 1000.0,
            verified=verified,
            mismatch_count=mismatch,
            counters=counters,
            notes=[
                f"Independent full-duplex: host TX pattern(rx_seed={rx_seed}) -> 2560 RX; "
                f"2560 TX pattern(tx_seed={tx_seed}) -> host RX (no echo/clock lockstep).",
                "Aggregate is 2 x payload / host elapsed; per-direction rate is payload / host elapsed.",
            ],
            host_rx_sum16=host_rx_sum,
            expected_tx_sum16=tx_expected,
            device_tx_sent=device_tx_sent,
            device_tx_sum16=device_tx_sum,
        )

    def close(self) -> None:
        self.closed = True


# ---------------------------------------------------------------------------
# Measurement orchestration
# ---------------------------------------------------------------------------


def _empty_counters() -> dict[str, None]:
    return {
        "device_rx_overflow": None,
        "device_framing": None,
        "device_parity": None,
        "device_data_overrun": None,
        "host_read_errors": None,
        "host_write_errors": None,
        "mismatch_count": None,
    }


def _counter_fields(outcome: TransferOutcome) -> dict[str, int]:
    c = outcome.counters
    return {
        "device_rx_overflow": int(c.get("rx_overflow", 0) or 0),
        "device_framing": int(c.get("rx_framing", 0) or 0),
        "device_parity": int(c.get("rx_parity", 0) or 0),
        "device_data_overrun": int(c.get("rx_data_overrun", 0) or 0),
        "host_read_errors": int(outcome.host_read_errors),
        "host_write_errors": int(outcome.host_write_errors),
        "mismatch_count": int(outcome.mismatch_count),
    }


def _mode_direction(mode: str) -> str:
    return {
        "tx": "pc_to_mcu",
        "rx": "mcu_to_pc",
        "duplex": "full_duplex_loopback",
        "duplex-independent": "full_duplex_independent",
    }[mode]


def _throughput_entry(mode: str, outcome: TransferOutcome, simulated: bool) -> dict[str, Any]:
    n = int(outcome.payload_bytes)
    full_duplex = mode in FULL_DUPLEX_MODES
    raw_kbps = kbps_from_bytes(n, outcome.host_elapsed_s)
    raw_aggregate = kbps_from_bytes(2 * n, outcome.host_elapsed_s) if full_duplex else None
    kbps = _round_or_none(raw_kbps, 3)
    aggregate = _round_or_none(raw_aggregate, 3)
    device_kbps = _round_or_none(device_kbps_from_ms(n, outcome.device_elapsed_ms), 3)
    target_met = None if simulated else evaluate_target(mode, outcome.verified, raw_kbps, raw_aggregate)
    notes = list(outcome.notes)
    if mode == "tx":
        notes.append("PC -> 2560 sink transfer; reverse direction idle except command/response.")
    elif mode == "rx":
        notes.append("2560 -> PC source transfer; reverse direction idle except command/response.")
    elif mode == "duplex":
        notes.append("Aggregate is 2 x payload / host elapsed; per-direction rate is payload / host elapsed.")
        notes.append(
            "Loopback ECHO requires 2560 TX to lockstep 16U2 TX; >300 kB is clock-drift limited (B15)."
        )
    elif mode == "duplex-independent":
        notes.append("Aggregate is 2 x payload / host elapsed; per-direction rate is payload / host elapsed.")
        notes.append(
            "Host TX and 2560 TX are independent pattern streams; no echo or clock lockstep (B15)."
        )
    return {
        "mode": mode,
        "direction": _mode_direction(mode),
        "payload_bytes": n,
        "payload_bytes_each_direction": n,
        "aggregate_payload_bytes": 2 * n if full_duplex else n,
        "sent_bytes": int(outcome.sent_bytes),
        "received_bytes": int(outcome.received_bytes),
        "host_elapsed_s": _round_or_none(outcome.host_elapsed_s, 6),
        "device_elapsed_ms": _round_or_none(outcome.device_elapsed_ms, 3),
        "kBps": kbps,
        "aggregate_kBps": aggregate,
        "device_kBps": device_kbps,
        "target_kBps": TARGET_KBPS,
        "target_aggregate_kBps": TARGET_AGGREGATE_KBPS if full_duplex else None,
        "target_met": target_met,
        "verified": bool(outcome.verified),
        "simulated": bool(simulated),
        "got": int(outcome.got),
        "expected_sum16": outcome.expected_sum16,
        "device_sum16": outcome.device_sum16,
        "host_rx_sum16": outcome.host_rx_sum16,
        "expected_tx_sum16": outcome.expected_tx_sum16,
        "device_tx_sent": outcome.device_tx_sent,
        "device_tx_sum16": outcome.device_tx_sum16,
        "errors": _counter_fields(outcome),
        "notes": notes,
    }


def _error_entry(mode: str, config: BenchmarkConfig, simulated: bool, message: str) -> dict[str, Any]:
    full_duplex = mode in FULL_DUPLEX_MODES
    return {
        "mode": mode,
        "direction": _mode_direction(mode) if mode in THROUGHPUT_MODES else "round_trip",
        "payload_bytes": config.target_bytes() if mode in THROUGHPUT_MODES else None,
        "payload_bytes_each_direction": config.target_bytes() if mode in THROUGHPUT_MODES else None,
        "aggregate_payload_bytes": (2 * config.target_bytes()) if full_duplex else None,
        "sent_bytes": None,
        "received_bytes": None,
        "host_elapsed_s": None,
        "device_elapsed_ms": None,
        "kBps": None,
        "aggregate_kBps": None,
        "device_kBps": None,
        "target_kBps": TARGET_KBPS if mode in THROUGHPUT_MODES else None,
        "target_aggregate_kBps": TARGET_AGGREGATE_KBPS if full_duplex else None,
        "target_met": False if not simulated else None,
        "verified": False,
        "simulated": bool(simulated),
        "got": None,
        "expected_sum16": None,
        "device_sum16": None,
        "host_rx_sum16": None,
        "expected_tx_sum16": None,
        "device_tx_sent": None,
        "device_tx_sum16": None,
        "errors": _empty_counters(),
        "error": message,
        "notes": ["Measurement failed; see error field."],
    }


def _latency_entry(config: BenchmarkConfig, simulated: bool, error: str | None = None) -> dict[str, Any]:
    return {
        "mode": "latency",
        "direction": "round_trip",
        "samples": None,
        "requested_samples": config.latency_samples,
        "rtt_ms": {"min": None, "mean": None, "median": None, "p95": None, "max": None, "stdev": None},
        "raw_rtt_ms": [],
        "verified": None if error is None else False,
        "simulated": bool(simulated),
        "error": error,
        "notes": [
            "Host round-trip PING/PONG; includes the 16U2 partial-packet flush timer "
            "and USB frame scheduling. One-way latency is not measured."
        ],
    }


def measure_latency(device: BenchDevice, config: BenchmarkConfig, simulated: bool) -> dict[str, Any]:
    entry = _latency_entry(config, simulated)
    samples_ms: list[float] = []
    errors: list[str] = []
    try:
        for seq in range(config.latency_samples):
            t0 = time.perf_counter()
            device.ping(seq)
            t1 = time.perf_counter()
            samples_ms.append((t1 - t0) * 1000.0)
    except BenchmarkError as exc:
        errors.append(str(exc))
    entry["samples"] = len(samples_ms)
    entry["rtt_ms"] = latency_stats(samples_ms)
    entry["raw_rtt_ms"] = [round(value, 4) for value in samples_ms]
    entry["verified"] = (not errors) and len(samples_ms) == config.latency_samples
    if errors:
        entry["error"] = "; ".join(errors)
    return entry


def run_benchmark(
    device: BenchDevice,
    config: BenchmarkConfig,
    *,
    simulated: bool | None = None,
    device_info: Mapping[str, Any] | None = None,
    host_info: Mapping[str, Any] | None = None,
    invocation: Mapping[str, Any] | None = None,
    label: str | None = None,
) -> dict[str, Any]:
    """Run the requested modes and return a complete JSON-serializable record."""
    validate_config(config)
    if simulated is None:
        simulated = bool(getattr(device, "simulated", False))

    warmup_error: str | None = None
    warmup_performed = False
    if config.warmup_s > 0:
        warmup_performed = True
        wb = config.warmup_bytes()
        try:
            if "tx" in config.modes:
                device.sink(wb, config.seed, config.payload_size, config.timeout_s)
            if "rx" in config.modes:
                device.source(wb, config.seed, config.payload_size, config.timeout_s)
            if "duplex-independent" in config.modes:
                device.duplex_independent(
                    wb,
                    independent_rx_seed(config.seed),
                    independent_tx_seed(config.seed),
                    config.payload_size,
                    config.timeout_s,
                )
            if "duplex" in config.modes:
                device.echo(wb, config.seed, config.payload_size, config.timeout_s)
            if "latency" in config.modes:
                for i in range(3):
                    device.ping(1_000_000 + i)
        except BenchmarkError as exc:
            warmup_error = str(exc)

    # Reset device counters after warmup; a failure here is a hard error.
    device.reset()

    results: dict[str, Any] = {
        "throughput": [],
        "latency": None,
        "warmup": {
            "performed": warmup_performed,
            "seconds_requested": config.warmup_s,
            "bytes_per_transfer": config.warmup_bytes() if warmup_performed else 0,
            "error": warmup_error,
        },
        "errors": {},
    }
    failed = False
    if warmup_error is not None:
        failed = True

    for mode in config.modes:
        if mode == "latency":
            entry = measure_latency(device, config, simulated)
            results["latency"] = entry
            if not entry.get("verified"):
                failed = True
            continue
        n = config.target_bytes()
        try:
            if mode == "tx":
                outcome = device.sink(n, config.seed, config.payload_size, config.timeout_s)
            elif mode == "rx":
                outcome = device.source(n, config.seed, config.payload_size, config.timeout_s)
            elif mode == "duplex-independent":
                outcome = device.duplex_independent(
                    n,
                    independent_rx_seed(config.seed),
                    independent_tx_seed(config.seed),
                    config.payload_size,
                    config.timeout_s,
                )
            elif mode == "duplex":
                outcome = device.echo(n, config.seed, config.payload_size, config.timeout_s)
            else:  # pragma: no cover - validated above
                raise UsageError(f"unknown mode {mode!r}")
        except HardwareError:
            raise
        except BenchmarkError as exc:
            failed = True
            results["throughput"].append(_error_entry(mode, config, simulated, str(exc)))
            continue
        entry = _throughput_entry(mode, outcome, simulated)
        results["throughput"].append(entry)
        if not outcome.verified:
            failed = True
        if not simulated and entry["target_met"] is not True:
            failed = True

    all_verified = (
        warmup_error is None
        and all(entry.get("verified") is True for entry in results["throughput"])
        and (results["latency"] is None or results["latency"].get("verified") is True)
    )
    if not results["throughput"] and results["latency"] is None:
        all_verified = False

    if results["throughput"] and not simulated:
        target_met: bool | None = (
            warmup_error is None
            and all(entry.get("target_met") is True for entry in results["throughput"])
        )
    else:
        target_met = None

    if simulated:
        status = "self_check_simulated"
    elif failed:
        status = "measured_failed"
    else:
        status = "measured"

    limitations = list(LIMITATIONS_COMMON)
    if simulated:
        limitations.insert(0, LIMITATIONS_SIMULATED[0])
    limitations.append(
        "No 16U2/2560 firmware behaviour is changed by this harness; record board revision, "
        "16U2 image SHA-256, sketch SHA-256 and host OS/driver/USB scheduling notes with every run."
    )

    record: dict[str, Any] = {
        "schema": SCHEMA,
        "tool": {"name": TOOL_NAME, "version": TOOL_VERSION},
        "created_utc": utc_now_iso(),
        "status": status,
        "measurement_status": "simulated" if simulated else "hardware",
        "label": label,
        "task": {
            "id": "T18",
            "covers": ["B08", "D06"],
            "hardware_execution": "T24 / E06 (pending; this tool records, it does not claim results without hardware)",
        },
        "device": dict(device_info or {}),
        "host": dict(host_info or {}),
        "config": config.to_dict(),
        "targets": {
            "link_baud": LINK_BAUD,
            "framing": LINK_FRAMING,
            "payload_Bps_per_direction": LINK_BYTES_PER_SEC,
            "payload_kBps_per_direction": TARGET_KBPS,
            "payload_kBps_aggregate": TARGET_AGGREGATE_KBPS,
            "usb_64B_per_1ms_frame_Bps_per_direction": USB_64B_PER_FRAME_BYTES_PER_SEC,
            "usb_64B_per_1ms_frame_kBps_per_direction": USB_64B_PER_FRAME_KBPS,
            "note": (
                "One 64-byte USB bulk packet per 1 ms frame is only 64 kB/s, below the "
                "100 kB/s UART line rate; measured host scheduling must be recorded."
            ),
        },
        "results": results,
        "verdict": {
            "hardware_evidence": not simulated,
            "all_verified": all_verified,
            "target_met": target_met,
            "note": (
                "Simulated self-check; not hardware evidence."
                if simulated
                else "Hardware run; evaluate targets only with recorded host/board metadata."
                if not failed
                else "Hardware run did not pass all verification/target checks; see results."
            ),
        },
        "limitations": limitations,
    }
    if invocation:
        record["invocation"] = dict(invocation)
    return record


def pending_record(
    config: BenchmarkConfig,
    *,
    device_info: Mapping[str, Any] | None = None,
    host_info: Mapping[str, Any] | None = None,
    invocation: Mapping[str, Any] | None = None,
    label: str | None = None,
) -> dict[str, Any]:
    """Build a clearly marked pending-hardware recording template (no numbers)."""
    validate_config(config)
    throughput: list[dict[str, Any]] = []
    for mode in config.modes:
        if mode not in THROUGHPUT_MODES:
            continue
        n = config.target_bytes()
        throughput.append(
            {
                "mode": mode,
                "direction": _mode_direction(mode),
                "payload_bytes": None,
                "planned_payload_bytes": n,
                "payload_bytes_each_direction": None,
                "aggregate_payload_bytes": None,
                "sent_bytes": None,
                "received_bytes": None,
                "host_elapsed_s": None,
                "device_elapsed_ms": None,
                "kBps": None,
                "aggregate_kBps": None,
                "device_kBps": None,
                "target_kBps": TARGET_KBPS,
                "target_aggregate_kBps": TARGET_AGGREGATE_KBPS if mode in FULL_DUPLEX_MODES else None,
                "target_met": None,
                "verified": None,
                "simulated": False,
                "got": None,
                "expected_sum16": None,
                "device_sum16": None,
                "host_rx_sum16": None,
                "expected_tx_sum16": None,
                "device_tx_sent": None,
                "device_tx_sum16": None,
                "errors": _empty_counters(),
                "notes": ["PENDING HARDWARE: no measurement recorded (T24/E06)."],
            }
        )
    latency = _latency_entry(config, simulated=False) if "latency" in config.modes else None
    if latency is not None:
        latency["notes"] = [
            "PENDING HARDWARE: no latency samples recorded (T24/E06).",
            "RTT includes the 16U2 partial-packet flush timer and USB frame scheduling.",
        ]
    record: dict[str, Any] = {
        "schema": SCHEMA,
        "tool": {"name": TOOL_NAME, "version": TOOL_VERSION},
        "created_utc": utc_now_iso(),
        "status": "pending_hardware",
        "measurement_status": "pending_hardware",
        "label": label,
        "task": {
            "id": "T18",
            "covers": ["B08", "D06"],
            "hardware_execution": "T24 / E06 (pending; no hardware measurements recorded)",
        },
        "device": dict(device_info or {}),
        "host": dict(host_info or {}),
        "config": config.to_dict(),
        "targets": {
            "link_baud": LINK_BAUD,
            "framing": LINK_FRAMING,
            "payload_Bps_per_direction": LINK_BYTES_PER_SEC,
            "payload_kBps_per_direction": TARGET_KBPS,
            "payload_kBps_aggregate": TARGET_AGGREGATE_KBPS,
            "usb_64B_per_1ms_frame_Bps_per_direction": USB_64B_PER_FRAME_BYTES_PER_SEC,
            "usb_64B_per_1ms_frame_kBps_per_direction": USB_64B_PER_FRAME_KBPS,
            "note": (
                "One 64-byte USB bulk packet per 1 ms frame is only 64 kB/s, below the "
                "100 kB/s UART line rate; measured host scheduling must be recorded."
            ),
        },
        "results": {
            "throughput": throughput,
            "latency": latency,
            "warmup": {"performed": None, "seconds_requested": config.warmup_s, "bytes_per_transfer": None, "error": None},
            "errors": {},
        },
        "verdict": {
            "hardware_evidence": False,
            "all_verified": None,
            "target_met": None,
            "note": "PENDING HARDWARE: no measurements recorded; bench execution remains T24/E06.",
        },
        "limitations": [LIMITATIONS_PENDING[0], *LIMITATIONS_COMMON],
    }
    if invocation:
        record["invocation"] = dict(invocation)
    return record


# ---------------------------------------------------------------------------
# Result renderers (JSON / CSV / Markdown)
# ---------------------------------------------------------------------------


def render_markdown(record: Mapping[str, Any]) -> str:
    status = str(record.get("status", ""))
    lines: list[str] = []
    lines.append("# ATmega16U2 Bridge Benchmark (B08 / D06)")
    lines.append("")
    lines.append(f"**Status:** `{status}`  ")
    lines.append(f"**Created (UTC):** {record.get('created_utc')}  ")
    lines.append(f"**Tool:** {record.get('tool', {}).get('name')} {record.get('tool', {}).get('version')}  ")
    if record.get("label"):
        lines.append(f"**Label:** {record.get('label')}  ")
    lines.append("")
    if status == "pending_hardware":
        lines.append("> **PENDING HARDWARE (T24 / E06): no measurements have been recorded.**")
        lines.append("> This is a recording template only; every achieved value below is blank, not zero.")
    elif status == "self_check_simulated" or record.get("measurement_status") == "simulated":
        lines.append("> **SELF-CHECK SIMULATION ONLY (not hardware evidence).**")
        lines.append("> Values come from an in-memory fake device and cannot support a performance claim.")
    elif status == "measured_failed":
        lines.append("> **Hardware run did not pass all verification/target checks.** See error fields/notes.")
    else:
        lines.append("> **Hardware measurement recorded.** Follow the limitations and host scheduling notes.")
    lines.append("")

    lines.append("## Targets (locked link contract)")
    lines.append("")
    lines.append("| Metric | Target |")
    lines.append("|---|---|")
    lines.append(f"| Link | {LINK_BAUD:,} baud, {LINK_FRAMING}, full duplex (fixed) |")
    lines.append(f"| PC -> 2560 | {TARGET_KBPS:g} kB/s (100,000 B/s) |")
    lines.append(f"| 2560 -> PC | {TARGET_KBPS:g} kB/s (100,000 B/s) |")
    lines.append(f"| Full-duplex aggregate | {TARGET_AGGREGATE_KBPS:g} kB/s |")
    lines.append(
        f"| USB FS 64 B/frame model | {USB_64B_PER_FRAME_KBPS:g} kB/s per direction at one 64 B packet per 1 ms frame "
        "(below 100 kB/s; host scheduling caveat) |"
    )
    lines.append("")

    lines.append("## Recording metadata")
    lines.append("")
    dev = record.get("device", {}) or {}
    host = record.get("host", {}) or {}
    rows = [
        ("Board revision", dev.get("board_revision")),
        ("Board hash", dev.get("board_hash")),
        ("16U2 image SHA-256", dev.get("image_sha256")),
        ("16U2 image path", dev.get("firmware_image_path")),
        ("2560 sketch SHA-256", dev.get("sketch_sha256")),
        ("2560 sketch path", dev.get("sketch_path")),
        ("Device notes", dev.get("notes")),
        ("Host OS", host.get("os")),
        ("Python", host.get("python")),
        ("pyserial", host.get("pyserial_version")),
        ("Serial port", host.get("port")),
        ("Port info", json.dumps(host.get("port_info"), sort_keys=True) if host.get("port_info") else None),
        ("Host baud / framing", f"{host.get('host_baud')} / {host.get('framing')}"),
        ("Link baud / framing", f"{host.get('link_baud')} / {host.get('framing')}"),
        ("USB scheduling notes", host.get("usb_scheduling_notes")),
        ("Driver notes", host.get("driver_notes")),
        ("Host notes", host.get("host_notes")),
    ]
    lines.append("| Field | Value |")
    lines.append("|---|---|")
    for key, value in rows:
        text = "pending" if value is None or value == "" else str(value)
        text = text.replace("|", "\\|").replace("\n", " ")
        lines.append(f"| {key} | {text} |")
    lines.append("")

    cfg = record.get("config", {}) or {}
    lines.append("## Configuration")
    lines.append("")
    lines.append("| Field | Value |")
    lines.append("|---|---|")
    for key in (
        "modes",
        "duration_s",
        "size_bytes",
        "target_bytes_per_direction",
        "warmup_s",
        "warmup_bytes_per_transfer",
        "payload_size_bytes",
        "latency_samples",
        "timeout_s",
        "seed",
        "duplex_independent_rx_seed",
        "duplex_independent_tx_seed",
        "link_baud",
        "framing",
    ):
        value = cfg.get(key)
        lines.append(f"| {key} | {json.dumps(value) if isinstance(value, list) else value} |")
    lines.append("")

    lines.append("## Throughput results")
    lines.append("")
    lines.append(
        "| Mode | Direction | Payload bytes | Host elapsed (s) | Device elapsed (ms) | kB/s | "
        "Aggregate kB/s | Device kB/s | Target kB/s | Target met | Verified | Simulated |"
    )
    lines.append("|---|---|---:|---:|---:|---:|---:|---:|---:|---|---|---|")
    throughput = (record.get("results", {}) or {}).get("throughput", []) or []
    if not throughput:
        lines.append("| (none) | - | - | - | - | - | - | - | - | - | - | - |")
    for entry in throughput:
        def fmt(value: Any) -> str:
            if value is None:
                return "pending"
            if isinstance(value, bool):
                return "yes" if value else "no"
            return str(value)

        lines.append(
            "| {mode} | {direction} | {bytes} | {host} | {device} | {kbps} | {agg} | {dev_kbps} | "
            "{target} | {met} | {verified} | {sim} |".format(
                mode=entry.get("mode"),
                direction=entry.get("direction"),
                bytes=fmt(entry.get("payload_bytes")),
                host=fmt(entry.get("host_elapsed_s")),
                device=fmt(entry.get("device_elapsed_ms")),
                kbps=fmt(entry.get("kBps")),
                agg=fmt(entry.get("aggregate_kBps")),
                dev_kbps=fmt(entry.get("device_kBps")),
                target=fmt(entry.get("target_kBps")),
                met=fmt(entry.get("target_met")),
                verified=fmt(entry.get("verified")),
                sim=fmt(entry.get("simulated")),
            )
        )
    lines.append("")

    independent = [entry for entry in throughput if entry.get("mode") == "duplex-independent"]
    if independent:
        lines.append("## Independent full-duplex verification")
        lines.append("")
        lines.append(
            "Independent streams: host TX uses pattern(rx_seed) into the 2560 RX, 2560 TX generates "
            "pattern(tx_seed) into the host RX; no echo or clock lockstep (B15)."
        )
        lines.append("")
        lines.append(
            "| Mode | Payload bytes/dir | Host TX sent | Device RX got | RX sum16 expected/device | "
            "Device TX sent | TX sum16 expected/device | Host RX got | Host RX sum16 | "
            "Mismatch count | Verified |"
        )
        lines.append("|---|---:|---:|---:|---|---:|---|---:|---:|---:|---|")
        for entry in independent:
            def ifmt(value: Any) -> str:
                if value is None:
                    return "pending"
                if isinstance(value, bool):
                    return "yes" if value else "no"
                return str(value)

            err = entry.get("errors") if isinstance(entry.get("errors"), Mapping) else {}
            rx_sums = f"{ifmt(entry.get('expected_sum16'))} / {ifmt(entry.get('device_sum16'))}"
            tx_sums = f"{ifmt(entry.get('expected_tx_sum16'))} / {ifmt(entry.get('device_tx_sum16'))}"
            lines.append(
                f"| {entry.get('mode')} | {ifmt(entry.get('payload_bytes'))} | "
                f"{ifmt(entry.get('sent_bytes'))} | {ifmt(entry.get('got'))} | {rx_sums} | "
                f"{ifmt(entry.get('device_tx_sent'))} | {tx_sums} | "
                f"{ifmt(entry.get('received_bytes'))} | {ifmt(entry.get('host_rx_sum16'))} | "
                f"{ifmt(err.get('mismatch_count'))} | {ifmt(entry.get('verified'))} |"
            )
        lines.append("")

    latency = (record.get("results", {}) or {}).get("latency")
    lines.append("## Latency (round trip)")
    lines.append("")
    if latency:
        stats = latency.get("rtt_ms", {}) or {}

        def lfmt(v: Any) -> str:
            return "pending" if v is None else str(v)

        lines.append(
            f"Samples: {lfmt(latency.get('samples'))} / {latency.get('requested_samples')}; "
            f"verified: {'pending' if latency.get('verified') is None else ('yes' if latency.get('verified') else 'no')}"
        )
        lines.append("")
        lines.append("| min ms | mean ms | median ms | p95 ms | max ms | stdev ms |")
        lines.append("|---:|---:|---:|---:|---:|---:|")
        lines.append(
            f"| {lfmt(stats.get('min'))} | {lfmt(stats.get('mean'))} | {lfmt(stats.get('median'))} | "
            f"{lfmt(stats.get('p95'))} | {lfmt(stats.get('max'))} | {lfmt(stats.get('stdev'))} |"
        )
        lines.append("")
        lines.append(
            "RTT includes the 16U2 `MSP430PROG_IN_FLUSH_MS` partial-packet flush timer (default 1 ms) "
            "and USB frame scheduling. One-way latency is not measured."
        )
    else:
        lines.append("Not requested / no latency result.")
    lines.append("")

    lines.append("## Overflow / error counters")
    lines.append("")
    lines.append(
        "| Mode | Device RX overflow | Device framing | Device parity | Device data overrun | "
        "Host read errors | Host write errors | Mismatch count | Error |"
    )
    lines.append("|---|---:|---:|---:|---:|---:|---:|---:|---|")
    entries = list(throughput)
    if latency:
        entries.append(latency)
    for entry in entries:
        err = entry.get("errors")
        if isinstance(err, Mapping):
            def efmt(key: str) -> str:
                value = err.get(key)
                return "pending" if value is None else str(value)

            lines.append(
                f"| {entry.get('mode')} | {efmt('device_rx_overflow')} | {efmt('device_framing')} | "
                f"{efmt('device_parity')} | {efmt('device_data_overrun')} | {efmt('host_read_errors')} | "
                f"{efmt('host_write_errors')} | {efmt('mismatch_count')} | - |"
            )
        else:
            error_text = entry.get("error") or "-"
            lines.append(f"| {entry.get('mode')} | - | - | - | - | - | - | - | {error_text} |")
    lines.append("")

    warmup = (record.get("results", {}) or {}).get("warmup", {}) or {}

    def pfmt(value: Any) -> str:
        return "pending" if value is None else str(value)

    lines.append("## Warm-up and verification")
    lines.append("")
    lines.append(f"- Warm-up requested: {cfg.get('warmup_s')} s; performed: {pfmt(warmup.get('performed'))}; "
                 f"bytes per transfer: {pfmt(warmup.get('bytes_per_transfer'))}; error: {pfmt(warmup.get('error'))}")
    verdict = record.get("verdict", {}) or {}
    lines.append(f"- Hardware evidence: {pfmt(verdict.get('hardware_evidence'))}; all verified: {pfmt(verdict.get('all_verified'))}; "
                 f"target met: {pfmt(verdict.get('target_met'))}")
    if verdict.get("note"):
        lines.append(f"- Note: {verdict.get('note')}")
    lines.append("")

    lines.append("## Limitations and host scheduling caveat")
    lines.append("")
    for item in record.get("limitations", []) or []:
        lines.append(f"- {item}")
    lines.append("")

    inv = record.get("invocation")
    if inv:
        lines.append("## Reproduction")
        lines.append("")
        lines.append("```")
        lines.append(str(inv.get("command", "")))
        lines.append("```")
        lines.append("")
    return "\n".join(lines).rstrip() + "\n"


CSV_FIELDS = (
    "status",
    "measurement_status",
    "created_utc",
    "label",
    "mode",
    "direction",
    "payload_bytes",
    "payload_bytes_each_direction",
    "aggregate_payload_bytes",
    "sent_bytes",
    "received_bytes",
    "host_elapsed_s",
    "device_elapsed_ms",
    "kBps",
    "aggregate_kBps",
    "device_kBps",
    "target_kBps",
    "target_aggregate_kBps",
    "target_met",
    "verified",
    "simulated",
    "latency_samples",
    "latency_min_ms",
    "latency_mean_ms",
    "latency_median_ms",
    "latency_p95_ms",
    "latency_max_ms",
    "device_rx_overflow",
    "device_framing",
    "device_parity",
    "device_data_overrun",
    "host_read_errors",
    "host_write_errors",
    "mismatch_count",
    "got",
    "expected_sum16",
    "device_sum16",
    "host_rx_sum16",
    "expected_tx_sum16",
    "device_tx_sent",
    "device_tx_sum16",
    "board_revision",
    "board_hash",
    "image_sha256",
    "sketch_sha256",
    "port",
    "host_baud",
    "link_baud",
    "error",
    "notes",
)


def _csv_value(value: Any) -> str:
    if value is None:
        return ""
    if isinstance(value, bool):
        return "true" if value else "false"
    return str(value)


def render_csv(record: Mapping[str, Any]) -> str:
    buf = io.StringIO()
    writer = csv.DictWriter(buf, fieldnames=CSV_FIELDS, lineterminator="\n", extrasaction="ignore")
    writer.writeheader()
    dev = record.get("device", {}) or {}
    host = record.get("host", {}) or {}
    base = {
        "status": record.get("status"),
        "measurement_status": record.get("measurement_status"),
        "created_utc": record.get("created_utc"),
        "label": record.get("label"),
        "board_revision": dev.get("board_revision"),
        "board_hash": dev.get("board_hash"),
        "image_sha256": dev.get("image_sha256"),
        "sketch_sha256": dev.get("sketch_sha256"),
        "port": host.get("port"),
        "host_baud": host.get("host_baud"),
        "link_baud": host.get("link_baud"),
    }
    results = record.get("results", {}) or {}
    for entry in results.get("throughput", []) or []:
        err = entry.get("errors") if isinstance(entry.get("errors"), Mapping) else {}
        row = dict(base)
        row.update(
            {
                "mode": entry.get("mode"),
                "direction": entry.get("direction"),
                "payload_bytes": entry.get("payload_bytes"),
                "payload_bytes_each_direction": entry.get("payload_bytes_each_direction"),
                "aggregate_payload_bytes": entry.get("aggregate_payload_bytes"),
                "sent_bytes": entry.get("sent_bytes"),
                "received_bytes": entry.get("received_bytes"),
                "host_elapsed_s": entry.get("host_elapsed_s"),
                "device_elapsed_ms": entry.get("device_elapsed_ms"),
                "kBps": entry.get("kBps"),
                "aggregate_kBps": entry.get("aggregate_kBps"),
                "device_kBps": entry.get("device_kBps"),
                "target_kBps": entry.get("target_kBps"),
                "target_aggregate_kBps": entry.get("target_aggregate_kBps"),
                "target_met": entry.get("target_met"),
                "verified": entry.get("verified"),
                "simulated": entry.get("simulated"),
                "device_rx_overflow": err.get("device_rx_overflow"),
                "device_framing": err.get("device_framing"),
                "device_parity": err.get("device_parity"),
                "device_data_overrun": err.get("device_data_overrun"),
                "host_read_errors": err.get("host_read_errors"),
                "host_write_errors": err.get("host_write_errors"),
                "mismatch_count": err.get("mismatch_count"),
                "got": entry.get("got"),
                "expected_sum16": entry.get("expected_sum16"),
                "device_sum16": entry.get("device_sum16"),
                "host_rx_sum16": entry.get("host_rx_sum16"),
                "expected_tx_sum16": entry.get("expected_tx_sum16"),
                "device_tx_sent": entry.get("device_tx_sent"),
                "device_tx_sum16": entry.get("device_tx_sum16"),
                "error": entry.get("error"),
                "notes": " | ".join(str(n) for n in (entry.get("notes") or [])),
            }
        )
        writer.writerow({key: _csv_value(row.get(key)) for key in CSV_FIELDS})
    latency = results.get("latency")
    if latency:
        stats = latency.get("rtt_ms", {}) or {}
        row = dict(base)
        row.update(
            {
                "mode": "latency",
                "direction": latency.get("direction", "round_trip"),
                "target_kBps": None,
                "target_met": None,
                "verified": latency.get("verified"),
                "simulated": latency.get("simulated"),
                "latency_samples": latency.get("samples"),
                "latency_min_ms": stats.get("min"),
                "latency_mean_ms": stats.get("mean"),
                "latency_median_ms": stats.get("median"),
                "latency_p95_ms": stats.get("p95"),
                "latency_max_ms": stats.get("max"),
                "error": latency.get("error"),
                "notes": " | ".join(str(n) for n in (latency.get("notes") or [])),
            }
        )
        writer.writerow({key: _csv_value(row.get(key)) for key in CSV_FIELDS})
    return buf.getvalue()


def write_outputs(
    record: Mapping[str, Any],
    *,
    out_dir: str | os.PathLike[str] | None = None,
    json_out: str | os.PathLike[str] | None = None,
    csv_out: str | os.PathLike[str] | None = None,
    markdown_out: str | os.PathLike[str] | None = None,
) -> list[Path]:
    """Write requested output formats; returns the paths written."""
    written: list[Path] = []
    base_paths: dict[str, Path] = {}
    if out_dir is not None:
        base = Path(out_dir) / f"benchmark-{utc_stamp()}"
        base_paths = {
            "json": base.with_suffix(".json"),
            "csv": base.with_suffix(".csv"),
            "markdown": base.with_suffix(".md"),
        }
    if json_out is not None:
        base_paths["json"] = Path(json_out)
    if csv_out is not None:
        base_paths["csv"] = Path(csv_out)
    if markdown_out is not None:
        base_paths["markdown"] = Path(markdown_out)
    if "json" in base_paths:
        _write_text(base_paths["json"], json.dumps(record, indent=2) + "\n")
        written.append(base_paths["json"])
    if "csv" in base_paths:
        _write_text(base_paths["csv"], render_csv(record))
        written.append(base_paths["csv"])
    if "markdown" in base_paths:
        _write_text(base_paths["markdown"], render_markdown(record))
        written.append(base_paths["markdown"])
    return written


# ---------------------------------------------------------------------------
# Built-in host-only self-check (simulated device; NOT hardware evidence)
# ---------------------------------------------------------------------------


def run_self_check() -> list[tuple[str, bool, str]]:
    results: list[tuple[str, bool, str]] = []

    def case(name: str, fn: Callable[[], str | None]) -> None:
        try:
            detail = fn() or ""
            results.append((name, True, detail))
        except Exception as exc:  # noqa: BLE001 - self-check reports any failure
            results.append((name, False, f"{type(exc).__name__}: {exc}"))

    def t_pattern() -> str:
        assert pattern_chunk(DEFAULT_SEED, 0, 4) == bytes(
            ((DEFAULT_SEED + 97 * (i + 1)) & 0xFF) for i in range(4)
        )
        chunk = pattern_chunk(7, 250, 12)
        assert chunk == bytes(((7 + 97 * (i + 1)) & 0xFF) for i in range(250, 262))
        assert pattern_sum(DEFAULT_SEED, 1000) == sum(pattern_chunk(DEFAULT_SEED, 0, 1000))
        assert fold_sum16(0x1FFFE) == 0xFFFF
        assert fold_sum16(0x1FFFF) == 1
        return "pattern chunk/cycle and sum16 fold match the sketch definition"

    def t_stats() -> str:
        stats = latency_stats([1.0, 2.0, 3.0, 4.0, 5.0])
        assert stats["min"] == 1.0 and stats["max"] == 5.0
        assert stats["median"] == 3.0 and stats["mean"] == 3.0
        assert nearest_rank_percentile([1, 2, 3, 4, 5], 95.0) == 5
        assert latency_stats([])["mean"] is None
        return "latency min/mean/median/p95/max/stdev and empty-sample handling"

    def t_math() -> str:
        assert kbps_from_bytes(100_000, 1.0) == 100.0
        assert kbps_from_bytes(64_000, 1.0) == 64.0
        assert evaluate_target("tx", True, 100.0, None) is True
        assert evaluate_target("tx", True, 99.9, None) is False
        assert evaluate_target("duplex", True, 100.0, 200.0) is True
        assert evaluate_target("duplex", True, 99.0, 198.0) is False
        assert evaluate_target("duplex-independent", True, 100.0, 200.0) is True
        assert evaluate_target("duplex-independent", True, 99.0, 198.0) is False
        assert evaluate_target("tx", False, 100.0, None) is False
        assert evaluate_target("tx", None, None, None) is None
        return "decimal kB/s and 100/200 kB/s target evaluation"

    simulated_record: dict[str, Any] = {}

    def t_fake_pipeline() -> str:
        cfg = BenchmarkConfig(
            modes=ALL_MODES,
            duration_s=0.01,
            size=1024,
            warmup_s=0.001,
            payload_size=128,
            latency_samples=5,
            timeout_s=1.0,
        )
        dev = FakeBenchDevice()
        rec = run_benchmark(dev, cfg, simulated=True, device_info={"board_revision": "self-check"}, host_info=collect_host_info(port=None))
        assert rec["status"] == "self_check_simulated"
        assert rec["measurement_status"] == "simulated"
        assert [e["mode"] for e in rec["results"]["throughput"]] == ["tx", "rx", "duplex-independent"]
        assert all(e["verified"] is True for e in rec["results"]["throughput"]), rec["results"]["throughput"]
        ind = rec["results"]["throughput"][2]
        assert ind["aggregate_kBps"] == round(2 * ind["kBps"], 3), ind
        assert ind["target_aggregate_kBps"] == 200.0
        assert ind["sent_bytes"] == 1024 and ind["received_bytes"] == 1024
        assert ind["device_tx_sent"] == 1024
        assert ind["host_rx_sum16"] == ind["expected_tx_sum16"] == ind["device_tx_sum16"]
        assert ind["expected_sum16"] == ind["device_sum16"]
        assert rec["results"]["latency"]["verified"] is True
        assert rec["results"]["latency"]["samples"] == 5
        assert rec["verdict"]["hardware_evidence"] is False
        assert rec["verdict"]["target_met"] is None
        simulated_record.update(rec)
        return "sink/source/independent-duplex/latency via fake device, all verified, marked simulated"

    def t_fake_error_detection() -> str:
        cfg = BenchmarkConfig(modes=("tx",), duration_s=0.001, size=256, warmup_s=0.0, payload_size=64, timeout_s=1.0)
        bad = FakeBenchDevice(faults={"drop_tx": 3})
        rec = run_benchmark(bad, cfg, simulated=True)
        entry = rec["results"]["throughput"][0]
        assert entry["verified"] is False and entry["got"] == 253, entry
        assert rec["verdict"]["all_verified"] is False
        rec2 = run_benchmark(FakeBenchDevice(faults={"fail_tx": True}), cfg, simulated=True)
        assert rec2["results"]["throughput"][0]["verified"] is False
        cfg_ind = BenchmarkConfig(
            modes=("duplex-independent",), duration_s=0.001, size=256, warmup_s=0.0, payload_size=64, timeout_s=1.0
        )
        ind_drop = run_benchmark(
            FakeBenchDevice(faults={"drop_duplex_independent_tx": 2}), cfg_ind, simulated=True
        )["results"]["throughput"][0]
        assert ind_drop["verified"] is False and ind_drop["received_bytes"] == 254, ind_drop
        ind_ovf = run_benchmark(FakeBenchDevice(faults={"rx_overflow": 1}), cfg_ind, simulated=True)[
            "results"
        ]["throughput"][0]
        assert ind_ovf["verified"] is False and ind_ovf["errors"]["device_rx_overflow"] == 1, ind_ovf
        return "dropped bytes, counters and protocol failure are detected, never reported as verified"

    def t_independent() -> str:
        cfg = BenchmarkConfig(
            modes=("duplex-independent",), duration_s=0.001, size=512, warmup_s=0.0, payload_size=64, timeout_s=1.0
        )
        rec = run_benchmark(FakeBenchDevice(sim_bps=100_000.0), cfg, simulated=True)
        entry = rec["results"]["throughput"][0]
        assert entry["direction"] == "full_duplex_independent"
        assert entry["verified"] is True and entry["target_met"] is None
        assert entry["sent_bytes"] == 512 and entry["received_bytes"] == 512 and entry["got"] == 512
        assert entry["expected_sum16"] == entry["device_sum16"]
        assert entry["host_rx_sum16"] == entry["expected_tx_sum16"] == entry["device_tx_sum16"]
        md = render_markdown(rec)
        assert "Independent full-duplex verification" in md
        rows = list(csv.DictReader(io.StringIO(render_csv(rec))))
        assert rows and rows[0]["mode"] == "duplex-independent"
        assert rows[0]["sent_bytes"] == "512" and rows[0]["received_bytes"] == "512"
        return "independent full-duplex verification, labels and reporting"

    def t_template() -> str:
        cfg = BenchmarkConfig(modes=ALL_MODES, duration_s=1.0, warmup_s=0.0)
        rec = pending_record(cfg, device_info={}, host_info=collect_host_info(port=None))
        assert rec["status"] == "pending_hardware"
        assert [e["mode"] for e in rec["results"]["throughput"]] == ["tx", "rx", "duplex-independent"]
        for entry in rec["results"]["throughput"]:
            assert entry["kBps"] is None and entry["verified"] is None and entry["target_met"] is None
        ind = rec["results"]["throughput"][2]
        for key in ("sent_bytes", "received_bytes", "host_rx_sum16", "expected_tx_sum16", "device_tx_sent", "device_tx_sum16"):
            assert ind[key] is None, key
        assert ind["target_aggregate_kBps"] == 200.0
        assert rec["results"]["latency"]["rtt_ms"]["mean"] is None
        md = render_markdown(rec)
        assert "PENDING HARDWARE" in md and "T24" in md and "E06" in md
        assert "Independent full-duplex verification" in md
        csv_text = render_csv(rec)
        rows = list(csv.DictReader(io.StringIO(csv_text)))
        assert rows and all(row["status"] == "pending_hardware" for row in rows)
        assert all(row["kBps"] == "" for row in rows)
        return "pending template has no fabricated numbers in JSON/CSV/Markdown"

    def t_outputs() -> str:
        assert simulated_record, "fake pipeline must run first"
        with tempfile.TemporaryDirectory(prefix="benchmark-selftest-") as td:
            paths = write_outputs(simulated_record, out_dir=td)
            assert len(paths) == 3 and all(p.is_file() for p in paths), paths
            parsed = json.loads(paths[0].read_text(encoding="utf-8")) if paths[0].suffix == ".json" else json.loads(
                next(p for p in paths if p.suffix == ".json").read_text(encoding="utf-8")
            )
            assert parsed["schema"] == SCHEMA
            csv_path = next(p for p in paths if p.suffix == ".csv")
            md_path = next(p for p in paths if p.suffix == ".md")
            assert list(csv.DictReader(io.StringIO(csv_path.read_text(encoding="utf-8"))))
            assert "SELF-CHECK SIMULATION ONLY" in md_path.read_text(encoding="utf-8")
        return "JSON/CSV/Markdown files written and re-parsed"

    case("pattern/checksum framing", t_pattern)
    case("latency statistics", t_stats)
    case("throughput/target math", t_math)
    case("fake-device measurement pipeline", t_fake_pipeline)
    case("fake error/fault detection", t_fake_error_detection)
    case("independent full-duplex reporting", t_independent)
    case("pending-hardware template", t_template)
    case("JSON/CSV/Markdown output", t_outputs)
    return results


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def _add_common_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--out-dir", default=None, help="write benchmark-<UTC>.{json,csv,md} into this directory")
    parser.add_argument("--json-out", default=None, help="exact JSON output path")
    parser.add_argument("--csv-out", default=None, help="exact CSV output path")
    parser.add_argument("--markdown-out", default=None, help="exact Markdown output path")
    parser.add_argument("--quiet", action="store_true", help="do not print the Markdown report to stdout")
    parser.add_argument("--label", default=None, help="free-form run label recorded in the output")
    parser.add_argument("--port", default=None, help="serial port (required for 'run'; optional planning field for 'template')")
    parser.add_argument("--board-revision", default=None, help="Mega 2560 board revision/marking")
    parser.add_argument("--board-hash", default=None, help="board identifier/hash (free form)")
    parser.add_argument("--image", default=None, help="16U2 firmware image file; records SHA-256")
    parser.add_argument("--image-hash", default=None, help="16U2 image hash if the file is not available")
    parser.add_argument("--sketch", default=None, help="2560 benchmark sketch file; records SHA-256")
    parser.add_argument("--sketch-hash", default=None, help="2560 sketch hash if the file is not available")
    parser.add_argument("--device-notes", default=None, help="device setup notes (resonator, board, wiring, sketch)")
    parser.add_argument("--host-notes", default=None, help="host notes (CPU, USB topology, power plan, load)")
    parser.add_argument("--usb-notes", default=None, help="USB scheduling notes (driver, transactions per frame, hub)")
    parser.add_argument("--driver-notes", default=None, help="serial driver/version notes")


def _add_config_options(parser: argparse.ArgumentParser, *, for_run: bool) -> None:
    parser.add_argument(
        "--mode",
        action="append",
        choices=("tx", "rx", "duplex-independent", "duplex", "latency", "all"),
        default=None,
        help="mode to run (repeatable; default: all = tx,rx,duplex-independent,latency). "
        "tx=PC->2560 sink, rx=2560->PC source, duplex-independent=independent full-duplex "
        "streams (sustained >300 kB, B15), duplex=full-duplex ECHO loopback (explicit-only; "
        "clock-drift limited >300 kB), latency=PING RTT",
    )
    parser.add_argument("--duration", type=float, default=DEFAULT_DURATION_S,
                        help="nominal throughput window in seconds at 100,000 B/s line rate (default: 5)")
    parser.add_argument("--size", type=int, default=None,
                        help="exact payload bytes per direction (overrides --duration byte target)")
    parser.add_argument("--warmup", type=float, default=DEFAULT_WARMUP_S,
                        help="warm-up seconds before measured runs (default: 0.5; 0 disables)")
    parser.add_argument("--payload-size", type=int, default=DEFAULT_PAYLOAD_SIZE,
                        help="host chunk size in bytes (default: 1024)")
    parser.add_argument("--latency-samples", type=int, default=DEFAULT_LATENCY_SAMPLES,
                        help="number of PING samples (default: 200)")
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_S,
                        help="per-response/progress timeout in seconds (default: 5)")
    parser.add_argument("--seed", type=int, default=DEFAULT_SEED,
                        help="payload pattern seed 0..255 (default: 0xA5)")
    parser.add_argument("--baud", type=int, default=LINK_BAUD,
                        help=f"host serial line-coding baud (fixed {LINK_BAUD} for the locked contract)")
    if for_run:
        parser.set_defaults(port_required=True)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog=TOOL_NAME,
        description=(
            "Reproducible throughput/latency benchmark harness and recording framework for the "
            "fixed 1 Mbaud 8N1 full-duplex ATmega16U2 <-> ATmega2560 bridge link (B08/D06)."
        ),
        epilog=(
            "No hardware is attached by default: 'template' emits a pending recording template and "
            "'self-check' validates the harness against an in-memory fake device. Real bench "
            "execution requires the reference sketch host/bench_2560/bench_2560.ino, pyserial, and "
            "a serial port; hardware bench execution remains T24/E06. 'all' runs tx, rx, "
            "duplex-independent and latency; ECHO loopback 'duplex' is explicit-only (clock-drift "
            "limited >300 kB, B15). See host/README.md."
        ),
    )
    parser.add_argument("--version", action="version", version=f"{TOOL_NAME} {TOOL_VERSION}")
    sub = parser.add_subparsers(dest="command", metavar="COMMAND")
    sub.required = True

    p = sub.add_parser(
        "template",
        help="write a clearly marked PENDING-HARDWARE recording template (no measurements)",
        description=(
            "Emit a JSON/CSV/Markdown recording template with every measurement field blank and "
            "status=pending_hardware. This is not evidence; hardware execution remains T24/E06."
        ),
    )
    _add_common_options(p)
    _add_config_options(p, for_run=False)
    p.set_defaults(func="template")

    p = sub.add_parser(
        "self-check",
        help="run host-only validation against an in-memory fake device (numbers are simulated)",
        description=(
            "Validate framing/checksum math, latency statistics, target evaluation, the full "
            "measurement pipeline against an in-memory fake device, and JSON/CSV/Markdown output. "
            "The fake numbers are labelled self_check_simulated and are NOT hardware evidence."
        ),
    )
    _add_common_options(p)
    p.set_defaults(func="self-check")

    p = sub.add_parser(
        "run",
        help="run measurements on a real serial port (requires pyserial and the 2560 reference sketch)",
        description=(
            "Open the real serial port at 1,000,000 8N1, talk to the reference ATmega2560 sketch "
            "host/bench_2560/bench_2560.ino, measure tx/rx/duplex-independent/duplex/latency, and "
            "write JSON/CSV/Markdown records. Requires pyserial (optional dependency; never "
            "installed by this tool)."
        ),
    )
    _add_common_options(p)
    _add_config_options(p, for_run=True)
    p.set_defaults(func="run")
    return parser


def _config_from_args(args: argparse.Namespace) -> BenchmarkConfig:
    modes = resolve_modes(args.mode)
    cfg = BenchmarkConfig(
        modes=modes,
        duration_s=float(args.duration),
        size=args.size,
        warmup_s=float(args.warmup),
        payload_size=int(args.payload_size),
        latency_samples=int(args.latency_samples),
        timeout_s=float(args.timeout),
        seed=int(args.seed),
    )
    validate_config(cfg)
    return cfg


def _host_info_from_args(args: argparse.Namespace, *, port_info: Mapping[str, Any] | None = None) -> dict[str, Any]:
    return collect_host_info(
        port=getattr(args, "port", None),
        port_info=port_info,
        usb_notes=getattr(args, "usb_notes", None),
        driver_notes=getattr(args, "driver_notes", None),
        host_notes=getattr(args, "host_notes", None),
    )


def _invocation(raw_argv: Sequence[str]) -> dict[str, Any]:
    return {
        "argv": list(raw_argv),
        "command": format_command(["python", "host/benchmark_bridge.py", *raw_argv]),
    }


def _maybe_write(record: Mapping[str, Any], args: argparse.Namespace) -> list[Path]:
    return write_outputs(
        record,
        out_dir=getattr(args, "out_dir", None),
        json_out=getattr(args, "json_out", None),
        csv_out=getattr(args, "csv_out", None),
        markdown_out=getattr(args, "markdown_out", None),
    )


def _print_written(paths: Sequence[Path], out: Any) -> None:
    if paths:
        print("Wrote:", file=out)
        for path in paths:
            print(f"  {path}", file=out)


def cmd_template(args: argparse.Namespace, raw_argv: Sequence[str], out: Any) -> int:
    cfg = _config_from_args(args)
    if int(args.baud) != LINK_BAUD:
        raise UsageError(
            f"--baud must be {LINK_BAUD} for the locked 1 Mbaud contract (got {args.baud})"
        )
    device_info = build_device_info(args)
    host_info = _host_info_from_args(args)
    host_info["hardware_accessed"] = False
    record = pending_record(
        cfg,
        device_info=device_info,
        host_info=host_info,
        invocation=_invocation(raw_argv),
        label=args.label,
    )
    paths = _maybe_write(record, args)
    if not args.quiet:
        print(render_markdown(record), end="", file=out)
        _print_written(paths, out)
    return EXIT_OK


def cmd_self_check(args: argparse.Namespace, raw_argv: Sequence[str], out: Any) -> int:
    results = run_self_check()
    failed = [item for item in results if not item[1]]
    print(f"self-check (host-only; simulated fake device; NOT hardware evidence): "
          f"{len(results) - len(failed)}/{len(results)} passed", file=out)
    for name, ok, detail in results:
        print(f"[{'PASS' if ok else 'FAIL'}] {name}: {detail}", file=out)
    if args.out_dir or args.json_out or args.csv_out or args.markdown_out:
        cfg = BenchmarkConfig(modes=ALL_MODES, duration_s=0.01, size=1024, warmup_s=0.001,
                              payload_size=128, latency_samples=5, timeout_s=1.0)
        device_info = build_device_info(args)
        host_info = _host_info_from_args(args)
        host_info["hardware_accessed"] = False
        rec = run_benchmark(
            FakeBenchDevice(),
            cfg,
            simulated=True,
            device_info=device_info,
            host_info=host_info,
            invocation=_invocation(raw_argv),
            label=args.label,
        )
        paths = _maybe_write(rec, args)
        _print_written(paths, out)
    return EXIT_OK if not failed else EXIT_ERROR


def cmd_run(
    args: argparse.Namespace,
    raw_argv: Sequence[str],
    out: Any,
    *,
    device_factory: Callable[[argparse.Namespace], tuple[BenchDevice, dict[str, Any]]] | None = None,
) -> int:
    cfg = _config_from_args(args)
    if int(args.baud) != LINK_BAUD:
        raise UsageError(
            f"--baud must be {LINK_BAUD} for the locked 1 Mbaud contract (got {args.baud}); "
            "the 16U2 link is fixed at 1 Mbaud 8N1 and 115200 would enter bootloader pass-through"
        )
    if not getattr(args, "port", None):
        raise UsageError("'run' requires --port PORT (use 'template' or 'self-check' without hardware)")
    device_info = build_device_info(args)
    if device_factory is not None:
        device, host_info = device_factory(args)
        host_info = dict(host_info)
        host_info.setdefault("port", args.port)
        host_info.setdefault("host_baud", LINK_BAUD)
        host_info.setdefault("link_baud", LINK_BAUD)
        host_info.setdefault("framing", LINK_FRAMING)
    else:
        device, host_info = open_serial_device(args.port, cfg.timeout_s)
        host_info = dict(host_info)
        host_info.update(
            {
                "usb_scheduling_notes": args.usb_notes,
                "driver_notes": args.driver_notes,
                "host_notes": args.host_notes,
            }
        )
    simulated = bool(getattr(device, "simulated", False))
    host_info["hardware_accessed"] = not simulated
    try:
        record = run_benchmark(
            device,
            cfg,
            simulated=simulated,
            device_info=device_info,
            host_info=host_info,
            invocation=_invocation(raw_argv),
            label=args.label,
        )
    finally:
        device.close()
    if simulated:
        # Only test injection can reach this; never pretend it is hardware.
        record["status"] = "self_check_simulated"
        record["measurement_status"] = "simulated"
        record["verdict"]["hardware_evidence"] = False
    paths = _maybe_write(record, args)
    if not args.quiet:
        print(render_markdown(record), end="", file=out)
        _print_written(paths, out)
    if record["status"] == "measured":
        return EXIT_OK
    return EXIT_ERROR


def main(
    argv: Sequence[str] | None = None,
    *,
    stdout: Any = None,
    stderr: Any = None,
    device_factory: Callable[[argparse.Namespace], tuple[BenchDevice, dict[str, Any]]] | None = None,
) -> int:
    out_stream = stdout if stdout is not None else sys.stdout
    err_stream = stderr if stderr is not None else sys.stderr
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    parser = build_parser()
    args = parser.parse_args(raw_argv)
    try:
        if args.command == "template":
            return cmd_template(args, raw_argv, out_stream)
        if args.command == "self-check":
            return cmd_self_check(args, raw_argv, out_stream)
        if args.command == "run":
            return cmd_run(args, raw_argv, out_stream, device_factory=device_factory)
        raise UsageError(f"unknown command {args.command!r}")
    except BenchmarkError as exc:
        print(f"error ({exc.kind}): {exc.message}", file=err_stream)
        if exc.details:
            print(json.dumps(exc.details, sort_keys=True), file=err_stream)
        return exc.exit_code


if __name__ == "__main__":
    sys.exit(main())
