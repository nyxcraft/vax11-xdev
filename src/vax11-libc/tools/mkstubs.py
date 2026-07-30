#!/usr/bin/env python3
"""Generate the pure syscall stubs for the one universal libc.

A pure stub is `chmk' and an error check -- the ONLY thing that varies between
UNIX releases is the number, and sometimes not even that.  So a personality is
a table of numbers, not a directory of hand-written files.  The numbers come
from src/vax11-apsim/docs/syscalls/numbers.tsv, the measured Ultrix-era data.

Given the SET of universes the library must serve, each stub is emitted once:

  - if a call's number is the same in every universe that has it, a plain stub:
        _stat:  .word 0; chmk $18; bcc noerror; jmp cerror; noerror: clrl r0; ret

  - if the number MOVED (stat 18->38 at 4.2, wait 7->84, fstat 28->62), one stub
    that dispatches on __univ -- the era id ld stamped, in ___univ -- picking the
    right number.  The moves are monotonic in __univ order, so it is a threshold
    chain.  This is why 4.2 support is just adding "4.2bsd" to the universe set:
    the divergence falls out of the table.

Only the pure stubs are generated here.  Calls with real logic -- fork, wait,
sbrk, pipe, the dup/dup2 and getuid/geteuid pairs, cerror -- are hand-written in
common/sys and, where their ABI moved, dispatch on __univ themselves.

    mkstubs.py numbers.tsv OUTDIR UNIVERSE [UNIVERSE ...]
"""
import os
import sys

# __univ ids, the same numbering vax11-ld --universe stamps and apsim uses.
# The universe id + aliases come from the shared table, not a private copy, so
# a canonical name (bsd42) resolves to both its __univ id (42) and its numbers.tsv
# personality (4.2bsd, reached through the aliases).
def load_universes(path=None):
    if path is None:
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                            '..', '..', 'common', 'universes.tsv')
    u = {}
    with open(path) as f:
        for line in f:
            line = line.rstrip('\n')
            if not line or line.startswith('#'):
                continue
            name, uid, kern, flag, rnd, aliases, desc = line.split('\t')
            u[name] = {'id': int(uid),
                       'aliases': [a for a in aliases.split(',') if a]}
    return u


UNIV = load_universes()


def univ_id(u):
    if u in UNIV:
        return UNIV[u]['id']
    for canon, rec in UNIV.items():
        if u in rec['aliases']:
            return rec['id']
    sys.exit('%s: unknown universe (not in universes.tsv)' % u)


def numkey(u, per):
    """The numbers.tsv personality name for universe u: u itself or the first of
    its aliases that the table actually carries (bsd42 -> 4.2bsd)."""
    cands = [u] + UNIV.get(u, {}).get('aliases', [])
    if u not in UNIV:
        for canon, rec in UNIV.items():
            if u in rec['aliases']:
                cands = [canon, u] + rec['aliases']
                break
    for c in cands:
        if c in per:
            return c
    return None

# The pure syscall stubs -- the ones that are nothing but chmk and an error
# check.  Everything else in common/sys is hand-written (real logic, multiple
# entry points, or a quirk we will not reproduce from a template).
# NOTE: creat and signal are NOT generated here -- OpenBSD dropped both syscalls
# and reused their numbers (8 -> __tfork, 48 -> sigprocmask), so a plain chmk
# would collide.  They live in common/sys/{creat,signal}.s as __univ-dispatched
# routines (classic chmk below __univ 201, open/sigaction wrappers at/above it).
STUBS = [
    'access', 'acct', 'chdir', 'chmod', 'chown', 'chroot', 'close',
    'fstat', 'ioctl', 'kill', 'link', 'lseek', 'mdate', 'mknod', 'mount',
    'nice', 'open', 'read', 'setgid', 'setuid', 'stat',
    'umask', 'unlink', 'utime', 'write',
]

# The calls that return 0 on success (their stub ends in `clrl r0') rather than
# a value.  Verified against the 32V/3BSD vendored stubs; the object each stub
# generates is checked byte-for-byte (bar the `.globl cerror' cosmetic) against
# the hand-written one it replaces, so a wrong entry here does not slip through.
# The 4.x names are here for when those universes' stubs are generated.
CLEARS_R0 = {
    'chdir', 'chmod', 'chown', 'close', 'fstat', 'kill', 'link', 'mdate',
    'mknod', 'mount', 'nice', 'setgid', 'setuid', 'stat', 'unlink',
    'rename', 'mkdir', 'rmdir', 'lstat', 'utimes', 'ftruncate', 'truncate',
    'flock', 'fsync', 'settimeofday', 'gettimeofday',
}


