#!/usr/bin/env python3
"""Build a System III VAX a.out by hand.

No System III VAX object survives in any tree here -- its shipped libraries are
PDP-11 -- so the only way to exercise that path is to construct one from the
distribution's own <a.out.h>:

    exec   short a_magic, short a_stamp, then text/data/bss/syms/entry/
           trsize/drsize as unsigned      -- 32 bytes, same size as BSD's
    nlist  char n_name[8]; char n_type; char n_other; short n_desc;
           unsigned n_value               -- 16 bytes, name INSIDE the entry

The stamp is what makes it distinguishable: BSD's magic is four bytes wide, so
its bytes 2..3 are zero, and System III spends them here.
"""
import struct, sys

text = b"\x04\x00" * 8          # 16 bytes of plausible text
syms = b""
for name, typ, val in ((b"_alpha", 0x05, 0), (b"_shared", 0x07, 4),
                       (b"_undef", 0x01, 0), (b"local", 0x04, 8)):
    syms += name.ljust(8, b"\0") + bytes([typ, 0]) + struct.pack("<h", 0) \
            + struct.pack("<I", val)

hdr = struct.pack("<hhIIIIIII", 0o407, 0x1234, len(text), 0, 0, len(syms), 0, 0, 0)
open(sys.argv[1], "wb").write(hdr + text + syms)
