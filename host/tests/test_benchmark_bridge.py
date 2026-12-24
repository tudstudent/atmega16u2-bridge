#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 ATmega16U2 bridge project contributors
#
# Hardware-free unit tests for host/benchmark_bridge.py (B08/D06 harness).
# Run from the repository root:
#   python -m unittest discover -s host/tests -p "test_*.py" -v
#   python host/run_tests.py

from __future__ import annotations

import csv
import io
import json
import shutil
import sys
import tempfile
import threading
import time
import types
import unittest
from pathlib import Path
from unittest import mock

HOST_DIR = Path(__file__).resolve().parents[1]
if str(HOST_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_DIR))

import benchmark_bridge as bb  # noqa: E402


def run_cli(argv, device_factory=None):
    out, err = io.StringIO(), io.StringIO()
    rc = bb.main(argv, stdout=out, stderr=err, device_factory=device_factory)
    return rc, out.getvalue(), err.getvalue()


class TestPatternAndMath(unittest.TestCase):
    def test_pattern_matches_documented_definition(self):
        for seed in (0, 1, 0xA5, 255):
            data = bb.pattern_chunk(seed, 0, 600)
            expected = bytes(((seed + 97 * (i + 1)) & 0xFF) for i in range(600))
            self.assertEqual(data, expected)
            self.assertEqual(bb.pattern_sum(seed, 600), sum(expected))
            self.assertEqual(bb.pattern_sum16(seed, 600), bb.fold_sum16(sum(expected)))

    def test_pattern_chunk_offsets(self):
        full = bb.pattern_chunk(0x5A, 0, 1000)
        self.assertEqual(bb.pattern_chunk(0x5A, 250, 12), full[250:262])
        self.assertEqual(bb.pattern_chunk(0x5A, 999, 0), b"")
        self.assertEqual(bb.pattern_sum(0x5A, 0), 0)

    def test_fold_sum16(self):
        self.assertEqual(bb.fold_sum16(0), 0)
        self.assertEqual(bb.fold_sum16(0x1FFFE), 0xFFFF)
        self.assertEqual(bb.fold_sum16(0x1FFFF), 1)
        self.assertEqual(bb.fold_sum16(0x10000), 1)
        self.assertEqual(bb.fold_sum16(0x12345678), (0x5678 + 0x1234) & 0xFFFF)

    def test_latency_statistics(self):
        stats = bb.latency_stats([5.0, 1.0, 4.0, 2.0, 3.0])
        self.assertEqual(stats["min"], 1.0)
        self.assertEqual(stats["max"], 5.0)
        self.assertEqual(stats["mean"], 3.0)
        self.assertEqual(stats["median"], 3.0)
        self.assertEqual(stats["p95"], 5.0)
        self.assertIsNotNone(stats["stdev"])
        self.assertEqual(
            bb.latency_stats([]),
            {"min": None, "mean": None, "median": None, "p95": None, "max": None, "stdev": None},
        )

    def test_nearest_rank_percentile(self):
        values = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10]
        self.assertEqual(bb.nearest_rank_percentile(values, 50), 5)
        self.assertEqual(bb.nearest_rank_percentile(values, 95), 10)
        self.assertEqual(bb.nearest_rank_percentile([1.0], 95), 1.0)
        with self.assertRaises(ValueError):
            bb.nearest_rank_percentile([], 95)

    def test_throughput_math_and_targets(self):
        self.assertEqual(bb.LINK_BYTES_PER_SEC, 100_000)
        self.assertEqual(bb.TARGET_KBPS, 100.0)
        self.assertEqual(bb.TARGET_AGGREGATE_KBPS, 200.0)
        self.assertEqual(bb.kbps_from_bytes(100_000, 1.0), 100.0)
        self.assertEqual(bb.kbps_from_bytes(64_000, 1.0), 64.0)
        self.assertIsNone(bb.kbps_from_bytes(1000, 0))
        self.assertTrue(bb.evaluate_target("tx", True, 100.0, None))
        self.assertFalse(bb.evaluate_target("tx", True, 99.999, None))
        self.assertTrue(bb.evaluate_target("rx", True, 100.0, None))
        self.assertTrue(bb.evaluate_target("duplex", True, 100.0, 200.0))
        self.assertFalse(bb.evaluate_target("duplex", True, 99.0, 198.0))
        self.assertFalse(bb.evaluate_target("duplex", True, 100.0, 199.0))
        self.assertTrue(bb.evaluate_target("duplex-independent", True, 100.0, 200.0))
        self.assertFalse(bb.evaluate_target("duplex-independent", True, 99.0, 198.0))
        self.assertFalse(bb.evaluate_target("duplex-independent", True, 100.0, 199.0))
        self.assertFalse(bb.evaluate_target("duplex-independent", False, 100.0, 200.0))
        self.assertFalse(bb.evaluate_target("tx", False, 100.0, None))
        self.assertIsNone(bb.evaluate_target("tx", None, None, None))

    def test_resolve_modes(self):
        self.assertEqual(bb.ALL_MODES, ("tx", "rx", "duplex-independent", "latency"))
        self.assertEqual(bb.resolve_modes(None), bb.ALL_MODES)
        self.assertEqual(bb.resolve_modes(["all"]), bb.ALL_MODES)
        self.assertNotIn("duplex", bb.ALL_MODES)
        self.assertIn("duplex", bb.MODES)
        self.assertIn("duplex-independent", bb.MODES)
        self.assertEqual(bb.resolve_modes(["all", "duplex"]), (*bb.ALL_MODES, "duplex"))
        self.assertEqual(bb.resolve_modes(["duplex"]), ("duplex",))
        self.assertEqual(bb.resolve_modes(["duplex-independent"]), ("duplex-independent",))
        self.assertEqual(bb.resolve_modes(["tx", "tx", "latency"]), ("tx", "latency"))
        self.assertEqual(bb.resolve_modes(["rx,tx"]), ("rx", "tx"))
        with self.assertRaises(bb.UsageError):
            bb.resolve_modes(["bogus"])

    def test_independent_seed_derivation(self):
        for seed in range(256):
            rx = bb.independent_rx_seed(seed)
            tx = bb.independent_tx_seed(seed)
            self.assertEqual(rx, seed)
            self.assertNotEqual(rx, tx)
            self.assertTrue(0 <= tx <= 255)
        self.assertEqual(bb.independent_rx_seed(0xFF), 0xFF)
        self.assertEqual(bb.independent_tx_seed(0xFF), 0x00)
        self.assertEqual(bb.independent_tx_seed(0xA5), 0xA6)
        cfg = bb.BenchmarkConfig(seed=0xA5)
        self.assertEqual(cfg.to_dict()["duplex_independent_rx_seed"], 0xA5)
        self.assertEqual(cfg.to_dict()["duplex_independent_tx_seed"], 0xA6)

    def test_config_size_duration_and_validation(self):
        cfg = bb.BenchmarkConfig(duration_s=2.0, size=None)
        self.assertEqual(cfg.target_bytes(), 200_000)
        self.assertEqual(bb.BenchmarkConfig(duration_s=2.0, size=123).target_bytes(), 123)
        bb.validate_config(cfg)
        with self.assertRaises(bb.UsageError):
            bb.validate_config(bb.BenchmarkConfig(duration_s=0))
        with self.assertRaises(bb.UsageError):
            bb.validate_config(bb.BenchmarkConfig(size=0))
        with self.assertRaises(bb.UsageError):
            bb.validate_config(bb.BenchmarkConfig(warmup_s=-1))
        with self.assertRaises(bb.UsageError):
            bb.validate_config(bb.BenchmarkConfig(payload_size=0))
        with self.assertRaises(bb.UsageError):
            bb.validate_config(bb.BenchmarkConfig(seed=256))

    def test_validate_config_rejects_non_finite_floats(self):
        for field in ("duration_s", "warmup_s", "timeout_s"):
            for bad in (float("nan"), float("inf"), float("-inf")):
                with self.subTest(field=field, value=bad):
                    cfg = bb.BenchmarkConfig(**{field: bad})
                    with self.assertRaises(bb.UsageError) as cm:
                        bb.validate_config(cfg)
                    self.assertIn("finite", cm.exception.message)
        # Entry points validate before computing target/warm-up byte counts
        # (which would raise ValueError/OverflowError) or writing JSON.
        for bad in (float("nan"), float("inf")):
            with self.subTest(entry="pending", value=bad):
                with self.assertRaises(bb.UsageError):
                    bb.pending_record(bb.BenchmarkConfig(duration_s=bad, warmup_s=0.0))
            with self.subTest(entry="run", value=bad):
                with self.assertRaises(bb.UsageError):
                    bb.run_benchmark(
                        bb.FakeBenchDevice(),
                        bb.BenchmarkConfig(modes=("tx",), duration_s=0.001, warmup_s=bad, timeout_s=1.0),
                        simulated=True,
                    )

    def test_device_kbps_from_ms(self):
        self.assertEqual(bb.device_kbps_from_ms(100_000, 1000.0), 100.0)
        self.assertEqual(bb.device_kbps_from_ms(100_000, 1250.0), 80.0)
        self.assertIsNone(bb.device_kbps_from_ms(100_000, 0.0))
        self.assertIsNone(bb.device_kbps_from_ms(100_000, None))

    def test_throughput_entry_target_evaluation(self):
        def outcome(n, seconds, verified=True):
            return bb.TransferOutcome(
                payload_bytes=n,
                sent_bytes=n,
                received_bytes=n,
                got=n,
                expected_sum16=0,
                device_sum16=0,
                host_elapsed_s=seconds,
                device_elapsed_ms=seconds * 1000.0,
                verified=verified,
                counters={"rx_overflow": 0, "rx_framing": 0, "rx_parity": 0, "rx_data_overrun": 0},
            )

        tx_ok = bb._throughput_entry("tx", outcome(100_000, 1.0), simulated=False)
        self.assertEqual(tx_ok["kBps"], 100.0)
        self.assertTrue(tx_ok["target_met"])
        tx_slow = bb._throughput_entry("tx", outcome(64_000, 1.0), simulated=False)
        self.assertEqual(tx_slow["kBps"], 64.0)
        self.assertFalse(tx_slow["target_met"])
        tx_bad = bb._throughput_entry("tx", outcome(100_000, 1.0, verified=False), simulated=False)
        self.assertFalse(tx_bad["target_met"])
        dup_ok = bb._throughput_entry("duplex", outcome(100_000, 1.0), simulated=False)
        self.assertEqual(dup_ok["kBps"], 100.0)
        self.assertEqual(dup_ok["aggregate_kBps"], 200.0)
        self.assertTrue(dup_ok["target_met"])
        dup_slow = bb._throughput_entry("duplex", outcome(95_000, 1.0), simulated=False)
        self.assertEqual(dup_slow["aggregate_kBps"], 190.0)
        self.assertFalse(dup_slow["target_met"])
        sim = bb._throughput_entry("tx", outcome(100_000, 1.0), simulated=True)
        self.assertIsNone(sim["target_met"])
        self.assertTrue(sim["simulated"])

        ind = bb._throughput_entry("duplex-independent", outcome(100_000, 1.0), simulated=False)
        self.assertEqual(ind["direction"], "full_duplex_independent")
        self.assertEqual(ind["kBps"], 100.0)
        self.assertEqual(ind["aggregate_kBps"], 200.0)
        self.assertEqual(ind["aggregate_payload_bytes"], 200_000)
        self.assertEqual(ind["target_aggregate_kBps"], 200.0)
        self.assertTrue(ind["target_met"])
        ind_slow = bb._throughput_entry("duplex-independent", outcome(95_000, 1.0), simulated=False)
        self.assertEqual(ind_slow["aggregate_kBps"], 190.0)
        self.assertFalse(ind_slow["target_met"])
        ind_bad = bb._throughput_entry("duplex-independent", outcome(100_000, 1.0, verified=False), simulated=False)
        self.assertFalse(ind_bad["target_met"])
        self.assertEqual(ind["sent_bytes"], 100_000)
        self.assertEqual(ind["received_bytes"], 100_000)

        independent_outcome = bb.TransferOutcome(
            payload_bytes=512,
            sent_bytes=512,
            received_bytes=512,
            got=512,
            expected_sum16=111,
            device_sum16=111,
            host_elapsed_s=1.0,
            device_elapsed_ms=1000.0,
            verified=True,
            counters={"rx_overflow": 0, "rx_framing": 0, "rx_parity": 0, "rx_data_overrun": 0},
            host_rx_sum16=222,
            expected_tx_sum16=222,
            device_tx_sent=512,
            device_tx_sum16=222,
        )
        entry = bb._throughput_entry("duplex-independent", independent_outcome, simulated=False)
        self.assertEqual(entry["host_rx_sum16"], 222)
        self.assertEqual(entry["expected_tx_sum16"], 222)
        self.assertEqual(entry["device_tx_sent"], 512)
        self.assertEqual(entry["device_tx_sum16"], 222)


