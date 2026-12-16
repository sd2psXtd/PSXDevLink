#!/usr/bin/env python3
"""check_isa.py ELF...: fail if a function is not safe on the PS1's R3000A:

* instructions MIPS I does not implement, e.g. the `teq` divide trap that
  clang emits unless -mno-check-zero-division is given;
* load delay hazards: the R3000A has no load interlock, so the instruction
  right after a load still sees the old register value. Clang 19 calls its
  MIPS I support experimental and does emit such sequences.

Only bytes inside STT_FUNC symbols are decoded, so data and linker padding
cannot cause false alarms. COP2 (GTE) and COP0 instructions such as rfe are
valid on the PS1."""
import struct
import sys

SPECIAL_BAD = {0x0A: "movz", 0x0B: "movn", 0x0F: "sync", 0x14: "dsllv", 0x30: "tge", 0x31: "tgeu",
               0x32: "tlt", 0x33: "tltu", 0x34: "teq", 0x36: "tne"}
REGIMM_BAD = {0x02: "bltzl", 0x03: "bgezl", 0x08: "tgei", 0x09: "tgeiu", 0x0A: "tlti",
              0x0B: "tltiu", 0x0C: "teqi", 0x0E: "tnei", 0x12: "bltzall", 0x13: "bgezall"}
OPCODE_BAD = {0x14: "beql", 0x15: "bnel", 0x16: "blezl", 0x17: "bgtzl", 0x1C: "special2",
              0x1F: "special3", 0x30: "ll", 0x38: "sc", 0x31: "lwc1", 0x39: "swc1",
              0x35: "ldc1", 0x3D: "sdc1", 0x11: "cop1"}


LOADS = {0x20, 0x21, 0x23, 0x24, 0x25, 0x22, 0x26}   # lb lh lw lbu lhu lwl lwr


def sources(word):
    """Registers an instruction reads (enough for hazard detection)."""
    op, rs, rt, funct = word >> 26, (word >> 21) & 31, (word >> 16) & 31, word & 0x3F
    if word == 0:
        return set()
    if op == 0:
        if funct in (0x00, 0x02, 0x03):              # sll srl sra (shamt)
            return {rt}
        if funct in (0x10, 0x12, 0x0C, 0x0D):        # mfhi mflo syscall break
            return set()
        if funct in (0x08, 0x09, 0x11, 0x13):        # jr jalr mthi mtlo
            return {rs}
        return {rs, rt}
    if op == 1 or op in (0x06, 0x07):                # regimm, blez, bgtz
        return {rs}
    if op in (0x02, 0x03, 0x0F):                     # j jal lui
        return set()
    if op in (0x04, 0x05) or op in (0x28, 0x29, 0x2A, 0x2B, 0x2E):   # beq bne, stores
        return {rs, rt}
    if op in (0x22, 0x26):                           # lwl lwr merge into rt
        return {rs, rt}
    if op in (0x10, 0x12):                           # cop0/cop2 moves: mtc reads rt
        return {rt} if rs in (0x04, 0x06) else set()
    if op in (0x32, 0x3A):                           # lwc2 swc2
        return {rs}
    return {rs}                                      # remaining I-type ALU ops


def check(path):
    elf = open(path, "rb").read()
    shoff = struct.unpack_from("<I", elf, 32)[0]
    shentsize, shnum = struct.unpack_from("<HH", elf, 46)
    sections = [struct.unpack_from("<10I", elf, shoff + i * shentsize) for i in range(shnum)]
    bad = []
    count = 0
    for sec in sections:
        if sec[1] != 2:                                   # SHT_SYMTAB
            continue
        strtab = sections[sec[6]]
        for i in range(sec[5] // 16):
            name_off, value, size, info, _, shndx = struct.unpack_from("<IIIBBH", elf, sec[4] + i * 16)
            if info & 0xF != 2 or not size or shndx >= len(sections):   # STT_FUNC
                continue
            target = sections[shndx]
            start = target[4] + (value - target[3])
            name = elf[strtab[4] + name_off:elf.index(b"\0", strtab[4] + name_off)].decode()
            previous = before = None
            for off in range(0, size - size % 4, 4):
                word = struct.unpack_from("<I", elf, start + off)[0]
                count += 1
                # A load in the delay slot of j/jal/jr/jalr is not followed by
                # the next word: execution continues at the jump target.
                jumped = before is not None and (before >> 26 in (0x02, 0x03) or (
                    before >> 26 == 0 and before & 0x3F in (0x08, 0x09)))
                if previous is not None and previous >> 26 in LOADS and not jumped:
                    loaded = (previous >> 16) & 31
                    pair = {previous >> 26, word >> 26} == {0x22, 0x26}
                    if loaded and loaded in sources(word) and not pair:
                        bad.append(f"{path}: {name}+0x{off:x} 0x{word:08x} uses ${loaded} "
                                   f"in the load delay slot")
                before, previous = previous, word
                op = word >> 26
                what = OPCODE_BAD.get(op)
                if op == 0:
                    what = SPECIAL_BAD.get(word & 0x3F)
                elif op == 1:
                    what = REGIMM_BAD.get((word >> 16) & 0x1F)
                if what:
                    bad.append(f"{path}: {name}+0x{off:x} 0x{word:08x} {what}")
    for line in bad:
        print(line)
    print(f"{path}: {count} instructions checked, {len(bad)} problems")
    return not bad


if __name__ == "__main__":
    sys.exit(0 if all([check(p) for p in sys.argv[1:]]) else 1)
