#!/usr/bin/env python3
"""How does apsim answer each of DEC's own syscalls, and are any left silent?

Reads the `case N:` labels out of apsim_syscall.c and the per-release numbers
out of numbers.tsv, and reports the Ultrix-only numbers with no case at all.
Plain 4.2BSD numbers are excluded: those are not "found with Ultrix", they are
the base apsim was already built against.

All 31 are answered now, so this reports an empty UNANSWERED list.  It is kept
because the next Ultrix release read in, or a case accidentally deleted, should
show up here rather than as a silent ENOSYS -- which is exactly how exportfs sat
unnoticed until someone asked.

REFUSED records the ones answered with an error ON PURPOSE.  "Answered" and
"implemented" are not the same thing, and a table that conflated them would
hide the distinction this file exists to keep.
"""
import collections, csv, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.normpath(HERE + "/../../apsim_syscall.c")
TSV = HERE + "/numbers.tsv"

# Answered with a deliberate error rather than an implementation.
REFUSED = {
    165: "EPERM -- NFS server internals, nothing for a client to reach",
    166: "EPERM -- NFS server internals, nothing for a client to reach",
    167: "EPERM -- nfs_svc never returns on real hardware; it becomes a server",
    168: "EPERM -- exportfs; no NFS server, and no read-back to stay honest with",
    233: "ENOSYS -- utc_gettime, undocumented in every distribution read",
    234: "ENOSYS -- utc_adjtime, undocumented in every distribution read",
    252: "EPERM -- audit subsystem; apsim keeps no audit trail",
    253: "EPERM -- audit subsystem; apsim keeps no audit trail",
    254: "EPERM -- starts a CPU on a multiprocessor; apsim has none",
    255: "EPERM -- stops a CPU on a multiprocessor; apsim has none",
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

    print("ANSWERED BY REFUSING, ON PURPOSE (%d):" % len(REFUSED))
    for n in sorted(REFUSED):
        rel = sorted(dec[n])
        print("   %-4d %-14s since %-4s  %s"
              % (n, dec[n][rel[-1]], rel[0].replace("ultrix-", ""), REFUSED[n]))
    print()
    print("UNANSWERED -- would reach the dispatcher's default (%d):" % len(missing))
    for n in missing:
        rel = sorted(dec[n])
        print("   %-4d %-14s since %s" % (n, dec[n][rel[-1]], rel[0].replace("ultrix-", "")))
    if not missing:
        print("   (none)")

if __name__ == "__main__":
    main()