class TestProtocolParsing(unittest.TestCase):
    def test_parse_done_line(self):
        done = bb.parse_done_line("DONE SINK 1024 1024 4660 1000 1 2 3 4")
        self.assertEqual(done["cmd"], "SINK")
        self.assertEqual(done["n"], 1024)
        self.assertEqual(done["got"], 1024)
        self.assertEqual(done["sum16"], 4660)
        self.assertEqual(done["elapsed_us"], 1000)
        self.assertEqual(
            done["counters"],
            {"rx_overflow": 1, "rx_framing": 2, "rx_parity": 3, "rx_data_overrun": 4},
        )
        with self.assertRaises(bb.ProtocolError):
            bb.parse_done_line("DONE SINK 1 1 0 0 0 0 0")
        with self.assertRaises(bb.ProtocolError):
            bb.parse_done_line("DONE SINK x 1 0 0 0 0 0 0")

    def test_parse_done_duplex_line(self):
        done = bb.parse_done_line("DONE DUPLEX 1024 1024 4660 1024 1234 1234567 0 0 0 0")
        self.assertEqual(done["cmd"], "DUPLEX")
        self.assertEqual(done["n"], 1024)
        self.assertEqual(done["rx_got"], 1024)
        self.assertEqual(done["got"], 1024)
        self.assertEqual(done["rx_sum16"], 4660)
        self.assertEqual(done["sum16"], 4660)
        self.assertEqual(done["tx_sent"], 1024)
        self.assertEqual(done["tx_sum16"], 1234)
        self.assertEqual(done["elapsed_us"], 1234567)
        self.assertEqual(
            done["counters"],
            {"rx_overflow": 0, "rx_framing": 0, "rx_parity": 0, "rx_data_overrun": 0},
        )
        done2 = bb.parse_done_line("DONE DUPLEX 8 7 100 6 200 10 1 2 3 4")
        self.assertEqual(done2["rx_got"], 7)
        self.assertEqual(done2["tx_sent"], 6)
        self.assertEqual(done2["counters"]["rx_overflow"], 1)
        self.assertEqual(done2["counters"]["rx_data_overrun"], 4)
        self.assertEqual(bb.parse_done_line("DONE DUPLEX 1 1 65536 1 65536 0 0 0 0 0")["rx_sum16"], 0)
        for bad in (
            "DONE DUPLEX 1 1 0 1 0 0 0 0 0",
            "DONE DUPLEX 1 1 0 1 0 0 0 0 0 0 0",
            "DONE DUPLEX x 1 0 1 0 0 0 0 0 0",
            "DONE DUPLEX 1 1 x 1 0 0 0 0 0 0",
            "DONE",
        ):
            with self.subTest(line=bad):
                with self.assertRaises(bb.ProtocolError):
                    bb.parse_done_line(bad)

    def test_parse_stats_line(self):
        stats = bb.parse_stats_line("STATS 12345 100 200 3 4 5 6")
        self.assertEqual(stats["uptime_ms"], 12345)
        self.assertEqual(stats["rx_total"], 100)
        self.assertEqual(stats["tx_total"], 200)
        self.assertEqual(stats["rx_overflow"], 3)
        self.assertEqual(stats["rx_data_overrun"], 6)
        with self.assertRaises(bb.ProtocolError):
            bb.parse_stats_line("STATS 1 2 3")


class ScriptedSerialBase:
    """Minimal pyserial-like object for exercising SerialBenchDevice."""

    def __init__(self):
        self.written = bytearray()
        self._rx = bytearray()
        self._cond = threading.Condition()
        self.closed = False

    @property
    def in_waiting(self):
        with self._cond:
            return len(self._rx)

    def feed(self, data: bytes):
        with self._cond:
            self._rx.extend(data)
            self._cond.notify_all()

    def read(self, size=1):
        deadline = time.monotonic() + 0.05
        with self._cond:
            while not self._rx:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return b""
                self._cond.wait(remaining)
            take = min(size, len(self._rx))
            out = bytes(self._rx[:take])
            del self._rx[:take]
            return out

    def write(self, data):
        with self._cond:
            self.written.extend(data)
        self.on_write(bytes(data))
        return len(data)

    def on_write(self, data: bytes):
        pass

    def flush(self):
        pass

    def reset_input_buffer(self):
        with self._cond:
            self._rx.clear()

    def close(self):
        self.closed = True


