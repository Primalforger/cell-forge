"""Generate the small PPU homebrew test fixture tests/ppu/data/homebrew.elf.

A minimal big-endian ELF64/EM_PPC64 image. The program computes 6*7 = 42 in
registers and exits via `sys_process_exit` (LV2 syscall 3) with 42 as the
process status; the kernel-driven boot path terminates the process there.
Used by the PPU loader tests and the emulator boot test.
"""

import struct
import sys

MAGIC = b"\x7fELF"
CLASS64, DATA_BE, VER_CURRENT = 2, 2, 1
ET_EXEC, EM_PPC64 = 2, 21
PT_LOAD = 1
PF_RX = 0x5

# Program (big-endian PPC64 at vaddr 0x100):
#   0x100: li r3, 6         (addi r3, r0, 6)
#   0x104: li r4, 7         (addi r4, r0, 7)
#   0x108: mullw r3, r4, r3 (r3 = 6*7 = 42)  exit status
#   0x10c: li r11, 3        (addi r11, r0, 3) sys_process_exit id
#   0x110: sc                                   kernel terminates the process
def D_FORM(prim, rt, ra, imm16):
    return (prim << 26) | ((rt & 0x1F) << 21) | ((ra & 0x1F) << 16) | (imm16 & 0xFFFF)


def X_FORM(xo, rt, ra, rb):
    return (31 << 26) | ((rt & 0x1F) << 21) | ((ra & 0x1F) << 16) | ((rb & 0x1F) << 11) | ((xo & 0x3FF) << 1)


ADDI = 14
SC = (17 << 26)
MULLW_XO = 0x0EB

CODE = "".join(
    "%08X" % w for w in (
        D_FORM(ADDI, 3, 0, 6),   # li r3, 6
        D_FORM(ADDI, 4, 0, 7),   # li r4, 7
        X_FORM(MULLW_XO, 3, 4, 3),  # mullw r3, r4, r3 -> 42
        D_FORM(ADDI, 11, 0, 3),  # li r11, 3 (sys_process_exit)
        SC,                      # sc
    )
)
CODE = bytes.fromhex(CODE)
assert len(CODE) == 20

ENTRY = 0x100
VADDR = 0x100
FILESZ = MEMSZ = len(CODE)
PH_OFF = 64
CODE_OFF = PH_OFF + 56
FLAGS = PF_RX

ident = MAGIC + bytes([CLASS64, DATA_BE, VER_CURRENT]) + bytes(9)

ehdr = struct.pack(
    ">16sHHIQQQIHHHHHH",
    ident,
    ET_EXEC,      # e_type
    EM_PPC64,     # e_machine
    1,            # e_version
    ENTRY,        # e_entry
    64,           # e_phoff
    0,            # e_shoff
    0,            # e_flags
    64,           # e_ehsize
    56,           # e_phentsize
    1,            # e_phnum
    64,           # e_shentsize
    0,            # e_shnum
    0,            # e_shstrndx
)

phdr = struct.pack(
    ">IIQQQQQQ",
    PT_LOAD,  # p_type
    FLAGS,    # p_flags
    CODE_OFF, # p_offset
    VADDR,    # p_vaddr
    VADDR,    # p_paddr
    FILESZ,   # p_filesz
    MEMSZ,    # p_memsz
    4,        # p_align
)

assert len(ehdr) == 64 and len(phdr) == 56
image = ehdr + phdr + CODE

out = sys.argv[1] if len(sys.argv) > 1 else "tests/ppu/data/homebrew.elf"
with open(out, "wb") as f:
    f.write(image)
print(f"wrote {out} ({len(image)} bytes, entry 0x{ENTRY:x})")