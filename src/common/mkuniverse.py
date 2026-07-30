#!/usr/bin/env python3
"""Generate universe.h from universes.tsv.

The header is the C face of the shared universe table: named __univ id macros,
an X-macro over the canonical universes, and an X-macro over the input aliases.
vax11-ld, vax11-apsim and vax11-universe include it and iterate; nobody
hand-maintains a second copy.  Run via `make -C src/common`.

    mkuniverse.py universes.tsv > universe.h
"""
import sys


def rows(path):
    for line in open(path):
        line = line.rstrip("\n")
        if not line or line.startswith("#"):
            continue
        yield line.split("\t")


def cname(name):  # canonical name -> id-macro suffix: 32v -> 32V, bsd41c -> BSD41C
    return "".join(c if c.isalnum() else "_" for c in name).upper()


def main(tsv):
    us = list(rows(tsv))
    flags = ["none", "sys3", "svr2", "k44", "ultrix", "net2", "netbsd", "v8", "v9", "v10", "openbsd", "openbsd64"]

    o = []
    o.append("/* GENERATED from universes.tsv by mkuniverse.py -- do not edit. */")
    o.append("#ifndef VAX11_UNIVERSE_H")
    o.append("#define VAX11_UNIVERSE_H")
    o.append("")
    o.append("/* apsim personality flags (0 = plain BSD era, governed by Kern) */")
    o.append("enum univ_flag {")
    for f in flags:
        o.append("\tUF_%s," % f.upper())
    o.append("};")
    o.append("")
    o.append("/* __univ era ids: the value ld stamps and libc dispatches on. */")
    for name, uid, kern, flag, rnd, al, desc in us:
        o.append("#define UNIV_%-8s %s" % (cname(name), uid))
    o.append("")
    o.append("/* X(name, univ_id, apsim_kern, apsim_flag, ld_round, \"desc\") */")
    o.append("#define UNIVERSE_TABLE(X) \\")
    for name, uid, kern, flag, rnd, al, desc in us:
        o.append('\tX("%s", %s, %s, UF_%s, %s, "%s") \\'
                 % (name, uid, kern, flag.upper(), rnd, desc))
    o.append("")
    o.append("/* X(alias, canonical) -- period/historical input spellings */")
    o.append("#define UNIVERSE_ALIASES(X) \\")
    for name, uid, kern, flag, rnd, al, desc in us:
        for a in al.split(","):
            if a:
                o.append('\tX("%s", "%s") \\' % (a, name))
    o.append("")
    o.append("#define UNIVERSE_COUNT %d" % len(us))
    o.append("")
    o.append("#endif /* VAX11_UNIVERSE_H */")
    print("\n".join(o))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "universes.tsv")
