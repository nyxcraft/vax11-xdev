#!/usr/bin/env python3
"""Build a BSD a.out carrying STABS, because nothing in these trees does.

Every vintage object here was assembled, not compiled, and stabs come from a C
compiler -- so the debug path has no natural exercise.  (An earlier scan appeared
to find some; it was reading 16-byte System III entries at BSD's 12-byte stride,
which is exactly the confusion vaxobj.h exists to prevent.)

Layout, from 4.2BSD's <a.out.h> and <stab.h>:
  exec    int magic, text, data, bss, syms, entry, trsize, drsize
  nlist   long n_strx; u_char n_type; char n_other; short n_desc; u_long n_value
  N_SO    0x64  source file, n_value = start address
  N_SLINE 0x44  n_desc = line number, n_value = address
  N_TEXT|N_EXT  0x05  an ordinary function symbol, for -f
"""
import struct, sys

text = b"\x04\x00" * 16                       # 32 bytes
names, strs = {}, bytearray(b"\0\0\0\0")      # offset 0 unused; length patched
def add(s):
    if s not in names:
        names[s] = len(strs)
        strs.extend(s.encode() + b"\0")
    return names[s]

syms = b""
for nm, typ, desc, val in (
        ("hello.c",  0x64, 0,  0),   # N_SO
        ("_main",    0x05, 0,  0),   # a real text symbol
        ("",         0x44, 10, 0),   # N_SLINE line 10 at 0
        ("",         0x44, 11, 8),   # line 11 at 8
        ("",         0x44, 12, 16),  # line 12 at 16
        ("_helper",  0x05, 0,  24),
        ("",         0x44, 40, 24)): # line 40 at 24
    syms += struct.pack("<IBbhI", add(nm) if nm else 0, typ, 0, desc, val)

struct.pack_into("<I", strs, 0, len(strs))
hdr = struct.pack("<IIIIIIII", 0o407, len(text), 0, 0, len(syms), 0, 0, 0)
open(sys.argv[1], "wb").write(hdr + text + syms + bytes(strs))