class ScriptedSerial(ScriptedSerialBase):
    pass


class TestSerialBenchDevice(unittest.TestCase):
    def make_device(self, serial_obj):
        line = bb.SerialLine(serial_obj, timeout_s=0.5)
        return bb.SerialBenchDevice(line, timeout_s=0.5)

    def test_ping_and_stats_commands(self):
        ser = ScriptedSerial()
        dev = self.make_device(ser)
        ser.feed(b"PONG 7 42\n")
        self.assertEqual(dev.ping(7), 42)
        self.assertEqual(bytes(ser.written), b"PING 7\n")
        ser.written.clear()
        ser.feed(b"STATS 99 1 2 3 4 5 6\n")
        stats = dev.stats()
        self.assertEqual(stats["uptime_ms"], 99)
        self.assertEqual(stats["rx_overflow"], 3)
        self.assertEqual(bytes(ser.written), b"STATS\n")

    def test_sink_transfer_verifies_sum(self):
        ser = ScriptedSerial()
        dev = self.make_device(ser)
        n = 128
        expected_sum = bb.pattern_sum16(0x33, n)
        ser.feed(f"READY SINK {n}\n".encode())
        ser.feed(f"DONE SINK {n} {n} {expected_sum} 1234 0 0 0 0\n".encode())
        outcome = dev.sink(n, 0x33, 64, 0.5)
        self.assertTrue(outcome.verified)
        self.assertEqual(outcome.got, n)
        self.assertEqual(outcome.expected_sum16, expected_sum)
        self.assertEqual(outcome.device_elapsed_ms, 1.234)
        self.assertEqual(outcome.counters["rx_overflow"], 0)
        self.assertTrue(bytes(ser.written).startswith(b"SINK 128\n"))
        self.assertIn(bb.pattern_chunk(0x33, 0, n), bytes(ser.written))

    def test_sink_corrupt_sum_not_verified(self):
        ser = ScriptedSerial()
        dev = self.make_device(ser)
        n = 64
        ser.feed(f"READY SINK {n}\n".encode())
        ser.feed(f"DONE SINK {n} {n} {bb.pattern_sum16(1, n) ^ 0xFFFF} 100 0 0 0 0\n".encode())
        outcome = dev.sink(n, 1, 32, 0.5)
        self.assertFalse(outcome.verified)

    def test_source_transfer_verifies_pattern(self):
        ser = ScriptedSerial()
        dev = self.make_device(ser)
        n = 200
        payload = bb.pattern_chunk(0x44, 0, n)
        ser.feed(f"READY SOURCE {n} 68\n".encode())
        ser.feed(payload)
        ser.feed(f"DONE SOURCE {n} {n} {bb.pattern_sum16(0x44, n)} 2000 0 0 0 0\n".encode())
        outcome = dev.source(n, 0x44, 64, 0.5)
        self.assertTrue(outcome.verified)
        self.assertEqual(outcome.received_bytes, n)
        self.assertEqual(outcome.mismatch_count, 0)
        self.assertEqual(bytes(ser.written), b"SOURCE 200 68\n")

    def test_source_corruption_detected(self):
        ser = ScriptedSerial()
        dev = self.make_device(ser)
        n = 64
        payload = bytearray(bb.pattern_chunk(0x44, 0, n))
        payload[10] ^= 0xFF
        ser.feed(f"READY SOURCE {n} 68\n".encode())
        ser.feed(bytes(payload))
        ser.feed(f"DONE SOURCE {n} {n} {bb.pattern_sum16(0x44, n)} 2000 0 0 0 0\n".encode())
        outcome = dev.source(n, 0x44, 64, 0.5)
        self.assertFalse(outcome.verified)
        self.assertEqual(outcome.mismatch_count, 1)

    def test_echo_transfer_concurrent(self):
        seed = 0x55
        n = 128
        ser = ScriptedSerial()
        dev = self.make_device(ser)

        # Feed READY, then on each payload write echo the bytes back and append
        # the DONE line after the full payload has been written.
        ser.feed(f"READY ECHO {n}\n".encode())
        state = {"echoed": 0, "got_ready": False}
        original_on_write = ser.on_write

        def on_write(data: bytes):
            if data.startswith(b"ECHO "):
                state["got_ready"] = True
                return
            with ser._cond:
                ser._rx.extend(data)
                state["echoed"] += len(data)
                if state["echoed"] >= n:
                    ser._rx.extend(
                        f"DONE ECHO {n} {n} {bb.pattern_sum16(seed, n)} 500 0 0 0 0\n".encode()
                    )
                ser._cond.notify_all()

        ser.on_write = on_write  # type: ignore[method-assign]
        outcome = dev.echo(n, seed, 32, 0.5)
        self.assertTrue(outcome.verified)
        self.assertEqual(outcome.got, n)
        self.assertEqual(outcome.received_bytes, n)
        self.assertEqual(state["echoed"], n)
        self.assertTrue(bytes(ser.written).startswith(b"ECHO 128\n"))

    def test_reset_and_error_response(self):
        ser = ScriptedSerial()
        dev = self.make_device(ser)

        def on_write(data: bytes):
            if data.startswith(b"RESET"):
                ser.feed(b"OK RESET\n")

        ser.on_write = on_write  # type: ignore[method-assign]
        dev.reset()
        self.assertEqual(bytes(ser.written), b"RESET\n")
        ser.written.clear()
        ser.on_write = lambda _data: None  # type: ignore[method-assign]
        ser.feed(b"ERR UNKNOWN\n")
        with self.assertRaises(bb.ProtocolError):
            dev.ping(1)

    def test_malformed_ready_source_seed_is_protocol_error(self):
        ser = ScriptedSerial()
        dev = self.make_device(ser)
        ser.feed(b"READY SOURCE 64 xyz\n")
        with self.assertRaises(bb.ProtocolError) as cm:
            dev.source(64, 0xA5, 64, 0.5)
        self.assertIn("malformed READY SOURCE seed", cm.exception.message)
        self.assertEqual(bytes(ser.written), b"SOURCE 64 165\n")

        ser2 = ScriptedSerial()
        dev2 = self.make_device(ser2)
        ser2.feed(b"READY SOURCE 64\n")
        with self.assertRaises(bb.ProtocolError) as cm2:
            dev2.source(64, 0xA5, 64, 0.5)
        self.assertIn("missing seed", cm2.exception.message)

    # -- independent full-duplex (DUPLEX) ---------------------------------

    def _wire_duplex(self, n, rx_seed, tx_seed, *, ready_override=None, corrupt_tx_at=None,
                     stop_tx_before=None, done_rx_got=None, done_rx_sum=None,
                     done_tx_sent=None, done_tx_sum=None, counters=(0, 0, 0, 0),
                     send_done=True):
        ser = ScriptedSerial()
        state = {"rx": bytearray(), "tx_sent": 0, "done": False, "command": None}

        def on_write(data: bytes):
            if data.startswith(b"DUPLEX "):
                state["command"] = bytes(data)
                if ready_override is not None:
                    ser.feed(ready_override)
                else:
                    ser.feed(f"READY DUPLEX {n} {rx_seed} {tx_seed}\n".encode())
                return
            state["rx"].extend(data)
            target_tx = len(state["rx"])
            if stop_tx_before is not None:
                target_tx = min(target_tx, stop_tx_before)
            if target_tx > state["tx_sent"]:
                chunk = bytearray(
                    bb.pattern_chunk(tx_seed, state["tx_sent"], target_tx - state["tx_sent"])
                )
                if corrupt_tx_at is not None:
                    for pos in range(state["tx_sent"], target_tx):
                        if pos == corrupt_tx_at:
                            chunk[pos - state["tx_sent"]] ^= 0xFF
                state["tx_sent"] = target_tx
                ser.feed(bytes(chunk))
            if send_done and len(state["rx"]) >= n and not state["done"]:
                state["done"] = True
                rx_got = n if done_rx_got is None else done_rx_got
                rx_sum = (
                    bb.fold_sum16(sum(state["rx"])) if done_rx_sum is None else done_rx_sum
                )
                tx_sent = state["tx_sent"] if done_tx_sent is None else done_tx_sent
                tx_sum = (
                    bb.pattern_sum16(tx_seed, n) if done_tx_sum is None else done_tx_sum
                )
                ovf, fe, pe, dor = counters
                ser.feed(
                    (
                        f"DONE DUPLEX {n} {rx_got} {rx_sum} {tx_sent} {tx_sum} 1000 "
                        f"{ovf} {fe} {pe} {dor}\n"
                    ).encode()
                )

        ser.on_write = on_write  # type: ignore[method-assign]
        return ser, state

    def test_duplex_independent_concurrent_success(self):
        n = 128
        rx_seed = 0xA5
        tx_seed = 0xA6
        ser, state = self._wire_duplex(n, rx_seed, tx_seed)
        dev = self.make_device(ser)
        outcome = dev.duplex_independent(n, rx_seed, tx_seed, 32, 0.5)
        self.assertTrue(outcome.verified)
        self.assertEqual(outcome.payload_bytes, n)
        self.assertEqual(outcome.sent_bytes, n)
        self.assertEqual(outcome.received_bytes, n)
        self.assertEqual(outcome.got, n)
        self.assertEqual(outcome.expected_sum16, bb.pattern_sum16(rx_seed, n))
        self.assertEqual(outcome.device_sum16, outcome.expected_sum16)
        self.assertEqual(outcome.host_rx_sum16, bb.pattern_sum16(tx_seed, n))
        self.assertEqual(outcome.expected_tx_sum16, bb.pattern_sum16(tx_seed, n))
        self.assertEqual(outcome.device_tx_sum16, outcome.expected_tx_sum16)
        self.assertEqual(outcome.device_tx_sent, n)
        self.assertEqual(outcome.mismatch_count, 0)
        self.assertEqual(outcome.host_read_errors, 0)
        self.assertEqual(outcome.host_write_errors, 0)
        self.assertEqual(
            outcome.counters,
            {"rx_overflow": 0, "rx_framing": 0, "rx_parity": 0, "rx_data_overrun": 0},
        )
        self.assertEqual(outcome.device_elapsed_ms, 1.0)
        self.assertTrue(any("Independent full-duplex" in note for note in outcome.notes))
        self.assertEqual(state["command"], f"DUPLEX {n} {rx_seed} {tx_seed}\n".encode())
        self.assertEqual(bytes(state["rx"]), bb.pattern_chunk(rx_seed, 0, n))
        self.assertEqual(state["tx_sent"], n)
        self.assertTrue(bytes(ser.written).startswith(f"DUPLEX {n} {rx_seed} {tx_seed}\n".encode()))

    def test_duplex_independent_host_rx_corruption_detected(self):
        n = 64
        ser, _state = self._wire_duplex(n, 1, 2, corrupt_tx_at=10)
        dev = self.make_device(ser)
        outcome = dev.duplex_independent(n, 1, 2, 32, 0.5)
        self.assertFalse(outcome.verified)
        self.assertEqual(outcome.mismatch_count, 1)
        self.assertNotEqual(outcome.host_rx_sum16, outcome.expected_tx_sum16)
        self.assertEqual(outcome.device_tx_sent, n)
        self.assertEqual(outcome.device_tx_sum16, outcome.expected_tx_sum16)

    def test_duplex_independent_device_rx_sum_mismatch_detected(self):
        n = 64
        expected = bb.pattern_sum16(5, n)
        ser, _state = self._wire_duplex(n, 5, 6, done_rx_sum=(expected ^ 0xFFFF) & 0xFFFF)
        dev = self.make_device(ser)
        outcome = dev.duplex_independent(n, 5, 6, 32, 0.5)
        self.assertFalse(outcome.verified)
        self.assertEqual(outcome.got, n)
        self.assertNotEqual(outcome.device_sum16, outcome.expected_sum16)
        self.assertGreaterEqual(outcome.mismatch_count, 1)

    def test_duplex_independent_device_tx_failures_detected(self):
        n = 64
        expected_tx = bb.pattern_sum16(9, n)
        cases = (
            {"done_tx_sum": (expected_tx ^ 0xFFFF) & 0xFFFF},
            {"done_tx_sent": n - 1},
            {"done_rx_got": n - 1},
        )
        for overrides in cases:
            with self.subTest(overrides=overrides):
                ser, _state = self._wire_duplex(n, 8, 9, **overrides)
                dev = self.make_device(ser)
                outcome = dev.duplex_independent(n, 8, 9, 32, 0.5)
                self.assertFalse(outcome.verified, overrides)
                self.assertGreaterEqual(outcome.mismatch_count, 1, overrides)

    def test_duplex_independent_nonzero_counters_fail_verified(self):
        n = 64
        for counters in ((1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 1)):
            with self.subTest(counters=counters):
                ser, _state = self._wire_duplex(n, 3, 4, counters=counters)
                dev = self.make_device(ser)
                outcome = dev.duplex_independent(n, 3, 4, 32, 0.5)
                self.assertFalse(outcome.verified, counters)
                self.assertEqual(
                    outcome.counters,
                    {
                        "rx_overflow": counters[0],
                        "rx_framing": counters[1],
                        "rx_parity": counters[2],
                        "rx_data_overrun": counters[3],
                    },
                )
                self.assertGreaterEqual(outcome.mismatch_count, 1)

    def test_duplex_independent_reader_timeout_is_protocol_error(self):
        n = 32
        ser, _state = self._wire_duplex(n, 3, 4, stop_tx_before=0, send_done=False)
        dev = self.make_device(ser)
        with self.assertRaises(bb.ProtocolError) as cm:
            dev.duplex_independent(n, 3, 4, 16, 0.05)
        self.assertIn("timeout", cm.exception.message.lower())

    def test_duplex_independent_missing_done_times_out(self):
        n = 32
        ser, _state = self._wire_duplex(n, 3, 4, send_done=False)
        line = bb.SerialLine(ser, timeout_s=0.05)
        dev = bb.SerialBenchDevice(line, timeout_s=0.05)
        with self.assertRaises(bb.ProtocolError) as cm:
            dev.duplex_independent(n, 3, 4, 16, 0.05)
        self.assertIn("timeout", cm.exception.message.lower())

    def test_duplex_independent_ready_validation(self):
        n = 64
        rx_seed, tx_seed = 0xA5, 0xA6
        cases = (
            (b"READY DUPLEX 64 165\n", "missing seeds"),
            (b"READY DUPLEX 64 xyz 166\n", "malformed READY DUPLEX seeds"),
            (b"READY DUPLEX 64 165 167\n", "seed mismatch"),
            (b"READY DUPLEX 63 165 166\n", "expected n=64"),
            (b"READY SINK 64\n", "unexpected READY"),
        )
        for ready, expected in cases:
            with self.subTest(ready=ready):
                ser, _state = self._wire_duplex(n, rx_seed, tx_seed, ready_override=ready)
                dev = self.make_device(ser)
                with self.assertRaises(bb.ProtocolError) as cm:
                    dev.duplex_independent(n, rx_seed, tx_seed, 32, 0.5)
                self.assertIn(expected, cm.exception.message)
                self.assertEqual(
                    bytes(ser.written), f"DUPLEX {n} {rx_seed} {tx_seed}\n".encode()
                )


