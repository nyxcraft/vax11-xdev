#!/usr/bin/env python3
"""Generate the syscall stubs for one personality.

Every stub in 3BSD's libc has the same shape, and exactly one line in it varies
between systems:

	.set	chmod,15
    _chmod:	.word 0x0000
	chmk	$chmod
	bcc	noerror
	jmp	cerror
    noerror:	clrl r0		# only where the call returns 0 on success
	ret

So a personality is a table of numbers, not a directory of hand-written files.
The numbers come from src/vax11-apsim/docs/syscalls/numbers.tsv, built during
the Ultrix work -- 21 personalities of measured data.

Two things the table decides that a hand-written libc would get wrong:

  Five of the primitives move.  stat is 18, 38 or 188 by era; lseek is 19 or
  199; sbrk does not exist before 4.2 (break does).  Generating from the table
  means the right number, not the 4.3 number everywhere.

  Two vanish.  creat is gone from 4.3-Reno onward and signal from 4.2 onward.
  Those cannot be a stub at all on those systems and are reported here rather
  than silently emitted with a wrong number -- a stub calling syscall 8 on 4.4
  would not fail, it would call something else.

    mkstubs.py numbers.tsv PERSONALITY OUTDIR
"""
import os
import sys

# The calls that return 0 on success rather than a value.  Taken from which
# 3BSD stubs end in `clrl r0'; getting it wrong means returning uninitialised
# junk from close() and friends, which callers do test.
CLEARS_R0 = {
    'chmod', 'chown', 'chdir', 'chroot', 'close', 'link', 'unlink', 'rename',
    'mknod', 'mkdir', 'rmdir', 'utimes', 'stat', 'lstat', 'fstat', 'access',
    'kill', 'setuid', 'setgid', 'acct', 'sync', 'umount', 'mount', 'ftruncate',
    'truncate', 'flock', 'fsync', 'settimeofday', 'gettimeofday', 'ioctl',
}

STUB = """# C library -- %(name)s   (generated for %(pers)s)

\t.set\t%(name)s,%(num)d
.globl\t_%(name)s
.globl\tcerror

_%(name)s:
\t.word\t0x0000
\tchmk\t$%(name)s
\tbcc\tok_%(name)s
\tjmp\tcerror
ok_%(name)s:
%(clear)s\tret
"""


def main(table, pers, outdir, wanted):
    numbers = {}
    with open(table) as f:
        next(f)
        for line in f:
            p, num, name = line.rstrip('\n').split('\t')[:3]
            if p == pers:
                numbers[name] = int(num)

    if not numbers:
        sys.exit('%s: no such personality in %s' % (pers, table))

    os.makedirs(outdir, exist_ok=True)
    made, missing = [], []

    for name in wanted:
        if name not in numbers:
            missing.append(name)
            continue
        body = STUB % {
            'name': name, 'num': numbers[name], 'pers': pers,
            'clear': '\tclrl\tr0\n' if name in CLEARS_R0 else '',
        }
        with open(os.path.join(outdir, name + '.s'), 'w') as f:
            f.write(body)
        made.append(name)

    print('%s: %d stubs' % (pers, len(made)))
    if missing:
        print('  absent from this personality: %s' % ' '.join(missing))
    return missing


if __name__ == '__main__':
    WANTED = ['open', 'close', 'read', 'write', 'lseek', 'creat', 'unlink',
              'chmod', 'stat', 'fstat', 'sbrk', 'break', 'exit', 'signal',
              'access', 'getpid', 'kill', 'ioctl', 'dup', 'pipe']
    main(sys.argv[1], sys.argv[2], sys.argv[3], WANTED)
