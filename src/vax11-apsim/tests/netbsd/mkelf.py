#!/usr/bin/env python3
# Wrap the .text of a vax11-as a.out into a minimal static ELF32-VAX EXEC,
# mimicking a NetBSD/vax binary: one R+E PT_LOAD covering [ELF headers | text]
# mapped at BASE, e_entry at the code minus the 2-byte entry-mask slot the
# kernel skips (start = e_entry + 2, like NetBSD setregs; nb1.s pads with nops;
# since our test program has none).  The program must be position-independent
# (our nb1.s builds its string on the stack), so no relocation is needed.
import struct, sys

aout, out = sys.argv[1], sys.argv[2]
BASE = 0x10000                                  # like real NetBSD/vax

b = open(aout, "rb").read()
magic, text, data, bss, syms, entry = struct.unpack_from("<IIIIII", b, 0)
assert magic == 0o407, "expected OMAGIC a.out, got 0%o" % magic
toff = 32
code = b[toff:toff + text]                      # the assembled .text bytes

EHSIZE, PHENT = 52, 32
code_off = EHSIZE + PHENT                        # text right after the two headers
e_entry = BASE + code_off + entry                # entry field is 0 (_main at text base)
filesz = code_off + len(code)

ehdr = b"\x7fELF" + bytes([1,1,1,0]) + b"\x00"*8 # e_ident: ELF32, LSB, v1, SYSV
ehdr += struct.pack("<HHI", 2, 75, 1)            # e_type=EXEC, e_machine=EM_VAX, e_version
ehdr += struct.pack("<III", e_entry, EHSIZE, 0)  # e_entry, e_phoff, e_shoff
ehdr += struct.pack("<I", 0)                      # e_flags
ehdr += struct.pack("<HHHHHH", EHSIZE, PHENT, 1, 0, 0, 0)  # sizes/counts; 1 phdr

# PT_LOAD: type, offset, vaddr, paddr, filesz, memsz, flags(R+E=5), align
phdr = struct.pack("<IIIIIIII", 1, 0, BASE, BASE, filesz, filesz, 5, 0x1000)

open(out, "wb").write(ehdr + phdr + code)
print("wrote %s: BASE=0x%x entry=0x%x textbytes=%d" % (out, BASE, e_entry, len(code)))