class FakeHardwareLikeDevice(bb.FakeBenchDevice):
    """Test double with simulated=False to exercise measured/failed status paths."""

    simulated = False


class TestSerialOpen(unittest.TestCase):
    def test_open_serial_device_configures_fixed_8n1_1mbaud(self):
        created = []

        class FakeSerial:
            def __init__(self):
                self.port = None
                self.baudrate = None
                self.bytesize = None
                self.parity = None
                self.stopbits = None
                self.timeout = None
                self.write_timeout = None
                self.xonxoff = True
                self.rtscts = True
                self.dsrdtr = True
                self.dtr = True
                self.rts = True
                self.opened = False
                self.reset_called = False
                self.closed = False
                created.append(self)

            def open(self):
                self.opened = True

            def reset_input_buffer(self):
                self.reset_called = True

            def close(self):
                self.closed = True

            def read(self, size=1):
                return b""

            def write(self, data):
                return len(data)

            def flush(self):
                pass

            @property
            def in_waiting(self):
                return 0

        fake_serial = types.ModuleType("serial")
        fake_serial.__version__ = "test-1.0"
        fake_serial.EIGHTBITS = 8
        fake_serial.PARITY_NONE = "N"
        fake_serial.STOPBITS_ONE = 1
        fake_serial.Serial = FakeSerial

        with mock.patch.dict(sys.modules, {"serial": fake_serial}):
            device, host_info = bb.open_serial_device("COM7", 5.0)
            try:
                self.assertEqual(len(created), 1)
                ser = created[0]
                self.assertTrue(ser.opened)
                self.assertEqual(ser.port, "COM7")
                self.assertEqual(ser.baudrate, bb.LINK_BAUD)
                self.assertEqual(ser.bytesize, 8)
                self.assertEqual(ser.parity, "N")
                self.assertEqual(ser.stopbits, 1)
                self.assertEqual(ser.timeout, 0.02)
                self.assertEqual(ser.write_timeout, 5.0)
                self.assertFalse(ser.xonxoff)
                self.assertFalse(ser.rtscts)
                self.assertFalse(ser.dsrdtr)
                self.assertFalse(ser.dtr)
                self.assertFalse(ser.rts)
                self.assertTrue(ser.reset_called)
                self.assertEqual(host_info["port"], "COM7")
                self.assertEqual(host_info["host_baud"], bb.LINK_BAUD)
                self.assertEqual(host_info["link_baud"], bb.LINK_BAUD)
                self.assertEqual(host_info["framing"], "8N1")
                self.assertEqual(host_info["operating_mode"], "probe_fixed_1mbaud")
                self.assertEqual(host_info["pyserial_version"], "test-1.0")
            finally:
                device.close()
            self.assertTrue(created[0].closed)

    def test_open_serial_device_missing_pyserial_is_clean(self):
        with mock.patch.dict(sys.modules, {"serial": None}):
            with self.assertRaises(bb.ToolMissingError) as cm:
                bb.open_serial_device("COM7", 5.0)
            self.assertEqual(cm.exception.exit_code, bb.EXIT_TOOL_MISSING)
            self.assertIn("pyserial", cm.exception.message)