def load(table):
    per = {}
    with open(table) as f:
        next(f)
        for line in f:
            p, num, name = line.rstrip('\n').split('\t')[:3]
            per.setdefault(p, {})[name] = int(num)
    return per


HEAD = "# C library -- %(name)s   (generated: %(how)s)\n\n" \
       "\t.set\t%(name)s,%(one)s\n.globl\t_%(name)s\n.globl\tcerror\n\n" \
       "_%(name)s:\n\t.word\t0x0000\n"
TAIL = "\tbcc\tnoerror\n\tjmp\tcerror\nnoerror:\n%(clear)s\tret\n"


def pure_body(name, num):
    # `.set name,num' keeps the vendored form so the object matches; the chmk
    # then reads the number by name, exactly as the hand-written stub did.
    head = HEAD % {'name': name, 'one': str(num), 'how': 'chmk $%d' % num}
    tail = TAIL % {'clear': '\tclrl\tr0\n' if name in CLEARS_R0 else ''}
    return head + '\tchmk\t$%s\n' % name + tail


def disp_body(name, segs):
    # segs: [(min_univ_id, number), ...] ascending, distinct consecutive numbers.
    # `.set' the LOWEST era's number so the name still means something; the
    # dispatch selects the number literally per __univ threshold.
    how = 'chmk ' + '/'.join('$%d>=%d' % (n, i) for i, n in segs)
    out = [HEAD % {'name': name, 'one': str(segs[0][1]), 'how': how}]
    for i in range(len(segs) - 1, 0, -1):
        out.append('\tcmpl\t___univ,$%d\n\tbgeq\tLk%d\n' % (segs[i][0], i))
    out.append('\tchmk\t$%d\n\tbrb\tLdone\n' % segs[0][1])
    for i in range(1, len(segs)):
        out.append('Lk%d:\n\tchmk\t$%d\n' % (i, segs[i][1]))
        if i != len(segs) - 1:
            out.append('\tbrb\tLdone\n')
    out.append('Ldone:\n')
    out.append(TAIL % {'clear': '\tclrl\tr0\n' if name in CLEARS_R0 else ''})
    return ''.join(out)


def generatable(per, universes):
    """The stub names that will be emitted -- STUBS minus any absent from every
    listed universe.  Used by --list so the Makefile knows the objects up front."""
    names = []
    for name in STUBS:
        if any(name in per[numkey(u, per)] for u in universes if numkey(u, per)):
            names.append(name)
    return names


def main(table, outdir, universes):
    per = load(table)
    for u in universes:
        if numkey(u, per) is None:
            sys.exit('%s: no syscall numbers for this universe in %s' % (u, table))
        univ_id(u)  # validate it is a known universe

    os.makedirs(outdir, exist_ok=True)
    pure, disp, absent = [], [], []
    for name in STUBS:
        variants = {}          # univ_id -> number, over universes that have it
        for u in universes:
            nk = numkey(u, per)
            if name in per[nk]:
                variants[univ_id(u)] = per[nk][name]
        if not variants:
            absent.append(name)
            continue
        # contiguous segments by ascending id
        segs = []
        for uid in sorted(variants):
            num = variants[uid]
            if not segs or segs[-1][1] != num:
                segs.append((uid, num))
        nums = [n for _, n in segs]
        if len(set(nums)) != len(nums):
            sys.exit('%s: number is not monotonic in __univ order: %r'
                     % (name, variants))
        body = pure_body(name, segs[0][1]) if len(segs) == 1 \
            else disp_body(name, segs)
        with open(os.path.join(outdir, name + '.s'), 'w') as f:
            f.write(body)
        (pure if len(segs) == 1 else disp).append(name)

    print('%d stubs for {%s}: %d pure, %d dispatched'
          % (len(pure) + len(disp), ' '.join(universes), len(pure), len(disp)))
    if disp:
        print('  dispatched on __univ: %s' % ' '.join(disp))
    if absent:
        print('  absent from every listed universe: %s' % ' '.join(absent))


if __name__ == '__main__':
    # --list numbers.tsv UNIVERSE...  ->  the stub names, space-separated
    if len(sys.argv) >= 4 and sys.argv[1] == '--list':
        per = load(sys.argv[2])
        print(' '.join(generatable(per, sys.argv[3:])))
    elif len(sys.argv) >= 4:
        main(sys.argv[1], sys.argv[2], sys.argv[3:])
    else:
        sys.exit(__doc__.strip().splitlines()[-1].strip())
