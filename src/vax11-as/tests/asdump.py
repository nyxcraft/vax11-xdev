#!/usr/bin/env python3
"""Decode a VAX a.out produced by vax11-as into a stable, readable text form.

The golden files are diffs of THIS output rather than of raw object bytes, so a
regression names the field that moved -- "a_text 40 -> 44", "reloc 0x0c pcrel
long extern _foo" -- instead of showing a hexdump that shifted by two bytes.

Layout (src/common/a.out.h): 32-byte exec header, text, data, text relocs, data
relocs, symbol table, string table.  Symbols are the 12-byte on-disk nlist plus
a string table, or -- under --std=32v/bsd3, which set feat_symtab_inline -- a
16-byte entry carrying the name inline with no string table.  The two are told
apart by which one divides a_syms and yields sane strings, exactly as a reader
of these files has to.

Usage: asdump.py <a.out>
"""
import struct
import sys

OMAGIC, NMAGIC, ZMAGIC = 0o407, 0o410, 0o413
MAGICS = {OMAGIC: "OMAGIC", NMAGIC: "NMAGIC", ZMAGIC: "ZMAGIC"}

# nlist n_type: low bit is "external", the rest is the segment
NTYPE = {0x0: "UNDF", 0x2: "ABS", 0x4: "TEXT", 0x6: "DATA", 0x8: "BSS", 0x1F: "FN"}


def hexblock(b, base, indent="  "):
    """16 bytes per line, address-prefixed; runs of identical lines collapse."""
    out, prev, folded = [], None, False
    for off in range(0, len(b), 16):
        row = b[off:off + 16]
        text = " ".join("%02x" % c for c in row)
        if row == prev and off + 16 < len(b):
            if not folded:
                out.append(indent + "*")
                folded = True
            continue
        folded = False
        prev = row
        out.append("%s%04x  %-47s |%s|" % (
            indent, base + off, text,
            "".join(chr(c) if 32 <= c < 127 else "." for c in row)))
    return out


def sym_name(strtab, strx):
    if strx <= 0 or strx >= len(strtab):
        return "<bad strx %d>" % strx
    end = strtab.find(b"\0", strx)
    return strtab[strx:end if end >= 0 else len(strtab)].decode("latin-1")


def type_name(t):
    base = NTYPE.get(t & 0x1E, "?%02x" % (t & 0x1E))
    if t & 0xE0:                       # stab entries keep their raw type
        return "stab(0x%02x)" % t
    return base + ("|EXT" if t & 1 else "")


def decode_syms(blob, strtab):
    """Return (entry_size, [rendered, ...]).  Inline-name entries are 16 bytes
    with the name in the first 8; string-table entries are 12 with an index."""
    if not blob:
        return 12, []

    inline = len(blob) % 16 == 0 and (len(blob) % 12 != 0 or not strtab)
    size = 16 if inline else 12
    out = []
    for off in range(0, len(blob) - size + 1, size):
        e = blob[off:off + size]
        if inline:
            nm = e[0:8].split(b"\0")[0].decode("latin-1")
            t, o, d, v = struct.unpack("<BBhI", e[8:16])
        else:
            strx, t, o, d, v = struct.unpack("<iBBhI", e)
            nm = sym_name(strtab, strx)
        out.append("  %-24s %-12s other=%d desc=%d value=0x%08x" %
                   (nm, type_name(t), o, d, v))
    return size, out


def decode_relocs(blob, base_label):
    out = []
    for off in range(0, len(blob) - 7, 8):
        addr, word = struct.unpack("<iI", blob[off:off + 8])
        symnum = word & 0xFFFFFF
        pcrel = (word >> 24) & 1
        length = (word >> 25) & 3
        ext = (word >> 27) & 1
        out.append("  %s 0x%08x %-4s %-5s %-6s %s=%d" % (
            base_label, addr,
            ("byte", "word", "long", "quad")[length],
            "pcrel" if pcrel else "-",
            "extern" if ext else "local",
            "sym" if ext else "seg", symnum))
    return out


def main(path):
    with open(path, "rb") as f:
        b = f.read()

    print("file size %d" % len(b))
    if len(b) < 32:
        print("TRUNCATED: shorter than an exec header")
        return 0

    (magic, text, data, bss, syms, entry, trsize, drsize) = struct.unpack("<iIIIIIII", b[:32])
    print("exec header")
    print("  a_magic  0%o (%s)" % (magic, MAGICS.get(magic, "UNKNOWN")))
    for nm, v in (("a_text", text), ("a_data", data), ("a_bss", bss),
                  ("a_syms", syms), ("a_entry", entry),
                  ("a_trsize", trsize), ("a_drsize", drsize)):
        print("  %-8s %d" % (nm, v))

    off = 1024 if magic == ZMAGIC else 32
    seg = {}
    for nm, size in (("text", text), ("data", data),
                     ("trel", trsize), ("drel", drsize), ("syms", syms)):
        seg[nm] = b[off:off + size]
        off += size
    strtab = b[off:]

    # A short file means the header promised more than it wrote -- worth saying
    # loudly, since that is exactly what a size-accounting bug looks like.
    want = (1024 if magic == ZMAGIC else 32) + text + data + trsize + drsize + syms
    if len(b) < want:
        print("SHORT FILE: header accounts for %d bytes, file has %d" % (want, len(b)))

    for nm, label in (("text", "text"), ("data", "data")):
        print("%s segment (%d bytes)" % (label, len(seg[nm])))
        for line in hexblock(seg[nm], 0) or ["  <empty>"]:
            print(line)

    rel = decode_relocs(seg["trel"], "text") + decode_relocs(seg["drel"], "data")
    print("relocation (%d text + %d data records)" %
          (len(seg["trel"]) // 8, len(seg["drel"]) // 8))
    for line in rel or ["  <none>"]:
        print(line)

    size, rendered = decode_syms(seg["syms"], strtab)
    print("symbol table (%d bytes, %d-byte entries, %d symbols)" %
          (len(seg["syms"]), size, len(rendered)))
    for line in rendered or ["  <none>"]:
        print(line)

    print("string table (%d bytes)" % len(strtab))
    if strtab:
        names = [s.decode("latin-1") for s in strtab[4:].split(b"\0") if s]
        print("  " + " ".join(names) if names else "  <empty>")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: asdump.py <a.out>")
    sys.exit(main(sys.argv[1]))