class TestFakePipelineAndRecord(unittest.TestCase):
    def small_config(self, modes=bb.ALL_MODES):
        return bb.BenchmarkConfig(
            modes=modes,
            duration_s=0.01,
            size=512,
            warmup_s=0.001,
            payload_size=64,
            latency_samples=4,
            timeout_s=0.5,
        )

    def test_fake_all_modes_simulated(self):
        dev = bb.FakeBenchDevice()
        rec = bb.run_benchmark(
            dev,
            self.small_config(),
            simulated=True,
            device_info={"board_revision": "test"},
            host_info=bb.collect_host_info(port=None),
            label="unit",
        )
        self.assertEqual(rec["status"], "self_check_simulated")
        self.assertEqual(rec["measurement_status"], "simulated")
        self.assertEqual(rec["schema"], bb.SCHEMA)
        self.assertEqual(rec["task"]["id"], "T18")
        self.assertIn("B08", rec["task"]["covers"])
        self.assertIn("D06", rec["task"]["covers"])
        modes = [e["mode"] for e in rec["results"]["throughput"]]
        self.assertEqual(modes, ["tx", "rx", "duplex-independent"])
        for entry in rec["results"]["throughput"]:
            self.assertTrue(entry["verified"])
            self.assertTrue(entry["simulated"])
            self.assertIsNone(entry["target_met"])
            self.assertEqual(entry["payload_bytes"], 512)
            self.assertEqual(entry["target_kBps"], 100.0)
            self.assertIsNotNone(entry["kBps"])
            self.assertLess(entry["kBps"], 100.0)  # fake sim_bps is 80 kB/s
        ind = next(e for e in rec["results"]["throughput"] if e["mode"] == "duplex-independent")
        self.assertEqual(ind["direction"], "full_duplex_independent")
        self.assertAlmostEqual(ind["aggregate_kBps"], 2 * ind["kBps"], places=2)
        self.assertEqual(ind["target_aggregate_kBps"], 200.0)
        self.assertEqual(ind["aggregate_payload_bytes"], 1024)
        self.assertEqual(ind["sent_bytes"], 512)
        self.assertEqual(ind["received_bytes"], 512)
        self.assertEqual(ind["got"], 512)
        self.assertEqual(ind["device_tx_sent"], 512)
        self.assertEqual(ind["expected_sum16"], ind["device_sum16"])
        self.assertEqual(ind["host_rx_sum16"], ind["expected_tx_sum16"])
        self.assertEqual(ind["expected_tx_sum16"], ind["device_tx_sum16"])
        self.assertEqual(rec["config"]["duplex_independent_rx_seed"], bb.DEFAULT_SEED)
        self.assertEqual(
            rec["config"]["duplex_independent_tx_seed"], (bb.DEFAULT_SEED + 1) & 0xFF
        )
        lat = rec["results"]["latency"]
        self.assertEqual(lat["samples"], 4)
        self.assertTrue(lat["verified"])
        self.assertIsNotNone(lat["rtt_ms"]["mean"])
        self.assertFalse(rec["verdict"]["hardware_evidence"])
        self.assertIsNone(rec["verdict"]["target_met"])
        self.assertTrue(any("SELF-CHECK SIMULATION ONLY" in x for x in rec["limitations"]))
        self.assertTrue(any("B15" in x or "clock" in x.lower() for x in rec["limitations"]))

    def test_fake_explicit_echo_duplex_mode_preserved(self):
        rec = bb.run_benchmark(
            bb.FakeBenchDevice(),
            self.small_config(("duplex",)),
            simulated=True,
        )
        entry = rec["results"]["throughput"][0]
        self.assertEqual(entry["mode"], "duplex")
        self.assertEqual(entry["direction"], "full_duplex_loopback")
        self.assertTrue(entry["verified"])
        self.assertAlmostEqual(entry["aggregate_kBps"], 2 * entry["kBps"], places=2)
        self.assertEqual(entry["target_aggregate_kBps"], 200.0)
        self.assertIsNone(entry["host_rx_sum16"])
        self.assertIsNone(entry["device_tx_sent"])

    def test_fake_faults_detected(self):
        cfg = self.small_config(("tx", "rx", "duplex"))
        rec = bb.run_benchmark(
            bb.FakeBenchDevice(faults={"drop_tx": 2, "corrupt_rx": 1, "drop_duplex": 4}),
            cfg,
            simulated=True,
        )
        by_mode = {e["mode"]: e for e in rec["results"]["throughput"]}
        self.assertFalse(by_mode["tx"]["verified"])
        self.assertEqual(by_mode["tx"]["got"], 510)
        self.assertFalse(by_mode["rx"]["verified"])
        self.assertEqual(by_mode["rx"]["errors"]["mismatch_count"], 1)
        self.assertFalse(by_mode["duplex"]["verified"])
        self.assertFalse(rec["verdict"]["all_verified"])

    def test_fake_independent_faults_detected(self):
        cfg = self.small_config(("duplex-independent",))
        cases = (
            {"drop_duplex_independent_rx": 2},
            {"drop_duplex_independent_tx": 3},
            {"drop_duplex_independent": 4},
            {"corrupt_duplex_independent_rx": 1},
            {"corrupt_duplex_independent_tx": 1},
            {"short_duplex_independent_tx": 2},
            {"rx_overflow": 1},
            {"rx_framing": 1},
            {"rx_parity": 1},
            {"rx_data_overrun": 1},
        )
        for faults in cases:
            with self.subTest(faults=faults):
                rec = bb.run_benchmark(
                    bb.FakeBenchDevice(faults=faults), cfg, simulated=True
                )
                entry = rec["results"]["throughput"][0]
                self.assertFalse(entry["verified"], entry)
                self.assertFalse(rec["verdict"]["all_verified"])
                self.assertGreaterEqual(entry["errors"]["mismatch_count"], 1)
                if faults == {"drop_duplex_independent_rx": 2}:
                    self.assertEqual(entry["got"], 510)
                    self.assertEqual(entry["device_tx_sent"], 512)
                if faults == {"drop_duplex_independent_tx": 3}:
                    self.assertEqual(entry["received_bytes"], 509)
                    self.assertEqual(entry["got"], 512)
                if "rx_overflow" in faults:
                    self.assertEqual(entry["errors"]["device_rx_overflow"], 1)
        rec_fail = bb.run_benchmark(
            bb.FakeBenchDevice(faults={"fail_duplex_independent": True}), cfg, simulated=True
        )
        entry = rec_fail["results"]["throughput"][0]
        self.assertFalse(entry["verified"])
        self.assertIn("simulated DUPLEX failure", entry["error"])
        self.assertEqual(entry["direction"], "full_duplex_independent")
        self.assertEqual(entry["target_aggregate_kBps"], 200.0)

    def test_fake_protocol_failure_recorded(self):
        cfg = self.small_config(("tx",))
        rec = bb.run_benchmark(bb.FakeBenchDevice(faults={"fail_tx": True}), cfg, simulated=True)
        entry = rec["results"]["throughput"][0]
        self.assertFalse(entry["verified"])
        self.assertIn("simulated SINK failure", entry["error"])
        self.assertIn("error", entry)

    def test_measured_and_failed_status_paths(self):
        cfg = self.small_config(("tx", "rx", "duplex"))
        # 100 kB/s simulated test double satisfies the 100/200 kB/s targets.
        rec = bb.run_benchmark(FakeHardwareLikeDevice(sim_bps=100_000.0), cfg, simulated=False)
        self.assertEqual(rec["status"], "measured")
        self.assertEqual(rec["measurement_status"], "hardware")
        self.assertTrue(rec["verdict"]["hardware_evidence"])
        self.assertTrue(rec["verdict"]["all_verified"])
        self.assertIs(rec["verdict"]["target_met"], True)
        for entry in rec["results"]["throughput"]:
            self.assertTrue(entry["target_met"], entry)
        # Independent full-duplex uses the same 100/200 kB/s target logic.
        cfg_ind = bb.BenchmarkConfig(
            modes=("duplex-independent",), size=512, warmup_s=0.0, payload_size=64, timeout_s=0.5
        )
        rec_ind = bb.run_benchmark(FakeHardwareLikeDevice(sim_bps=100_000.0), cfg_ind, simulated=False)
        self.assertEqual(rec_ind["status"], "measured")
        self.assertIs(rec_ind["verdict"]["target_met"], True)
        ind_entry = rec_ind["results"]["throughput"][0]
        self.assertTrue(ind_entry["verified"])
        self.assertTrue(ind_entry["target_met"])
        self.assertEqual(ind_entry["kBps"], 100.0)
        self.assertEqual(ind_entry["aggregate_kBps"], 200.0)
        self.assertEqual(ind_entry["target_aggregate_kBps"], 200.0)
        self.assertEqual(ind_entry["sent_bytes"], 512)
        self.assertEqual(ind_entry["received_bytes"], 512)
        slow_ind = bb.run_benchmark(
            FakeHardwareLikeDevice(sim_bps=80_000.0), cfg_ind, simulated=False
        )
        self.assertEqual(slow_ind["status"], "measured_failed")
        self.assertIs(slow_ind["verdict"]["target_met"], False)
        self.assertFalse(slow_ind["results"]["throughput"][0]["target_met"])
        bad_ind = bb.run_benchmark(
            FakeHardwareLikeDevice(sim_bps=100_000.0, faults={"drop_duplex_independent_tx": 1}),
            cfg_ind,
            simulated=False,
        )
        self.assertEqual(bad_ind["status"], "measured_failed")
        self.assertFalse(bad_ind["verdict"]["all_verified"])
        self.assertFalse(bad_ind["results"]["throughput"][0]["target_met"])
        # Below target is a failed hardware measurement, not a pass.
        slow = bb.run_benchmark(FakeHardwareLikeDevice(sim_bps=80_000.0), cfg, simulated=False)
        self.assertEqual(slow["status"], "measured_failed")
        self.assertEqual(slow["measurement_status"], "hardware")
        self.assertIs(slow["verdict"]["target_met"], False)
        self.assertTrue(all(entry["target_met"] is False for entry in slow["results"]["throughput"]))
        # A dropped transfer is also a failed measurement even at high rate.
        bad = bb.run_benchmark(
            FakeHardwareLikeDevice(sim_bps=100_000.0, faults={"drop_tx": 1}),
            bb.BenchmarkConfig(modes=("tx",), size=256, warmup_s=0.0, payload_size=64),
            simulated=False,
        )
        self.assertEqual(bad["status"], "measured_failed")
        self.assertFalse(bad["verdict"]["all_verified"])
        self.assertFalse(bad["results"]["throughput"][0]["target_met"])

    def test_pending_template_has_no_measurements(self):
        cfg = bb.BenchmarkConfig(modes=bb.ALL_MODES, duration_s=1.0, size=None, warmup_s=0.0)
        rec = bb.pending_record(cfg, device_info={"board_revision": "rev"}, host_info=bb.collect_host_info(port=None))
        self.assertEqual(rec["status"], "pending_hardware")
        self.assertEqual(rec["measurement_status"], "pending_hardware")
        self.assertEqual(len(rec["results"]["throughput"]), 3)
        self.assertEqual(
            [e["mode"] for e in rec["results"]["throughput"]],
            ["tx", "rx", "duplex-independent"],
        )
        for entry in rec["results"]["throughput"]:
            for key in ("payload_bytes", "host_elapsed_s", "device_elapsed_ms", "kBps", "aggregate_kBps", "verified", "target_met"):
                self.assertIsNone(entry[key], key)
            self.assertEqual(entry["target_kBps"], 100.0)
        ind = rec["results"]["throughput"][2]
        for key in ("sent_bytes", "received_bytes", "host_rx_sum16", "expected_tx_sum16", "device_tx_sent", "device_tx_sum16"):
            self.assertIsNone(ind[key], key)
        self.assertEqual(ind["target_aggregate_kBps"], 200.0)
        self.assertEqual(ind["direction"], "full_duplex_independent")
        lat = rec["results"]["latency"]
        self.assertIsNone(lat["samples"])
        self.assertTrue(all(v is None for v in lat["rtt_ms"].values()))
        self.assertEqual(lat["raw_rtt_ms"], [])
        self.assertFalse(rec["verdict"]["hardware_evidence"])
        self.assertIsNone(rec["verdict"]["target_met"])
        markdown = bb.render_markdown(rec)
        self.assertIn("PENDING HARDWARE", markdown)
        self.assertIn("T24", markdown)
        self.assertIn("E06", markdown)
        self.assertIn("Independent full-duplex verification", markdown)
        self.assertNotIn("100.0 | yes", markdown)
        rows = list(csv.DictReader(io.StringIO(bb.render_csv(rec))))
        self.assertEqual(len(rows), 4)
        for row in rows:
            self.assertEqual(row["status"], "pending_hardware")
            self.assertEqual(row["kBps"], "")
            self.assertEqual(row["aggregate_kBps"], "")
        json.dumps(rec)

    def test_outputs_all_formats(self):
        dev = bb.FakeBenchDevice()
        rec = bb.run_benchmark(dev, self.small_config(), simulated=True, label="out-test")
        tmp = Path(tempfile.mkdtemp(prefix="test-bench-out-"))
        self.addCleanup(shutil.rmtree, tmp, ignore_errors=True)
        paths = bb.write_outputs(rec, out_dir=tmp)
        self.assertEqual(len(paths), 3)
        suffixes = {p.suffix for p in paths}
        self.assertEqual(suffixes, {".json", ".csv", ".md"})
        json_path = next(p for p in paths if p.suffix == ".json")
        csv_path = next(p for p in paths if p.suffix == ".csv")
        md_path = next(p for p in paths if p.suffix == ".md")
        parsed = json.loads(json_path.read_text(encoding="utf-8"))
        self.assertEqual(parsed["status"], "self_check_simulated")
        rows = list(csv.DictReader(io.StringIO(csv_path.read_text(encoding="utf-8"))))
        self.assertEqual(len(rows), 4)
        self.assertEqual({row["mode"] for row in rows}, {"tx", "rx", "duplex-independent", "latency"})
        self.assertEqual(set(rows[0].keys()), set(bb.CSV_FIELDS))
        for key in ("sent_bytes", "received_bytes", "device_tx_sent", "device_tx_sum16", "expected_tx_sum16", "host_rx_sum16"):
            self.assertIn(key, rows[0])
        ind_row = next(row for row in rows if row["mode"] == "duplex-independent")
        self.assertEqual(ind_row["sent_bytes"], "512")
        self.assertEqual(ind_row["received_bytes"], "512")
        self.assertEqual(ind_row["device_tx_sent"], "512")
        md = md_path.read_text(encoding="utf-8")
        self.assertIn("SELF-CHECK SIMULATION ONLY", md)
        self.assertIn("64 kB/s", md)
        self.assertIn("64 B/frame", md)
        self.assertIn("duplex-independent", md)
        self.assertIn("Independent full-duplex verification", md)
        self.assertIn("duplex_independent_rx_seed", md)
        self.assertIn("duplex_independent_tx_seed", md)

    def test_write_individual_paths(self):
        rec = bb.pending_record(bb.BenchmarkConfig(modes=("latency",), warmup_s=0))
        tmp = Path(tempfile.mkdtemp(prefix="test-bench-paths-"))
        self.addCleanup(shutil.rmtree, tmp, ignore_errors=True)
        paths = bb.write_outputs(
            rec,
            json_out=tmp / "r.json",
            csv_out=tmp / "r.csv",
            markdown_out=tmp / "r.md",
        )
        self.assertEqual(len(paths), 3)
        for path in paths:
            self.assertTrue(path.is_file(), path)
        rows = list(csv.DictReader(io.StringIO((tmp / "r.csv").read_text(encoding="utf-8"))))
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["mode"], "latency")
        self.assertEqual(rows[0]["status"], "pending_hardware")


