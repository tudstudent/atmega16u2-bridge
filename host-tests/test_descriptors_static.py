#!/usr/bin/env python3
"""Static source-level check of the ATmega16U2 USB descriptor tables.

Part of MSP430Prog, GPL-3.0-or-later.

Parses firmware/src/descriptors.c (C initializer lists), resolves the macros
from fw_config.h / descriptors.h, and checks that every descriptor's bLength
and wTotalLength fields agree with the actual array sizes and with the USB
descriptor layout.  This is a build-time guard against accidentally editing a
descriptor without updating its length; the C host tests additionally drive
the tables through the protocol state machine.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.normpath(os.path.join(HERE, "..", "firmware", "src"))
DESCRIPTORS_C = os.path.join(SRC, "descriptors.c")
BOARD_PROFILE_H = os.path.join(SRC, "board_profile.h")
FW_CONFIG_H = os.path.join(SRC, "fw_config.h")
DESCRIPTORS_H = os.path.join(SRC, "descriptors.h")
PROFILES_DIR = os.path.join(HERE, "..", "firmware", "profiles")
DEFAULT_MANUFACTURER = "ATmega16U2"
DEFAULT_PRODUCT = "ATmega16U2 USB Bridge"
PROFILE_IDENTITIES = (
    ("msp430prog", "MSP430Prog", "MSP430Prog USB Bridge"),
    ("atmegaprog", "ATmegaProg", "ATmegaProg USB Bridge"),
)


class Fail(Exception):
    pass


def read_defines(paths, names):
    """Return {name: int} for #define NAME <integer literal> in headers.

    Paths are searched in order so board-profile defaults (board_profile.h)
    are resolved alongside the config/descriptor headers.
    """
    if isinstance(paths, str):
        paths = [paths]
    texts = [(p, strip_comments(open(p, encoding="utf-8").read()))
             for p in paths]
    out = {}
    for name in names:
        found = False
        for path, text in texts:
            m = re.search(r"^\s*#define\s+" + re.escape(name) +
                          r"\s+([0-9xXa-fA-FuUlL]+)\s*$", text, re.M)
            if m:
                out[name] = int(m.group(1).rstrip("uUlL"), 0)
                found = True
                break
        if not found:
            raise Fail("macro %s not found in %s" %
                       (name, ", ".join(os.path.basename(p) for p in paths)))
    return out


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def read_macro_bodies(path, names):
    """Return {name: replacement text} for object-like macros in a header."""
    raw = open(path, encoding="utf-8").read()
    raw = re.sub(r"\\\r?\n", " ", raw)
    text = strip_comments(raw)
    out = {}
    for name in names:
        m = re.search(r"^\s*#define\s+" + re.escape(name) +
                      r"\s+(.+)$", text, re.M)
        if not m:
            raise Fail("macro %s not found in %s" %
                       (name, os.path.basename(path)))
        out[name] = m.group(1).strip()
    return out


def expand_macro_bodies(text, bodies):
    """Expand object-like byte-list macros (e.g. profile descriptor bytes)."""
    for _ in range(8):
        changed = False
        for name, body in sorted(bodies.items(), key=lambda kv: -len(kv[0])):
            new = re.sub(r"\b" + re.escape(name) + r"\b",
                         lambda _m, b=body: b, text)
            if new != text:
                text = new
                changed = True
        if not changed:
            break
    return text


def eval_token(tok, macros):
    """Evaluate one C initializer element (byte literal or masked macro)."""
    tok = tok.strip()
    if not tok:
        raise Fail("empty initializer token")
    if re.fullmatch(r"(0[xX][0-9a-fA-F]+|\d+)[uUlL]*", tok):
        return int(re.sub(r"[uUlL]+$", "", tok), 0)
    # Remove byte casts and mask the final value: all descriptor casts are
    # byte truncations of 16/32-bit macro fields or expressions.
    expr = re.sub(r"\(\s*uint8_t\s*\)", "", tok)
    for name, val in sorted(macros.items(), key=lambda kv: -len(kv[0])):
        expr = re.sub(r"\b" + re.escape(name) + r"\b", str(val), expr)
    expr = re.sub(r"\b(0[xX][0-9a-fA-F]+|\d+)[uUlL]+\b", r"\1", expr)
    if not re.fullmatch(r"[0-9xXa-fA-F\s()+\-*/%&|<>^~]+", expr):
        raise Fail("unsupported characters in initializer token %r" % tok)
    try:
        val = eval(expr, {"__builtins__": {}}, {})
    except Exception as exc:
        raise Fail("cannot evaluate initializer token %r (%s)" % (tok, exc))
    if not isinstance(val, int):
        raise Fail("token %r did not evaluate to an integer" % tok)
    return val & 0xFF


def parse_arrays(text, macros):
    """Extract all 'desc_*' initializer arrays as lists of byte values."""
    text = strip_comments(text)
    arrays = {}
    pattern = (r"static\s+const\s+uint8_t\s+(?:PROGMEM\s+)?(desc_\w+)\s*"
               r"\[([^\]]*)\]\s*(?:PROGMEM\s*)?=\s*\{(.*?)\};")
    for m in re.finditer(pattern, text, re.S):
        name, dim, body = m.group(1), m.group(2).strip(), m.group(3)
        tokens = [t.strip() for t in body.split(",") if t.strip()]
        vals = [eval_token(tok, macros) for tok in tokens]
        if dim:
            if re.fullmatch(r"(0[xX][0-9a-fA-F]+|\d+)[uUlL]*", dim):
                dim_val = int(dim.rstrip("uUlL"), 0)
            elif dim in macros:
                dim_val = macros[dim]
            else:
                raise Fail("%s: unknown array size expression %r" % (name, dim))
            if len(vals) != dim_val:
                raise Fail("%s: declared [%d] but has %d initializers"
                           % (name, dim_val, len(vals)))
        arrays[name] = vals
    return arrays


def u16(bytes_, off):
    return bytes_[off] | (bytes_[off + 1] << 8)


def check_device(d, fw, string_count):
    if len(d) != 18:
        raise Fail("device descriptor length %d != 18" % len(d))
    if d[0] != 18 or d[1] != 0x01:
        raise Fail("device descriptor bLength/bDescriptorType wrong")
    if u16(d, 2) != 0x0200:
        raise Fail("device bcdUSB is not 2.00")
    if d[4] != 0x02 or d[5] != 0x00 or d[6] != 0x00:
        raise Fail("device class/subclass/protocol are not CDC (0x02/0/0)")
    if d[7] not in (8, 16, 32, 64):
        raise Fail("device bMaxPacketSize0 %d invalid" % d[7])
    if (u16(d, 8) != fw["MSP430PROG_USB_VID"] or
            u16(d, 10) != fw["MSP430PROG_USB_PID"]):
        raise Fail("device VID:PID does not match fw_config.h macros")
    if u16(d, 8) != 0x2341 or u16(d, 10) != 0x0042:
        raise Fail("default VID:PID is not 0x2341:0x0042 (Mega 2560)")
    if u16(d, 12) != fw["MSP430PROG_USB_BCD_DEVICE"]:
        raise Fail("device bcdDevice 0x%04X != MSP430PROG_USB_BCD_DEVICE 0x%04X"
                   % (u16(d, 12), fw["MSP430PROG_USB_BCD_DEVICE"] & 0xFFFF))
    if u16(d, 12) != 0x0100:
        raise Fail("default bcdDevice is not 0x0100 (C07 compatibility)")
    # iManufacturer/iProduct must name existing non-zero strings; the serial
    # index must stay 0 (C01: no serial string) and there is one configuration.
    if (d[14] < 1 or d[15] < 1 or d[14] >= string_count or
            d[15] >= string_count or d[16] != 0 or d[17] != 1):
        raise Fail("device string indices / bNumConfigurations wrong "
                   "(iSerialNumber must be 0: no serial string, C01)")
    return d[7]


def check_config(c, interface_protocol=0x01):
    if len(c) != 67:
        raise Fail("configuration descriptor length %d != 67" % len(c))
    if c[0] != 9 or c[1] != 0x02:
        raise Fail("configuration descriptor header wrong")
    if u16(c, 2) != len(c):
        raise Fail("wTotalLength %d != actual length %d" % (u16(c, 2), len(c)))
    if c[4] != 2 or c[5] != 1 or c[6] != 0 or c[7] != 0x80 or c[8] != 100:
        raise Fail("configuration fields wrong (bNumInterfaces/value/attrs/power)")
    off = 0
    interfaces = 0
    endpoints = {}
    funcs = 0
    intervals = {0x81: (0x03, 16, 16), 0x02: (0x02, 64, 0), 0x83: (0x02, 64, 0)}
    while off < len(c):
        blen = c[off]
        if off + 1 >= len(c):
            raise Fail("truncated descriptor at offset %d" % off)
        btype = c[off + 1]
        if blen < 2 or off + blen > len(c):
            raise Fail("bad sub-descriptor at offset %d (bLength %d)" % (off, blen))
        if btype == 0x04:
            interfaces += 1
            if blen != 9:
                raise Fail("interface descriptor length %d != 9" % blen)
            if c[off + 5] == 0x02:
                if (c[off + 6], c[off + 7], c[off + 3]) != (
                        0x02, interface_protocol, 0):
                    raise Fail("interface 0 is not CDC ACM alt 0 "
                               "(subclass 2, protocol 0x%02X)" %
                               interface_protocol)
                if c[off + 4] != 1:
                    raise Fail("interface 0 must have 1 endpoint")
            elif c[off + 5] == 0x0A:
                if c[off + 4] != 2:
                    raise Fail("interface 1 must have 2 endpoints")
            else:
                raise Fail("unexpected interface class 0x%02X" % c[off + 5])
        elif btype == 0x05:
            addr = c[off + 2]
            attr = c[off + 3]
            mps = u16(c, off + 4)
            if addr not in intervals:
                raise Fail("unexpected endpoint address 0x%02X" % addr)
            exp_attr, exp_mps, exp_int = intervals[addr]
            if blen != 7 or attr != exp_attr or mps != exp_mps:
                raise Fail("endpoint 0x%02X attr/mps mismatch" % addr)
            if c[off + 6] != exp_int:
                raise Fail("endpoint 0x%02X bInterval mismatch" % addr)
            endpoints[addr] = mps
        elif btype == 0x24:
            funcs += 1
        elif btype == 0x02 and off != 0:
            raise Fail("unexpected nested configuration descriptor")
        off += blen
    if off != len(c):
        raise Fail("descriptor walk ended at %d, expected %d" % (off, len(c)))
    if interfaces != 2:
        raise Fail("expected 2 interfaces, found %d" % interfaces)
    if funcs != 4:
        raise Fail("expected 4 CDC functional descriptors, found %d" % funcs)
    if set(endpoints) != {0x81, 0x02, 0x83}:
        raise Fail("endpoint set is not {0x81, 0x02, 0x83}")
    return endpoints


def check_string(s, expected, langid=0x0409):
    if len(s) < 4 or s[0] != len(s) or s[1] != 0x03 or (len(s) % 2) != 0:
        raise Fail("string descriptor framing error")
    if expected is None:
        if len(s) != 4 or u16(s, 2) != langid:
            raise Fail("string 0 is not LANGID 0x%04X" % langid)
        return
    chars = []
    for i in range(2, len(s), 2):
        if s[i + 1] != 0:
            raise Fail("string has non-ASCII UTF-16 code unit")
        chars.append(chr(s[i]))
    if "".join(chars) != expected:
        raise Fail("string text %r != %r" % ("".join(chars), expected))


def parse_profile_strings(path, macros):
    """Return (chars, descs) for a firmware profiles/<name>.h identity header.

    Verifies each identity macro is #ifndef-guarded (so the profile is safe to
    force-include before board_profile.h) and that the UTF-16LE descriptor
    byte lists match the declared character counts and expected text.
    """
    if not os.path.isfile(path):
        raise Fail("missing USB identity profile %s" % path)
    raw = open(path, encoding="utf-8").read()
    joined = strip_comments(re.sub(r"\\\r?\n", " ", raw))
    names = (
        "MSP430PROG_USB_MANUFACTURER_CHARS",
        "MSP430PROG_USB_MANUFACTURER_DESC",
        "MSP430PROG_USB_PRODUCT_CHARS",
        "MSP430PROG_USB_PRODUCT_DESC",
    )
    for name in names:
        if not re.search(r"^[ \t]*#ifndef[ \t]+" + re.escape(name) +
                         r"[ \t]*$", joined, re.M):
            raise Fail("%s: macro %s is not #ifndef-guarded"
                       % (os.path.basename(path), name))
    chars = read_defines(path, names[:1] + names[2:3])
    bodies = read_macro_bodies(path, (names[1], names[3]))
    token_macros = dict(macros)
    token_macros.update(chars)
    descs = {}
    for key, name in (("manufacturer", names[1]), ("product", names[3])):
        tokens = [t.strip() for t in bodies[name].split(",") if t.strip()]
        descs[key] = [eval_token(tok, token_macros) for tok in tokens]
    return chars, descs


def main():
    try:
        fw = read_defines([BOARD_PROFILE_H, FW_CONFIG_H, DESCRIPTORS_H], [
            "MSP430PROG_USB_VID", "MSP430PROG_USB_PID",
            "MSP430PROG_USB_BCD_DEVICE", "MSP430PROG_USB_LANGID",
            "MSP430PROG_USB_INTERFACE_PROTOCOL",
            "MSP430PROG_USB_MANUFACTURER_CHARS",
            "MSP430PROG_USB_PRODUCT_CHARS",
            "USB_CDC_EP0_MPS", "USB_CDC_NOTIFY_MPS", "USB_CDC_BULK_MPS",
            "USB_CDC_EP0_BANKS", "USB_CDC_NOTIFY_BANKS",
            "USB_CDC_BULK_OUT_BANKS", "USB_CDC_BULK_IN_BANKS",
            "MSP430PROG_USB_DPRAM_BYTES",
        ])
        dh = read_defines(DESCRIPTORS_H, [
            "USB_DESC_DEVICE_LEN", "USB_DESC_CONFIG_LEN", "USB_DESC_STRING_COUNT",
        ])
        macros = dict(fw)
        macros.update(dh)
        # descriptors.h aliases USB_DESC_LANGID to the board-profile LANGID.
        macros["USB_DESC_LANGID"] = fw["MSP430PROG_USB_LANGID"]
        desc_raw = open(DESCRIPTORS_C, encoding="utf-8").read()
        # Resolve board-profile byte-list macros (manufacturer/product string
        # descriptors) before parsing descriptors.c initializer arrays.
        profile_bodies = read_macro_bodies(BOARD_PROFILE_H, [
            "MSP430PROG_USB_MANUFACTURER_DESC",
            "MSP430PROG_USB_PRODUCT_DESC",
        ])
        arrays = parse_arrays(expand_macro_bodies(desc_raw, profile_bodies),
                              macros)
        expected_arrays = {"desc_device", "desc_config", "desc_string_0",
                           "desc_string_1", "desc_string_2"}
        if set(arrays) != expected_arrays:
            raise Fail("descriptor arrays in descriptors.c are %s, expected %s"
                       % (sorted(arrays), sorted(expected_arrays)))
        if "MSP430Prog-0001" in strip_comments(desc_raw):
            raise Fail("fixed serial string 'MSP430Prog-0001' still present in "
                       "descriptor code (C01: iSerialNumber=0, no serial)")
        if dh["USB_DESC_STRING_COUNT"] != 3:
            raise Fail("USB_DESC_STRING_COUNT %d != 3 (no serial string)"
                       % dh["USB_DESC_STRING_COUNT"])
        if fw["MSP430PROG_USB_LANGID"] != 0x0409:
            raise Fail("default LANGID is not 0x0409")
        if fw["MSP430PROG_USB_INTERFACE_PROTOCOL"] != 0x01:
            raise Fail("default interface protocol is not 0x01")
        ep0_mps = check_device(arrays["desc_device"], fw,
                               dh["USB_DESC_STRING_COUNT"])
        endpoints = check_config(arrays["desc_config"],
                                 fw["MSP430PROG_USB_INTERFACE_PROTOCOL"])
        check_string(arrays["desc_string_0"], None, fw["MSP430PROG_USB_LANGID"])
        check_string(arrays["desc_string_1"], DEFAULT_MANUFACTURER)
        check_string(arrays["desc_string_2"], DEFAULT_PRODUCT)
        if len(arrays["desc_string_1"]) != (
                2 + 2 * fw["MSP430PROG_USB_MANUFACTURER_CHARS"]):
            raise Fail("manufacturer string bytes do not match character count")
        if len(arrays["desc_string_2"]) != (
                2 + 2 * fw["MSP430PROG_USB_PRODUCT_CHARS"]):
            raise Fail("product string bytes do not match character count")
        if fw["MSP430PROG_USB_MANUFACTURER_CHARS"] != 10 or \
                fw["MSP430PROG_USB_PRODUCT_CHARS"] != 21:
            raise Fail("default string character counts changed from 10/21")
        # Build-time USB identity profiles: same 10/21 char descriptor sizes
        # as the neutral default, with consistent UTF-16LE bytes.
        for profile_name, mfr, product in PROFILE_IDENTITIES:
            pchars, pdescs = parse_profile_strings(
                os.path.join(PROFILES_DIR, profile_name + ".h"), macros)
            if pchars["MSP430PROG_USB_MANUFACTURER_CHARS"] != len(mfr):
                raise Fail("%s profile manufacturer character count != %d"
                           % (profile_name, len(mfr)))
            if pchars["MSP430PROG_USB_PRODUCT_CHARS"] != len(product):
                raise Fail("%s profile product character count != %d"
                           % (profile_name, len(product)))
            if len(pdescs["manufacturer"]) != 22 or \
                    len(pdescs["product"]) != 44:
                raise Fail("%s profile descriptor sizes are not 22/44 bytes"
                           % profile_name)
            check_string(pdescs["manufacturer"], mfr)
            check_string(pdescs["product"], product)
            if len(pdescs["manufacturer"]) != (
                    2 + 2 * pchars["MSP430PROG_USB_MANUFACTURER_CHARS"]):
                raise Fail("%s profile manufacturer bytes != character count"
                           % profile_name)
            if len(pdescs["product"]) != (
                    2 + 2 * pchars["MSP430PROG_USB_PRODUCT_CHARS"]):
                raise Fail("%s profile product bytes != character count"
                           % profile_name)
        for bank_name in ("USB_CDC_EP0_BANKS", "USB_CDC_NOTIFY_BANKS",
                          "USB_CDC_BULK_OUT_BANKS", "USB_CDC_BULK_IN_BANKS"):
            if fw[bank_name] not in (1, 2):
                raise Fail("%s must be 1 or 2 (got %d)"
                           % (bank_name, fw[bank_name]))
        dpram_limit = fw["MSP430PROG_USB_DPRAM_BYTES"]
        if dpram_limit > 176:
            raise Fail("MSP430PROG_USB_DPRAM_BYTES %d exceeds ATmega16U2 "
                       "176 bytes" % dpram_limit)
        # C18: apply EPBK bank multipliers, matching fw_config.h's
        # MSP430PROG_USB_DPRAM_BUDGET compile-time guard.
        dpram = (ep0_mps * fw["USB_CDC_EP0_BANKS"] +
                 endpoints[0x81] * fw["USB_CDC_NOTIFY_BANKS"] +
                 endpoints[0x02] * fw["USB_CDC_BULK_OUT_BANKS"] +
                 endpoints[0x83] * fw["USB_CDC_BULK_IN_BANKS"])
        if dpram > dpram_limit:
            raise Fail("endpoint DPRAM use %d (bank-aware) exceeds %d bytes"
                       % (dpram, dpram_limit))
        if ep0_mps != fw["USB_CDC_EP0_MPS"]:
            raise Fail("device bMaxPacketSize0 (%d) != USB_CDC_EP0_MPS (%d)"
                       % (ep0_mps, fw["USB_CDC_EP0_MPS"]))
        if endpoints[0x81] != fw["USB_CDC_NOTIFY_MPS"]:
            raise Fail("EP1 wMaxPacketSize != USB_CDC_NOTIFY_MPS")
        if endpoints[0x02] != fw["USB_CDC_BULK_MPS"] or endpoints[0x83] != fw["USB_CDC_BULK_MPS"]:
            raise Fail("bulk wMaxPacketSize != USB_CDC_BULK_MPS")
        print("descriptor static check: OK (device 18 bytes, config 67 bytes, "
              "2 interfaces, 3 strings, no serial, DPRAM %d/%d bytes)"
              % (dpram, dpram_limit))
        return 0
    except Fail as exc:
        print("descriptor static check: FAIL: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
