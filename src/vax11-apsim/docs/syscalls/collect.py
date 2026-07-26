#!/usr/bin/env python3
"""Extract the VAX syscall numbers for every personality apsim implements, from
each system's own authoritative file, and emit numbers.tsv.

Four formats, because the answer moved as UNIX did:

  sysent   a kernel table with `/* N = name */` comments  (System III)
  set      libc's assembler stubs, `.set name,N`          (3BSD, 4.1BSD)
  equ      the same idea in PDP-11 notation, `name = N.`
  define   an actual <syscall.h>, `#define SYS_name N`    (4.2BSD onward)

The `define' reader tracks #ifdef __mips and takes the VAX arm.  That is not
defensive coding: Ultrix 4.x shipped one header for both its VAX and DECstation
ports, the two disagree (uname 158 vs 179, getdirentries 164 vs 159), and the
blocks sit adjacent with no release number in sight.  Reading the MIPS arm as a
later revision of the VAX one is the mistake this file exists to make hard.
"""
import hashlib, os, re, sys

HOME = os.path.expanduser("~")
CACHE = HOME + "/.cache/claude-vax11-apsim/ultrix"
REPO = os.path.normpath(os.path.dirname(os.path.abspath(__file__)) + "/../../../..")

# (id, label, path, format).  Order is chronological, which is also the order
# the personalities inherit from one another.
SOURCES = [
    ("3bsd",       "3BSD",              HOME + "/bsd/3bsd/usr/include/sys.s",                   "set"),
    ("4.1bsd",     "4.1BSD",            HOME + "/bsd/4.1/usr/include/sys.s",                    "set"),
    ("sys3",       "System III (VAX)",  HOME + "/unix/sys3/usr/src/uts/vax/os/sysent.c",        "sysent"),
    ("4.2bsd",     "4.2BSD",            HOME + "/bsd/4.2/usr/include/syscall.h",                "define"),
    ("ultrix-1.0", "Ultrix-32 1.0",     CACHE + "/r10/usr/include/syscall.h",                   "define"),
    ("ultrix-1.1", "Ultrix-32 1.1",     CACHE + "/r11/usr/include/syscall.h",                   "define"),
    ("ultrix-1.2", "Ultrix-32M 1.2",    CACHE + "/r12/usr/include/syscall.h",                   "define"),
    ("4.3bsd",     "4.3BSD",            HOME + "/bsd/4.3/usr/include/syscall.h",                "define"),
    ("ultrix-2.0", "Ultrix-32 2.0",     CACHE + "/r20/usr/include/syscall.h",                   "define"),
    ("4.3tahoe",   "4.3BSD-Tahoe",      HOME + "/bsd/4.3tahoe/usr/include/syscall.h",           "define"),
    ("ultrix-2.2", "Ultrix-32 2.2",     CACHE + "/r22/usr/include/syscall.h",                   "define"),
    ("ultrix-3.0", "Ultrix-32 3.0",     CACHE + "/r30/usr/include/syscall.h",                   "define"),
    ("ultrix-4.0", "ULTRIX 4.0",        CACHE + "/r40/usr/sys/h/syscall.h",                     "define"),
    ("ultrix-4.5", "Ultrix-32 4.5",     CACHE + "/r45/usr/sys/h/syscall.h",                     "define"),
    ("4.3reno",    "4.3BSD-Reno",       HOME + "/bsd/4.3reno/usr/src/sys/sys/syscall.h",        "define"),
    ("net2",       "BSD Net/2",         HOME + "/bsd/net.2/usr/src/sys/sys/syscall.h",          "define"),
    ("4.4bsd",     "4.4BSD",            HOME + "/bsd/4.4/usr/include/sys/syscall.h",            "define"),
    ("4.4lite1",   "4.4BSD-Lite1",      HOME + "/bsd/4.4BSD-Lite1/usr/src/sys/sys/syscall.h",   "define"),
    ("4.4lite2",   "4.4BSD-Lite2",      HOME + "/bsd/4.4BSD-Lite2/usr/src/sys/sys/syscall.h",   "define"),
    ("quasijarus", "4.3BSD-Quasijarus", HOME + "/bsd/4.3BSD-Quasijarus/sys/h/syscall.h",        "define"),
    ("netbsd-10",  "NetBSD 10/vax",     REPO + "/src/vax11-apsim/tests/netbsd/nbsets/root/usr/include/sys/syscall.h", "define"),
]