class TestCLI(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="test-bench-cli-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def test_help(self):
        import contextlib

        buf = io.StringIO()
        with contextlib.redirect_stdout(buf), self.assertRaises(SystemExit) as cm:
            bb.main(["--help"], stdout=io.StringIO(), stderr=io.StringIO())
        self.assertEqual(cm.exception.code, 0)
        self.assertIn("template", buf.getvalue())
        buf2 = io.StringIO()
        with contextlib.redirect_stdout(buf2), self.assertRaises(SystemExit) as cm2:
            bb.main(["run", "--help"], stdout=io.StringIO(), stderr=io.StringIO())
        self.assertEqual(cm2.exception.code, 0)
        self.assertIn("--port", buf2.getvalue())
        self.assertIn("--mode", buf2.getvalue())
        self.assertIn("duplex-independent", buf2.getvalue())
        self.assertIn("duplex", buf2.getvalue())
        self.assertIn("all", buf2.getvalue())
        template_help = io.StringIO()
        with contextlib.redirect_stdout(template_help), self.assertRaises(SystemExit) as cm3:
            bb.main(["template", "--help"], stdout=io.StringIO(), stderr=io.StringIO())
        self.assertEqual(cm3.exception.code, 0)
        self.assertIn("duplex-independent", template_help.getvalue())

    def test_template_cli_writes_pending_files(self):
        rc, out, err = run_cli(
            [
                "template",
                "--out-dir",
                str(self.tmp),
                "--quiet",
                "--mode",
                "all",
                "--duration",
                "2",
                "--warmup",
                "0",
                "--board-revision",
                "Mega2560 R3",
                "--image-hash",
                "abc123",
                "--host-notes",
                "test host",
            ]
        )
        self.assertEqual(rc, 0, err)
        self.assertEqual(out, "")
        files = sorted(self.tmp.glob("benchmark-*"))
        self.assertEqual(len(files), 3, files)
        json_path = next(p for p in files if p.suffix == ".json")
        rec = json.loads(json_path.read_text(encoding="utf-8"))
        self.assertEqual(rec["status"], "pending_hardware")
        self.assertEqual(rec["device"]["board_revision"], "Mega2560 R3")
        self.assertEqual(rec["device"]["image_sha256"], "abc123")
        self.assertEqual(rec["host"]["host_notes"], "test host")
        self.assertEqual(rec["config"]["target_bytes_per_direction"], 200_000)
        self.assertEqual(rec["config"]["modes"], list(bb.ALL_MODES))
        self.assertEqual(
            [entry["mode"] for entry in rec["results"]["throughput"]],
            ["tx", "rx", "duplex-independent"],
        )
        self.assertNotIn("duplex", rec["config"]["modes"])
        self.assertEqual(rec["results"]["latency"]["requested_samples"], 200)
        for entry in rec["results"]["throughput"]:
            self.assertIsNone(entry["kBps"])
        md = next(p for p in files if p.suffix == ".md").read_text(encoding="utf-8")
        self.assertIn("PENDING HARDWARE", md)
        self.assertIn("duplex-independent", md)

    def test_template_explicit_echo_duplex_mode(self):
        json_path = self.tmp / "echo.json"
        rc, out, err = run_cli(
            [
                "template",
                "--mode",
                "duplex",
                "--size",
                "1024",
                "--warmup",
                "0",
                "--json-out",
                str(json_path),
                "--quiet",
            ]
        )
        self.assertEqual(rc, 0, err)
        rec = json.loads(json_path.read_text(encoding="utf-8"))
        self.assertEqual(rec["config"]["modes"], ["duplex"])
        entry = rec["results"]["throughput"][0]
        self.assertEqual(entry["mode"], "duplex")
        self.assertEqual(entry["direction"], "full_duplex_loopback")
        self.assertEqual(entry["target_aggregate_kBps"], 200.0)

    def test_template_independent_mode(self):
        json_path = self.tmp / "ind.json"
        rc, out, err = run_cli(
            [
                "template",
                "--mode",
                "duplex-independent",
                "--size",
                "1024",
                "--warmup",
                "0",
                "--seed",
                "255",
                "--json-out",
                str(json_path),
                "--quiet",
            ]
        )
        self.assertEqual(rc, 0, err)
        rec = json.loads(json_path.read_text(encoding="utf-8"))
        self.assertEqual(rec["config"]["modes"], ["duplex-independent"])
        self.assertEqual(rec["config"]["duplex_independent_rx_seed"], 255)
        self.assertEqual(rec["config"]["duplex_independent_tx_seed"], 0)
        entry = rec["results"]["throughput"][0]
        self.assertEqual(entry["mode"], "duplex-independent")
        self.assertEqual(entry["direction"], "full_duplex_independent")
        self.assertEqual(entry["target_aggregate_kBps"], 200.0)
        self.assertIsNone(entry["sent_bytes"])
        self.assertIsNone(entry["received_bytes"])

    def test_template_cli_prints_markdown(self):
        rc, out, err = run_cli(["template", "--warmup", "0", "--size", "4096"])
        self.assertEqual(rc, 0, err)
        self.assertIn("PENDING HARDWARE", out)
        self.assertIn("T24", out)
        self.assertIn("| tx | pc_to_mcu | pending |", out)

    def test_template_rejects_non_contract_baud(self):
        rc, out, err = run_cli(["template", "--baud", "115200"])
        self.assertEqual(rc, 2)
        self.assertIn("--baud", err)

    def test_template_hashes_image_and_sketch_files(self):
        image = self.tmp / "firmware.hex"
        sketch = self.tmp / "bench.ino"
        image.write_bytes(b":00000001FF\n")
        sketch.write_bytes(b"// sketch\n")
        rc, out, err = run_cli(
            [
                "template",
                "--json-out",
                str(self.tmp / "r.json"),
                "--quiet",
                "--warmup",
                "0",
                "--image",
                str(image),
                "--sketch",
                str(sketch),
                "--board-hash",
                "board-123",
            ]
        )
        self.assertEqual(rc, 0, err)
        rec = json.loads((self.tmp / "r.json").read_text(encoding="utf-8"))
        self.assertEqual(rec["device"]["image_sha256"], bb.sha256_file(image))
        self.assertEqual(rec["device"]["sketch_sha256"], bb.sha256_file(sketch))
        self.assertEqual(rec["device"]["board_hash"], "board-123")
        self.assertEqual(rec["device"]["firmware_image_path"], str(image))
        self.assertEqual(rec["device"]["sketch_path"], str(sketch))

    def test_template_rejects_missing_or_conflicting_hashes(self):
        rc, out, err = run_cli(["template", "--image", str(self.tmp / "missing.hex")])
        self.assertEqual(rc, 2)
        self.assertIn("not found", err)
        rc, out, err = run_cli(
            ["template", "--image", str(self.tmp / "x.hex"), "--image-hash", "abc"]
        )
        self.assertEqual(rc, 2)
        self.assertIn("not both", err)

    def test_run_requires_port(self):
        rc, out, err = run_cli(["run", "--size", "100"])
        self.assertEqual(rc, 2)
        self.assertIn("--port", err)

    def test_run_rejects_non_contract_baud(self):
        rc, out, err = run_cli(["run", "--port", "COM99", "--baud", "115200", "--size", "100"])
        self.assertEqual(rc, 2)
        self.assertTrue("1,000,000" in err or "1000000" in err)

    def test_cli_rejects_non_finite_float_options(self):
        cases = (
            ("--duration", "nan"),
            ("--duration", "inf"),
            ("--duration", "-inf"),
            ("--warmup", "nan"),
            ("--warmup", "inf"),
            ("--timeout", "nan"),
            ("--timeout", "inf"),
        )
        for option, value in cases:
            with self.subTest(option=option, value=value):
                out_dir = self.tmp / f"bad-{option.strip('-')}-{value.strip('-')}"
                argv = ["template", "--out-dir", str(out_dir), "--quiet"]
                if option != "--warmup":
                    argv.extend(["--warmup", "0"])
                argv.append(f"{option}={value}")
                rc, out, err = run_cli(argv)
                self.assertEqual(rc, bb.EXIT_USAGE)
                self.assertEqual(out, "")
                self.assertNotIn("Traceback", err)
                self.assertIn(option, err)
                self.assertIn("finite", err)
                self.assertFalse(out_dir.exists(), out_dir)
        rc, out, err = run_cli(
            ["run", "--port", "FAKE", "--size", "64", "--timeout", "inf"]
        )
        self.assertEqual(rc, bb.EXIT_USAGE)
        self.assertNotIn("Traceback", err)
        self.assertIn("--timeout", err)

    def test_run_malformed_ready_source_seed_is_clean_error(self):
        ser = ScriptedSerial()

        def on_write(data: bytes):
            if data.startswith(b"RESET"):
                ser.feed(b"OK RESET\n")
            elif data.startswith(b"SOURCE"):
                ser.feed(b"READY SOURCE 64 xyz\n")

        ser.on_write = on_write  # type: ignore[method-assign]
        device = bb.SerialBenchDevice(bb.SerialLine(ser, timeout_s=0.5), timeout_s=0.5)

        def factory(args):
            return device, bb.collect_host_info(port=args.port)

        json_path = self.tmp / "malformed-ready.json"
        rc, out, err = run_cli(
            [
                "run",
                "--port",
                "FAKE",
                "--size",
                "64",
                "--warmup",
                "0",
                "--timeout",
                "0.5",
                "--mode",
                "rx",
                "--json-out",
                str(json_path),
                "--quiet",
            ],
            device_factory=factory,
        )
        self.assertEqual(rc, bb.EXIT_ERROR)
        self.assertEqual(err, "")
        self.assertNotIn("Traceback", out)
        rec = json.loads(json_path.read_text(encoding="utf-8"))
        self.assertEqual(rec["status"], "measured_failed")
        entry = rec["results"]["throughput"][0]
        self.assertFalse(entry["verified"])
        self.assertIn("malformed READY SOURCE seed", entry["error"])
        self.assertTrue(ser.closed)

    def test_run_missing_port_hardware_error_is_clean(self):
        if bb.pyserial_status()[0]:
            # A nonexistent port must fail cleanly (no traceback), with exit 3/4.
            rc, out, err = run_cli(["run", "--port", "COM_DOES_NOT_EXIST_999", "--size", "64", "--warmup", "0"])
            self.assertIn(rc, (bb.EXIT_HARDWARE, bb.EXIT_TOOL_MISSING))
            self.assertNotIn("Traceback", err)
        else:
            rc, out, err = run_cli(["run", "--port", "COM1", "--size", "64"])
            self.assertEqual(rc, bb.EXIT_TOOL_MISSING)
            self.assertIn("pyserial", err)

    def test_self_check_cli(self):
        rc, out, err = run_cli(["self-check"])
        self.assertEqual(rc, 0, out + err)
        self.assertIn("self-check", out)
        self.assertIn("NOT hardware evidence", out)
        self.assertIn("[PASS] pattern/checksum framing", out)
        self.assertIn("[PASS] independent full-duplex reporting", out)
        self.assertIn("[PASS] pending-hardware template", out)
        self.assertNotIn("[FAIL]", out)

    def test_self_check_cli_writes_simulated_outputs(self):
        rc, out, err = run_cli(["self-check", "--out-dir", str(self.tmp)])
        self.assertEqual(rc, 0, out + err)
        files = sorted(self.tmp.glob("benchmark-*"))
        self.assertEqual(len(files), 3, files)
        json_path = next(p for p in files if p.suffix == ".json")
        rec = json.loads(json_path.read_text(encoding="utf-8"))
        self.assertEqual(rec["status"], "self_check_simulated")
        self.assertEqual(rec["measurement_status"], "simulated")
        self.assertFalse(rec["verdict"]["hardware_evidence"])
        self.assertEqual(rec["config"]["modes"], list(bb.ALL_MODES))
        self.assertEqual(
            [e["mode"] for e in rec["results"]["throughput"]],
            ["tx", "rx", "duplex-independent"],
        )
        md = next(p for p in files if p.suffix == ".md").read_text(encoding="utf-8")
        self.assertIn("SELF-CHECK SIMULATION ONLY", md)
        self.assertIn("Independent full-duplex verification", md)
        rows = list(
            csv.DictReader(
                io.StringIO(
                    next(p for p in files if p.suffix == ".csv").read_text(encoding="utf-8")
                )
            )
        )
        self.assertEqual(
            {row["mode"] for row in rows},
            {"tx", "rx", "duplex-independent", "latency"},
        )

    def test_run_self_check_direct(self):
        results = bb.run_self_check()
        self.assertTrue(all(ok for _, ok, _ in results), results)

    def test_run_with_injected_fake_is_marked_simulated(self):
        def factory(args):
            return bb.FakeBenchDevice(), bb.collect_host_info(port=args.port)

        rc, out, err = run_cli(
            [
                "run",
                "--port",
                "FAKE",
                "--out-dir",
                str(self.tmp),
                "--size",
                "256",
                "--warmup",
                "0",
                "--payload-size",
                "64",
                "--mode",
                "tx",
                "--mode",
                "latency",
                "--latency-samples",
                "3",
                "--quiet",
            ],
            device_factory=factory,
        )
        # Injected fake devices cannot produce a measured result.
        self.assertEqual(rc, 1)
        files = sorted(self.tmp.glob("benchmark-*"))
        self.assertEqual(len(files), 3, files)
        rec = json.loads(next(p for p in files if p.suffix == ".json").read_text(encoding="utf-8"))
        self.assertEqual(rec["status"], "self_check_simulated")
        self.assertEqual(rec["measurement_status"], "simulated")
        self.assertFalse(rec["verdict"]["hardware_evidence"])
        self.assertFalse(rec["host"]["hardware_accessed"])
        self.assertEqual([e["mode"] for e in rec["results"]["throughput"]], ["tx"])
        self.assertEqual(rec["results"]["latency"]["samples"], 3)

    def test_run_with_injected_fake_independent_mode(self):
        def factory(args):
            return bb.FakeBenchDevice(sim_bps=100_000.0), bb.collect_host_info(port=args.port)

        json_path = self.tmp / "ind-run.json"
        csv_path = self.tmp / "ind-run.csv"
        md_path = self.tmp / "ind-run.md"
        rc, out, err = run_cli(
            [
                "run",
                "--port",
                "FAKE",
                "--mode",
                "duplex-independent",
                "--size",
                "512",
                "--warmup",
                "0",
                "--payload-size",
                "64",
                "--seed",
                "10",
                "--json-out",
                str(json_path),
                "--csv-out",
                str(csv_path),
                "--markdown-out",
                str(md_path),
                "--quiet",
            ],
            device_factory=factory,
        )
        # Injected fake hardware-like device still marks measurement simulated.
        self.assertEqual(rc, 1)
        self.assertEqual(err, "")
        rec = json.loads(json_path.read_text(encoding="utf-8"))
        self.assertEqual(rec["status"], "self_check_simulated")
        self.assertEqual(rec["config"]["modes"], ["duplex-independent"])
        self.assertEqual(rec["config"]["duplex_independent_rx_seed"], 10)
        self.assertEqual(rec["config"]["duplex_independent_tx_seed"], 11)
        entry = rec["results"]["throughput"][0]
        self.assertEqual(entry["mode"], "duplex-independent")
        self.assertTrue(entry["verified"])
        self.assertEqual(entry["kBps"], 100.0)
        self.assertEqual(entry["aggregate_kBps"], 200.0)
        self.assertIsNone(entry["target_met"])  # simulated target is never claimed
        self.assertEqual(entry["sent_bytes"], 512)
        self.assertEqual(entry["received_bytes"], 512)
        rows = list(csv.DictReader(io.StringIO(csv_path.read_text(encoding="utf-8"))))
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["mode"], "duplex-independent")
        self.assertEqual(rows[0]["sent_bytes"], "512")
        self.assertEqual(rows[0]["device_tx_sent"], "512")
        md = md_path.read_text(encoding="utf-8")
        self.assertIn("SELF-CHECK SIMULATION ONLY", md)
        self.assertIn("Independent full-duplex verification", md)


if __name__ == "__main__":
    unittest.main()
