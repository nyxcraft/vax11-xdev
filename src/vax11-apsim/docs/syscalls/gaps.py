#!/usr/bin/env python3
"""Which of DEC's own syscalls does apsim not answer for an Ultrix guest?

Reads the `case N:` labels out of apsim_syscall.c and the per-release numbers
out of numbers.tsv, and reports the Ultrix-only numbers with no case at all.
Plain 4.2BSD numbers are excluded: those are not "found with Ultrix", they are
the base apsim was already built against.

The ELSEWHERE table below is the part a grep cannot produce, and the part worth
having.  Several of these calls are already implemented -- under a DIFFERENT
personality's number, because Ultrix numbers them its own way.  System V IPC is
the clearest case: apsim translates it to the host's, but only through SVR2's
multiplexed msgsys/semsys/shmsys at 49/53/52, so an Ultrix guest asking for
msgget at 152 gets ENOSYS from machinery that is sitting right there.  That is
the same per-personality numbering trap that has bitten this project twice, seen
from the other side.

A number missing here is not automatically work worth doing -- see OUT_OF_SCOPE
-- but it should be a deliberate answer rather than a silent ENOSYS.
"""
import collections, csv, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.normpath(HERE + "/../../apsim_syscall.c")
TSV = HERE + "/numbers.tsv"

# Capability already in apsim, reachable only from another personality.
ELSEWHERE = {
    151: "SVR2 msgsys(49), gated Ksvr2", 152: "SVR2 msgsys(49), gated Ksvr2",
    153: "SVR2 msgsys(49), gated Ksvr2", 154: "SVR2 msgsys(49), gated Ksvr2",
    155: "SVR2 semsys(53), gated Ksvr2", 156: "SVR2 semsys(53), gated Ksvr2",
    157: "SVR2 semsys(53), gated Ksvr2", 159: "SVR2 shmsys(52), gated Ksvr2",
    160: "case 45, lock/plock",
    162: "inside utssys(57) type 2, gated Ksys3",
    171: "case 52, compat_13_sigpending, gated Knetbsd",
    172: "case 147, setsid, gated Knetbsd",
}

# Deliberately not provided; the reason belongs with the decision.
OUT_OF_SCOPE = {
    165: "NFS server internals -- nothing for a client to reach",
    166: "NFS server internals -- nothing for a client to reach",
    167: "NFS server internals -- nothing for a client to reach",
    252: "security auditing subsystem (wanted by chfn, chsh)",
    253: "security auditing subsystem (wanted by chfn, chsh)",
    254: "starts a CPU on a multiprocessor; apsim has none",
    255: "stops a CPU on a multiprocessor; apsim has none",
}

def main():
    src = open(SRC).read()
    cases = {int(m.group(1)) for m in re.finditer(r"^\t\tcase (\d+):", src, re.M)}
    rows = list(csv.DictReader(open(TSV), delimiter="\t"))
    bsd = {int(r["number"]) for r in rows if r["personality"] in ("4.2bsd", "4.3bsd")}
    ult = collections.defaultdict(dict)
    for r in rows:
        if r["personality"].startswith("ultrix"):
            ult[int(r["number"])][r["personality"]] = r["name"]

    dec = {n: v for n, v in ult.items() if n not in bsd}
    missing = sorted(n for n in dec if n not in cases)
    print("DEC's own additions: %d numbers, %d answered, %d not\n"
          % (len(dec), len(dec) - len(missing), len(missing)))

    buckets = [("ALREADY IMPLEMENTED ELSEWHERE -- wiring only", ELSEWHERE),
               ("DELIBERATELY OUT OF SCOPE", OUT_OF_SCOPE)]
    seen = set()
    for title, table in buckets:
        rows_ = [n for n in missing if n in table]
        seen |= set(rows_)
        print("%s (%d):" % (title, len(rows_)))
        for n in rows_:
            rel = sorted(dec[n])
            print("   %-4d %-14s since %-4s  %s"
                  % (n, dec[n][rel[-1]], rel[0].replace("ultrix-", ""), table[n]))
        print()
    rest = [n for n in missing if n not in seen]
    print("UNCLASSIFIED -- would be new work (%d):" % len(rest))
    for n in rest:
        rel = sorted(dec[n])
        print("   %-4d %-14s since %s" % (n, dec[n][rel[-1]], rel[0].replace("ultrix-", "")))

if __name__ == "__main__":
    main()
