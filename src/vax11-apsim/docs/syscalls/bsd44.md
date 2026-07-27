# The 4.4BSD personality (`APSIM_KERNEL=4.4`)

4.4 renumbered the system call table more heavily than any release since V7,
and the numbers it reused are the problem.  A 4.4 binary run under the 4.3
personality does not fail cleanly: syscall 46 is `sigaction` to the binary and
`setgid` to the kernel, so installing a signal handler quietly changes the
process group id and reports success.

`APSIM_KERNEL=4.4` (also `lite1`, `lite2`, `44`) selects the 4.4 numbering.
Nothing about it is inferred at load time -- an a.out header carries no era, and
a wrong guess here is worse than no guess.

## What the three trees define

The tables come from each tree's own `sys/sys/syscall.h`, recorded in
`numbers.tsv` (`4.4bsd`, `4.4lite1`, `4.4lite2`) and cross-checked against
`sys/kern/syscalls.master`, which is also where the argument counts below come
from.

    4.4BSD        137 calls
    4.4BSD-Lite1  137   identical to 4.4BSD, number for number
    4.4BSD-Lite2  141   drops shmsys 171; adds undelete 205 and
                        shmat/shmctl/shmdt/shmget 228-231

So there is one 4.4 numbering, not three, and `lite2` is the only flag that
changes behaviour.

## What changed from 4.3, and why each case is handled the way it is

Three distinct things happened; they need different treatment.

**The sockets moved down into 27-32**, onto numbers the earlier lineage spends
on `alarm`/`fstat`/`pause`/`utime`/`stty`/`gtty`.  NetBSD inherited this
arrangement, so apsim already keeps its canonical socket handlers at the old
compat_43 numbers (99, 113, 114, 125, 141, 150) and both personalities route to
them.

**Calls whose arguments outgrew their shape moved up into 188-204.**  `off_t`
became a quad and `struct stat` grew from 64 bytes to 96, so `stat`/`fstat`/
`lstat` went to 188/189/190 and `lseek`/`truncate`/`ftruncate` to 199/200/201.
The old numbers stay behind with the old shape -- which is why 38 can mean one
thing to a 4.3 binary and another to a 4.4 one, and why apsim marshals by how
the call arrived rather than by which personality is set.

**Numbers 4.3 had retired as "old" came back.**  23 was old `setuid` and is
POSIX `setuid`; 25 was old `stime` and is `geteuid`; 43 was `times` and is
`getegid`; 39 was 4.1's `setpgrp` and is `getppid`.  These are the ones that
would return a plausible wrong answer rather than an error.

Calls whose earlier meaning is unrelated go to synthetic codes (`B44(n)`) so the
two meanings cannot be confused -- `sigaction` 46, `sigprocmask` 48,
`sigpending` 52, `sigaltstack` 53, `sigsuspend` 111, `fchdir` 13, `chflags` 34,
`fchflags` 35, `wait4` 7, `revoke` 56, `msync` 65, `statfs` 157, `fstatfs` 158.

Everything else -- 92 of the 137 -- keeps its 4.3 number and meaning and falls
through unchanged.

## The two layouts that fail silently

Both were measured rather than read off the headers: compiled against 4.4's own
`<sys/stat.h>` and `<sys/mount.h>` with the cross compiler and run under apsim.

`struct stat`, 96 bytes:

    dev 0  ino 4  mode 8  nlink 10  uid 12  gid 16  rdev 20
    atimespec 24  mtimespec 32  ctimespec 40
    size 48 (quad)  blocks 56 (quad)  blksize 64  flags 68  gen 72

`struct statfs`, 256 bytes, `MNAMELEN` 90:

    type 0 (short)  flags 2 (short)  bsize 4  iosize 8
    blocks 12  bfree 16  bavail 20  files 24  ffree 28  fsid 32 (8)
    mntonname 76 (90)  mntfromname 166 (90)

And `struct dirent`: 4.2 spends bytes 6 and 7 on a `u_short d_namlen`, while 4.4
split them into `d_type` then `d_namlen`.  Handing the 4.2 form to a 4.4 reader
on a little-endian VAX yields `d_namlen == 0` for every entry -- an empty
directory, reported successfully.  `Dir44` selects the split.

## Coverage

    4.4BSD / Lite1   130 of 137 served
    4.4BSD-Lite2     129 of 141

The seven left in Lite1 are the seven 4.4 does not implement either:

    70  sstk       vm_mmap.c: "Not yet implemented", returns EOPNOTSUPP
    115 vtrace     syscalls.master: OBSOL
    119 resuba     syscalls.master: UNIMPL nosys
    184 lfs_bmapv  UNIMPL nosys
    185 lfs_markv  UNIMPL nosys
    186 lfs_segclean UNIMPL nosys
    187 lfs_segwait  UNIMPL nosys

so ENOSYS from apsim is the same answer the real kernel gives.

Lite2 additionally leaves `undelete` 205 (apsim has no whiteout support) and
`shmat`/`shmctl`/`shmdt`/`shmget` 228-231.  Lite1 reaches the same shared memory
through `shmsys` 171, which apsim serves via the SVR2 multiplexed handler; the
Lite2 split would need the arguments repacked into that form and has not been
done.

## Tests

`tests/bsd44.s` -- the renumbering, the 96-byte stat, and
sigaction/sigprocmask/sigpending.  `run.sh` runs it under 4.4, lite1 and lite2,
where it must print `ok`, and under 4.3, netbsd, svr2 and ultrix, where it must
not: the failure mode being guarded against is a wrong success, not an error.

`tests/bsd44dir.s` -- `getdirentries` with the `d_type`/`d_namlen` split, and
`lseek`/`ftruncate` with a quad offset whose high longword is set.  Both are
things that pass by accident if half-implemented; forcing `Dir44` off was
checked to make this test print `bad`.
