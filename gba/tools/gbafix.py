#!/usr/bin/env python3
"""Writes the GBA header complement checksum (0xBD) and pads the ROM.

    gbafix.py <rom.gba>

The Nintendo logo area (0x04-0x9F) is left empty: emulators started without
an official BIOS (mGBA's default) do not check it. For a real cartridge or a
BIOS boot, run devkitPro's gbafix on the ROM, which fills it in.
"""
import sys

path = sys.argv[1]
data = bytearray(open(path, "rb").read())
chk = (-(sum(data[0xA0:0xBD]) + 0x19)) & 0xFF
data[0xBD] = chk
while len(data) % 4:
    data.append(0)
open(path, "wb").write(data)
print(f"{path}: {len(data)} bytes, header checksum 0x{chk:02X}")
