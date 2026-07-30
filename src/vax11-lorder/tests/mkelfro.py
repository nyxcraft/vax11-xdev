#!/usr/bin/env python3
# Build two minimal ELF32-VAX relocatable objects for the lorder suite, because
# this toolchain's own ELF output has no read-only-data section (it is built
# from the a.out text/data/bss model), so an R symbol -- a global in .rodata --
# can only be hand-made.  def.o defines `foo' in a read-only allocated section
# (nm reads it as R); ref.o references `foo' (U) and defines `bar' in .text (T).
# NetBSD's lorder counts an R definition; classic BSD's, matching only T and D,
# would miss the dependency, which is exactly what the ELF test checks.
import struct, sys


def le32(v): return struct.pack('<I', v & 0xffffffff)
def le16(v): return struct.pack('<H', v & 0xffff)


def build(symbols, path):
    # symbols: (name, kind), kind 'R' rodata def, 'T' text def, 'U' undefined
    text, rodata = b'\x00\x00', b'\x01\x02\x03\x04'
    strtab, stroff = b'\x00', {}
    for nm, _ in symbols:
        stroff[nm] = len(strtab)
        strtab += nm.encode() + b'\x00'

    TEXT, ROD, GLOBAL = 1, 2, 1
    syms = b'\x00' * 16  # index 0: the null (local) symbol
    for nm, k in symbols:
        if k == 'R':
            shndx, info = ROD, (GLOBAL << 4) | 1     # STT_OBJECT
        elif k == 'T':
            shndx, info = TEXT, (GLOBAL << 4) | 2    # STT_FUNC
        else:
            shndx, info = 0, (GLOBAL << 4) | 0       # SHN_UNDEF, STT_NOTYPE
        syms += le32(stroff[nm]) + le32(0) + le32(0) + bytes([info, 0]) + le16(shndx)

    shstr, so = b'\x00', {'': 0}
    for s in ('.text', '.rodata', '.symtab', '.strtab', '.shstrtab'):
        so[s] = len(shstr)
        shstr += s.encode() + b'\x00'

    off = 52
    def place(x):
        nonlocal off
        o = off
        off += len(x)
        return o
    to, ro, syo, sto, sso = (place(text), place(rodata), place(syms),
                             place(strtab), place(shstr))
    shoff = off

    # (name, type, flags, addr, offset, size, link, info, align, entsize)
    sh = [(0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
          (so['.text'], 1, 2 | 4, 0, to, len(text), 0, 0, 1, 0),   # ALLOC|EXEC
          (so['.rodata'], 1, 2, 0, ro, len(rodata), 0, 0, 1, 0),   # ALLOC (read-only)
          (so['.symtab'], 2, 0, 0, syo, len(syms), 4, 1, 4, 16),   # link=strtab, info=1st global
          (so['.strtab'], 3, 0, 0, sto, len(strtab), 0, 0, 1, 0),
          (so['.shstrtab'], 3, 0, 0, sso, len(shstr), 0, 0, 1, 0)]
    shdrs = b''.join(b''.join(le32(x) for x in row) for row in sh)

    eh = bytearray(52)
    eh[0:4] = b'\x7fELF'
    eh[4], eh[5], eh[6] = 1, 1, 1                 # ELFCLASS32, LSB, EV_CURRENT
    eh[16:18] = le16(1)                            # ET_REL
    eh[18:20] = le16(75)                           # EM_VAX
    eh[20:24] = le32(1)
    eh[32:36] = le32(shoff)
    eh[40:42] = le16(52)                           # e_ehsize
    eh[46:48] = le16(40)                           # e_shentsize
    eh[48:50] = le16(6)                            # e_shnum
    eh[50:52] = le16(5)                            # e_shstrndx
    open(path, 'wb').write(bytes(eh) + text + rodata + syms + strtab + shstr + shdrs)


build([('foo', 'R')], sys.argv[1])
build([('foo', 'U'), ('bar', 'T')], sys.argv[2])