def read_define(text):
    """#define SYS_name N -- taking the VAX arm wherever a port disagrees.

    Conditional NESTING has to be tracked, not just the __mips line: Ultrix
    4.5 wraps an `#ifdef notdef' block inside its __mips arm, and a reader that
    treats the first #endif as the end of the arm silently starts collecting
    MIPS numbers as VAX ones -- 158 comes out as nfs_svc instead of uname,
    which is precisely the wrong answer this file is meant to prevent.
    """
    out = {}
    depth = 0        # conditional nesting depth
    mips_at = None   # depth at which the __mips arm opened, if we are in one
    skip = False     # currently inside the MIPS half
    for line in text.splitlines():
        s = line.strip()
        if re.match(r"#\s*if", s):
            depth += 1
            if mips_at is None and re.search(r"\b(__)?mips\b", s) and not re.match(r"#\s*ifn", s):
                mips_at, skip = depth, True
            continue
        if re.match(r"#\s*el", s):                 # #else / #elif
            if mips_at is not None and depth == mips_at:
                skip = False                        # the VAX arm starts here
            continue
        if re.match(r"#\s*endif", s):
            if mips_at is not None and depth == mips_at:
                mips_at, skip = None, False
            depth -= 1
            continue
        if skip:
            continue
        m = re.match(r"#\s*define\s+SYS_(\w+)\s+\(?(?:int\)?)?\s*(\d+)", s)
        if m:
            out.setdefault(int(m.group(2)), m.group(1))
    return out

def read_set(text):
    out = {}
    for m in re.finditer(r"^\s*\.set\s+(\w+)\s*,\s*(\d+)", text, re.M):
        out.setdefault(int(m.group(2)), m.group(1))
    return out

def read_equ(text):
    out = {}
    for m in re.finditer(r"^\s*(\w+)\s*=\s*(\d+)\.?\s*$", text, re.M):
        out.setdefault(int(m.group(2)), m.group(1))
    return out

def read_sysent(text):
    out = {}
    for m in re.finditer(r"/\*\s*(\d+)\s*=\s*([\w /]+?)\s*\*/", text):
        out.setdefault(int(m.group(1)), m.group(2).split()[0])
    return out

READERS = {"define": read_define, "set": read_set, "equ": read_equ, "sysent": read_sysent}

def main():
    rows, manifest = [], []
    for sid, label, path, fmt in SOURCES:
        if not os.path.exists(path):
            print("MISSING %-12s %s" % (sid, path), file=sys.stderr)
            continue
        raw = open(path, "rb").read()
        nums = READERS[fmt](raw.decode("latin-1"))
        shown = path.replace(HOME, "~").replace(REPO, "<repo>")
        manifest.append((sid, label, fmt, len(nums), hashlib.sha256(raw).hexdigest()[:16], shown))
        for n, name in nums.items():
            rows.append((sid, n, name))
        print("%-12s %4d numbers  %s" % (sid, len(nums), path), file=sys.stderr)

    here = os.path.dirname(os.path.abspath(__file__))
    with open(here + "/numbers.tsv", "w") as fh:
        fh.write("personality\tnumber\tname\n")
        for sid, n, name in sorted(rows, key=lambda r: (r[0], r[1])):
            fh.write("%s\t%d\t%s\n" % (sid, n, name))
    with open(here + "/MANIFEST.tsv", "w") as fh:
        fh.write("personality\tlabel\tformat\tcount\tsha256_16\tsource\n")
        for row in manifest:
            fh.write("\t".join(str(c) for c in row) + "\n")
    print("wrote numbers.tsv (%d rows) and MANIFEST.tsv" % len(rows), file=sys.stderr)

if __name__ == "__main__":
    main()
