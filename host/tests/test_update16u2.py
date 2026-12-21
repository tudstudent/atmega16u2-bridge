#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 ATmega16U2 bridge project contributors
#
# Hardware-free unit tests for host/update16u2.py (stdlib unittest only).
# Run from the repository root:
#   python -m unittest discover -s host/tests -p "test_*.py" -v

from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HOST_DIR = Path(__file__).resolve().parents[1]
if str(HOST_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_DIR))

import update16u2 as u  # noqa: E402


# ---------------------------------------------------------------------------
# Test helpers
# ---------------------------------------------------------------------------


def make_ihex(rtype: int, addr: int, payload: bytes) -> str:
    """Build one Intel HEX record with a correct checksum."""
    raw = bytes((len(payload), (addr >> 8) & 0xFF, addr & 0xFF, rtype)) + bytes(payload)
    checksum = (-sum(raw)) & 0xFF
    return ":" + raw.hex().upper() + f"{checksum:02X}"


def hex_bytes(data: bytes, base: int = 0) -> str:
    return u.write_intel_hex(data, base_address=base)


class NullGitRunner(u.Runner):
    """Deterministic git runner for manifest tests."""

    def __init__(self, describe_out: str = "v0.1.0-3-gabc1234\n", describe_rc: int = 0, rev_out: str = "abc1234\n"):
        self.describe_out = describe_out
        self.describe_rc = describe_rc
        self.rev_out = rev_out
        self.calls: list[list[str]] = []

    def run(self, args, *, timeout=None):
        argv = [str(a) for a in args]
        self.calls.append(argv)
        if "describe" in argv:
            return u.RunResult(argv, self.describe_rc, self.describe_out if self.describe_rc == 0 else "", "")
        if "rev-parse" in argv:
            return u.RunResult(argv, 0, self.rev_out, "")
        return u.RunResult(argv, 1, "", "unexpected git call")


class ScriptedRunner(u.Runner):
    """Runner that delegates to a handler and records every argv."""

    def __init__(self, handler):
        self.handler = handler
        self.calls: list[list[str]] = []

    def run(self, args, *, timeout=None):
        argv = [str(a) for a in args]
        self.calls.append(argv)
        res = self.handler(argv)
        if isinstance(res, u.RunResult):
            return res
        if isinstance(res, Exception):
            raise res
        rc, out, err = res
        return u.RunResult(argv, rc, out, err)


def dfu_runner(path="/fake/dfu-programmer", *, targets="at90usb162\natmega16u2\natmega8u2\n", version="dfu-programmer 1.1.0\n", fail_on=None, rc=0, stderr="", on_flash=None, reset_rc=0):
    """Build a ScriptedRunner that emulates dfu-programmer."""

    def handler(argv):
        if fail_on is not None and fail_on in argv:
            return (rc, "", stderr or "Error: simulated failure")
        if argv[1] == "--version":
            return (0, version, "")
        if argv[1] == "--targets":
            return (0, targets, "")
        if argv[1:3] == ["atmega16u2", "erase"]:
            return (0, "Erasing flash...\n", "")
        if argv[1:3] == ["atmega16u2", "flash"]:
            if on_flash is not None:
                on_flash(argv)
            return (0, "Flashing... done\n", "")
        if argv[1:3] == ["atmega16u2", "reset"]:
            return (reset_rc, "", "")
        return (1, "", f"Error: unexpected dfu-programmer arguments: {argv!r}")

    return ScriptedRunner(handler)


class FailingWriteFake(u.FakeAvrdudeRunner):
    """Simulated device whose flash write fails."""

    def _apply_write(self, mem, data_map, stderr):
        if mem == "flash":
            stderr.append("Error: verification error, first mismatch at byte 0x0000")
            return False
        return super()._apply_write(mem, data_map, stderr)


class CorruptingReadbackFake(u.FakeAvrdudeRunner):
    """Simulated device whose flash gets corrupted right after a successful write.

    The write call itself succeeds (avrdude's own verify passes); the corruption
    happens afterwards, so only the tool's independent read-back can catch it.
    """

    def run(self, args, *, timeout=None):
        res = super().run(args, timeout=timeout)
        if res.ok and any(isinstance(a, str) and a.startswith("flash:w:") for a in args):
            self.flash[0] ^= 0xFF
        return res


class StubbornFuseFake(u.FakeAvrdudeRunner):
    """Simulated device that accepts fuse writes but does not retain them."""

    def run(self, args, *, timeout=None):
        before = dict(self.fuses)
        res = super().run(args, timeout=timeout)
        if any(isinstance(a, str) and re.match(r"^(lfuse|hfuse|efuse):w:", a) for a in args):
            self.fuses = before
            # the write call's own verify happened before we reverted; force a re-read mismatch
        return res


