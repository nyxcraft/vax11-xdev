#!/usr/bin/env python3
"""Resolve a symbol in a dynamic ELF the way ld.elf_so does.

The point of this script is that it does NOT read .dynsym linearly.  It starts
from PT_DYNAMIC, follows DT_HASH, computes the System V hash of the name,
indexes the bucket array, and walks the chain -- which is the only path a real
loader takes.  A .dynsym that is byte-perfect but whose hash chains are wrong
looks fine to readelf and fails at the first lookup; walking it this way is
what makes that difference visible before a loader is in the picture.

    hashwalk.py FILE NAME     -> prints the st_value in hex, or "unresolved"
    hashwalk.py FILE          -> lists every name the chains reach

Deliberately independent of vaxobj.h: if both the writer and the checker share
a definition of the format, they agree with each other rather than with ELF.
"""
import sys

DT_HASH, DT_STRTAB, DT_SYMTAB, DT_STRSZ, DT_SYMENT = 4, 5, 6, 10, 11


def u32(b, o):
    return int.from_bytes(b[o:o + 4], "little")


def u16(b, o):
    return int.from_bytes(b[o:o + 2], "little")


def elf_hash(name):
    h = 0
    for c in name.encode():
        h = ((h << 4) + c) & 0xFFFFFFFF
        g = h & 0xF0000000
        if g:
            h ^= g >> 24
        h &= ~g & 0xFFFFFFFF
    return h


class Image:
    """Addresses to file offsets, through the PT_LOAD segments.

    Every pointer in .dynamic is a virtual address, so nothing can be read
    until there is a way back to a file offset -- and it has to go through the
    program headers, because a dynamic file need not carry section headers at
    all.
    """

    def __init__(self, b):
        self.b = b
        if b[:4] != b"\x7fELF":
            sys.exit("not an ELF file")
        phoff, phentsize, phnum = u32(b, 28), u16(b, 42), u16(b, 44)
        self.loads, self.dynamic = [], None
        for i in range(phnum):
            p = phoff + i * phentsize
            typ, off, vaddr = u32(b, p), u32(b, p + 4), u32(b, p + 8)
            filesz = u32(b, p + 16)
            if typ == 1:
                self.loads.append((vaddr, off, filesz))
            elif typ == 2:
                self.dynamic = (off, u32(b, p + 16))
        if self.dynamic is None:
            sys.exit("no PT_DYNAMIC: this is not a dynamic object")

    def off(self, addr):
        for vaddr, off, filesz in self.loads:
            if vaddr <= addr < vaddr + filesz:
                return off + (addr - vaddr)
        sys.exit("address 0x%08x is in no PT_LOAD segment" % addr)

    def tags(self):
        off, size = self.dynamic
        out = []
        for i in range(size // 8):
            tag, val = u32(self.b, off + i * 8), u32(self.b, off + i * 8 + 4)
            if tag == 0:
                break
            out.append((tag, val))
        return dict(out), out


def main():
    if len(sys.argv) < 2:
        sys.exit("usage: hashwalk.py FILE [NAME]")
    b = open(sys.argv[1], "rb").read()
    img = Image(b)
    tags, _ = img.tags()

    for need in (DT_HASH, DT_STRTAB, DT_SYMTAB):
        if need not in tags:
            sys.exit("missing DT tag %d" % need)

    hoff = img.off(tags[DT_HASH])
    stroff = img.off(tags[DT_STRTAB])
    symoff = img.off(tags[DT_SYMTAB])
    syment = tags.get(DT_SYMENT, 16)
    nbucket, nchain = u32(b, hoff), u32(b, hoff + 4)

    def name_of(idx):
        strx = u32(b, symoff + idx * syment)
        end = b.index(b"\0", stroff + strx)
        return b[stroff + strx:end].decode()

    def value_of(idx):
        return u32(b, symoff + idx * syment + 4)

    if len(sys.argv) == 2:
        # Every name the chains actually reach.  A symbol present in .dynsym
        # but absent here is one the loader can never find.
        seen = []
        for bkt in range(nbucket):
            i = u32(b, hoff + 8 + bkt * 4)
            guard = 0
            while i != 0 and guard <= nchain:
                seen.append(name_of(i))
                i = u32(b, hoff + 8 + (nbucket + i) * 4)
                guard += 1
            if guard > nchain:
                sys.exit("bucket %d chains in a loop" % bkt)
        print("\n".join(sorted(seen)))
        return

    want = sys.argv[2]
    i = u32(b, hoff + 8 + (elf_hash(want) % nbucket) * 4)
    guard = 0
    while i != 0 and guard <= nchain:
        if name_of(i) == want:
            print("0x%08x" % value_of(i))
            return
        i = u32(b, hoff + 8 + (nbucket + i) * 4)
        guard += 1
    print("unresolved")


main()
