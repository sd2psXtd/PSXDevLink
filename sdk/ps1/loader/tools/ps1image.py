#!/usr/bin/env python3
"""Turn linked ELF images into PS1 artefacts.

  ps1image.py exe ELF OUT.exe --stack ADDR   PS-X EXE (2 KiB header, sector padded)
  ps1image.py bin ELF OUT.bin                raw load image (cartridge payload)
  ps1image.py rom ELF OUT.rom                checked DEV0 image padded to 128 KiB

Every ELF must have exactly one PT_LOAD segment (see ld/*.ld).
"""
import argparse
import pathlib
import struct
import sys

SECTOR = 0x800
ROM_BASE, ROM_SIZE = 0x1F000000, 128 * 1024
LICENSE = b"Licensed by Sony Computer Entertainment Inc."


def elf_image(path):
    elf = pathlib.Path(path).read_bytes()
    if elf[:7] != b"\x7fELF\x01\x01\x01":
        sys.exit(f"{path}: not a little-endian ELF32 file")
    kind, machine, _, entry, phoff = struct.unpack_from("<HHIII", elf, 16)
    phentsize, phnum = struct.unpack_from("<HH", elf, 42)
    if kind != 2 or machine != 8 or phentsize != 32:
        sys.exit(f"{path}: not a fixed-address MIPS executable")
    loads = [h for h in (struct.unpack_from("<8I", elf, phoff + i * phentsize) for i in range(phnum))
             if h[0] == 1]
    if len(loads) != 1:
        sys.exit(f"{path}: expected one PT_LOAD segment, found {len(loads)}")
    _, offset, base, physical, file_size, memory_size, flags, _ = loads[0]
    if (base != physical or offset + file_size > len(elf) or file_size > memory_size
            or memory_size > 0x200000 or not base <= entry < base + file_size
            or not flags & 1 or (base | entry) & 3):
        sys.exit(f"{path}: invalid load segment")
    return base, entry, elf[offset:offset + file_size]


def cmd_exe(a):
    base, entry, image = elf_image(a.elf)
    image += bytes(-len(image) % SECTOR)
    stack = int(a.stack, 0)
    if base < 0x80010000 or base + len(image) + 4096 > stack or stack > 0x80200000:
        sys.exit(f"{a.elf}: image does not fit below its stack 0x{stack:08x}")
    header = bytearray(SECTOR)
    header[:8] = b"PS-X EXE"
    struct.pack_into("<9I", header, 0x10, entry, 0, base, len(image), 0, 0, 0, 0, stack)
    pathlib.Path(a.out).write_bytes(header + image)


def cmd_bin(a):
    _, _, image = elf_image(a.elf)
    pathlib.Path(a.out).write_bytes(image + bytes(-len(image) % 4))


def cmd_rom(a):
    base, entry, raw = elf_image(a.elf)
    if base != ROM_BASE or entry != ROM_BASE + 0x100 or len(raw) > ROM_SIZE:
        sys.exit(f"{a.elf}: does not fit the DEV0 expansion layout")
    if struct.unpack_from("<I", raw, 0x80)[0] != entry:
        sys.exit(f"{a.elf}: pre-boot vector does not point at the entry")
    if raw[0x84:0x100].split(b"\0", 1)[0] != LICENSE:
        sys.exit(f"{a.elf}: missing pre-boot licence string")
    if raw[0:4] != bytes(4):
        sys.exit(f"{a.elf}: unexpected post-boot vector")
    pathlib.Path(a.out).write_bytes(raw.ljust(ROM_SIZE, b"\xff"))
    print(f"{a.out}: {len(raw)} of {ROM_SIZE} bytes used")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("exe"); s.add_argument("elf"); s.add_argument("out")
    s.add_argument("--stack", required=True); s.set_defaults(fn=cmd_exe)
    s = sub.add_parser("bin"); s.add_argument("elf"); s.add_argument("out"); s.set_defaults(fn=cmd_bin)
    s = sub.add_parser("rom"); s.add_argument("elf"); s.add_argument("out"); s.set_defaults(fn=cmd_rom)
    a = p.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