class BaseCase(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="test-update16u2-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def mk_tool(self, runner=None, *, dry_run=False, bitclock=None, cfg=None, which=None, usb_probe=None, git_runner=None, dfu_programmer="dfu-programmer"):
        runner = runner if runner is not None else u.FakeAvrdudeRunner()
        config = cfg or u.AvrdudeConfig(bitclock=bitclock)
        if cfg is not None and bitclock is not None:
            config.bitclock = bitclock
        return u.Tool(
            config,
            runner=runner,
            which=which or (lambda _n: None),
            usb_probe=usb_probe or (lambda _t: (None, "not probed")),
            git_runner=git_runner or NullGitRunner(),
            dfu_programmer=dfu_programmer,
            dry_run=dry_run,
        )

    def run_cli(self, argv, *, runner=None, which=None, usb_probe=None, git_runner=None):
        out, err = io.StringIO(), io.StringIO()
        rc = u.main(
            argv,
            runner=runner if runner is not None else u.FakeAvrdudeRunner(),
            stdout=out,
            stderr=err,
            which=which or (lambda _n: None),
            usb_probe=usb_probe or (lambda _t: (None, "not probed")),
            git_runner=git_runner or NullGitRunner(),
        )
        return rc, out.getvalue(), err.getvalue()

    def write_app_hex(self, name="app.hex", *, base=0, data=None, size=600):
        if data is None:
            data = bytes(((i * 7 + 0x31) & 0xFF) for i in range(size))
        p = self.tmp / name
        p.write_text(hex_bytes(data, base), encoding="ascii")
        return p, data


# ---------------------------------------------------------------------------
# Verified device facts, fuse decoding, boot region mapping
# ---------------------------------------------------------------------------


class TestVerifiedFacts(unittest.TestCase):
    def test_part_constants(self):
        self.assertEqual(u.PART_ID, "m16u2")
        self.assertEqual(u.PART_DESCRIPTION, "ATmega16U2")
        self.assertEqual(u.SIGNATURE_BYTES, b"\x1e\x94\x89")
        self.assertEqual(u.SIGNATURE_HEX, "1e9489")
        self.assertEqual(u.FLASH_SIZE, 0x4000)
        self.assertEqual(u.FLASH_PAGE_SIZE, 128)
        self.assertEqual(u.EEPROM_SIZE, 512)
        self.assertEqual(u.EEPROM_PAGE_SIZE, 4)
        self.assertEqual(u.DEFAULT_PROGRAMMER, "avrispmkII")
        self.assertEqual(u.DEFAULT_PORT, "usb")
        self.assertEqual((u.DFU_VID, u.DFU_PID, u.DFU_TARGET), (0x03EB, 0x2FEF, "atmega16u2"))

    def test_boot_region_from_hfuse_all_bootsz_values(self):
        # Table 23-11 word addresses: 2048/1024/512/256 words -> 4096/2048/1024/512 bytes
        self.assertEqual(u.boot_region_from_hfuse(0xD9), (0x3000, 4096, 0))  # BOOTSZ=00
        self.assertEqual(u.boot_region_from_hfuse(0xDB), (0x3800, 2048, 1))  # BOOTSZ=01
        self.assertEqual(u.boot_region_from_hfuse(0xDD), (0x3C00, 1024, 2))  # BOOTSZ=10
        self.assertEqual(u.boot_region_from_hfuse(0xDF), (0x3E00, 512, 3))   # BOOTSZ=11

    def test_boot_region_ignores_bootrst_for_boundaries_but_decodes_it(self):
        # BOOTRST=0 (0xD8) keeps BOOTSZ=00: region is still 0x3000-0x3FFF
        self.assertEqual(u.boot_region_from_hfuse(0xD8)[:2], (0x3000, 4096))
        self.assertTrue(u.decode_fuses(0xEF, 0xD8, 0xF4)["hfuse"]["BOOTRST_programmed"])
        self.assertFalse(u.decode_fuses(0xEF, 0xD9, 0xF4)["hfuse"]["BOOTRST_programmed"])

    def test_decode_fuses_factory_defaults(self):
        d = u.decode_fuses(u.FACTORY_LFUSE, u.FACTORY_HFUSE, u.FACTORY_EFUSE)
        self.assertEqual((u.FACTORY_LFUSE, u.FACTORY_HFUSE, u.FACTORY_EFUSE), (0x5E, 0xD9, 0xF4))
        self.assertTrue(d["lfuse"]["CKDIV8_programmed"])
        self.assertEqual(d["lfuse"]["SUT"], "01")
        self.assertEqual(d["lfuse"]["CKSEL"], "1110")
        self.assertTrue(d["hfuse"]["SPIEN_programmed"])
        self.assertFalse(d["hfuse"]["RSTDISBL_programmed"])
        self.assertFalse(d["hfuse"]["DWEN_programmed"])
        self.assertEqual(d["hfuse"]["BOOTSZ"], "00")
        self.assertEqual(d["efuse"]["BODLEVEL"], "100")
        self.assertEqual(d["efuse"]["BODLEVEL_voltage"], "3.0 V")  # datasheet Table 26-4
        self.assertTrue(d["efuse"]["HWBE_programmed"])
        self.assertEqual(d["efuse"]["reserved_bits_7_4"], "1111")

    def test_decode_stock_arduino_fuses(self):
        for lfuse in (0xEF, 0xFF):
            d = u.decode_fuses(lfuse, u.STOCK_ARDUINO_HFUSE, u.STOCK_ARDUINO_EFUSE)
            self.assertFalse(d["lfuse"]["CKDIV8_programmed"])
            self.assertFalse(d["lfuse"]["CKOUT_programmed"])
            self.assertEqual(d["lfuse"]["CKSEL"], "1111")
            self.assertIn("crystal", d["lfuse"]["CKSEL_hint"])
            self.assertEqual(d["bootloader"]["boot_start"], 0x3000)
            self.assertEqual(d["bootloader"]["boot_size"], 4096)
            self.assertEqual(d["bootloader"]["app_size"], 12288)
            self.assertEqual(d["bootloader"]["boot_words"], 2048)
        self.assertEqual(u.decode_fuses(0xEF, 0xD9, 0xF4)["lfuse"]["SUT"], "10")
        self.assertEqual(u.decode_fuses(0xFF, 0xD9, 0xF4)["lfuse"]["SUT"], "11")

    def test_describe_fuses_lines(self):
        lines = u.describe_fuses(0xEF, 0xD9, 0xF4, 0xCF)
        self.assertEqual(len(lines), 4)
        joined = "\n".join(lines)
        self.assertIn("lfuse 0xEF", joined)
        self.assertIn("BOOTSZ=00 -> boot 4096 bytes @ 0x3000-0x3FFF", joined)
        self.assertIn("app 0x0000-0x2FFF", joined)
        self.assertIn("HWBE=programmed (0)", joined)
        self.assertIn("BODLEVEL=100 (3.0 V)", joined)
        self.assertIn("lock  0xCF", joined)


# ---------------------------------------------------------------------------
# Runner
# ---------------------------------------------------------------------------


class TestRunner(BaseCase):
    def test_missing_executable_is_reported_not_raised(self):
        res = u.SubprocessRunner().run(["definitely-not-a-real-executable-xyz"], timeout=5)
        self.assertFalse(res.ok)
        self.assertIsNone(res.returncode)
        self.assertEqual(res.error, "not_found")
        self.assertFalse(res.timed_out)

    def test_stdout_and_stderr_are_captured_separately(self):
        code = "import sys; sys.stdout.write('OUT'); sys.stderr.write('ERR')"
        res = u.SubprocessRunner().run([sys.executable, "-c", code], timeout=30)
        self.assertTrue(res.ok, res)
        self.assertEqual(res.stdout, "OUT")
        self.assertEqual(res.stderr, "ERR")

    def test_nonzero_exit_code(self):
        res = u.SubprocessRunner().run([sys.executable, "-c", "import sys; sys.exit(3)"], timeout=30)
        self.assertEqual(res.returncode, 3)
        self.assertFalse(res.ok)

    def test_timeout_is_captured(self):
        res = u.SubprocessRunner().run([sys.executable, "-c", "import time; time.sleep(10)"], timeout=0.4)
        self.assertTrue(res.timed_out)
        self.assertFalse(res.ok)
        self.assertIsNone(res.returncode)

    def test_run_result_to_dict(self):
        res = u.RunResult(["avrdude", "-c", "x"], 1, "out", "err")
        d = res.to_dict()
        self.assertEqual(d["command"], ["avrdude", "-c", "x"])
        self.assertEqual(d["returncode"], 1)
        self.assertEqual(d["stdout"], "out")
        self.assertEqual(d["stderr"], "err")


# ---------------------------------------------------------------------------
# avrdude output parsing
# ---------------------------------------------------------------------------


class TestAvrdudeParsing(unittest.TestCase):
    def test_signature_avrdude_8_3_verbose(self):
        text = (
            "Avrdude version 8.3\n"
            "AVR device initialized and ready to accept instructions\n"
            "Device signature = 1E 94 89 (ATmega16U2)\n"
            "Avrdude done.  Thank you.\n"
        )
        p = u.parse_avrdude_output(text)
        self.assertEqual(p.signature, "1e9489")
        self.assertEqual(p.detected_part, "ATmega16U2")
        self.assertTrue(p.signature_ok)
        self.assertTrue(p.init_ok)
        self.assertFalse(p.signature_mismatch)

    def test_signature_classic_style(self):
        p = u.parse_avrdude_output("avrdude: Device signature = 0x1e9489 (probably m16u2)\n")
        self.assertEqual(p.signature, "1e9489")
        self.assertEqual(p.detected_part, "m16u2")
        self.assertTrue(p.signature_ok)

    def test_signature_avrdude_8_lowercase_hex_word_style_mismatch(self):
        text = (
            "avrdude: device signature = 1E 93 89 (probably m8u2)\n"
            "avrdude: expected signature for ATmega16U2 is 1E 94 89\n"
            "avrdude: double check chip or use -F to carry on regardless\n"
        )
        p = u.parse_avrdude_output(text)
        self.assertEqual(p.signature, "1e9389")
        self.assertEqual(p.detected_part, "m8u2")
        self.assertEqual(p.expected_signature, "1e9489")
        self.assertTrue(p.signature_mismatch)
        self.assertFalse(p.signature_ok)

    def test_signature_with_0x_per_byte(self):
        p = u.parse_avrdude_output("avrdude: Device signature = 0x1e, 0x94, 0x89\n")
        self.assertEqual(p.signature, "1e9489")

    def test_invalid_all_ff_signature(self):
        text = (
            "avrdude: device signature = 0xFFFFFF\n"
            "avrdude: invalid device signature\n"
            "avrdude: expected signature for ATmega16U2 is 1E 94 89\n"
        )
        p = u.parse_avrdude_output(text)
        self.assertEqual(p.signature, "ffffff")
        self.assertTrue(p.invalid_signature)
        self.assertTrue(p.signature_mismatch)
        self.assertFalse(p.signature_ok)

    def test_fuses_ok_safemode_line(self):
        p = u.parse_avrdude_output("avrdude: safemode: Fuses OK (E:F4, H:D9, L:EF)\n")
        self.assertEqual(p.fuses, {"efuse": 0xF4, "hfuse": 0xD9, "lfuse": 0xEF})

    def test_fuses_reads_as_lines(self):
        text = (
            "avrdude: safemode: lfuse reads as EF\n"
            "avrdude: safemode: hfuse reads as D9\n"
            "avrdude: safemode: efuse reads as F4\n"
        )
        p = u.parse_avrdude_output(text)
        self.assertEqual(p.fuses, {"lfuse": 0xEF, "hfuse": 0xD9, "efuse": 0xF4})

    def test_written_and_verified_counts(self):
        text = (
            "avrdude: reading input file \"app.hex\"\n"
            "avrdude: 600 bytes of flash written\n"
            "avrdude: 600 bytes of flash verified\n"
            "avrdude: 1 byte of lfuse written\n"
            "avrdude: 512 bytes of eeprom written\n"
            "avrdude: 512 bytes of eeprom verified\n"
        )
        p = u.parse_avrdude_output(text)
        self.assertIn(("flash", 600), p.written)
        self.assertIn(("lfuse", 1), p.written)
        self.assertIn(("eeprom", 512), p.written)
        self.assertIn(("flash", 600), p.verified)
        self.assertIn(("eeprom", 512), p.verified)

    def test_programmer_not_found_real_avrdude_8_3_output(self):
        text = (
            "Avrdude version 8.3\n"
            "Using port            : usb\n"
            "Using programmer      : avrispmkII\n"
            "Error: did not find any USB device usb (03eb:2104)\n"
            "Error: unable to open port usb for programmer avrispmkII\n"
            "Avrdude done.  Thank you.\n"
        )
        p = u.parse_avrdude_output(text)
        self.assertTrue(p.programmer_not_found)
        self.assertFalse(p.init_ok)
        self.assertFalse(p.device_not_responding)

    def test_device_not_responding(self):
        text = (
            "avrdude: AVR device not responding\n"
            "avrdude: initialization failed, rc=-1\n"
            "avrdude: Double check connections and try again, or use -F to override this check.\n"
        )
        p = u.parse_avrdude_output(text)
        self.assertTrue(p.device_not_responding)
        self.assertTrue(p.errors)

    def test_target_voltage_error_marks_device_not_responding(self):
        p = u.parse_avrdude_output("Error: target voltage too low (0.0 V); check target power\n")
        self.assertTrue(p.device_not_responding)

    def test_timeout_output(self):
        text = (
            "avrdude: stk500v2_ReceiveMessage(): timeout\n"
            "avrdude: stk500v2_getsync(): timeout communicating with programmer\n"
        )
        p = u.parse_avrdude_output(text)
        self.assertTrue(p.timeout)

    def test_verification_error(self):
        text = (
            "avrdude: verification error, first mismatch at byte 0x0010\n"
            "         0x00 != 0xff\n"
            "avrdude: verification error; content mismatch\n"
        )
        p = u.parse_avrdude_output(text)
        self.assertTrue(p.verification_mismatch)
        self.assertFalse(p.signature_mismatch)

    def test_erased_chip_message(self):
        self.assertTrue(u.parse_avrdude_output("avrdude: erased chip\n").erased)
        self.assertFalse(u.parse_avrdude_output("avrdude: chip erase failed\n").erased)

    def test_parse_avrdude_version(self):
        self.assertEqual(u.parse_avrdude_version("Avrdude version 8.3\nCopyright\n"), "8.3")
        self.assertEqual(u.parse_avrdude_version("avrdude version 6.3-20171130\n"), "6.3-20171130")
        self.assertIsNone(u.parse_avrdude_version("nothing here"))

    def test_parse_hex_values(self):
        self.assertEqual(u.parse_hex_values("0x5e\r\n", what="lfuse"), b"\x5e")
        self.assertEqual(u.parse_hex_values("0x1e,0x94,0x89\r\n", what="signature"), b"\x1e\x94\x89")
        with self.assertRaises(u.AvrdudeError):
            u.parse_hex_values("garbage", what="lfuse")

    def test_empty_output(self):
        p = u.parse_avrdude_output("")
        self.assertIsNone(p.signature)
        self.assertIsNone(p.signature_ok)
        self.assertFalse(p.programmer_not_found)


# ---------------------------------------------------------------------------
# Intel HEX and image helpers
# ---------------------------------------------------------------------------


class TestIntelHex(BaseCase):
    def test_parse_simple_data_and_eof(self):
        text = ":0400000001020304F2\n:00000001FF\n"
        img = u.parse_intel_hex(text, source="simple.hex")
        self.assertEqual(img.segments, [(0, b"\x01\x02\x03\x04")])
        self.assertEqual(img.data_bytes, 4)
        self.assertEqual(img.min_address, 0)
        self.assertEqual(img.max_address, 3)
        self.assertEqual(img.records, 2)
        self.assertEqual(dict(img.iter_bytes()), {0: 1, 1: 2, 2: 3, 3: 4})

    def test_parse_extended_linear_address(self):
        text = make_ihex(4, 0, b"\x00\x01") + "\n" + make_ihex(0, 0x0010, b"\xAA\xBB") + "\n" + make_ihex(1, 0, b"")
        img = u.parse_intel_hex(text)
        self.assertEqual(img.segments, [(0x10010, b"\xAA\xBB")])
        self.assertEqual(img.min_address, 0x10010)
        self.assertEqual(img.max_address, 0x10011)

    def test_parse_crlf_lowercase_and_blank_lines(self):
        text = ":0400000001020304f2\r\n\r\n:00000001ff\r\n"
        img = u.parse_intel_hex(text)
        self.assertEqual(img.segments, [(0, b"\x01\x02\x03\x04")])

    def test_parse_contiguous_records_merge_into_one_segment(self):
        text = make_ihex(0, 0, b"\x01\x02") + "\n" + make_ihex(0, 2, b"\x03\x04") + "\n" + make_ihex(1, 0, b"") + "\n"
        img = u.parse_intel_hex(text)
        self.assertEqual(img.segments, [(0, b"\x01\x02\x03\x04")])

    def test_checksum_mismatch_reports_line_and_values(self):
        with self.assertRaises(u.IntelHexError) as cm:
            u.parse_intel_hex(":0400000001020304F2\n:040004000506070800\n:00000001FF\n", source="bad.hex")
        msg = str(cm.exception)
        self.assertIn("bad.hex", msg)
        self.assertIn("line 2", msg)
        self.assertIn("checksum mismatch", msg)
        self.assertIn("checksum=0x00", msg)

    def test_missing_eof(self):
        with self.assertRaises(u.IntelHexError) as cm:
            u.parse_intel_hex(":0400000001020304F2\n")
        self.assertIn("missing EOF", str(cm.exception))

    def test_data_after_eof_rejected(self):
        with self.assertRaises(u.IntelHexError) as cm:
            u.parse_intel_hex(":00000001FF\n:0400000001020304F2\n")
        self.assertIn("data after EOF", str(cm.exception))

    def test_non_colon_line_rejected(self):
        with self.assertRaises(u.IntelHexError) as cm:
            u.parse_intel_hex("0400000001020304F2\n:00000001FF\n")
        self.assertIn("does not start with ':'", str(cm.exception))

    def test_odd_length_and_non_hex_rejected(self):
        with self.assertRaises(u.IntelHexError):
            u.parse_intel_hex(":0400000001020304F\n:00000001FF\n")
        with self.assertRaises(u.IntelHexError) as cm:
            u.parse_intel_hex(":04000000ZZ020304F2\n:00000001FF\n")
        self.assertIn("non-hex", str(cm.exception))

    def test_record_length_mismatch_rejected(self):
        with self.assertRaises(u.IntelHexError) as cm:
            u.parse_intel_hex(":04000000010203F6\n:00000001FF\n")
        self.assertIn("byte count field says 4", str(cm.exception))

    def test_overlapping_data_records_rejected(self):
        text = ":020000000102FB\n:020001000304F6\n:00000001FF\n"
        with self.assertRaises(u.IntelHexError) as cm:
            u.parse_intel_hex(text)
        self.assertIn("overlapping data at address 0x0001", str(cm.exception))

    def test_unsupported_record_type_rejected(self):
        with self.assertRaises(u.IntelHexError) as cm:
            u.parse_intel_hex(":00000006FA\n:00000001FF\n")
        self.assertIn("unsupported record type 0x06", str(cm.exception))

    def test_bad_extended_address_length_rejected(self):
        with self.assertRaises(u.IntelHexError) as cm:
            u.parse_intel_hex(":0100000401FA\n:00000001FF\n")
        self.assertIn("must have 2 data bytes", str(cm.exception))

    def test_eof_with_data_rejected(self):
        with self.assertRaises(u.IntelHexError):
            u.parse_intel_hex(":0100000100FE\n")

    def test_write_intel_hex_format_and_checksums(self):
        text = u.write_intel_hex(bytes(range(32)))
        lines = text.strip().splitlines()
        self.assertEqual(lines[0], ":10000000000102030405060708090A0B0C0D0E0F78")
        self.assertEqual(lines[-1], ":00000001FF")
        self.assertTrue(all(len(line) % 2 == 1 for line in lines))
        for line in lines:
            raw = bytes.fromhex(line[1:])
            self.assertEqual(sum(raw) & 0xFF, 0)

    def test_write_intel_hex_roundtrip_across_64k_boundary(self):
        data = bytes((i * 13 + 7) & 0xFF for i in range(300))
        text = u.write_intel_hex(data, base_address=0xFFF0)
        lines = text.strip().splitlines()
        self.assertTrue(any(line.startswith(":020000040001") for line in lines), "missing type 04 record for upper=1")
        img = u.parse_intel_hex(text)
        self.assertEqual(img.min_address, 0xFFF0)
        self.assertEqual(img.max_address, 0xFFF0 + 299)
        self.assertEqual(img.segments, [(0xFFF0, data)])
        # no data record may cross the 64 KiB boundary
        for line in lines:
            raw = bytes.fromhex(line[1:])
            if raw[3] == 0:
                addr = (raw[1] << 8) | raw[2]
                self.assertLessEqual(addr + raw[0], 0x10000)

    def test_write_intel_hex_empty_is_eof_only(self):
        self.assertEqual(u.write_intel_hex(b""), ":00000001FF\n")

    def test_write_intel_hex_segments(self):
        text = u.write_intel_hex([(0x10, b"\xAA\xBB"), (0x30, b"\xCC")])
        img = u.parse_intel_hex(text)
        self.assertEqual(img.segments, [(0x10, b"\xAA\xBB"), (0x30, b"\xCC")])

    def test_load_image_hex(self):
        p, data = self.write_app_hex("app.hex", base=0x20, size=48)
        img = u.load_image(p)
        self.assertEqual(img.format, "ihex")
        self.assertEqual(img.offset, 0)
        self.assertEqual(img.file_size, p.stat().st_size)
        self.assertEqual(img.data_bytes, 48)
        self.assertEqual(img.min_address, 0x20)
        self.assertEqual(img.max_address, 0x20 + 47)
        self.assertEqual(img.sha256, hashlib.sha256(p.read_bytes()).hexdigest())
        self.assertEqual(dict(img.iter_bytes()), {0x20 + i: b for i, b in enumerate(data)})

    def test_load_image_hex_with_offset_is_refused(self):
        p, _ = self.write_app_hex("app.hex")
        with self.assertRaises(u.ImageError) as cm:
            u.load_image(p, offset=0x100)
        self.assertIn("--offset is only valid for raw .bin images", str(cm.exception))

    def test_load_image_bin_default_and_explicit_offset(self):
        p = self.tmp / "fw.bin"
        payload = bytes(range(64))
        p.write_bytes(payload)
        img = u.load_image(p)
        self.assertEqual((img.format, img.offset, img.min_address, img.max_address), ("bin", 0, 0, 63))
        self.assertEqual(img.segments, [(0, payload)])
        img2 = u.load_image(p, offset=0x100)
        self.assertEqual((img2.offset, img2.min_address, img2.max_address), (0x100, 0x100, 0x13F))
        self.assertEqual(img2.segments, [(0x100, payload)])

    def test_load_image_bin_negative_offset_refused(self):
        p = self.tmp / "fw.bin"
        p.write_bytes(b"\x00")
        with self.assertRaises(u.ImageError):
            u.load_image(p, offset=-1)

    def test_load_image_wrong_extension_refused(self):
        p = self.tmp / "firmware.txt"
        p.write_bytes(b"\x00\x01")
        with self.assertRaises(u.ImageError) as cm:
            u.load_image(p)
        self.assertIn("unsupported or missing image file extension", str(cm.exception))
        p2 = self.tmp / "firmware"
        p2.write_bytes(b"\x00\x01")
        with self.assertRaises(u.ImageError):
            u.load_image(p2)

    def test_load_image_format_override(self):
        p = self.tmp / "firmware.dat"
        p.write_bytes(b"\x01\x02\x03")
        with self.assertRaises(u.ImageError):
            u.load_image(p)
        img = u.load_image(p, fmt="bin", offset=0x10)
        self.assertEqual((img.format, img.min_address), ("bin", 0x10))
        phex = self.tmp / "fw.dat"
        phex.write_text(hex_bytes(b"\x01\x02\x03"), encoding="ascii")
        img2 = u.load_image(phex, fmt="hex")
        self.assertEqual(img2.format, "ihex")
        with self.assertRaises(u.UsageError):
            u.load_image(p, fmt="elf")

    def test_load_image_hex_extension_with_binary_content_refused(self):
        p = self.tmp / "fake.hex"
        p.write_bytes(b"\xff\xfe\x00\x01binary junk")
        with self.assertRaises(u.IntelHexError) as cm:
            u.load_image(p)
        self.assertIn("not valid Intel HEX", str(cm.exception))
        p2 = self.tmp / "fake2.hex"
        p2.write_text("this is not intel hex\n", encoding="ascii")
        with self.assertRaises(u.IntelHexError):
            u.load_image(p2)

    def test_load_image_bin_extension_with_hex_text_is_taken_as_raw(self):
        # A .bin file is raw by definition; hex text in a .bin file is just bytes.
        p = self.tmp / "mislabeled.bin"
        text = hex_bytes(b"\x01\x02")
        p.write_text(text, encoding="ascii")
        img = u.load_image(p)
        self.assertEqual(img.format, "bin")
        self.assertEqual(img.data_bytes, len(p.read_bytes()))

    def test_load_image_missing_file(self):
        with self.assertRaises(u.Update16U2Error) as cm:
            u.load_image(self.tmp / "nope.hex")
        self.assertEqual(cm.exception.exit_code, u.EXIT_ERROR)
        self.assertIn("not found", str(cm.exception))

    def test_load_image_empty_bin_and_empty_hex_refused(self):
        p = self.tmp / "empty.bin"
        p.write_bytes(b"")
        with self.assertRaises(u.ImageError):
            u.load_image(p)
        p2 = self.tmp / "only-eof.hex"
        p2.write_text(":00000001FF\n", encoding="ascii")
        with self.assertRaises(u.ImageError) as cm:
            u.load_image(p2)
        self.assertIn("no data records", str(cm.exception))

    def test_hexify_bin_to_hex_at_offset(self):
        p = self.tmp / "fw.bin"
        payload = bytes((i * 3) & 0xFF for i in range(40))
        p.write_bytes(payload)
        out = self.tmp / "fw.hex"
        result = u.hexify_file(p, out, offset=0x200)
        self.assertTrue(result["ok"])
        img = u.parse_intel_hex(out.read_text(encoding="ascii"))
        self.assertEqual(img.segments, [(0x200, payload)])
        self.assertEqual(result["source"]["start_address"], 0x200)
        self.assertEqual(result["source"]["end_address"], 0x200 + 39)

    def test_hexify_hex_normalizes(self):
        src, data = self.write_app_hex("src.hex", base=0x10, size=20)
        out = self.tmp / "norm.hex"
        u.hexify_file(src, out)
        img = u.parse_intel_hex(out.read_text(encoding="ascii"))
        self.assertEqual(img.segments, [(0x10, data)])

    def test_image_overlaps(self):
        img = u.load_image(self._bin(offset=0x2FF0, size=32), offset=0x2FF0)
        self.assertTrue(img.overlaps(0x3000, 0x4000))
        self.assertFalse(img.overlaps(0x3000, 0x3000))
        self.assertTrue(img.overlaps(0x2FFF, 0x3001))

    def _bin(self, *, offset, size, name="x.bin"):
        p = self.tmp / name
        p.write_bytes(b"\x00" * size)
        return p

    def test_ihex_to_buffer_fills_uncovered_with_ff(self):
        img = u.parse_intel_hex(hex_bytes(b"\x01\x02", base=4))
        buf = u._ihex_to_buffer(img, 8, "test")
        self.assertEqual(buf, b"\xff\xff\xff\xff\x01\x02\xff\xff")

    def test_ihex_to_buffer_rejects_oversize(self):
        img = u.parse_intel_hex(hex_bytes(b"\x01\x02", base=8))
        with self.assertRaises(u.SafetyError):
            u._ihex_to_buffer(img, 8, "test")


# ---------------------------------------------------------------------------
# Fuse validation
# ---------------------------------------------------------------------------


class TestFuseValidation(unittest.TestCase):
    def test_stock_values_are_clean(self):
        v = u.validate_fuses(0xEF, 0xD9, 0xF4)
        self.assertEqual((v.errors, v.risky, v.warnings), ([], [], []))
        v2 = u.validate_fuses(0xFF, 0xD9, 0xF4)
        self.assertEqual((v2.errors, v2.risky, v2.warnings), ([], [], []))

    def test_factory_default_lfuse_flagged_risky(self):
        v = u.validate_fuses(0x5E, 0xD9, 0xF4)
        self.assertEqual(v.errors, [])
        self.assertTrue(any("CKDIV8" in r for r in v.risky))
        self.assertTrue(any("CKSEL" in r for r in v.risky))

    def test_spien_unprogrammed_is_hard_error(self):
        v = u.validate_fuses(0xEF, 0xF9, 0xF4)  # SPIEN bit5 = 1
        self.assertEqual(v.risky, [])
        self.assertTrue(any("SPIEN" in e for e in v.errors))

    def test_rstdisbl_programmed_is_hard_error(self):
        v = u.validate_fuses(0xEF, 0x99, 0xF4)  # RSTDISBL bit6 = 0
        self.assertEqual(v.risky, [])
        self.assertTrue(any("RSTDISBL" in e for e in v.errors))

    def test_dwen_programmed_is_hard_error(self):
        v = u.validate_fuses(0xEF, 0x59, 0xF4)  # DWEN bit7 = 0
        self.assertEqual(v.risky, [])
        self.assertTrue(any("DWEN" in e for e in v.errors))

    def test_efuse_reserved_bits_must_be_one(self):
        for bad in (0x04, 0xE4, 0x00, 0x14):
            v = u.validate_fuses(0xEF, 0xD9, bad)
            self.assertTrue(any("reserved" in e for e in v.errors), hex(bad))
        v = u.validate_fuses(0xEF, 0xD9, 0xF5)
        self.assertEqual(v.errors, [])

    def test_wdton_is_risky(self):
        v = u.validate_fuses(0xEF, 0xC9, 0xF4)  # WDTON bit4 = 0
        self.assertEqual(v.errors, [])
        self.assertTrue(any("WDTON" in r for r in v.risky))

    def test_bootrst_is_risky(self):
        v = u.validate_fuses(0xEF, 0xD8, 0xF4)  # BOOTRST bit0 = 0
        self.assertEqual(v.errors, [])
        self.assertTrue(any("BOOTRST" in r for r in v.risky))

    def test_ckdiv8_is_risky(self):
        v = u.validate_fuses(0x6F, 0xD9, 0xF4)  # CKDIV8 bit7 = 0
        self.assertEqual(v.errors, [])
        self.assertTrue(any("CKDIV8" in r for r in v.risky))

    def test_non_crystal_cksel_is_risky(self):
        v = u.validate_fuses(0xE2, 0xD9, 0xF4)  # internal RC oscillator
        self.assertTrue(any("CKSEL" in r for r in v.risky))
        v2 = u.validate_fuses(0xE0, 0xD9, 0xF4)  # external clock
        self.assertTrue(any("CKSEL" in r for r in v2.risky))

    def test_eesave_programmed_is_informational_warning(self):
        v = u.validate_fuses(0xEF, 0xD1, 0xF4)  # EESAVE bit3 = 0
        self.assertEqual(v.errors, [])
        self.assertEqual(v.risky, [])
        self.assertTrue(any("EESAVE" in w for w in v.warnings))

    def test_ckout_programmed_is_warning_only(self):
        v = u.validate_fuses(0xAF, 0xD9, 0xF4)  # CKOUT bit6 = 0
        self.assertEqual((v.errors, v.risky), ([], []))
        self.assertTrue(any("CKOUT" in w for w in v.warnings))

    def test_bootsz_change_against_current_is_risky(self):
        v = u.validate_fuses(0xEF, 0xDB, 0xF4, current_hfuse=0xD9)
        self.assertTrue(any("BOOTSZ" in r for r in v.risky))
        v_same = u.validate_fuses(0xEF, 0xD9, 0xF4, current_hfuse=0xD9)
        self.assertEqual(v_same.risky, [])

    def test_out_of_range_values(self):
        self.assertTrue(u.validate_fuses(256, 0xD9, 0xF4).errors)
        self.assertTrue(u.validate_fuses(-1, 0xD9, 0xF4).errors)
        self.assertTrue(u.validate_fuses(0xEF, 0x1D9, 0xF4).errors)
        self.assertTrue(u.validate_fuses(0xEF, 0xD9, None).errors)

    def test_raise_for_fuse_validation(self):
        with self.assertRaises(u.SafetyError) as cm:
            u.raise_for_fuse_validation(u.validate_fuses(0xEF, 0xF9, 0xF4), allow_risky=True)
        self.assertEqual(cm.exception.kind, "unsafe_fuses")
        self.assertEqual(cm.exception.exit_code, u.EXIT_SAFETY)
        with self.assertRaises(u.SafetyError) as cm:
            u.raise_for_fuse_validation(u.validate_fuses(0xEF, 0xD8, 0xF4), allow_risky=False)
        self.assertEqual(cm.exception.kind, "risky_fuses")
        u.raise_for_fuse_validation(u.validate_fuses(0xEF, 0xD8, 0xF4), allow_risky=True)
        u.raise_for_fuse_validation(u.validate_fuses(0xEF, 0xD9, 0xF4), allow_risky=False)

    def test_parse_int(self):
        self.assertEqual(u.parse_int("0xEF", "x"), 0xEF)
        self.assertEqual(u.parse_int("239", "x"), 239)
        self.assertEqual(u.parse_int("08", "x"), 8)
        self.assertEqual(u.parse_int("0", "x"), 0)
        with self.assertRaises(u.UsageError):
            u.parse_int("zzz", "x")
        with self.assertRaises(u.UsageError):
            u.parse_int("0x1G", "x")


# ---------------------------------------------------------------------------
# probe
# ---------------------------------------------------------------------------


class TestProbe(BaseCase):
    def test_probe_exact_command_line(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1")
        info = tool.probe()
        self.assertEqual(len(fake.calls), 1)
        call = fake.calls[0]
        self.assertEqual(call[:11], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-v", "-A"])
        self.assertEqual(len(call), 11 + 5 * 2)
        mems = []
        dirs = set()
        for i in range(11, len(call), 2):
            self.assertEqual(call[i], "-U")
            m = re.match(r"^(signature|lfuse|hfuse|efuse|lock):r:(.+)[\\/](signature|lfuse|hfuse|efuse|lock)\.txt:h$", call[i + 1])
            self.assertIsNotNone(m, call[i + 1])
            self.assertEqual(m.group(1), m.group(3))
            mems.append(m.group(1))
            dirs.add(m.group(2))
        self.assertEqual(mems, ["signature", "lfuse", "hfuse", "efuse", "lock"])
        self.assertEqual(len(dirs), 1)
        self.assertEqual(info.signature_hex, "1e9489")

    def test_probe_without_bitclock_omits_B(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        tool.probe()
        self.assertNotIn("-B", fake.calls[0])

    def test_probe_custom_programmer_port_bitclock_conf_order(self):
        fake = u.FakeAvrdudeRunner()
        cfg = u.AvrdudeConfig(programmer="avrisp2", port="usb:123", bitclock="125kHz", conf="C:\\tools\\avrdude.conf")
        tool = self.mk_tool(fake, cfg=cfg)
        tool.probe()
        call = fake.calls[0]
        self.assertEqual(
            call[:13],
            ["avrdude", "-c", "avrisp2", "-p", "m16u2", "-P", "usb:123", "-B", "125kHz", "-C", "C:\\tools\\avrdude.conf", "-v", "-A"],
        )
        self.assertEqual(call[13], "-U")
        self.assertTrue(call[14].startswith("signature:r:"))

    def test_probe_result_fields(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1")
        info = tool.probe()
        self.assertEqual(info.signature, b"\x1e\x94\x89")
        self.assertEqual(info.detected_part, "ATmega16U2")
        self.assertEqual((info.lfuse, info.hfuse, info.efuse, info.lock), (0xEF, 0xD9, 0xF4, 0xCF))
        self.assertEqual(info.avrdude_version, "8.3")
        self.assertEqual((info.programmer, info.port, info.bitclock), ("avrispmkII", "usb", "1"))
        self.assertEqual((info.boot_start, info.boot_size, info.app_size), (0x3000, 4096, 12288))
        d = info.to_dict()
        self.assertTrue(d["ok"])
        self.assertEqual(d["signature"], "1e9489")
        self.assertEqual(d["fuses"], {"lfuse": 0xEF, "hfuse": 0xD9, "efuse": 0xF4, "lock": 0xCF})
        self.assertEqual(d["bootloader"], {"bootsz": "00", "boot_start": 0x3000, "boot_size": 4096, "app_size": 12288})
        self.assertEqual(d["decoded"]["efuse"]["BODLEVEL_voltage"], "3.0 V")

    def test_probe_uses_fuse_derived_boot_region(self):
        fake = u.FakeAvrdudeRunner(hfuse=0xDB)  # BOOTSZ=01 -> boot at 0x3800, 2048 bytes
        tool = self.mk_tool(fake)
        info = tool.probe()
        self.assertEqual((info.boot_start, info.boot_size, info.app_size), (0x3800, 2048, 14336))

    def test_probe_programmer_not_found(self):
        fake = u.FakeAvrdudeRunner(present=False)
        tool = self.mk_tool(fake)
        with self.assertRaises(u.Update16U2Error) as cm:
            tool.probe()
        exc = cm.exception
        self.assertEqual(exc.kind, "programmer_not_found")
        self.assertEqual(exc.exit_code, u.EXIT_ERROR)
        self.assertNotIsInstance(exc, u.SafetyError)
        self.assertIn("AVRISP mkII", exc.message)
        self.assertEqual(exc.details["action"], "probe")

    def test_probe_wrong_signature_aborts(self):
        fake = u.FakeAvrdudeRunner(signature=b"\x1e\x93\x89")
        tool = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            tool.probe()
        exc = cm.exception
        self.assertEqual(exc.kind, "signature_mismatch")
        self.assertEqual(exc.exit_code, u.EXIT_SAFETY)
        self.assertIn("0x1e9389", exc.message)
        self.assertIn("0x1e9489", exc.message)
        self.assertIn("refusing", exc.message)

    def test_probe_timeout(self):
        fake = u.FakeAvrdudeRunner(hang=True)
        tool = self.mk_tool(fake)
        with self.assertRaises(u.TimeoutError16U2) as cm:
            tool.probe()
        self.assertEqual(cm.exception.exit_code, u.EXIT_TIMEOUT)
        self.assertEqual(cm.exception.kind, "timeout")

    def test_probe_avrdude_missing(self):
        fake = u.FakeAvrdudeRunner(missing=True)
        tool = self.mk_tool(fake)
        with self.assertRaises(u.ToolMissingError) as cm:
            tool.probe()
        self.assertEqual(cm.exception.exit_code, u.EXIT_TOOL_MISSING)
        self.assertIn("avrdude", cm.exception.message)

    def test_probe_dry_run_executes_nothing(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1", dry_run=True)
        out = tool.cmd_probe()
        self.assertEqual(fake.calls, [])
        self.assertTrue(out.data["dry_run"])
        self.assertIn("-c avrispmkII -p m16u2 -P usb -B 1", out.data["command_lines"][0])
        self.assertIn("signature:r:", out.data["command_lines"][0])
        self.assertTrue(out.lines[0].startswith("[dry-run] "))


# ---------------------------------------------------------------------------
# backup / restore
# ---------------------------------------------------------------------------


class TestBackupRestore(BaseCase):
    def _do_backup(self, fake=None, **kwargs):
        fake = fake or u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1")
        out_dir = self.tmp / "backup"
        outcome = tool.cmd_backup(out=str(out_dir))
        return fake, tool, out_dir, outcome

    def test_backup_exact_command_line(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1")
        out_dir = self.tmp / "bk"
        tool.cmd_backup(out=str(out_dir))
        call = fake.calls[0]
        self.assertEqual(call[:11], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-v", "-A"])
        expected = [("flash", "flash.hex", "i"), ("eeprom", "eeprom.hex", "i"), ("signature", "signature.txt", "h"),
                    ("lfuse", "lfuse.txt", "h"), ("hfuse", "hfuse.txt", "h"), ("efuse", "efuse.txt", "h"), ("lock", "lock.txt", "h")]
        self.assertEqual(len(call), 11 + 2 * len(expected))
        for idx, (mem, name, fmt) in enumerate(expected):
            self.assertEqual(call[11 + 2 * idx], "-U")
            self.assertEqual(call[11 + 2 * idx + 1], f"{mem}:r:{out_dir / name}:{fmt}")
        for _mem, name, _fmt in expected:
            self.assertTrue((out_dir / name).is_file(), name)
        self.assertTrue((out_dir / "manifest.json").is_file())

    def test_backup_manifest_contents(self):
        fake, tool, out_dir, outcome = self._do_backup()
        m = json.loads((out_dir / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(m["schema"], u.BACKUP_SCHEMA)
        self.assertEqual(m["status"], "ok")
        self.assertEqual(m["tool"], {"name": u.TOOL_NAME, "version": u.TOOL_VERSION})
        self.assertTrue(m["created_utc"].endswith("Z"))
        self.assertEqual(m["target"]["part"], "m16u2")
        self.assertEqual(m["target"]["signature"], "1e9489")
        self.assertEqual(m["target"]["flash_size"], 16384)
        self.assertEqual(m["target"]["eeprom_size"], 512)
        self.assertEqual(m["programmer"]["name"], "avrispmkII")
        self.assertEqual(m["programmer"]["port"], "usb")
        self.assertEqual(m["programmer"]["bitclock"], "1")
        self.assertEqual(m["programmer"]["avrdude_version"], "8.3")
        self.assertEqual(m["fuses"], {"lfuse": 0xEF, "hfuse": 0xD9, "efuse": 0xF4, "lock": 0xCF})
        self.assertEqual(m["signature"], "1e9489")
        self.assertEqual(m["bootloader"]["boot_start"], 0x3000)
        self.assertEqual(m["bootloader"]["boot_size"], 4096)
        self.assertEqual(m["bootloader"]["app_size"], 12288)
        self.assertEqual(m["flash_full_sha256"], hashlib.sha256(bytes(fake.flash)).hexdigest())
        self.assertEqual(m["eeprom_full_sha256"], hashlib.sha256(bytes(fake.eeprom)).hexdigest())
        for name in ("flash.hex", "eeprom.hex", "signature.txt", "lfuse.txt", "hfuse.txt", "efuse.txt", "lock.txt"):
            entry = m["files"][name]
            p = out_dir / name
            self.assertEqual(entry["sha256"], hashlib.sha256(p.read_bytes()).hexdigest(), name)
            self.assertEqual(entry["size"], p.stat().st_size, name)
        self.assertEqual(m["files"]["flash.hex"]["format"], "ihex")
        self.assertEqual(m["files"]["flash.hex"]["data_bytes"], 16384)
        self.assertEqual(m["files"]["flash.hex"]["end_address"], 16383)
        self.assertEqual(m["files"]["eeprom.hex"]["data_bytes"], 512)
        run = m["avrdude_runs"][0]
        self.assertEqual(run["command"], fake.calls[0])
        self.assertEqual(run["returncode"], 0)
        self.assertIn("Device signature = 1E 94 89 (ATmega16U2)", run["stderr"])
        self.assertEqual(run["stdout"], "")
        self.assertIn("Backup written to:", "\n".join(outcome.lines))
        self.assertEqual(outcome.data["directory"], str(out_dir))
        self.assertEqual(outcome.data["backup"], m)

    def test_backup_default_timestamped_directory(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        root = self.tmp / "backups"
        out = tool.cmd_backup(backup_root=str(root))
        d = Path(out.data["directory"])
        self.assertTrue(d.is_dir())
        self.assertEqual(d.parent, root)
        self.assertRegex(d.name, r"^16u2-backup-\d{8}-\d{6}(-\d+)?$")
        self.assertTrue((d / "manifest.json").is_file())

    def test_backup_twice_gives_distinct_directories(self):
        tool = self.mk_tool(u.FakeAvrdudeRunner())
        root = self.tmp / "backups"
        d1 = Path(tool.cmd_backup(backup_root=str(root)).data["directory"])
        d2 = Path(tool.cmd_backup(backup_root=str(root)).data["directory"])
        self.assertNotEqual(d1, d2)
        self.assertTrue((d1 / "manifest.json").is_file() and (d2 / "manifest.json").is_file())

    def test_backup_dry_run(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, dry_run=True)
        out_dir = self.tmp / "dry-backup"
        out = tool.cmd_backup(out=str(out_dir))
        self.assertEqual(fake.calls, [])
        self.assertFalse(out_dir.exists())
        self.assertIn("flash.hex:i", out.data["command_lines"][0])
        self.assertIn(str(out_dir), out.data["directory"])

    def test_backup_programmer_missing_writes_failed_manifest(self):
        fake = u.FakeAvrdudeRunner(present=False)
        tool = self.mk_tool(fake)
        out_dir = self.tmp / "bk-fail"
        with self.assertRaises(u.Update16U2Error) as cm:
            tool.cmd_backup(out=str(out_dir))
        self.assertEqual(cm.exception.kind, "programmer_not_found")
        m = json.loads((out_dir / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(m["status"], "failed")
        self.assertEqual(m["error"]["kind"], "programmer_not_found")
        self.assertNotIn("files", m)
        self.assertEqual(len(m["avrdude_runs"]), 1)

    def test_backup_wrong_signature_refused(self):
        fake = u.FakeAvrdudeRunner(signature=b"\x1e\x93\x89")
        tool = self.mk_tool(fake)
        out_dir = self.tmp / "bk-sig"
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_backup(out=str(out_dir))
        self.assertEqual(cm.exception.kind, "signature_mismatch")
        self.assertEqual(cm.exception.exit_code, u.EXIT_SAFETY)
        m = json.loads((out_dir / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(m["status"], "failed")
        self.assertEqual(m["error"]["kind"], "signature_mismatch")

    def test_backup_avrdude_missing(self):
        fake = u.FakeAvrdudeRunner(missing=True)
        tool = self.mk_tool(fake)
        out_dir = self.tmp / "bk-missing"
        with self.assertRaises(u.ToolMissingError) as cm:
            tool.cmd_backup(out=str(out_dir))
        self.assertEqual(cm.exception.exit_code, u.EXIT_TOOL_MISSING)
        m = json.loads((out_dir / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(m["status"], "failed")
        self.assertEqual(m["error"]["kind"], "tool_missing")

    def test_restore_roundtrip_and_exact_commands(self):
        fake, _tool, backup_dir, _ = self._do_backup()
        original_flash = bytes(fake.flash)
        original_eeprom = bytes(fake.eeprom)
        # scribble over the simulated chip
        fake.flash[0:0x100] = b"\x00" * 0x100
        fake.flash[0x3F00] = 0x00
        fake.eeprom[0:16] = b"\x00" * 16
        fake.calls.clear()
        restorer = self.mk_tool(fake, bitclock="1")
        out = restorer.cmd_restore(str(backup_dir))
        self.assertEqual(out.exit_code, u.EXIT_OK)
        self.assertEqual(bytes(fake.flash), original_flash)
        self.assertEqual(bytes(fake.eeprom), original_eeprom)
        calls = fake.calls
        self.assertEqual(len(calls), 4, calls)  # probe, write, verify flash, verify eeprom
        write_call = calls[1]
        self.assertEqual(
            write_call,
            ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-e",
             "-U", f"flash:w:{backup_dir / 'flash.hex'}:i",
             "-U", f"eeprom:w:{backup_dir / 'eeprom.hex'}:i"],
        )
        self.assertTrue(out.data["verification"]["flash_ok"])
        self.assertTrue(out.data["verification"]["eeprom_ok"])
        self.assertIsNone(out.data["fuses"])
        self.assertIn("integrity OK", "\n".join(out.lines))

    def test_restore_fuses_requires_yes(self):
        fake, _tool, backup_dir, _ = self._do_backup()
        fake.fuses["lfuse"] = 0xFF  # changed after backup (valid stock alternative)
        fake.calls.clear()
        restorer = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            restorer.cmd_restore(str(backup_dir), fuses=True, yes=False)
        self.assertEqual(cm.exception.kind, "confirmation_required")
        self.assertEqual(fake.calls, [])
        self.assertEqual(fake.fuses["lfuse"], 0xFF)

    def test_restore_fuses_with_yes_restores_backup_bytes(self):
        fake, _tool, backup_dir, _ = self._do_backup()
        fake.fuses["lfuse"] = 0xFF
        fake.calls.clear()
        restorer = self.mk_tool(fake, bitclock="1")
        out = restorer.cmd_restore(str(backup_dir), fuses=True, yes=True)
        self.assertEqual(fake.fuses["lfuse"], 0xEF)
        self.assertTrue(out.data["fuses"]["written"])
        self.assertEqual(out.data["fuses"]["changed"], {"lfuse": 0xEF})
        write_fuse_calls = [c for c in fake.calls if any(a == "lfuse:w:0xEF:m" for a in c)]
        self.assertEqual(len(write_fuse_calls), 1)
        self.assertNotIn("-e", write_fuse_calls[0])
        self.assertIn("-U", write_fuse_calls[0])

    def test_restore_without_fuses_leaves_fuses_untouched_and_reports(self):
        fake, _tool, backup_dir, _ = self._do_backup()
        fake.fuses["lfuse"] = 0xFF
        restorer = self.mk_tool(fake)
        out = restorer.cmd_restore(str(backup_dir))
        self.assertEqual(fake.fuses["lfuse"], 0xFF)
        self.assertIn("NOT modified", "\n".join(out.lines))
        self.assertFalse(any("lfuse:w" in a for c in fake.calls for a in c))

    def test_restore_detects_tampered_flash_file(self):
        fake, _tool, backup_dir, _ = self._do_backup()
        before_flash = bytes(fake.flash)
        fh = backup_dir / "flash.hex"
        lines = fh.read_text(encoding="ascii").splitlines()
        # flip one data byte and fix the record checksum so it is a valid but different image
        first = lines[0]
        raw = bytearray(bytes.fromhex(first[1:]))
        raw[4] ^= 0xFF
        raw[-1] = (-sum(raw[:-1])) & 0xFF
        lines[0] = ":" + raw.hex().upper()
        fh.write_text("\n".join(lines) + "\n", encoding="ascii")
        fake.calls.clear()
        restorer = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            restorer.cmd_restore(str(backup_dir))
        self.assertEqual(cm.exception.kind, "backup_tampered")
        self.assertEqual(fake.calls, [])
        self.assertEqual(bytes(fake.flash), before_flash)

    def test_restore_detects_tampered_manifest_hash(self):
        fake, _tool, backup_dir, _ = self._do_backup()
        mp = backup_dir / "manifest.json"
        m = json.loads(mp.read_text(encoding="utf-8"))
        m["files"]["flash.hex"]["sha256"] = "0" * 64
        mp.write_text(json.dumps(m), encoding="utf-8")
        fake.calls.clear()
        restorer = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            restorer.cmd_restore(str(backup_dir))
        self.assertEqual(cm.exception.kind, "backup_tampered")
        self.assertEqual(fake.calls, [])

    def test_backup_manifest_has_self_checksum_and_detects_fuse_tamper(self):
        fake, _tool, backup_dir, _ = self._do_backup()
        mp = backup_dir / "manifest.json"
        m = json.loads(mp.read_text(encoding="utf-8"))
        self.assertEqual(len(m["manifest_sha256"]), 64)
        self.assertEqual(m["manifest_sha256"], u.manifest_checksum(m))
        # tamper with the recorded fuse values (files still hash-match, so only
        # the manifest self-checksum can detect this)
        m["fuses"]["lfuse"] = 0x5E
        mp.write_text(json.dumps(m), encoding="utf-8")
        fake.calls.clear()
        restorer = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            restorer.cmd_restore(str(backup_dir), fuses=True, yes=True)
        self.assertEqual(cm.exception.kind, "backup_tampered")
        self.assertIn("manifest_sha256", cm.exception.message)
        self.assertEqual(fake.calls, [])

    def test_restore_fuses_with_unsafe_backup_values_refused_before_writes(self):
        fake, _tool, backup_dir, _ = self._do_backup()
        mp = backup_dir / "manifest.json"
        m = json.loads(mp.read_text(encoding="utf-8"))
        m["fuses"]["hfuse"] = 0xF9  # SPIEN unprogrammed: hard-unsafe
        m["manifest_sha256"] = u.manifest_checksum(m)
        mp.write_text(json.dumps(m), encoding="utf-8")
        fake.calls.clear()
        before = bytes(fake.flash)
        restorer = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            restorer.cmd_restore(str(backup_dir), fuses=True, yes=True)
        self.assertEqual(cm.exception.kind, "unsafe_fuses")
        self.assertEqual(len(fake.calls), 1)  # probe only, no write attempted
        self.assertEqual(bytes(fake.flash), before)
        self.assertEqual(fake.fuses["hfuse"], 0xD9)

    def test_restore_missing_or_failed_manifest_refused(self):
        d = self.tmp / "nomanifest"
        d.mkdir()
        (d / "flash.hex").write_text(":00000001FF\n", encoding="ascii")
        tool = self.mk_tool(u.FakeAvrdudeRunner())
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_restore(str(d))
        self.assertEqual(cm.exception.kind, "backup_invalid")
        fake, _t, backup_dir, _ = self._do_backup()
        mp = backup_dir / "manifest.json"
        m = json.loads(mp.read_text(encoding="utf-8"))
        m["status"] = "failed"
        mp.write_text(json.dumps(m), encoding="utf-8")
        fake.calls.clear()
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_restore(str(backup_dir))
        self.assertEqual(cm.exception.kind, "backup_invalid")
        with self.assertRaises(u.Update16U2Error) as cm2:
            tool.cmd_restore(str(self.tmp / "does-not-exist"))
        self.assertEqual(cm2.exception.exit_code, u.EXIT_ERROR)
        self.assertEqual(fake.calls, [])

    def test_restore_no_eeprom(self):
        fake, _tool, backup_dir, _ = self._do_backup()
        fake.eeprom[:8] = b"\x00" * 8
        fake.calls.clear()
        restorer = self.mk_tool(fake)
        out = restorer.cmd_restore(str(backup_dir), eeprom=False)
        self.assertFalse(out.data["eeprom_restored"])
        self.assertNotIn("eeprom:w:", " ".join(fake.calls[1]))
        # chip erase cleared the EEPROM and it was intentionally not restored
        self.assertTrue(all(b == 0xFF for b in fake.eeprom))

    def test_restore_dry_run(self):
        _fake, _tool, backup_dir, _ = self._do_backup()
        dry = u.FakeAvrdudeRunner()
        restorer = self.mk_tool(dry, dry_run=True, bitclock="2")
        out = restorer.cmd_restore(str(backup_dir), fuses=True)
        self.assertEqual(dry.calls, [])
        self.assertTrue(out.data["dry_run"])
        joined = "\n".join(out.data["command_lines"])
        self.assertIn("-e -U flash:w:", joined)
        self.assertIn("eeprom:w:", joined)
        self.assertIn("lfuse:w:0xEF:m", joined)


# ---------------------------------------------------------------------------
# flash
# ---------------------------------------------------------------------------


class TestFlash(BaseCase):
    def test_flash_exact_flow_commands_and_state(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1")
        img, data = self.write_app_hex("app.hex", size=600)
        boot_before = bytes(fake.flash[0x3000:])
        ee_before = bytes(fake.eeprom)
        out = tool.cmd_flash(str(img))
        self.assertEqual(out.exit_code, u.EXIT_OK)
        calls = fake.calls
        self.assertEqual(len(calls), 5, calls)
        # 1) probe
        self.assertEqual(calls[0][:11], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-v", "-A"])
        # 2) read current flash + EEPROM
        self.assertEqual(calls[1][:10], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-A"])
        self.assertRegex(calls[1][10], r"^-U$")
        self.assertRegex(calls[1][11], r"^flash:r:.+current_flash\.hex:i$")
        self.assertEqual(calls[1][12], "-U")
        self.assertRegex(calls[1][13], r"^eeprom:r:.+current_eeprom\.hex:i$")
        # 3) chip erase + write full flash + restore EEPROM
        write = calls[2]
        self.assertEqual(len(write), 14)
        self.assertEqual(write[:10], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-e"])
        self.assertEqual(write[10], "-U")
        self.assertRegex(write[11], r"^flash:w:.+full_flash\.hex:i$")
        self.assertEqual(write[12], "-U")
        self.assertRegex(write[13], r"^eeprom:w:.+eeprom_restore\.hex:i$")
        self.assertNotIn("-V", write)
        self.assertNotIn("-D", write)
        # 4) verify flash readback
        self.assertEqual(calls[3][:10], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-A"])
        self.assertRegex(calls[3][11], r"^flash:r:.+verify_flash\.hex:i$")
        # 5) verify EEPROM readback
        self.assertRegex(calls[4][11], r"^eeprom:r:.+verify_eeprom\.hex:i$")
        # never write fuses / never force
        for call in calls:
            self.assertNotIn("-F", call)
            for a in call:
                self.assertFalse(re.match(r"^(lfuse|hfuse|efuse|lock):w:", a), a)
        # simulator state
        self.assertEqual(bytes(fake.flash[:600]), data)
        self.assertTrue(all(b == 0xFF for b in fake.flash[600:0x3000]), "app region beyond image must be erased to 0xFF")
        self.assertEqual(bytes(fake.flash[0x3000:]), boot_before)
        self.assertEqual(bytes(fake.eeprom), ee_before)
        # outcome data
        d = out.data
        self.assertTrue(d["ok"])
        self.assertTrue(d["eeprom_preserved"])
        self.assertEqual(d["preserved_bootloader"]["region_start"], 0x3000)
        self.assertEqual(d["preserved_bootloader"]["size"], 4096)
        self.assertEqual(d["preserved_bootloader"]["sha256"], hashlib.sha256(boot_before).hexdigest())
        self.assertTrue(d["verification"]["performed"])
        self.assertTrue(d["verification"]["flash_ok"])
        self.assertTrue(d["verification"]["eeprom_ok"])
        self.assertTrue(d["verification"]["bootloader_unchanged"])
        self.assertTrue(d["verification"]["app_matches_image"])
        self.assertEqual(d["full_flash_sha256"], d["verification"]["expected_flash_sha256"])
        self.assertEqual(d["full_flash_sha256"], d["verification"]["flash_sha256"])
        self.assertEqual(d["chip"]["fuses"], {"lfuse": 0xEF, "hfuse": 0xD9, "efuse": 0xF4, "lock": 0xCF})
        self.assertTrue(any("fuses and lock bits were not modified" in ln for ln in out.lines))

    def test_flash_bin_with_offset(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        payload = bytes((i * 9 + 1) & 0xFF for i in range(128))
        p = self.tmp / "fw.bin"
        p.write_bytes(payload)
        out = tool.cmd_flash(str(p), offset=0x100)
        self.assertTrue(out.data["ok"])
        self.assertEqual(out.data["image"]["offset"], 0x100)
        self.assertEqual(bytes(fake.flash[0x100:0x180]), payload)
        self.assertTrue(all(b == 0xFF for b in fake.flash[0:0x100]))
        self.assertTrue(all(b == 0xFF for b in fake.flash[0x180:0x3000]))
        self.assertEqual(bytes(fake.flash[0x3000:]), u.FakeAvrdudeRunner._default_flash()[0x3000:])
        self.assertEqual(bytes(fake.eeprom), u.FakeAvrdudeRunner._default_eeprom())

    def test_flash_bin_without_offset_loads_at_zero(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        payload = b"\xAA" * 64
        p = self.tmp / "fw.bin"
        p.write_bytes(payload)
        tool.cmd_flash(str(p))
        self.assertEqual(bytes(fake.flash[:64]), payload)
        self.assertEqual(fake.flash[64], 0xFF)

    def test_flash_hex_with_offset_rejected(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        img, _ = self.write_app_hex("app.hex")
        with self.assertRaises(u.ImageError):
            tool.cmd_flash(str(img), offset=0x100)
        self.assertEqual(fake.calls, [])

    def test_flash_wrong_extension_rejected(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        p = self.tmp / "app.elf"
        p.write_bytes(b"\x7fELF" + b"\x00" * 60)
        with self.assertRaises(u.ImageError):
            tool.cmd_flash(str(p))
        self.assertEqual(fake.calls, [])

    def test_flash_hex_extension_with_binary_content_rejected(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        p = self.tmp / "app.hex"
        p.write_bytes(bytes(range(256)))
        with self.assertRaises(u.IntelHexError):
            tool.cmd_flash(str(p))
        self.assertEqual(fake.calls, [])

    def test_flash_bootloader_overlap_refused_without_writes(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        before = bytes(fake.flash)
        p = self.tmp / "overlap.bin"
        p.write_bytes(b"\xAA" * 32)
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_flash(str(p), offset=0x2FF0)
        self.assertEqual(cm.exception.kind, "bootloader_overlap")
        self.assertEqual(cm.exception.exit_code, u.EXIT_SAFETY)
        self.assertIn("0x3000", cm.exception.message)
        self.assertNotIn("flash:w:", " ".join(" ".join(c) for c in fake.calls))
        self.assertEqual(bytes(fake.flash), before)
        # the probe (read-only) is the only call made before the refusal
        self.assertEqual(len(fake.calls), 1)

    def test_flash_follows_fuse_derived_boot_region(self):
        # BOOTSZ=01 -> bootloader at 0x3800-0x3FFF, application may extend to 0x37FF
        fake = u.FakeAvrdudeRunner(hfuse=0xDB)
        tool = self.mk_tool(fake)
        boot_before = bytes(fake.flash[0x3800:])
        data = b"\x5A" * 0x100
        p = self.tmp / "app3000.bin"
        p.write_bytes(data)
        out = tool.cmd_flash(str(p), offset=0x3000)
        self.assertTrue(out.data["ok"])
        self.assertEqual(out.data["chip"]["boot_start"], 0x3800)
        self.assertEqual(bytes(fake.flash[0x3000:0x3100]), data)
        self.assertTrue(all(b == 0xFF for b in fake.flash[0:0x3000]))
        self.assertEqual(bytes(fake.flash[0x3800:]), boot_before)
        self.assertEqual(bytes(fake.flash[0x3100:0x3800]), b"\xFF" * (0x3800 - 0x3100))

    def test_flash_image_ending_exactly_at_app_limit_is_allowed(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        full_app = bytes((i * 3) & 0xFF for i in range(0x3000))
        p = self.tmp / "full_app.bin"
        p.write_bytes(full_app)
        out = tool.cmd_flash(str(p))
        self.assertTrue(out.data["ok"])
        self.assertEqual(out.data["image"]["end_address"], 0x2FFF)
        self.assertEqual(bytes(fake.flash[:0x3000]), full_app)
        self.assertEqual(bytes(fake.flash[0x3000:]), u.FakeAvrdudeRunner._default_flash()[0x3000:])

    def test_flash_one_byte_into_bootloader_is_refused(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        p = self.tmp / "one-too-many.bin"
        p.write_bytes(b"\x00")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_flash(str(p), offset=0x3000)
        self.assertEqual(cm.exception.kind, "bootloader_overlap")

    def test_flash_oversize_images_refused(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        before = bytes(fake.flash)
        pb = self.tmp / "big.bin"
        pb.write_bytes(b"\x00" * (u.FLASH_SIZE + 1))
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_flash(str(pb))
        self.assertEqual(cm.exception.kind, "image_too_large")
        ph = self.tmp / "big-at-end.hex"
        ph.write_text(hex_bytes(b"\x00" * 4, base=0x3FFE), encoding="ascii")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_flash(str(ph), allow_bootloader_overlap=True)
        self.assertEqual(cm.exception.kind, "image_too_large")
        self.assertNotIn("flash:w:", " ".join(" ".join(c) for c in fake.calls))
        self.assertEqual(bytes(fake.flash), before)

    def test_flash_allow_bootloader_overlap_overlays_boot_region(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        boot_before = bytes(fake.flash[0x3000:])
        app = b"\x11" * 0x200
        boot_patch = b"\x22" * 0x100
        text = u.write_intel_hex([(0, app), (0x3000, boot_patch)])
        p = self.tmp / "combined.hex"
        p.write_text(text, encoding="ascii")
        out = tool.cmd_flash(str(p), allow_bootloader_overlap=True)
        self.assertTrue(out.data["ok"])
        self.assertEqual(bytes(fake.flash[0:0x200]), app)
        self.assertTrue(all(b == 0xFF for b in fake.flash[0x200:0x3000]))
        self.assertEqual(bytes(fake.flash[0x3000:0x3100]), boot_patch)
        self.assertEqual(bytes(fake.flash[0x3100:]), boot_before[0x100:])
        self.assertFalse(out.data["preserved_bootloader"]["sha256"] == hashlib.sha256(bytes(fake.flash[0x3000:])).hexdigest())

    def test_flash_erase_eeprom_option(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        img, _ = self.write_app_hex("app.hex")
        out = tool.cmd_flash(str(img), erase_eeprom=True)
        self.assertTrue(out.data["ok"])
        self.assertFalse(out.data["eeprom_preserved"])
        write_call = fake.calls[2]
        self.assertFalse(any("eeprom:w:" in a for a in write_call))
        self.assertTrue(all(b == 0xFF for b in fake.eeprom))
        self.assertFalse(any("eeprom:r:verify" in a for a in fake.calls[-1]))
        self.assertEqual(len(fake.calls), 4)  # probe, read, write, verify flash only

    def test_flash_blank_eeprom_needs_no_restore(self):
        fake = u.FakeAvrdudeRunner(eeprom=b"\xff" * u.EEPROM_SIZE)
        tool = self.mk_tool(fake)
        img, _ = self.write_app_hex("app.hex")
        out = tool.cmd_flash(str(img))
        self.assertFalse(out.data["eeprom_preserved"])
        self.assertFalse(any("eeprom:w:" in a for a in fake.calls[2]))
        self.assertTrue(all(b == 0xFF for b in fake.eeprom))

    def test_flash_no_verify(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        img, data = self.write_app_hex("app.hex")
        out = tool.cmd_flash(str(img), verify=False)
        self.assertEqual(len(fake.calls), 3)  # probe, read, write
        self.assertFalse(out.data["verification"]["performed"])
        self.assertEqual(bytes(fake.flash[:600]), data)

    def test_flash_signature_mismatch_aborts_before_any_write(self):
        fake = u.FakeAvrdudeRunner(signature=b"\x1e\x95\x8a")
        tool = self.mk_tool(fake)
        before_flash, before_ee = bytes(fake.flash), bytes(fake.eeprom)
        img, _ = self.write_app_hex("app.hex")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_flash(str(img))
        self.assertEqual(cm.exception.kind, "signature_mismatch")
        self.assertIn("0x1e958a", cm.exception.message)
        self.assertEqual(len(fake.calls), 1)  # only the probe
        self.assertEqual(bytes(fake.flash), before_flash)
        self.assertEqual(bytes(fake.eeprom), before_ee)

    def test_flash_programmer_missing(self):
        fake = u.FakeAvrdudeRunner(present=False)
        tool = self.mk_tool(fake)
        img, _ = self.write_app_hex("app.hex")
        with self.assertRaises(u.Update16U2Error) as cm:
            tool.cmd_flash(str(img))
        self.assertEqual(cm.exception.kind, "programmer_not_found")
        self.assertEqual(len(fake.calls), 1)

    def test_flash_avrdude_missing(self):
        fake = u.FakeAvrdudeRunner(missing=True)
        tool = self.mk_tool(fake)
        img, _ = self.write_app_hex("app.hex")
        with self.assertRaises(u.ToolMissingError) as cm:
            tool.cmd_flash(str(img))
        self.assertEqual(cm.exception.exit_code, u.EXIT_TOOL_MISSING)

    def test_flash_write_failure_propagates(self):
        fake = FailingWriteFake()
        tool = self.mk_tool(fake)
        img, _ = self.write_app_hex("app.hex")
        with self.assertRaises(u.Update16U2Error) as cm:
            tool.cmd_flash(str(img))
        self.assertEqual(cm.exception.kind, "verification_mismatch")
        self.assertEqual(cm.exception.exit_code, u.EXIT_ERROR)
        # only probe, read, failed write: no verify read-back after a failed write
        self.assertEqual(len(fake.calls), 3)

    def test_flash_readback_mismatch_detected(self):
        fake = CorruptingReadbackFake()
        tool = self.mk_tool(fake)
        img, _ = self.write_app_hex("app.hex")
        with self.assertRaises(u.Update16U2Error) as cm:
            tool.cmd_flash(str(img))
        self.assertEqual(cm.exception.kind, "verify_failed")
        self.assertEqual(cm.exception.exit_code, u.EXIT_ERROR)
        self.assertIn("read-back verification failed", cm.exception.message)

    def test_flash_dry_run(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, dry_run=True, bitclock="1")
        img, _ = self.write_app_hex("app.hex")
        out = tool.cmd_flash(str(img))
        self.assertEqual(fake.calls, [])
        self.assertTrue(out.data["dry_run"])
        self.assertEqual(len(out.data["commands"]), 4)
        self.assertEqual(len(out.data["command_lines"]), 4)
        probe_line, read_line, write_line, verify_line = out.data["command_lines"]
        self.assertIn("-c avrispmkII -p m16u2 -P usb -B 1 -v -A -U signature:r:", probe_line)
        self.assertIn("-c avrispmkII -p m16u2 -P usb -B 1 -A -U flash:r:", read_line)
        self.assertIn("-c avrispmkII -p m16u2 -P usb -B 1 -e -U flash:w:", write_line)
        self.assertIn("-U eeprom:w:", write_line)
        self.assertIn("-c avrispmkII -p m16u2 -P usb -B 1 -A -U flash:r:", verify_line)
        self.assertTrue(all(ln.startswith("[dry-run]") for ln in out.lines))
        self.assertIn("stock bootloader region 0x3000-0x3FFF", out.lines[0])
        self.assertEqual(out.data["assumed_stock_boot_start"], 0x3000)

    def test_flash_dry_run_erase_eeprom_and_no_verify(self):
        tool = self.mk_tool(u.FakeAvrdudeRunner(), dry_run=True)
        img, _ = self.write_app_hex("app.hex")
        out = tool.cmd_flash(str(img), erase_eeprom=True, verify=False)
        self.assertEqual(len(out.data["commands"]), 3)
        self.assertNotIn("eeprom:w:", out.data["command_lines"][2])
        self.assertIn("EEPROM left erased", "\n".join(out.lines))

    def test_flash_dry_run_refuses_overlap_and_oversize(self):
        tool = self.mk_tool(u.FakeAvrdudeRunner(), dry_run=True)
        p = self.tmp / "overlap.bin"
        p.write_bytes(b"\xAA" * 32)
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_flash(str(p), offset=0x2FF0)
        self.assertEqual(cm.exception.kind, "bootloader_overlap")
        p2 = self.tmp / "big.bin"
        p2.write_bytes(b"\x00" * (u.FLASH_SIZE + 1))
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_flash(str(p2))
        self.assertEqual(cm.exception.kind, "image_too_large")

    def test_flash_warns_when_image_starts_above_zero(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        p = self.tmp / "high-app.bin"
        p.write_bytes(b"\x11" * 64)
        out = tool.cmd_flash(str(p), offset=0x100)
        self.assertTrue(out.data["ok"])
        self.assertIn("Warning", "\n".join(out.lines))
        self.assertIn("0x0000-0x00FF", "\n".join(out.lines))

    def test_flash_with_manifest_check(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        img, _ = self.write_app_hex("app.hex")
        mf = self.tmp / "app.manifest.json"
        tool.cmd_manifest_build(str(img), output=str(mf), version="1.2.3")
        out = tool.cmd_flash(str(img), manifest_path=str(mf))
        self.assertTrue(out.data["ok"])
        # tamper with the image: manifest check must refuse before any hardware access
        fake2 = u.FakeAvrdudeRunner()
        tool2 = self.mk_tool(fake2)
        img.write_text(hex_bytes(b"\x99" * 600), encoding="ascii")
        with self.assertRaises(u.SafetyError) as cm:
            tool2.cmd_flash(str(img), manifest_path=str(mf))
        self.assertEqual(cm.exception.kind, "manifest_image_mismatch")
        self.assertEqual(fake2.calls, [])


# ---------------------------------------------------------------------------
# verify
# ---------------------------------------------------------------------------


class TestVerify(BaseCase):
    def _image_from_chip(self, fake, start, length, name="expect.hex"):
        p = self.tmp / name
        p.write_text(hex_bytes(bytes(fake.flash[start : start + length]), base=start), encoding="ascii")
        return p

    def test_verify_ok_exact_commands(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1")
        img = self._image_from_chip(fake, 0x100, 0x40)
        out = tool.cmd_verify(str(img))
        self.assertEqual(out.exit_code, u.EXIT_OK)
        self.assertTrue(out.data["ok"])
        self.assertEqual(out.data["bytes_compared"], 0x40)
        self.assertEqual(out.data["mismatch_count"], 0)
        self.assertEqual(len(fake.calls), 2)
        self.assertEqual(fake.calls[0][:11], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-v", "-A"])
        read = fake.calls[1]
        self.assertEqual(read[:10], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-A"])
        self.assertEqual(read[10], "-U")
        self.assertRegex(read[11], r"^flash:r:.+verify_flash\.hex:i$")
        self.assertIn("Verify : OK", "\n".join(out.lines))

    def test_verify_bin_with_offset_ok(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        p = self.tmp / "expect.bin"
        p.write_bytes(bytes(fake.flash[0x200:0x240]))
        out = tool.cmd_verify(str(p), offset=0x200)
        self.assertTrue(out.data["ok"])
        self.assertEqual(out.data["image"]["offset"], 0x200)

    def test_verify_reports_mismatch_addresses(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        data = bytearray(fake.flash[0x100:0x120])
        data[3] ^= 0xFF
        data[10] ^= 0xFF
        p = self.tmp / "wrong.hex"
        p.write_text(hex_bytes(bytes(data), base=0x100), encoding="ascii")
        out = tool.cmd_verify(str(p))
        self.assertEqual(out.exit_code, u.EXIT_ERROR)
        self.assertFalse(out.data["ok"])
        self.assertEqual(out.data["bytes_compared"], 0x20)
        self.assertEqual(out.data["mismatch_count"], 2)
        self.assertEqual([m["address"] for m in out.data["mismatches"]], [0x103, 0x10A])
        self.assertEqual(out.data["mismatches"][0]["expected"], data[3])
        self.assertEqual(out.data["mismatches"][0]["actual"], fake.flash[0x103])
        text = "\n".join(out.lines)
        self.assertIn("MISMATCH", text)
        self.assertIn("0x0103", text)

    def test_verify_hex_beyond_flash_refused(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        p = self.tmp / "high.hex"
        p.write_text(hex_bytes(b"\x00\x01", base=0x4000), encoding="ascii")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_verify(str(p))
        self.assertEqual(cm.exception.kind, "image_too_large")
        self.assertEqual(fake.calls, [])

    def test_verify_missing_image(self):
        tool = self.mk_tool(u.FakeAvrdudeRunner())
        with self.assertRaises(u.Update16U2Error) as cm:
            tool.cmd_verify(str(self.tmp / "missing.hex"))
        self.assertEqual(cm.exception.exit_code, u.EXIT_ERROR)

    def test_verify_wrong_signature(self):
        fake = u.FakeAvrdudeRunner(signature=b"\x1e\x93\x89")
        tool = self.mk_tool(fake)
        p = self.tmp / "anything.hex"
        p.write_text(hex_bytes(b"\x00" * 16), encoding="ascii")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_verify(str(p))
        self.assertEqual(cm.exception.kind, "signature_mismatch")
        self.assertEqual(len(fake.calls), 1)

    def test_verify_dry_run(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, dry_run=True)
        p = self.tmp / "x.hex"
        p.write_text(hex_bytes(b"\x00" * 16), encoding="ascii")
        out = tool.cmd_verify(str(p))
        self.assertEqual(fake.calls, [])
        self.assertEqual(len(out.data["command_lines"]), 2)
        self.assertIn("-U flash:r:", out.data["command_lines"][1])

    def test_verify_bootloader_region_allowed_read_only(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        img = self._image_from_chip(fake, 0x3F00, 0x100)
        out = tool.cmd_verify(str(img))
        self.assertTrue(out.data["ok"])


# ---------------------------------------------------------------------------
# erase / fuses
# ---------------------------------------------------------------------------


class TestErase(BaseCase):
    def test_erase_requires_yes(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_erase(yes=False)
        self.assertEqual(cm.exception.kind, "confirmation_required")
        self.assertEqual(cm.exception.exit_code, u.EXIT_SAFETY)
        self.assertEqual(fake.calls, [])
        self.assertEqual(bytes(fake.flash), u.FakeAvrdudeRunner._default_flash())

    def test_erase_with_yes_erases_and_verifies_blank(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1")
        out = tool.cmd_erase(yes=True)
        self.assertEqual(out.exit_code, u.EXIT_OK)
        self.assertEqual(len(fake.calls), 3)  # probe, erase, read blank
        self.assertEqual(fake.calls[1], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-e"])
        self.assertTrue(all(b == 0xFF for b in fake.flash))
        self.assertTrue(all(b == 0xFF for b in fake.eeprom))  # EESAVE unprogrammed in 0xD9
        self.assertTrue(out.data["verification"]["flash_blank"])
        self.assertEqual(fake.fuses, {"lfuse": 0xEF, "hfuse": 0xD9, "efuse": 0xF4})
        self.assertEqual(fake.lock, 0xCF)

    def test_erase_respects_eesave_fuse(self):
        fake = u.FakeAvrdudeRunner(hfuse=0xD1)  # EESAVE programmed
        tool = self.mk_tool(fake)
        ee_before = bytes(fake.eeprom)
        out = tool.cmd_erase(yes=True)
        self.assertTrue(out.data["ok"])
        self.assertTrue(all(b == 0xFF for b in fake.flash))
        self.assertEqual(bytes(fake.eeprom), ee_before)

    def test_erase_dry_run(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, dry_run=True)
        out = tool.cmd_erase()
        self.assertEqual(fake.calls, [])
        self.assertEqual(out.data["command_lines"], ["avrdude -c avrispmkII -p m16u2 -P usb -e"])
        self.assertIn("EESAVE", "\n".join(out.lines))

    def test_erase_wrong_signature_refused(self):
        fake = u.FakeAvrdudeRunner(signature=b"\x1e\x93\x89")
        tool = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_erase(yes=True)
        self.assertEqual(cm.exception.kind, "signature_mismatch")
        self.assertEqual(len(fake.calls), 1)


class TestFusesCommand(BaseCase):
    def test_read_only_never_writes(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1")
        out = tool.cmd_fuses()
        self.assertTrue(out.data["ok"])
        self.assertEqual(out.data["mode"], "read-only")
        self.assertFalse(out.data["fuses_modified"])
        self.assertEqual(len(fake.calls), 1)
        self.assertEqual(fake.calls[0][:11], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-v", "-A"])
        text = "\n".join(out.lines)
        self.assertIn("lfuse=0xEF  hfuse=0xD9  efuse=0xF4  lock=0xCF", text)
        self.assertIn("NOT modified", text)
        self.assertEqual(fake.fuses, {"lfuse": 0xEF, "hfuse": 0xD9, "efuse": 0xF4})

    def test_value_options_without_set_fuses_are_usage_error(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        for kw in ({"lfuse": 0xEF}, {"hfuse": 0xD9}, {"efuse": 0xF4}):
            with self.assertRaises(u.UsageError) as cm:
                tool.cmd_fuses(**kw)
            self.assertEqual(cm.exception.exit_code, u.EXIT_USAGE)
        self.assertEqual(fake.calls, [])

    def test_set_fuses_without_value_is_usage_error(self):
        tool = self.mk_tool(u.FakeAvrdudeRunner())
        with self.assertRaises(u.UsageError):
            tool.cmd_fuses(set_fuses=True, yes=True)

    def test_set_fuses_without_yes_refused(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_fuses(set_fuses=True, lfuse=0xFF)
        self.assertEqual(cm.exception.kind, "confirmation_required")
        self.assertEqual(fake.calls, [])
        self.assertEqual(fake.fuses["lfuse"], 0xEF)

    def test_valid_fuse_write_and_readback(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, bitclock="1")
        out = tool.cmd_fuses(set_fuses=True, lfuse=0xFF, hfuse=0xD9, efuse=0xF4, yes=True)
        self.assertEqual(out.exit_code, u.EXIT_OK)
        self.assertEqual(fake.fuses, {"lfuse": 0xFF, "hfuse": 0xD9, "efuse": 0xF4})
        self.assertEqual(fake.calls[0][:11], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1", "-v", "-A"])
        write = fake.calls[1]
        self.assertEqual(
            write,
            ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-B", "1",
             "-U", "lfuse:w:0xFF:m", "-U", "hfuse:w:0xD9:m", "-U", "efuse:w:0xF4:m"],
        )
        self.assertNotIn("-e", write)
        self.assertNotIn("-D", write)
        # readback probe follows the write
        self.assertIn("signature:r:", " ".join(fake.calls[2]))
        self.assertEqual(out.data["before"], {"lfuse": 0xEF, "hfuse": 0xD9, "efuse": 0xF4})
        self.assertEqual(out.data["after"], {"lfuse": 0xFF, "hfuse": 0xD9, "efuse": 0xF4})
        self.assertTrue(out.data["fuses_modified"])
        self.assertIn("WARNING", out.lines[0])
        self.assertIn("read-back OK", "\n".join(out.lines))

    def test_only_requested_fuses_are_written(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        out = tool.cmd_fuses(set_fuses=True, efuse=0xFC, yes=True)
        self.assertEqual(out.exit_code, u.EXIT_OK)
        write = fake.calls[1]
        self.assertEqual(write[write.index("-U") + 1 :], ["efuse:w:0xFC:m"])
        self.assertEqual(fake.fuses, {"lfuse": 0xEF, "hfuse": 0xD9, "efuse": 0xFC})

    def test_hard_unsafe_fuses_refused_even_with_yes(self):
        cases = [
            ({"hfuse": 0xF9}, "SPIEN"),
            ({"hfuse": 0x99}, "RSTDISBL"),
            ({"hfuse": 0x59}, "DWEN"),
            ({"efuse": 0x04}, "reserved"),
            ({"hfuse": 0x1D9}, "8-bit"),
        ]
        for kw, needle in cases:
            fake = u.FakeAvrdudeRunner()
            tool = self.mk_tool(fake)
            before = dict(fake.fuses)
            with self.assertRaises(u.SafetyError) as cm:
                tool.cmd_fuses(set_fuses=True, yes=True, allow_risky=True, **kw)
            self.assertEqual(cm.exception.kind, "unsafe_fuses", kw)
            self.assertIn(needle.lower(), cm.exception.message.lower(), kw)
            self.assertEqual(fake.fuses, before, kw)
            self.assertFalse(any(":w:" in a for c in fake.calls for a in c), kw)

    def test_risky_fuses_refused_without_opt_in_and_allowed_with_it(self):
        risky_cases = [
            ({"hfuse": 0xC9}, "WDTON"),   # WDTON
            ({"hfuse": 0xD8}, "BOOTRST"),  # BOOTRST
            ({"lfuse": 0x6F}, "CKDIV8"),  # CKDIV8
            ({"lfuse": 0xE2}, "CKSEL"),   # internal RC
            ({"hfuse": 0xDB}, "BOOTSZ"),  # boot region move vs current 0xD9
        ]
        for kw, needle in risky_cases:
            fake = u.FakeAvrdudeRunner()
            tool = self.mk_tool(fake)
            before = dict(fake.fuses)
            with self.assertRaises(u.SafetyError) as cm:
                tool.cmd_fuses(set_fuses=True, yes=True, **kw)
            self.assertEqual(cm.exception.kind, "risky_fuses", kw)
            self.assertIn(needle, cm.exception.message, kw)
            self.assertEqual(fake.fuses, before, kw)
            self.assertFalse(any(":w:" in a for c in fake.calls for a in c), kw)
            # with explicit opt-in the same write succeeds
            out = tool.cmd_fuses(set_fuses=True, yes=True, allow_risky=True, **kw)
            self.assertTrue(out.data["ok"], kw)
            for k, v in kw.items():
                self.assertEqual(fake.fuses[k], v, (kw, k))

    def test_bootsz_change_updates_reported_boot_region(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake)
        out = tool.cmd_fuses(set_fuses=True, hfuse=0xDB, yes=True, allow_risky=True)
        self.assertEqual(out.data["chip_before"]["boot_start"], 0x3000)
        self.assertEqual(out.data["chip_after"]["boot_start"], 0x3800)
        self.assertIn("Accepted risk", "\n".join(out.lines))

    def test_fuse_readback_mismatch_detected(self):
        fake = StubbornFuseFake()
        tool = self.mk_tool(fake)
        with self.assertRaises(u.Update16U2Error) as cm:
            tool.cmd_fuses(set_fuses=True, lfuse=0xFF, yes=True)
        self.assertEqual(cm.exception.kind, "verify_failed")
        self.assertIn("read-back mismatch", cm.exception.message)

    def test_fuses_dry_run_prints_exact_write_command_without_executing(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, dry_run=True, bitclock="1")
        out = tool.cmd_fuses(set_fuses=True, lfuse=0xFF, hfuse=0xD9, efuse=0xF4, yes=True)
        self.assertEqual(fake.calls, [])
        self.assertTrue(out.data["dry_run"])
        write_line = out.data["command_lines"][1]
        self.assertEqual(
            write_line,
            "avrdude -c avrispmkII -p m16u2 -P usb -B 1 -U lfuse:w:0xFF:m -U hfuse:w:0xD9:m -U efuse:w:0xF4:m",
        )
        self.assertIn("--yes", "\n".join(out.lines))

    def test_fuses_dry_run_still_refuses_bad_or_risky_values(self):
        tool = self.mk_tool(u.FakeAvrdudeRunner(), dry_run=True)
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_fuses(set_fuses=True, hfuse=0xF9, yes=True)
        self.assertEqual(cm.exception.kind, "unsafe_fuses")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_fuses(set_fuses=True, hfuse=0xD8, yes=True)
        self.assertEqual(cm.exception.kind, "risky_fuses")

    def test_fuses_dry_run_readonly(self):
        fake = u.FakeAvrdudeRunner()
        tool = self.mk_tool(fake, dry_run=True)
        out = tool.cmd_fuses()
        self.assertEqual(fake.calls, [])
        self.assertIn("-U signature:r:", out.data["command_lines"][0])

    def test_fuses_read_propagates_signature_refusal(self):
        fake = u.FakeAvrdudeRunner(signature=b"\x1e\x93\x89")
        tool = self.mk_tool(fake)
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_fuses()
        self.assertEqual(cm.exception.kind, "signature_mismatch")


# ---------------------------------------------------------------------------
# manifests
# ---------------------------------------------------------------------------


class TestManifest(BaseCase):
    def test_build_and_verify_hex(self):
        img, data = self.write_app_hex("app.hex", base=0x0, size=600)
        git = NullGitRunner("v0.2.0-5-gdeadbee-dirty\n")
        tool = self.mk_tool(git_runner=git)
        out = tool.cmd_manifest_build(str(img), version="0.2.0", notes="test build")
        mf = img.with_suffix(".manifest.json")
        self.assertEqual(out.data["output"], str(mf))
        self.assertTrue(mf.is_file())
        m = json.loads(mf.read_text(encoding="utf-8"))
        self.assertEqual(m["schema"], u.MANIFEST_SCHEMA)
        self.assertEqual(m["project"], {"name": "atmega16u2-bridge", "version": "0.2.0", "git_describe": "v0.2.0-5-gdeadbee-dirty"})
        self.assertEqual(m["tool"], {"name": u.TOOL_NAME, "version": u.TOOL_VERSION})
        self.assertEqual(m["image"]["file"], "app.hex")
        self.assertEqual(m["image"]["format"], "ihex")
        self.assertEqual(m["image"]["sha256"], hashlib.sha256(img.read_bytes()).hexdigest())
        self.assertEqual(m["image"]["size_bytes"], img.stat().st_size)
        self.assertEqual(m["image"]["data_bytes"], 600)
        self.assertEqual(m["image"]["start_address"], 0)
        self.assertEqual(m["image"]["end_address"], 599)
        self.assertEqual(m["image"]["end_address_exclusive"], 600)
        self.assertEqual(m["target"]["part"], "m16u2")
        self.assertEqual(m["target"]["description"], "ATmega16U2")
        self.assertEqual(m["target"]["signature"], "1e9489")
        self.assertEqual(m["target"]["flash_size"], 16384)
        self.assertEqual(m["target"]["bootloader"]["region_start"], 0x3000)
        self.assertEqual(m["target"]["bootloader"]["region_end"], 0x4000)
        self.assertEqual(m["target"]["bootloader"]["size"], 4096)
        self.assertFalse(m["target"]["bootloader"]["image_overlaps_bootloader_region"])
        self.assertEqual(m["notes"], "test build")
        self.assertEqual(len(m["manifest_sha256"]), 64)
        self.assertEqual(m["manifest_sha256"], u.manifest_checksum(m))
        self.assertTrue(any("describe" in c for c in git.calls))

        res = tool.cmd_manifest_verify(str(mf))
        self.assertTrue(res.data["ok"])
        self.assertEqual(res.data["image"]["path"], str(img))
        self.assertEqual(res.data["manifest_sha256"], m["manifest_sha256"])

    def test_build_manifest_bin_with_offset(self):
        p = self.tmp / "fw.bin"
        p.write_bytes(bytes(range(64)))
        tool = self.mk_tool()
        mf = self.tmp / "fw.manifest.json"
        tool.cmd_manifest_build(str(p), output=str(mf), offset=0x200)
        m = json.loads(mf.read_text(encoding="utf-8"))
        self.assertEqual(m["image"]["format"], "bin")
        self.assertEqual(m["image"]["offset"], 0x200)
        self.assertEqual(m["image"]["start_address"], 0x200)
        self.assertEqual(m["image"]["end_address"], 0x23F)
        self.assertEqual(m["image"]["size_bytes"], 64)
        res = tool.cmd_manifest_verify(str(mf))
        self.assertTrue(res.data["ok"])

    def test_build_manifest_overlap_gated(self):
        p = self.tmp / "ov.bin"
        p.write_bytes(b"\x00" * 32)
        tool = self.mk_tool()
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_manifest_build(str(p), offset=0x2FF0)
        self.assertEqual(cm.exception.kind, "bootloader_overlap")
        mf = self.tmp / "ov.manifest.json"
        tool.cmd_manifest_build(str(p), output=str(mf), offset=0x2FF0, allow_bootloader_overlap=True)
        m = json.loads(mf.read_text(encoding="utf-8"))
        self.assertTrue(m["target"]["bootloader"]["image_overlaps_bootloader_region"])
        self.assertTrue(m["target"]["bootloader"]["allow_bootloader_overlap"])
        self.assertTrue(tool.cmd_manifest_verify(str(mf)).data["ok"])

    def test_git_describe_fallback_and_failure(self):
        img, _ = self.write_app_hex("app.hex", size=32)
        tool = self.mk_tool(git_runner=NullGitRunner(describe_rc=1, rev_out="abc1234\n"))
        mf = self.tmp / "m.json"
        tool.cmd_manifest_build(str(img), output=str(mf))
        self.assertEqual(json.loads(mf.read_text(encoding="utf-8"))["project"]["git_describe"], "abc1234")
        # both git commands fail -> null
        def handler(argv):
            return (1, "", "fatal: not a git repository")

        git = ScriptedRunner(handler)
        self.assertIsNone(u.git_describe(Path("."), git))
        self.assertEqual(len(git.calls), 2)
        # git missing entirely
        def missing(argv):
            return u.RunResult(argv, None, "", "", error="not_found")

        self.assertIsNone(u.git_describe(Path("."), ScriptedRunner(missing)))

    def test_verify_detects_image_tamper(self):
        img, data = self.write_app_hex("app.hex", size=64)
        tool = self.mk_tool()
        mf = self.tmp / "m.json"
        tool.cmd_manifest_build(str(img), output=str(mf))
        tampered = bytearray(data)
        tampered[5] ^= 0xFF
        img.write_text(hex_bytes(bytes(tampered)), encoding="ascii")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_manifest_verify(str(mf))
        self.assertEqual(cm.exception.kind, "manifest_image_mismatch")
        self.assertIn("sha256", cm.exception.message)

    def test_verify_detects_manifest_field_tamper(self):
        img, _ = self.write_app_hex("app.hex", size=64)
        tool = self.mk_tool()
        mf = self.tmp / "m.json"
        tool.cmd_manifest_build(str(img), output=str(mf), version="1.0.0")
        m = json.loads(mf.read_text(encoding="utf-8"))
        m["project"]["version"] = "6.6.6"
        mf.write_text(json.dumps(m, indent=2), encoding="utf-8")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_manifest_verify(str(mf))
        self.assertEqual(cm.exception.kind, "manifest_tampered")
        self.assertIn("manifest_sha256", cm.exception.message)

    def test_verify_detects_target_tamper_even_with_recomputed_checksum(self):
        img, _ = self.write_app_hex("app.hex", size=64)
        tool = self.mk_tool()
        mf = self.tmp / "m.json"
        tool.cmd_manifest_build(str(img), output=str(mf))
        m = json.loads(mf.read_text(encoding="utf-8"))
        m["target"]["part"] = "m8u2"
        m["target"]["signature"] = "1e9389"
        m["manifest_sha256"] = u.manifest_checksum(m)
        mf.write_text(json.dumps(m), encoding="utf-8")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_manifest_verify(str(mf))
        self.assertEqual(cm.exception.kind, "manifest_target_mismatch")

    def test_verify_missing_image_and_bad_schema(self):
        img, _ = self.write_app_hex("app.hex", size=64)
        tool = self.mk_tool()
        mf = self.tmp / "m.json"
        tool.cmd_manifest_build(str(img), output=str(mf))
        img.unlink()
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_manifest_verify(str(mf))
        self.assertEqual(cm.exception.kind, "manifest_image_missing")
        m = json.loads(mf.read_text(encoding="utf-8"))
        m["schema"] = "something-else/1"
        m["manifest_sha256"] = u.manifest_checksum(m)
        mf.write_text(json.dumps(m), encoding="utf-8")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_manifest_verify(str(mf))
        self.assertEqual(cm.exception.kind, "manifest_invalid")
        with self.assertRaises(u.Update16U2Error) as cm2:
            tool.cmd_manifest_verify(str(self.tmp / "nope.json"))
        self.assertEqual(cm2.exception.exit_code, u.EXIT_ERROR)

    def test_verify_image_override(self):
        img, data = self.write_app_hex("app.hex", size=64)
        tool = self.mk_tool()
        mf = self.tmp / "m.json"
        tool.cmd_manifest_build(str(img), output=str(mf))
        copy = self.tmp / "copy.hex"
        copy.write_bytes(img.read_bytes())
        res = tool.cmd_manifest_verify(str(mf), image_path=str(copy))
        self.assertTrue(res.data["ok"])
        other = self.tmp / "other.hex"
        other.write_text(hex_bytes(b"\x00" * 64), encoding="ascii")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_manifest_verify(str(mf), image_path=str(other))
        self.assertEqual(cm.exception.kind, "manifest_image_mismatch")

    def test_manifest_in_other_directory_references_image_relatively(self):
        img_dir = self.tmp / "images"
        img_dir.mkdir()
        img, data = self.write_app_hex("rel.hex", size=48)
        img = img_dir / "rel.hex"
        img.write_text(hex_bytes(data), encoding="ascii")
        out_dir = self.tmp / "manifests"
        out_dir.mkdir()
        mf = out_dir / "rel.manifest.json"
        tool = self.mk_tool()
        tool.cmd_manifest_build(str(img), output=str(mf))
        m = json.loads(mf.read_text(encoding="utf-8"))
        self.assertFalse(os.path.isabs(m["image"]["file"]))
        self.assertNotEqual(m["image"]["file"], "rel.hex")
        res = tool.cmd_manifest_verify(str(mf))
        self.assertTrue(res.data["ok"])
        self.assertEqual(Path(res.data["image"]["path"]).resolve(), img.resolve())

    def test_manifest_verify_supports_bin_with_nonstandard_extension_and_format(self):
        p = self.tmp / "firmware.dat"
        p.write_bytes(bytes(range(32)))
        tool = self.mk_tool()
        mf = self.tmp / "fw.manifest.json"
        tool.cmd_manifest_build(str(p), output=str(mf), offset=0x40, fmt="bin")
        m = json.loads(mf.read_text(encoding="utf-8"))
        self.assertEqual((m["image"]["format"], m["image"]["offset"]), ("bin", 0x40))
        res = tool.cmd_manifest_verify(str(mf))
        self.assertTrue(res.data["ok"])

    def test_manifest_contains_sha256_of_canonical_json(self):
        img, _ = self.write_app_hex("app.hex", size=32)
        tool = self.mk_tool()
        mf = self.tmp / "m.json"
        tool.cmd_manifest_build(str(img), output=str(mf))
        m = json.loads(mf.read_text(encoding="utf-8"))
        body = {k: v for k, v in m.items() if k != "manifest_sha256"}
        canonical = json.dumps(body, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")
        self.assertEqual(m["manifest_sha256"], hashlib.sha256(canonical).hexdigest())

    def test_manifest_dry_run_does_not_write(self):
        img, _ = self.write_app_hex("app.hex", size=32)
        tool = self.mk_tool(dry_run=True)
        mf = self.tmp / "dry.json"
        out = tool.cmd_manifest_build(str(img), output=str(mf))
        self.assertFalse(mf.exists())
        self.assertTrue(out.data["dry_run"])
        self.assertEqual(out.data["manifest"]["image"]["data_bytes"], 32)


# ---------------------------------------------------------------------------
# DFU
# ---------------------------------------------------------------------------


class TestDfu(BaseCase):
    def test_dfu_detect_missing_tool(self):
        tool = self.mk_tool(which=lambda _n: None)
        with self.assertRaises(u.ToolMissingError) as cm:
            tool.cmd_dfu_detect()
        exc = cm.exception
        self.assertEqual(exc.exit_code, u.EXIT_TOOL_MISSING)
        self.assertEqual(exc.kind, "tool_missing")
        self.assertIn("dfu-programmer", exc.message)
        self.assertIn("github.com/dfu-programmer/dfu-programmer/releases", exc.message)
        self.assertIn("ICSP", exc.message)
        self.assertIn("03eb:2fef", exc.message)
        self.assertIn("FLIP", exc.message)

    def test_dfu_detect_found_and_present(self):
        runner = dfu_runner()
        tool = self.mk_tool(runner=runner, which=lambda n: "/fake/dfu-programmer" if n == "dfu-programmer" else None, usb_probe=lambda _t: (True, "USB 03eb:2fef present"))
        out = tool.cmd_dfu_detect()
        self.assertEqual(out.exit_code, u.EXIT_OK)
        self.assertTrue(out.data["ok"])
        self.assertEqual(out.data["tool"]["path"], "/fake/dfu-programmer")
        self.assertEqual(out.data["tool"]["version"], "dfu-programmer 1.1.0")
        self.assertTrue(out.data["tool"]["target_supported"])
        self.assertEqual(out.data["dfu_device"]["vid"], "0x03eb")
        self.assertEqual(out.data["dfu_device"]["pid"], "0x2fef")
        self.assertIs(out.data["dfu_device"]["present"], True)
        self.assertEqual(runner.calls[0], ["/fake/dfu-programmer", "--version"])
        self.assertEqual(runner.calls[1], ["/fake/dfu-programmer", "--targets"])
        self.assertIn("supported", "\n".join(out.lines))

    def test_dfu_detect_device_absent_gives_dfu_entry_hint(self):
        runner = dfu_runner()
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer", usb_probe=lambda _t: (False, "no matching device"))
        out = tool.cmd_dfu_detect()
        self.assertEqual(out.exit_code, u.EXIT_OK)
        self.assertIs(out.data["dfu_device"]["present"], False)
        text = "\n".join(out.lines)
        self.assertIn("not detected", text)
        self.assertIn("short ICSP1 pin 5", text)
        self.assertIn("pin 6", text)

    def test_dfu_detect_target_not_supported(self):
        runner = dfu_runner(targets="at90usb162\natmega8u2\n")
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer", usb_probe=lambda _t: (None, ""))
        out = tool.cmd_dfu_detect()
        self.assertEqual(out.exit_code, u.EXIT_ERROR)
        self.assertFalse(out.data["ok"])
        self.assertFalse(out.data["tool"]["target_supported"])
        self.assertIn("does not list atmega16u2", "\n".join(out.lines))

    def test_dfu_detect_explicit_path_without_which(self):
        runner = dfu_runner(path=str(self.tmp / "dfu-programmer.exe"))
        exe = self.tmp / "dfu-programmer.exe"
        exe.write_bytes(b"")
        tool = self.mk_tool(runner=runner, which=lambda _n: None, dfu_programmer=str(exe), usb_probe=lambda _t: (None, ""))
        out = tool.cmd_dfu_detect()
        self.assertTrue(out.data["ok"])
        self.assertEqual(out.data["tool"]["path"], str(exe))

    def test_dfu_flash_missing_tool(self):
        img, _ = self.write_app_hex("app.hex", size=64)
        runner = ScriptedRunner(lambda argv: (1, "", "should not run"))
        tool = self.mk_tool(runner=runner, which=lambda _n: None)
        with self.assertRaises(u.ToolMissingError) as cm:
            tool.cmd_dfu_flash(str(img))
        self.assertEqual(cm.exception.exit_code, u.EXIT_TOOL_MISSING)
        self.assertEqual(runner.calls, [])
        # dry-run still prints exact commands without requiring the tool
        dry = self.mk_tool(runner=runner, which=lambda _n: None, dry_run=True)
        out = dry.cmd_dfu_flash(str(img))
        self.assertEqual(runner.calls, [])
        self.assertTrue(out.data["dry_run"])
        self.assertFalse(out.data["dfu_tool_found"])
        self.assertEqual(out.data["command_lines"][0], "dfu-programmer atmega16u2 erase")
        self.assertRegex(out.data["command_lines"][1], r"^dfu-programmer atmega16u2 flash .*app\.hex$")
        self.assertEqual(out.data["command_lines"][2], "dfu-programmer atmega16u2 reset")
        self.assertIn("not installed", out.lines[-1])

    def test_dfu_flash_exact_sequence(self):
        img, data = self.write_app_hex("app.hex", base=0x40, size=64)
        seen = {}

        def on_flash(argv):
            hp = Path(argv[-1])
            seen["exists"] = hp.is_file()
            seen["name"] = hp.name
            if hp.is_file():
                seen["hex"] = hp.read_text(encoding="ascii")
                seen["segments"] = u.parse_intel_hex(seen["hex"]).segments

        runner = dfu_runner(on_flash=on_flash)
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer", usb_probe=lambda _t: (None, ""))
        out = tool.cmd_dfu_flash(str(img))
        self.assertEqual(out.exit_code, u.EXIT_OK)
        self.assertEqual(len(runner.calls), 3)
        self.assertEqual(runner.calls[0], ["/fake/dfu-programmer", "atmega16u2", "erase"])
        self.assertEqual(runner.calls[1][:3], ["/fake/dfu-programmer", "atmega16u2", "flash"])
        self.assertEqual(runner.calls[2], ["/fake/dfu-programmer", "atmega16u2", "reset"])
        self.assertEqual(len(runner.calls[1]), 4)
        self.assertTrue(runner.calls[1][3].endswith("app.hex"))
        self.assertTrue(seen["exists"])
        self.assertEqual(seen["segments"], [(0x40, data)])
        self.assertNotIn("--suppress-bootloader-mem", runner.calls[1])
        self.assertTrue(out.data["ok"])

    def test_dfu_flash_overlap_refused_and_override(self):
        p = self.tmp / "ov.bin"
        p.write_bytes(b"\x00" * 16)
        runner = dfu_runner()
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_dfu_flash(str(p), offset=0x2FF8)
        self.assertEqual(cm.exception.kind, "bootloader_overlap")
        self.assertEqual(runner.calls, [])
        out = tool.cmd_dfu_flash(str(p), offset=0x2FF8, allow_bootloader_overlap=True)
        self.assertTrue(out.data["ok"])
        flash_call = runner.calls[1]
        self.assertEqual(flash_call[1:4], ["atmega16u2", "flash", "--suppress-bootloader-mem"])
        self.assertEqual(len(flash_call), 5)
        self.assertTrue(flash_call[4].endswith(".hex"))
        self.assertEqual(len(runner.calls), 3)

    def test_dfu_flash_bin_converted_to_hex_at_offset(self):
        p = self.tmp / "fw.bin"
        payload = bytes((i * 5) & 0xFF for i in range(32))
        p.write_bytes(payload)
        seen = {}

        def on_flash(argv):
            seen["text"] = Path(argv[-1]).read_text(encoding="ascii")

        runner = dfu_runner(on_flash=on_flash)
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer")
        tool.cmd_dfu_flash(str(p), offset=0x120)
        img = u.parse_intel_hex(seen["text"])
        self.assertEqual(img.segments, [(0x120, payload)])
        self.assertTrue(runner.calls[1][-1].endswith(".hex"))

    def test_dfu_flash_no_reset(self):
        img, _ = self.write_app_hex("app.hex", size=16)
        runner = dfu_runner()
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer")
        tool.cmd_dfu_flash(str(img), no_reset=True)
        self.assertEqual(len(runner.calls), 2)
        self.assertEqual([c[1:3] for c in runner.calls], [["atmega16u2", "erase"], ["atmega16u2", "flash"]])

    def test_dfu_flash_dry_run(self):
        img, _ = self.write_app_hex("app.hex", size=16)
        runner = dfu_runner()
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer", dry_run=True)
        out = tool.cmd_dfu_flash(str(img))
        self.assertEqual(runner.calls, [])
        self.assertTrue(out.data["dry_run"])
        joined = "\n".join(out.data["command_lines"])
        self.assertIn("/fake/dfu-programmer atmega16u2 erase", joined)
        self.assertRegex(joined, r"/fake/dfu-programmer atmega16u2 flash \S+\.hex")
        self.assertIn("/fake/dfu-programmer atmega16u2 reset", joined)

    def test_dfu_flash_device_not_found_message(self):
        img, _ = self.write_app_hex("app.hex", size=16)
        runner = dfu_runner(fail_on="erase", rc=1, stderr="Error: no device with VID:PID 03eb:2fef found\n")
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer")
        with self.assertRaises(u.Update16U2Error) as cm:
            tool.cmd_dfu_flash(str(img))
        self.assertEqual(cm.exception.kind, "dfu_device_not_found")
        self.assertIn("ICSP1 pin 5", cm.exception.message)
        self.assertIn("03eb:2fef", cm.exception.message)
        self.assertEqual(len(runner.calls), 1)

    def test_dfu_flash_programmer_error(self):
        img, _ = self.write_app_hex("app.hex", size=16)
        runner = dfu_runner(fail_on="flash", rc=1, stderr="Error: verification failed\n")
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer")
        with self.assertRaises(u.Update16U2Error) as cm:
            tool.cmd_dfu_flash(str(img))
        self.assertEqual(cm.exception.kind, "dfu_programmer_error")
        self.assertIn("flash", cm.exception.message)

    def test_dfu_flash_oversize_refused(self):
        img = self.tmp / "big.hex"
        img.write_text(hex_bytes(b"\x00" * 16, base=0x3FF8), encoding="ascii")
        runner = dfu_runner()
        tool = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer")
        with self.assertRaises(u.SafetyError) as cm:
            tool.cmd_dfu_flash(str(img))
        self.assertEqual(cm.exception.kind, "image_too_large")
        self.assertEqual(runner.calls, [])

    def test_dfu_flash_manifest_mismatch_refused_before_tool(self):
        img, _ = self.write_app_hex("app.hex", size=16)
        tool = self.mk_tool()
        mf = self.tmp / "m.json"
        tool.cmd_manifest_build(str(img), output=str(mf))
        img.write_text(hex_bytes(b"\xAA" * 16), encoding="ascii")
        runner = dfu_runner()
        tool2 = self.mk_tool(runner=runner, which=lambda _n: "/fake/dfu-programmer")
        with self.assertRaises(u.SafetyError) as cm:
            tool2.cmd_dfu_flash(str(img), manifest_path=str(mf))
        self.assertEqual(cm.exception.kind, "manifest_image_mismatch")
        self.assertEqual(runner.calls, [])


@unittest.skipUnless(sys.platform.startswith("win"), "Windows PowerShell PnP probe")
class TestWindowsUsbProbe(unittest.TestCase):
    def test_windows_probe_present_absent_and_error(self):
        seen = {}

        def handler(argv):
            seen["argv"] = argv
            return (0, "OK\n", "")

        present, detail = u.probe_dfu_usb(ScriptedRunner(handler))
        self.assertIs(present, True)
        self.assertIn("OK", detail)
        self.assertEqual(seen["argv"][0], "powershell")
        self.assertIn("VID_03EB&PID_2FEF", " ".join(seen["argv"]))

        absent, _ = u.probe_dfu_usb(ScriptedRunner(lambda argv: (0, "", "")))
        self.assertIs(absent, False)
        unknown, _ = u.probe_dfu_usb(ScriptedRunner(lambda argv: (1, "", "boom")))
        self.assertIsNone(unknown)
        unknown2, _ = u.probe_dfu_usb(ScriptedRunner(lambda argv: u.RunResult(argv, None, "", "", error="not_found")))
        self.assertIsNone(unknown2)


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


class TestCli(BaseCase):
    def test_probe_text_and_json(self):
        fake = u.FakeAvrdudeRunner()
        rc, out, err = self.run_cli(["probe", "-B", "1"], runner=fake)
        self.assertEqual(rc, 0)
        self.assertEqual(err, "")
        self.assertIn("ATmega16U2 (m16u2), signature 0x1e9489  [OK]", out)
        self.assertIn("lfuse=0xEF  hfuse=0xD9  efuse=0xF4  lock=0xCF", out)
        self.assertIn("App region : 0x0000-0x2FFF (12288 bytes)", out)
        self.assertIn("reserved bootloader region 0x3000-0x3FFF (4096 bytes)", out)
        rc, out, err = self.run_cli(["probe", "-B", "1", "--json"], runner=u.FakeAvrdudeRunner())
        self.assertEqual(rc, 0)
        data = json.loads(out)
        self.assertTrue(data["ok"])
        self.assertEqual(data["signature"], "1e9489")
        self.assertEqual(data["fuses"]["lfuse"], 0xEF)
        self.assertEqual(data["bootloader"]["boot_start"], 0x3000)

    def test_probe_exit_codes(self):
        rc, out, err = self.run_cli(["probe"], runner=u.FakeAvrdudeRunner(signature=b"\x1e\x93\x89"))
        self.assertEqual(rc, u.EXIT_SAFETY)
        self.assertEqual(out, "")
        self.assertIn("error:", err)
        self.assertIn("0x1e9389", err)
        self.assertNotIn("Traceback", err)
        rc, out, err = self.run_cli(["probe"], runner=u.FakeAvrdudeRunner(present=False))
        self.assertEqual(rc, u.EXIT_ERROR)
        self.assertIn("programmer not found", err)
        self.assertIn("AVRISP mkII", err)
        rc, out, err = self.run_cli(["probe", "--json"], runner=u.FakeAvrdudeRunner(present=False))
        self.assertEqual(rc, u.EXIT_ERROR)
        data = json.loads(out)
        self.assertFalse(data["ok"])
        self.assertEqual(data["exit_code"], 1)
        self.assertEqual(data["error"]["kind"], "programmer_not_found")
        self.assertEqual(err, "")
        rc, out, err = self.run_cli(["probe"], runner=u.FakeAvrdudeRunner(hang=True))
        self.assertEqual(rc, u.EXIT_TIMEOUT)
        self.assertIn("timed out", err)
        rc, out, err = self.run_cli(["probe"], runner=u.FakeAvrdudeRunner(missing=True))
        self.assertEqual(rc, u.EXIT_TOOL_MISSING)
        self.assertIn("avrdude", err)

    def test_probe_dry_run(self):
        fake = u.FakeAvrdudeRunner()
        rc, out, err = self.run_cli(["probe", "--dry-run", "-B", "1", "--programmer", "avrisp2", "--port", "usb:5"], runner=fake)
        self.assertEqual(rc, 0)
        self.assertEqual(fake.calls, [])
        self.assertIn("[dry-run] avrdude -c avrisp2 -p m16u2 -P usb:5 -B 1 -v -A -U signature:r:", out)
        rc, out, _ = self.run_cli(["probe", "--dry-run", "--json"], runner=u.FakeAvrdudeRunner())
        self.assertEqual(rc, 0)
        data = json.loads(out)
        self.assertTrue(data["dry_run"])
        self.assertEqual(data["commands"][0][:10], ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb", "-v", "-A", "-U"])
        self.assertIn("signature:r:", data["commands"][0][10])

    def test_flash_cli_happy_path_and_dry_run(self):
        fake = u.FakeAvrdudeRunner()
        img, data = self.write_app_hex("cli-app.hex", size=128)
        rc, out, err = self.run_cli(["flash", str(img), "-B", "1", "--json"], runner=fake)
        self.assertEqual(rc, 0, err)
        d = json.loads(out)
        self.assertTrue(d["ok"])
        self.assertTrue(d["verification"]["flash_ok"])
        self.assertEqual(bytes(fake.flash[:128]), data)

        fake2 = u.FakeAvrdudeRunner()
        rc, out, err = self.run_cli(["flash", str(img), "--dry-run", "-B", "1"], runner=fake2)
        self.assertEqual(rc, 0)
        self.assertEqual(fake2.calls, [])
        self.assertIn("[dry-run] 3) chip erase + write full flash", out)
        self.assertIn("-e -U flash:w:", out)

    def test_flash_cli_error_exit_codes(self):
        p = self.tmp / "ov.bin"
        p.write_bytes(b"\xAA" * 32)
        rc, out, err = self.run_cli(["flash", str(p), "--offset", "0x2FF0"], runner=u.FakeAvrdudeRunner())
        self.assertEqual(rc, u.EXIT_SAFETY)
        self.assertIn("overlapping", err)
        rc, out, err = self.run_cli(["flash", str(self.tmp / "missing.hex")], runner=u.FakeAvrdudeRunner())
        self.assertEqual(rc, u.EXIT_ERROR)
        self.assertIn("image file not found", err)
        img, _ = self.write_app_hex("cli-app2.hex", size=64)
        rc, out, err = self.run_cli(["flash", str(img), "--offset", "0x10"], runner=u.FakeAvrdudeRunner())
        self.assertEqual(rc, u.EXIT_SAFETY)  # ImageError is a SafetyError
        self.assertIn("--offset", err)
        rc, out, err = self.run_cli(["flash", str(img), "--offset", "zzz"], runner=u.FakeAvrdudeRunner())
        self.assertEqual(rc, u.EXIT_USAGE)
        self.assertIn("invalid --offset", err)
        rc, out, err = self.run_cli(["flash", str(img)], runner=u.FakeAvrdudeRunner(signature=b"\x1e\x93\x89"))
        self.assertEqual(rc, u.EXIT_SAFETY)

    def test_backup_cli_dry_run_and_real(self):
        fake = u.FakeAvrdudeRunner()
        bk = self.tmp / "cli-backup"
        rc, out, err = self.run_cli(["backup", "--out", str(bk), "--dry-run"], runner=fake)
        self.assertEqual(rc, 0)
        self.assertEqual(fake.calls, [])
        self.assertFalse(bk.exists())
        self.assertIn("flash.hex:i", out)
        rc, out, err = self.run_cli(["backup", "--out", str(bk), "--json"], runner=fake)
        self.assertEqual(rc, 0)
        d = json.loads(out)
        self.assertEqual(d["backup"]["status"], "ok")
        self.assertTrue((bk / "manifest.json").is_file())

    def test_erase_cli(self):
        fake = u.FakeAvrdudeRunner()
        rc, out, err = self.run_cli(["erase"], runner=fake)
        self.assertEqual(rc, u.EXIT_SAFETY)
        self.assertEqual(fake.calls, [])
        self.assertIn("--yes", err)
        rc, out, err = self.run_cli(["erase", "--dry-run"], runner=fake)
        self.assertEqual(rc, 0)
        self.assertEqual(fake.calls, [])
        self.assertIn("avrdude -c avrispmkII -p m16u2 -P usb -e", out)
        rc, out, err = self.run_cli(["erase", "--yes", "--json"], runner=fake)
        self.assertEqual(rc, 0)
        self.assertTrue(json.loads(out)["ok"])

    def test_fuses_cli(self):
        fake = u.FakeAvrdudeRunner()
        rc, out, err = self.run_cli(["fuses", "-B", "1", "--json"], runner=fake)
        self.assertEqual(rc, 0)
        d = json.loads(out)
        self.assertEqual(d["mode"], "read-only")
        self.assertFalse(d["fuses_modified"])
        self.assertEqual(len(fake.calls), 1)
        rc, out, err = self.run_cli(["fuses", "--lfuse", "0xFF"], runner=fake)
        self.assertEqual(rc, u.EXIT_USAGE)
        self.assertIn("--set-fuses", err)
        rc, out, err = self.run_cli(["fuses", "--set-fuses", "--lfuse", "0xFF", "--yes", "--json"], runner=fake)
        self.assertEqual(rc, 0)
        d = json.loads(out)
        self.assertEqual(d["after"]["lfuse"], 0xFF)
        self.assertEqual(fake.fuses["lfuse"], 0xFF)
        rc, out, err = self.run_cli(["fuses", "--set-fuses", "--hfuse", "0xD8", "--yes"], runner=fake)
        self.assertEqual(rc, u.EXIT_SAFETY)
        self.assertIn("--allow-risky-fuses", err)
        rc, out, err = self.run_cli(["fuses", "--set-fuses", "--hfuse", "0xF9", "--yes", "--allow-risky-fuses"], runner=fake)
        self.assertEqual(rc, u.EXIT_SAFETY)
        self.assertIn("SPIEN", err)
        rc, out, err = self.run_cli(["fuses", "--set-fuses", "--lfuse", "zzz", "--yes"], runner=fake)
        self.assertEqual(rc, u.EXIT_USAGE)

    def test_manifest_cli_build_and_verify(self):
        img, _ = self.write_app_hex("cli-m.hex", size=64)
        mf = self.tmp / "cli-m.manifest.json"
        rc, out, err = self.run_cli(["manifest", "build", str(img), "-o", str(mf), "--version", "9.9.9", "--json"], git_runner=NullGitRunner("v9.9.9\n"))
        self.assertEqual(rc, 0, err)
        d = json.loads(out)
        self.assertEqual(d["manifest"]["project"]["version"], "9.9.9")
        self.assertEqual(d["manifest"]["project"]["git_describe"], "v9.9.9")
        rc, out, err = self.run_cli(["manifest", "verify", str(mf), "--json"])
        self.assertEqual(rc, 0, err)
        self.assertTrue(json.loads(out)["ok"])
        # tamper
        m = json.loads(mf.read_text(encoding="utf-8"))
        m["notes"] = "tampered"
        mf.write_text(json.dumps(m), encoding="utf-8")
        rc, out, err = self.run_cli(["manifest", "verify", str(mf)])
        self.assertEqual(rc, u.EXIT_SAFETY)
        self.assertIn("integrity check FAILED", err)
        rc, out, err = self.run_cli(["manifest", "verify", str(mf), "--json"])
        self.assertEqual(rc, u.EXIT_SAFETY)
        d = json.loads(out)
        self.assertFalse(d["ok"])
        self.assertEqual(d["error"]["kind"], "manifest_tampered")

    def test_restore_cli(self):
        fake = u.FakeAvrdudeRunner()
        bk = self.tmp / "cli-restore-bk"
        self.run_cli(["backup", "--out", str(bk)], runner=fake)
        fake.flash[0] ^= 0xFF
        rc, out, err = self.run_cli(["restore", str(bk), "--fuses"], runner=fake)
        self.assertEqual(rc, u.EXIT_SAFETY)
        self.assertIn("--yes", err)
        rc, out, err = self.run_cli(["restore", str(bk), "--json"], runner=fake)
        self.assertEqual(rc, 0, err)
        d = json.loads(out)
        self.assertTrue(d["verification"]["flash_ok"])

    def test_hexify_cli(self):
        p = self.tmp / "h.bin"
        p.write_bytes(b"\x01\x02\x03\x04")
        out_hex = self.tmp / "h.hex"
        rc, out, err = self.run_cli(["hexify", str(p), "--offset", "0x40", "-o", str(out_hex)])
        self.assertEqual(rc, 0, err)
        self.assertIn("Intel HEX written", out)
        img = u.parse_intel_hex(out_hex.read_text(encoding="ascii"))
        self.assertEqual(img.segments, [(0x40, b"\x01\x02\x03\x04")])
        rc, out, err = self.run_cli(["hexify", str(p), "--offset", "0x40", "-o", str(out_hex), "--json"])
        self.assertEqual(rc, 0)
        self.assertTrue(json.loads(out)["ok"])

    def test_dfu_cli_missing_and_dry_run(self):
        rc, out, err = self.run_cli(["dfu-detect"], which=lambda _n: None)
        self.assertEqual(rc, u.EXIT_TOOL_MISSING)
        self.assertIn("error:", err)
        self.assertIn("dfu-programmer", err)
        self.assertIn("ICSP", err)
        self.assertNotIn("Traceback", err)
        rc, out, err = self.run_cli(["dfu-detect", "--json"], which=lambda _n: None)
        self.assertEqual(rc, u.EXIT_TOOL_MISSING)
        d = json.loads(out)
        self.assertEqual(d["error"]["kind"], "tool_missing")
        self.assertEqual(d["exit_code"], 4)

        img, _ = self.write_app_hex("dfu-app.hex", size=64)
        runner = dfu_runner()
        rc, out, err = self.run_cli(["dfu-flash", str(img), "--dry-run"], runner=runner, which=lambda _n: "/fake/dfu-programmer")
        self.assertEqual(rc, 0, err)
        self.assertEqual(runner.calls, [])
        self.assertIn("/fake/dfu-programmer atmega16u2 erase", out)
        self.assertIn("reset", out)
        rc, out, err = self.run_cli(["dfu-flash", str(img), "--json"], runner=dfu_runner(), which=lambda _n: "/fake/dfu-programmer")
        self.assertEqual(rc, 0, err)
        self.assertTrue(json.loads(out)["ok"])
        rc, out, err = self.run_cli(["dfu-detect", "--json"], runner=dfu_runner(), which=lambda _n: "/fake/dfu-programmer", usb_probe=lambda _t: (True, "present"))
        self.assertEqual(rc, 0, err)
        self.assertTrue(json.loads(out)["tool"]["target_supported"])

    def test_recover_cli(self):
        rc, out, err = self.run_cli(["recover", "--backup", "bk-dir", "--stock-hex", "stock.hex", "--image", "custom.hex", "-B", "2"])
        self.assertEqual(rc, 0, err)
        self.assertIn("recovery runbook", out)
        self.assertIn("probe", out)
        self.assertIn("restore bk-dir", out)
        self.assertIn("flash stock.hex --allow-bootloader-overlap", out)
        self.assertIn("dfu-detect", out)
        self.assertIn("dfu-flash stock.hex --allow-bootloader-overlap", out)
        self.assertIn("flash custom.hex", out)
        self.assertIn("-B 2", out)
        self.assertIn("ICSP1", out)
        self.assertIn("does not supply power", out)
        rc, out, err = self.run_cli(["recover", "--json", "--programmer", "avrisp2"])
        self.assertEqual(rc, 0)
        d = json.loads(out)
        self.assertTrue(d["ok"])
        self.assertEqual(len(d["steps"]), 8)
        self.assertTrue(any("--programmer avrisp2" in " ".join(s.get("commands", [[]])[0]) for s in d["steps"] if s["commands"]))

    def test_self_test_cli(self):
        rc, out, err = self.run_cli(["self-test"])
        self.assertEqual(rc, 0, err)
        self.assertRegex(out, r"self-test \(hardware-free, simulated avrdude\): (\d+)/\1 passed")
        self.assertNotIn("[FAIL]", out)
        rc, out, err = self.run_cli(["self-test", "--json"])
        self.assertEqual(rc, 0)
        d = json.loads(out)
        self.assertTrue(d["ok"])
        self.assertEqual(d["failed"], 0)
        self.assertGreaterEqual(d["passed"], 10)

    def test_argument_errors_and_version(self):
        sink = io.StringIO()
        with contextlib.redirect_stderr(sink), self.assertRaises(SystemExit) as cm:
            u.main(["no-such-command"], runner=u.FakeAvrdudeRunner(), stdout=io.StringIO(), stderr=io.StringIO())
        self.assertEqual(cm.exception.code, 2)
        with contextlib.redirect_stderr(sink), self.assertRaises(SystemExit) as cm:
            u.main([], runner=u.FakeAvrdudeRunner(), stdout=io.StringIO(), stderr=io.StringIO())
        self.assertEqual(cm.exception.code, 2)
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(sink), self.assertRaises(SystemExit) as cm:
            u.main(["--version"], runner=u.FakeAvrdudeRunner(), stdout=io.StringIO(), stderr=io.StringIO())
        self.assertEqual(cm.exception.code, 0)
        self.assertIn(u.TOOL_VERSION, buf.getvalue())
        # invalid choice for --format is an argparse error (exit 2)
        with contextlib.redirect_stderr(sink), self.assertRaises(SystemExit) as cm:
            u.main(["flash", "x.hex", "--format", "elf"], runner=u.FakeAvrdudeRunner(), stdout=io.StringIO(), stderr=io.StringIO())
        self.assertEqual(cm.exception.code, 2)

    def test_default_subprocess_runner_path_is_not_required_to_exist_for_dry_run(self):
        # With the real runner but --dry-run, no hardware access and no avrdude lookup happens.
        rc, out, err = self.run_cli(["probe", "--dry-run", "--avrdude", "nonexistent-avrdude-xyz"], runner=u.SubprocessRunner())
        self.assertEqual(rc, 0, err)
        self.assertIn("nonexistent-avrdude-xyz", out)


class TestOutcomeAndErrors(unittest.TestCase):
    def test_error_hierarchy_and_exit_codes(self):
        self.assertEqual(u.Update16U2Error("x").exit_code, 1)
        self.assertEqual(u.SafetyError("x").exit_code, 3)
        self.assertEqual(u.ImageError("x").exit_code, 3)
        self.assertTrue(issubclass(u.ImageError, u.SafetyError))
        self.assertTrue(issubclass(u.IntelHexError, u.ImageError))
        self.assertEqual(u.UsageError("x").exit_code, 2)
        self.assertEqual(u.ToolMissingError("x").exit_code, 4)
        self.assertEqual(u.TimeoutError16U2("x").exit_code, 5)
        err = u.SafetyError("bad", kind="k", details={"a": 1})
        self.assertEqual(err.to_dict(), {"kind": "k", "message": "bad", "details": {"a": 1}})

    def test_format_command_quotes_spaces(self):
        line = u.format_command(["avrdude", "-U", "flash:w:C:\\my dir\\x.hex:i"])
        self.assertIn("avrdude", line)
        if os.name == "nt":
            self.assertIn('"flash:w:C:\\my dir\\x.hex:i"', line)
        else:
            self.assertIn("'flash:w:C:\\my dir\\x.hex:i'", line)

    def test_avrdude_base_args_order_and_flags(self):
        cfg = u.AvrdudeConfig()
        self.assertEqual(u.avrdude_base_args(cfg), ["avrdude", "-c", "avrispmkII", "-p", "m16u2", "-P", "usb"])
        cfg2 = u.AvrdudeConfig(executable="C:\\avrdude.exe", programmer="avrisp2", port="usb:1", bitclock="8", conf="c.conf")
        self.assertEqual(
            u.avrdude_base_args(cfg2, verbose=True, keep_ff=True),
            ["C:\\avrdude.exe", "-c", "avrisp2", "-p", "m16u2", "-P", "usb:1", "-B", "8", "-C", "c.conf", "-v", "-A"],
        )
        self.assertEqual(u.avrdude_base_args(cfg, erase=True)[-1], "-e")
        self.assertEqual(u.avrdude_base_args(cfg, no_erase=True)[-1], "-D")
        self.assertEqual(u.avrdude_base_args(cfg, no_verify=True)[-1], "-V")
        self.assertNotIn("-B", u.avrdude_base_args(u.AvrdudeConfig(bitclock="")))


if __name__ == "__main__":
    unittest.main()
