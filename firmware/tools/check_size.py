#!/usr/bin/env python3
"""Check ATmega16U2 firmware size against the Mega 2560 budget.

Part of MSP430Prog, GPL-3.0-or-later.

Flash: the top 4 KiB (0x3000-0x3FFF) holds the stock Atmel DFU bootloader,
so the application must stay at or below 12288 bytes of the 16384 available.
RAM:   the ATmega16U2 has 512 bytes of SRAM.  Static data (.data + .bss)
       must leave room for the stack; the limit here is 400 bytes.
"""
import re
import subprocess
import sys

FLASH_LIMIT = 12288
RAM_LIMIT = 400
FLASH_TOTAL = 16384
RAM_TOTAL = 512


def main():
    if len(sys.argv) != 3:
        print("usage: check_size.py <avr-size> <elf>", file=sys.stderr)
        return 2
    size_tool, elf = sys.argv[1], sys.argv[2]
    out = subprocess.run(
        [size_tool, "--format=avr", "--mcu=atmega16u2", elf],
        capture_output=True, text=True, check=True).stdout
    prog = re.search(r"Program:\s+(\d+) bytes", out)
    data = re.search(r"Data:\s+(\d+) bytes", out)
    if not prog or not data:
        print(out, file=sys.stderr)
        print("could not parse avr-size output", file=sys.stderr)
        return 2
    flash = int(prog.group(1))
    ram = int(data.group(1))
    print("ATmega16U2 firmware size: flash %d/%d bytes (application limit %d), "
          "static RAM %d/%d bytes (limit %d, stack headroom %d)"
          % (flash, FLASH_TOTAL, FLASH_LIMIT, ram, RAM_TOTAL, RAM_LIMIT,
             RAM_TOTAL - ram))
    if flash > FLASH_LIMIT:
        print("ERROR: firmware overlaps the 4 KiB DFU bootloader region "
              "(flash %d > %d)" % (flash, FLASH_LIMIT), file=sys.stderr)
        return 1
    if ram > RAM_LIMIT:
        print("ERROR: static RAM %d exceeds limit %d" % (ram, RAM_LIMIT),
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
