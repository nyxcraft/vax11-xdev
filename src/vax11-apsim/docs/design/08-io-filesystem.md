# 08 — I/O and the filesystem view

This chapter covers the data translators that sit between a guest system call
and the host kernel: everything in `apsim_io.c`, plus the pathname-remapping
helpers that live in `apsim_lwp.c`. These functions do not *decide* which host
call to make — that is the `switch` in `apsim_syscall.c:do_syscall`
([04](04-syscalls.md)). They convert the *shapes*: a host directory into the
guest's on-disk directory format, a host `struct stat` into the guest's stat
layout, a host errno number into the guest's numbering, a terminal's flags
between two encodings, and so on. The syscall cases call them; they own no
control flow beyond a couple of small caches.

Assumes you have read [00 — Overview](00-overview.md). The recurring theme is
that apsim stands in for the kernel at the *ABI* boundary, so every structure
the guest kernel would have filled must be laid out here byte-for-byte in guest
memory, at the offsets and widths the guest's `libc` and static tools (`as`,
`ld`, `ps`, `ls`) actually read.

Two conventions used below. The guest is 32-bit little-endian; `w16`/`w32`/`wb`
are the guest-memory store primitives (little-endian, page-table-routed) and
`r16`/`r32`/`rb` the loads, and all offsets are byte offsets into a guest
structure. "Guest" numbering for errno / ioctl / socket constants means the
value the *guest binary* was compiled against — BSD or NetBSD — which is
generally *not* the Linux value; translating those numbers is most of this
file's job.

---

## 1. Directory reading: the snapshot model

### 1.1 Why a snapshot at all

Seventh Edition through 4.3BSD had no `getdirentries`/`readdir` system call in
the modern sense. A program read a directory by opening it and calling `read(2)`
on the directory file descriptor, then walking the raw on-disk records itself
(exactly what the historic `readdir(3)` does internally). Linux flatly refuses
this: `read()` on a directory fd returns `EISDIR`, so apsim cannot pass a guest
`read()` of a directory through to the host.

The fix (`apsim_io.c`, top-of-file comment) is to **snapshot the directory at
`open()` time** into the exact on-disk byte format the guest expects, cache that
buffer, and serve the guest's `read()`/`lseek()` calls out of it. The guest
walks bytes that look precisely like the raw directory blocks its filesystem
would have produced. This path serves the historic BSD idiom only; NetBSD guests
use the modern `__getdents30` call (`apsim_syscall.c` case 390), translated
*live* from a host `getdents64`, which does **not** touch the snapshot — see
§1.6.

### 1.2 The cache

```c
struct dirsnap { int fd; unsigned char *buf; long len, off; };   /* apsim.h */
struct dirsnap Dirs[64];                                          /* apsim_io.c */
```

A fixed array of 64 slots. A slot is live iff `buf != 0`. `off` is the guest's
current read cursor (a byte offset into `buf`), `len` the snapshot size.

- `apsim_io.c:dir_find(fd)` — linear scan for a live slot whose `fd` matches;
  returns the `struct dirsnap *` or `0`. Called on every `read`/`lseek`/`close`
  to decide whether the fd is a snapshotted directory.
- `apsim_io.c:dir_open(fd, hp)` — idempotent (early-returns if `dir_find`
  already has the fd); otherwise takes the first free slot, calls `dir_build`,
  and records `fd`, `buf`, `len`, `off = 0`. If the array is full or `dir_build`
  fails it silently does nothing — a later `read` then falls through to the host
  and fails with `EISDIR`, the correct error anyway.
- `apsim_io.c:dir_close(fd)` — frees `buf`, clears the slot. Called
  unconditionally from `close` (case 6) before the real `close(2)`.

`dir_open` is invoked wherever a directory fd can be created: after `open`
(case 5) and after NetBSD `openat`. Both `fstat` the freshly
returned fd and call `dir_open` only when `S_ISDIR(st.st_mode)`.

### 1.3 The two on-disk formats

The global `int Dir42` selects the format: `0` = V7/4.1 fixed 16-byte records,
`1` = 4.2+ variable `struct direct` in 512-byte blocks. `dir_build`
(`apsim_io.c:dir_build`) branches on it per entry. A second global `int Dir44`
selects a one-byte refinement of the 4.2 record (below), for the universes that
use it.

**V7 / 4.1 — fixed 16-byte record.** The classic `struct direct`:

| field    | offset | width | notes |
|----------|-------:|------:|-------|
| `d_ino`  | 0      | 2     | `u_short`, little-endian; **0 = free slot** |
| `d_name` | 2      | 14    | filename, NUL-padded within the 14 bytes |

```
 0            2                                              16
 +-----+-----+------------------------------------------------+
 |  d_ino    |  d_name[14]  (NUL-padded, no length field)     |
 +-----+-----+------------------------------------------------+
```

Rules `dir_build` enforces for this format:

- Names longer than 14 bytes are **skipped** (`nl > 14` → `continue`) — the old
  filesystem simply could not represent them.
- A host inode whose low 16 bits are zero is rewritten to `1`
  (`(uint16_t)ino == 0` → `ino = 1`), because a zero `d_ino` is the on-disk
  marker for a *deleted* slot; emitting it would make the file vanish from the
  guest's `readdir`.
- The buffer grows in `16 * 64`-byte chunks, always `memset` to zero first, so
  the 14-byte name field is NUL-padded for free.

**4.2+ — variable `struct direct` in `DIRBLKSIZ` (512) blocks.** The FFS
format:

| field      | offset | width | notes |
|------------|-------:|------:|-------|
| `d_ino`    | 0      | 4     | `u_long`, little-endian |
| `d_reclen` | 4      | 2     | total record length, incl. header + padded name |
| `d_namlen` | 6      | 2     | name length, excluding NUL |
| `d_name`   | 8      | var   | `d_namlen` bytes + NUL, padded up to a 4-byte multiple |

```
 0        4        6        8                         d_reclen
 +--------+--------+--------+----------------------------+
 | d_ino  | reclen | namlen | d_name[]  NUL + 0..3 pad   |
 +--------+--------+--------+----------------------------+
```

The record length is `rl = 8 + ((nl + 1 + 3) & ~3)` — the 8-byte header plus the
name-plus-NUL rounded up to a 4-byte boundary. The defining FFS invariant is
that **a directory entry never straddles a `DIRBLKSIZ` boundary**, so a single
`read` of one 512-byte block always returns whole entries. `dir_build` keeps it:

- `blk` tracks the current block's start offset. If appending the next record
  would cross into the following block (`len - blk + rl > DIRBLKSIZ`), the block
  is *closed* — the **last** entry's `d_reclen` is stretched to cover the bytes
  to the block boundary (`buf[last+4..5] = blk + DIRBLKSIZ - last`), and
  `len`/`blk` advance — and the new record starts the fresh block.
- After the loop the final block's last entry is likewise stretched, so the
  buffer length is always a whole number of 512-byte blocks.
- Records with `rl > DIRBLKSIZ` are skipped; inode 0 is rewritten to 1.

**4.4 refinement (`Dir44`).** 4.4BSD (and NetBSD/OpenBSD after it) split the
`u_short d_namlen` at offset 6 into two bytes: `d_type`@6 and `d_namlen`@7. The
record is otherwise identical. When `Dir44` is set, `dir_build` writes
`d_type = 0` (`DT_UNKNOWN` — filling it would mean a `stat` per entry, and 4.4's
own `readdir(3)` does not rely on it) and `d_namlen`@7. Writing the 4.2 form to
a 4.4 guest would put the name length in the `d_type` byte and leave `d_namlen`
zero, so every name reads as empty — which is exactly what an OpenBSD `ls`
showed before `Dir44` was set for it. `Dir44` is on for the k44/net2/netbsd/
openbsd universes.

**Empty directory.** If a directory produced no records at all, `dir_build`
emits a single zeroed record — 16 bytes for V7, 512 for 4.2 — so a `read`
returns a well-formed empty block rather than nothing. (Real directories always
contain `.` and `..`; this is defensive.)

### 1.4 Serving read()

`apsim_syscall.c` case 3 checks `dir_find(fd)` first:

```c
if (ds) {                          /* directory snapshot */
    long avail = ds->len - ds->off;
    if (avail <= 0)  n = 0;                       /* EOF */
    else if ((uint64_t)n > (uint64_t)avail) n = (uint32_t)avail;
    guest_write(buf, ds->buf + ds->off, n);
    ds->off += n;
    rv = n;
    break;
}
```

The requested count is clamped to the bytes remaining; `avail <= 0` yields a
zero-length read, which is EOF exactly as the guest expects. (The in-code
comment flags a historical bug: the old guard `(long)n < 0` was *always false* on
an LP64 host, so a broken offset invariant could have turned a negative `avail`
into a gigantic unsigned count; the `(uint64_t)` comparison closes that.)

### 1.5 Serving lseek()

`apsim_syscall.c` case 19 makes `seekdir`/`telldir`/`rewinddir` work by treating
`off` as a byte cursor: `no = wh==0 ? o : wh==1 ? ds->off+o : ds->len+o`, clamped
to `[0, len]`, then `ds->off = rv = no`. That is exactly what `telldir` records
and `seekdir` replays; because the snapshot is frozen at `open`, the offsets stay
valid for the life of the fd.

### 1.6 Format selection (the era)

`Dir42` is chosen once, at startup, from two inputs (see
[07 — Process loading](07-process-loading.md)):

- **Explicit** `APSIM_DIRFMT` (`apsim.c`): sets `DirfmtExplicit` and
  `Dir42 = (strstr("4.2") || strstr("4.3") || strchr('n'))` — i.e. any of
  `4.2`, `4.3`, or an `n` (NetBSD) selects the FFS format.
- **Era default**, unless overridden: `Dir42 = (Kern >= 42) || Kopenbsd`. When
  the kernel era is auto-detected (`apsim_load.c`, scanning the text for 4.2-only
  syscall numbers), `Kern` is set to 42 or 41 and, if `!DirfmtExplicit`, `Dir42`
  follows. `Dir44 = K44 || Knet2 || Knetbsd || Kopenbsd` — the universes whose
  `dirent` splits `d_type` out of `d_namlen` (§1.3).

The v7/3BSD/4.1 ABIs are indistinguishable in a static binary, so the only split
that matters for the on-disk directory shape is `<= 4.1` vs `>= 4.2`, plus the
one-byte `Dir44` refinement on top of the 4.2 record.

NetBSD's `__getdents30` (case 390) is unrelated to `Dir42`: it reads the host
directory with `getdents64` on each call and re-encodes each entry into the
NetBSD `dirent` (`d_fileno` u64 @0, `d_reclen` u16 @8, `d_namlen` u16 @10,
`d_type` u8 @12, name @13, `reclen = (13 + len + 1 + 7) & ~7`), pushing
unconsumed entries back to the kernel with `lseek` when the guest buffer fills.
It is a live translator, not a snapshot; the two coexist because NetBSD binaries
never `read()` a directory fd.

---

## 2. Pathname remapping

All three helpers live in `apsim_lwp.c` (co-located with the LWP code only for
historical reasons; they are pure path utilities).

### 2.1 hostpath_nf — root-map without following

`apsim_io.c:hostpath_nf(gva)` reads a guest C string out of guest memory and
returns a host path in one of four static rotating 2048-byte buffers (four, so
several path arguments to one syscall can be live at once):

- A path under `/dev/` passes through **verbatim** — the controlling terminal,
  `/dev/null`, and especially `/dev/tty` (curses and `rogue` open it for
  raw-mode terminal I/O) must reach the real host devices, not a file inside the
  bundled root.
- Otherwise, an absolute path (`g[0] == '/'`) with a configured `Root` becomes
  `Root + g`.
- A relative path, or any path when no `Root` is set, is returned unchanged.

The `_nf` suffix is "no follow": it does **not** resolve a final absolute
symlink.

### 2.2 hostpath — root-map and re-root symlinks

`apsim_io.c:hostpath(gva)` is `hostpath_nf` followed by
`apsim_io.c:reroot_links(b, 2048)`. A guest tree extracted from a real
distribution is full of absolute symlinks like
`/usr/libexec/ld.elf_so -> /libexec/ld.elf_so`, whose targets must resolve
*inside* `APSIM_ROOT` (as they would under `chroot`), not on the host.
`reroot_links`:

- returns immediately if `!Root`, or if the path is under `/dev/` — `/dev/stdin`
  is itself an absolute symlink (`/proc/self/fd/0`) that must resolve on the
  host;
- otherwise `readlink`s up to 8 times, and for each hop whose target is
  *absolute* (`t[0] == '/'`) rewrites the buffer to `Root + t`. A relative
  target, a non-link, or a read error stops the loop — the host kernel resolves
  relative links naturally, and only absolute targets need rewriting.

### 2.3 The follow / no-follow split

`hostpath` (follows) is used by the syscalls that should act on the *target* of
a symlink: `open`, `stat`, `chdir`, `execve`, `connect`/`bind` (AF_UNIX),
`statvfs`, and so on.

`hostpath_nf` (does not follow) is used by the *l-family* and
link-manipulating calls — `lstat`, `readlink`, `unlink`, `rename`, `symlink`,
`rmdir` — which must operate on the link object itself. If those re-rooted the
final link, a guest `unlink()` of a symlink would delete the link's *target*
instead of the link.

`apsim_io.c:hostpath_s(const char *g)` applies the same rule to a host-side C
string that never sat in guest memory — the loader uses it for a `PT_INTERP`
path such as `/libexec/ld.elf_so`. `apsim_io.c:gstr(gva)` reads a guest string
with **no** mapping at all, for arguments that are not paths.

### 2.4 This is convenience, not confinement

`APSIM_ROOT` presents a bundled guest root, but it is *not* a jail. Relative
paths, `..` traversal, and every `/dev/` path bypass the prefix, and the guest
runs with the full privileges of the invoking host user. Path remapping is a
usability feature (run a whole 4.3BSD userland out of a directory), not a
security boundary — see [11 — Threat model](11-threat-model.md).

---

## 3. errno translation

`apsim_io.c:errno_h2g(e)` maps a host (Linux) errno to the guest (BSD/NetBSD)
number. `apsim_io.c:syscall_ret` calls it on every error return:

```c
if (err) { CC_C = 1; R[0] = (uint32_t)errno_h2g(err); }   /* carry set = error */
```

### 3.1 Why it is not a passthrough

The first 34 errno values are the shared 7th-Edition inheritance
(`EPERM`=1 … `ERANGE`=34) and are numerically identical on Linux and BSD, so
they pass through unchanged (`default: return e`). **Above 34, Linux and BSD
diverge completely.** Two consequences the in-code comment calls out:

- `EAGAIN` and `EDEADLK` are **literally swapped**. On Linux `EAGAIN`=11 and
  `EDEADLK`=35; on BSD `EDEADLK`=11 and `EAGAIN`/`EWOULDBLOCK`=35. So
  `errno_h2g(EAGAIN)` returns 35 and `errno_h2g(EDEADLK)` returns 11.
- The entire **socket error range** that Linux packs at 88–115 sits at 36–61 on
  BSD. A raw passthrough made a NetBSD guest's `perror` mis-decode results — the
  comment's example is Linux `ECONNREFUSED` (111) printing as the guest's
  message for number 111 ("Previous owner died") instead of "Connection
  refused". Every socket error would name the wrong condition.

Because v7/System-III guests never produced an errno above 34, this table is
harmless for them; the BSD numbering it targets is common to 4.2/4.3 and NetBSD.

### 3.2 The notable mappings

| host (Linux) errno | guest (BSD) | | host (Linux) errno | guest (BSD) |
|---|---:|---|---|---:|
| `EDEADLK` (35)          | 11 | | `ETOOMANYREFS`     | 59 |
| `EAGAIN`/`EWOULDBLOCK`  | 35 | | `ETIMEDOUT`        | 60 |
| `EINPROGRESS`           | 36 | | `ECONNREFUSED`     | 61 |
| `EALREADY`              | 37 | | `ELOOP`            | 62 |
| `ENOTSOCK`              | 38 | | `ENAMETOOLONG`     | 63 |
| `EDESTADDRREQ`          | 39 | | `EHOSTDOWN`        | 64 |
| `EMSGSIZE`              | 40 | | `EHOSTUNREACH`     | 65 |
| `EPROTOTYPE`            | 41 | | `ENOTEMPTY`        | 66 |
| `ENOPROTOOPT`           | 42 | | `EDQUOT`           | 69 |
| `EPROTONOSUPPORT`       | 43 | | `ESTALE`           | 70 |
| `ESOCKTNOSUPPORT`       | 44 | | `ENOLCK`           | 77 |
| `EOPNOTSUPP`            | 45 | | `ENOSYS`           | 78 |
| `EPFNOSUPPORT`          | 46 | | `EIDRM`            | 82 |
| `EAFNOSUPPORT`          | 47 | | `ENOMSG`           | 83 |
| `EADDRINUSE`            | 48 | | `EOVERFLOW`        | 84 |
| `EADDRNOTAVAIL`         | 49 | | `EILSEQ`           | 85 |
| `ENETDOWN`..`ENOTCONN`  | 50..57 | | *(1..34)*      | passthrough |
| `ESHUTDOWN`             | 58 | | *(anything else)*  | verbatim |

The socket cluster 38–61 is contiguous and mirrors BSD `sys/errno.h` exactly, so
a guest's static `strerror`/`perror` table lines up.

---

## 4. stat, statfs, and statvfs

The guest kernel would fill a `struct stat` in guest memory; apsim lays out the
host's `struct stat` at the offsets the guest was compiled to read. Because the
layout is frozen per era and reused across generations of a lineage, there is one
**shaped writer per layout**, and the syscall remap routes each `stat` number to
the writer for that number's era (never juggling numbers to reach a layout — see
[04 §3.2](04-syscalls.md)). §4.2–4.4 cover the three original layouts; §4.6 the
later ones (4.4/COMPAT_30/OpenBSD); §4.7 the `statfs` family; §4.5 `statvfs`.

### 4.1 map_uid / map_gid

`apsim_io.c:map_uid`/`map_gid` translate ownership as the guest should see
it: a file owned by the *invoking host user* is reported as owned by the guest
identity `Guid`/`Ggid` (`APSIM_UID`/`APSIM_GID`, default 1).

```c
uint32_t map_uid(uid_t u) { return u == getuid() ? (uint32_t)Guid : (uint32_t)u; }
uint32_t map_gid(gid_t g) { return g == getgid() ? (uint32_t)Ggid : (uint32_t)g; }
```

So `APSIM_UID=0` makes the guest's own files appear root-owned, letting a guest
that checks `st_uid == 0` behave. The mapping is applied only by the **NetBSD**
stat variant (§4.4); the 4.1 and 4.2 variants write the raw host uid.

### 4.2 put_guest_stat — the 32-byte 4.1 layout

`apsim_io.c:put_guest_stat(dst, st)`:

| offset | width | field | offset | width | field |
|---:|---:|---|---:|---:|---|
| 0  | 2 | `st_dev`  | 12 | 2 | `st_rdev` |
| 2  | 2 | `st_ino` (low 16) | 14 | 2 | pad (0) |
| 4  | 2 | `st_mode` | 16 | 4 | `st_size` |
| 6  | 2 | `st_nlink`| 20 | 4 | `st_atime` |
| 8  | 2 | `st_uid`  | 24 | 4 | `st_mtime` |
| 10 | 2 | `st_gid`  | 28 | 4 | `st_ctime` |

Inode is truncated to 16 bits; times are 32-bit `time_t`.

### 4.3 put_guest_stat42 — the 64-byte 4.2 layout

4.2BSD grew `struct stat`: a 4-byte inode, spare-padded time fields, and
`st_blksize`/`st_blocks` — 64 bytes on the VAX (pcc aligns `long` to 4). The
calls got new numbers (38/40/62 for `stat`/`lstat`/`fstat`) so the old 18/28
could keep the 4.1 layout. `apsim_io.c:put_guest_stat42(d, st)`:

| offset | width | field | offset | width | field |
|---:|---:|---|---:|---:|---|
| 0  | 2 | `st_dev`  | 28 | 4 | `st_atime` spare (0) |
| 4  | 4 | `st_ino`  | 32 | 4 | `st_mtime` |
| 8  | 2 | `st_mode` | 36 | 4 | spare (0) |
| 10 | 2 | `st_nlink`| 40 | 4 | `st_ctime` |
| 12 | 2 | `st_uid`  | 44 | 4 | spare (0) |
| 14 | 2 | `st_gid`  | 48 | 4 | `st_blksize` = 1024 |
| 16 | 2 | `st_rdev` | 52 | 4 | `st_blocks` = ⌈size/512⌉ |
| 20 | 4 | `st_size` | 56 | 8 | `st_spare4[2]` (0) |
| 24 | 4 | `st_atime`| | | |

The comment notes the only fields `as`/`ld`/`cc` actually read are dev, ino,
mode, size, and the times.

### 4.4 put_guest_stat_nb — the 124-byte NetBSD "50" layout

The NetBSD `__stat50` family uses 64-bit `dev`/`ino`/`off`/`time_t` with
`timespec` fields. The VAX `BIGGEST_ALIGNMENT` is 32 bits, so every field packs
at 4-byte alignment; the total is 124 bytes. `apsim_io.c:put_guest_stat_nb`:

| offset | width | field | notes |
|---:|---:|---|---|
| 0   | 8 | `st_dev`   | 64-bit |
| 8   | 4 | `st_mode`  | |
| 12  | 8 | `st_ino`   | 64-bit |
| 20  | 4 | `st_nlink` | |
| 24  | 4 | `st_uid`   | **`map_uid`** |
| 28  | 4 | `st_gid`   | **`map_gid`** |
| 32  | 8 | `st_rdev`  | 64-bit |
| 40  | 12| `st_atim`  | {sec64, nsec}; only low 32 of sec filled |
| 52  | 12| `st_mtim`  | |
| 64  | 12| `st_ctim`  | |
| 76  | 12| `st_birthtim` | 0 |
| 88  | 8 | `st_size`  | 64-bit |
| 96  | 8 | `st_blocks`| 64-bit |
| 104 | 4 | `st_blksize` | defaults to 1024 |
| 108 | 16| `flags`,`gen`,`spare[2]` | 0 |

Only the low 32 bits of each time's seconds are written — every date these
binaries produce fits.

### 4.5 put_guest_statvfs — the 3268-byte NetBSD statvfs

`apsim_io.c:put_guest_statvfs(g, hpath, fd)` fills the modern NetBSD
`struct statvfs` from a host `fstatvfs(fd)` (fd ≥ 0) or `statvfs(hpath)`
(otherwise, defaulting to `/`). The whole structure is zeroed first, then:

| offset | width | field | filled with |
|---:|---:|---|---|
| 0   | 4 | `f_flag`      | 0 |
| 4   | 4 | `f_bsize`     | `sv.f_bsize` (default 512) |
| 8   | 4 | `f_frsize`    | `sv.f_frsize` (default 512) |
| 12  | 4 | `f_iosize`    | `sv.f_bsize` (default 8192) |
| 16  | 8×4 | `f_blocks`,`f_bfree`,`f_bavail`,`f_bresvd` | 64-bit; `bresvd` = 0 |
| 48  | 8×4 | `f_files`,`f_ffree`,`f_favail`,`f_fresvd`  | 64-bit; `fresvd` = 0 |
| 80  | 32| r/w I/O stats | 0 |
| 112 | 8 | `f_fsidx`     | 0 |
| 120 | 4 | `f_fsid`      | 0 |
| 124 | 4 | `f_namemax`   | `sv.f_namemax` (default 255) |
| 128 | 4 | `f_owner`     | `Guid` |
| 132 | 32| `f_spare[4]`  | 0 |
| 164 | 32  | `f_fstypename`  | `"ffs"` |
| 196 | 1024| `f_mntonname`   | `"/"` |
| 1220| 1024| `f_mntfromname` | `"/dev/ra0a"` |
| 2244| 1024| `f_mntfromlabel`| 0 |

64-bit fields go through the local `w64` helper (two little-endian `w32`s).
The whole host filesystem holding the target is presented to the guest as a
single mounted `ffs` root. The syscalls served are the `...190`/`...90`
compat-numbered ones: `__statvfs190` (484), `__fstatvfs190` (485), and
`__getvfsstat90` (483), which reports exactly one mount. `opendir(3)` gates on
`__fstatvfs190` for `MNT_UNION`/NFS detection, so presenting real host free-space
numbers under an `ffs` guise is enough to satisfy it.

### 4.6 The later stat layouts (4.4, COMPAT_30, OpenBSD)

The 4.2 layout was not the last. Four more shaped writers cover the eras the
universe set now spans; each takes the same host `struct stat` and differs only
in offsets and field widths, verified against that release's own `sys/stat.h` +
`_types.h`:

| writer | size | used by | shape notes |
|---|---:|---|---|
| `put_guest_stat44` | 96 | 4.4/Lite (also NetBSD COMPAT_12, 188-190) | 4-byte ino, `st_mode`@8, quad `st_size`/`st_blocks`, `st_blksize`@64 |
| `put_guest_stat_nb30` | 100 | NetBSD COMPAT_30 (278-280 / 387-389) | `dev`@0, `mode`@4, quad `ino`@8, 32-bit-time 8-byte `timespec`s, `birthtim`@56, quad `size`@64 |
| `put_guest_stat_obsd32` | 112 | OpenBSD 2.7-5.4 (291-293) | **not** 4.4's 96: OpenBSD widened `mode_t`/`nlink_t` to 32-bit and added `st_lspare0`@28, so `st_blksize` lands at 72, not 64 — the bug that left `ls` reading a zero block size and getting empty directories |
| `put_guest_stat_obsd64` | 128 | OpenBSD 5.5-5.8 (`Kobsd64`; 38/40/53) | 64-bit `ino`/`time`/`off`/`blkcnt`; `mode`@0, `dev`@4, quad `ino`@8, `blksize`@96 |

`put_guest_stat_obsd` is the dispatcher: `put_guest_stat_obsd64` under `Kobsd64`,
else `put_guest_stat_obsd32`. The lesson recorded in the code: an OpenBSD struct
is *not* a 4.4 struct just because it descends from one — the widths come from the
release's own `_types.h`.

### 4.7 statfs — the filesystem-stat family

`df` and `mount` read a `struct statfs` (distinct from the newer `statvfs`).
Two shaped writers, both fed from a host `statvfs`:

- `put_guest_statfs44` (256 bytes, `MNAMELEN` 90) — 4.4BSD `statfs`, for `statfs`
  (157) / `fstatfs` (158).
- `put_guest_statfs_obsd` (562 bytes) — OpenBSD's much larger `statfs`: 64-bit
  block/inode counts, no `f_type`, four `MNAMELEN`-90 name buffers, and a
  160-byte `mount_info` union. OpenBSD moved the whole family onto numbers
  **62/63/64** (`getfsstat`/`statfs`/`fstatfs`), which the OpenBSD remap routes
  here; `getfsstat` reports exactly one mount (the guest root), returning count 1.

---

## 5. Terminal and termios translation

Interactive and `curses` guests need the tty line discipline to reflect the mode
they request (raw / cbreak / echo / window size). apsim owns no terminal state of
its own — it reflects the guest's request onto the *host* `termios` of the
underlying fd. `apsim_io.c:do_tty(fd, request, argp)` is the single entry point
(returns an errno, 0 = ok), reached from `stty` (case 31 → `B_TIOCSETP`), `gtty`
(case 32 → `B_TIOCGETP`), and `ioctl` (case 54, request verbatim).

`do_tty` switches on `request & 0xffff`, deliberately masking off the VAX
`_IOR`/`_IOW` direction-and-size bits so the same code matches old-style and
new-style ioctl encodings.

### 5.1 The two paths

**sgtty (4.1 and earlier).** The old 6-byte `struct sgttyb`
(`char ispeed, ospeed, erase, kill; short flags`) with these flag bits:

| bit | value | meaning |
|---|---:|---|
| `SG_XTABS`  | 0x0400 | expand tabs (recognized, not applied) |
| `SG_RAW`    | 0x0020 | raw mode |
| `SG_CRMOD`  | 0x0010 | map CR/LF on output (`OPOST`) |
| `SG_ECHO`   | 0x0008 | echo input |
| `SG_CBREAK` | 0x0002 | cbreak (character-at-a-time, signals on) |

`apsim_io.c:guest_flags_of(fd)` derives these from the host `termios`
(`tcgetattr`; returns −1 = "not a tty" → `ENOTTY`): `ECHO`→`SG_ECHO`; `!ICANON`
→ `SG_CBREAK` if `ISIG` else `SG_RAW`; `OPOST`→`SG_CRMOD`.
`apsim_io.c:apply_guest_flags(fd, fl)` does the reverse onto the current host
`termios`: `SG_RAW` calls `cfmakeraw`; otherwise it sets `ISIG|IEXTEN`, toggles
`ICANON` from `SG_CBREAK`, `ECHO` from `SG_ECHO`, and `OPOST` from `SG_CRMOD`,
then `tcsetattr(TCSANOW)`. (`APSIM_TTYDBG` prints the decoded flags to stderr.)

**termios (NetBSD).** The 44-byte NetBSD `struct termios`:
`c_iflag@0`, `c_oflag@4`, `c_cflag@8`, `c_lflag@12`, `c_cc[20]@16`,
`c_ispeed@36`, `c_ospeed@40`. Both the flag-bit *values* and the `c_cc[]`
*indices* differ from the host, so `apsim_io.c:termios_h2g` and `termios_g2h`
translate the bits that matter for interactive / job-control use.

### 5.2 The NetBSD termios flag bits

| flag word | guest bit (`NBT_*`) | value | host bit |
|---|---|---:|---|
| iflag | `NBT_BRKINT` | 0x2 | `BRKINT` |
| iflag | `NBT_ISTRIP` | 0x20 | `ISTRIP` |
| iflag | `NBT_INLCR`  | 0x40 | `INLCR` |
| iflag | `NBT_IGNCR`  | 0x80 | `IGNCR` |
| iflag | `NBT_ICRNL`  | 0x100 | `ICRNL` |
| iflag | `NBT_IXON`   | 0x200 | `IXON` |
| iflag | `NBT_IXOFF`  | 0x400 | `IXOFF` |
| oflag | `NBT_OPOST`  | 0x1  | `OPOST` |
| oflag | `NBT_ONLCR`  | 0x2  | `ONLCR` |
| lflag | `NBT_ECHOE`  | 0x2  | `ECHOE` |
| lflag | `NBT_ECHOK`  | 0x4  | `ECHOK` |
| lflag | `NBT_ECHO`   | 0x8  | `ECHO` |
| lflag | `NBT_ECHONL` | 0x10 | `ECHONL` |
| lflag | `NBT_ECHOCTL`| 0x40 | `ECHOCTL` |
| lflag | `NBT_ISIG`   | 0x80 | `ISIG` |
| lflag | `NBT_ICANON` | 0x100 | `ICANON` |
| lflag | `NBT_IEXTEN` | 0x400 | `IEXTEN` |
| lflag | `NBT_TOSTOP` | 0x400000 | `TOSTOP` |
| lflag | `NBT_NOFLSH` | 0x80000000 | `NOFLSH` |

The `c_cc[]` control characters are remapped by index through the `nbt_cc[]`
table (`{NetBSD index, host index}`):

| meaning | NB idx | host | meaning | NB idx | host |
|---|---:|---|---|---:|---|
| `VEOF`    | 0  | `VEOF`     | `VSUSP`    | 10 | `VSUSP` |
| `VEOL`    | 1  | `VEOL`     | `VSTART`   | 12 | `VSTART` |
| `VERASE`  | 3  | `VERASE`   | `VSTOP`    | 13 | `VSTOP` |
| `VWERASE` | 4  | `VWERASE`  | `VLNEXT`   | 14 | `VLNEXT` |
| `VKILL`   | 5  | `VKILL`    | `VDISCARD` | 15 | `VDISCARD` |
| `VREPRINT`| 6  | `VREPRINT` | `VMIN`     | 16 | `VMIN` |
| `VINTR`   | 8  | `VINTR`    | `VTIME`    | 17 | `VTIME` |
| `VQUIT`   | 9  | `VQUIT`    | | | |

`termios_h2g` writes the guest flags, sets `c_cflag` to a fixed `0x1500`
(≈ `CS8|CREAD`; unused by the emulator) and both speeds to 9600, and copies the
`c_cc[]` by meaning. `termios_g2h` **overlays** only the translatable guest flag
bits onto the *current* host `termios` — it clears then re-sets each managed bit,
leaving the `c_cflag` and line speed the host chose for the pty untouched.

### 5.3 The ioctl codes

Guest ioctl request numbers (`B_TIOC*`, the low 16 bits of the VAX code):

| code | value | action in `do_tty` |
|---|---:|---|
| `B_TIOCGETP`  | 0x7408 | fill `sgttyb`: speeds = 13 (`B9600`), erase = 0177 (DEL), kill = 025 (^U), flags = `guest_flags_of` |
| `B_TIOCSETP`  | 0x7409 | `apply_guest_flags(fd, r16(argp+4))` |
| `B_TIOCSETN`  | 0x740a | same as `SETP` (no drain distinction here) |
| `B_TIOCFLUSH` | 0x7410 | accepted, no-op |
| `B_TIOCGWINSZ`| 0x7468 | `_IOR('t',104)`: zero the `winsize`, then `ioctl(TIOCGWINSZ)`; write rows@0, cols@2, xpixel@4, ypixel@6 |
| `B_TIOCGPGRP` | 0x7477 | `_IOR('t',119)`: `w32(argp, tcgetpgrp(fd))` |
| `B_TIOCSPGRP` | 0x7476 | `_IOW('t',118)`: `tcsetpgrp(fd, r32(argp))` |
| `0x7413`      | `TIOCGETA` | `tcgetattr` → `termios_h2g` |
| `0x7414/5/6`  | `TIOCSETA`/`W`/`F` | `tcgetattr` (keep host cflag/speed) → `termios_g2h` → `tcsetattr` with `TCSANOW`/`TCSADRAIN`/`TCSAFLUSH` |

Any other ioctl on a real tty is accepted silently (`return 0`); on a non-tty fd
`do_tty` returns `ENOTTY`. For `B_TIOCGWINSZ`, a zeroed `winsize` (host has no
size) makes the guest fall back to the termcap `li#`/`co#` entries, and a real
host size is reported when available.

---

## 6. Sockets

Sockets are **opt-in** via `APSIM_NET` (the global `Gnet`); with it off, `socket`
and `socketpair` return `EAFNOSUPPORT`. The reason is scope: `AF_INET` gives the
guest *real host network access* — a 1983 binary would be making live TCP
connections from your machine — so it is disabled by default.

The 4.2BSD socket API is the direct ancestor of Linux's: `AF_UNIX`=1,
`AF_INET`=2, `SOCK_STREAM`=1, and `struct sockaddr`/`sockaddr_in` are
byte-compatible, so the calls themselves pass straight through to the host
socket layer. Only the address structure's framing and the `SOL_SOCKET` option
numbers need translation.

### 6.1 sockaddr in (guest → host)

`apsim_io.c:sockaddr_g2h(gaddr, ss)` returns the host `addrlen`, or −1 for an
unsupported family. The subtlety is *where the family byte lives*:

```c
int fam = Knetbsd ? rb(gaddr + 1) : r16(gaddr);
```

4.2BSD lays out `{ u_short sa_family; ... }`; the 4.3-Reno/NetBSD form is
`{ u_char sa_len; u_char sa_family; ... }`. Reading a 16-bit family under NetBSD
would yield `sa_len | (sa_family << 8)`, and every `connect()` failed "address
family not supported" — hence the universe-dependent read.

- **`AF_INET`**: a 16-byte `sockaddr_in`; `sin_port` (@+2) and `sin_addr` (@+4)
  are copied **verbatim** (both already network byte order).
- **`AF_UNIX`**: the path (@+2) is run through `hostpath` and mapped under
  `APSIM_ROOT` into `sun_path`; the returned length is
  `2 + strlen(sun_path) + 1`.

### 6.2 sockaddr out (host → guest)

`apsim_io.c:sockaddr_h2g(sa, gaddr, glenp)` writes the 16-byte generic form back
(used by `accept`, `getsockname`, `getpeername`, `recvfrom`). The family byte(s)
match the universe — NetBSD gets `sa_len = 16` at byte 0 and the family at
byte 1; BSD gets the family as a little-endian `u_short` at byte 0 — and for
`AF_INET` the port/addr are copied verbatim. `glenp`, when non-zero, receives 16.

### 6.3 Socket options

`apsim_io.c:sockopt_g2h(lvl, opt, hl, ho)` translates only `SOL_SOCKET` (guest
level `0xffff`): the option numbers differ (`SO_DEBUG`=0x0001, `SO_REUSEADDR`
=0x0004, `SO_KEEPALIVE`=0x0008, `SO_DONTROUTE`=0x0010, `SO_BROADCAST`=0x0020,
`SO_LINGER`=0x0080, `SO_OOBINLINE`=0x0100, `SO_SNDBUF`=0x1001, `SO_RCVBUF`
=0x1002, `SO_ERROR`=0x1007, `SO_TYPE`=0x1008). `IPPROTO_IP`/`IPPROTO_TCP` option
numbers already align with Linux and pass through. An unmapped option returns −1;
`setsockopt`/`getsockopt` then quietly succeed (writing zeros for the getter) so
a guest tuning an option apsim does not model is not fatally broken.

### 6.4 The socket syscalls

`socket` (97, `__socket30` 394), `socketpair` (135), `bind` (104), `connect`
(98), `listen` (106), `accept` (99), `send`/`recv` (101/102),
`sendto`/`recvfrom`, `sendmsg`/`recvmsg`, `setsockopt`/`getsockopt` (105/118),
`getsockname`/`getpeername` (150/141). The blocking ones — `connect`, `accept`,
and the recv/send family — drop the GIL around the host call so a sibling LWP can
run while they wait ([06](06-lwp-gil-threads.md)); payload buffers move through
`guest_read`/`guest_write`, bounded by `GIOMAX` (§10).

---

## 7. System V IPC

Enabled by the SVR2 universe (`Ksvr2`, `VAX11_UNIVERSE=svr2`). The three VAX
SVR2 multiplexed calls — `msgsys` (49), `semsys` (53), `shmsys` (52) — each take
a leading sub-op selector and translate to host SysV IPC. The `IPC_CREAT`/`EXCL`/
`NOWAIT` flags and the `IPC_RMID`/`SET`/`STAT` commands are identical to the
host's; only the sem-specific `semctl` commands differ. The real translation
work is that `long`/`time_t` widen 4→8 on the LP64 host, so every `*id_ds`
control structure is converted **field by field** between the host's 64-bit
layout and the guest's packed 32-bit VAX layout.

Because a guest `fork()` is a real host `fork()`, a host IPC object created in
one guest process is inherited by its children exactly as on a real SVR2 kernel.

### 7.1 ipc_perm

Guest `struct ipc_perm` (16 bytes): `uid@0 gid@2 cuid@4 cgid@6 mode@8 seq@10`
(all `u_short`) and `key@12` (`long`). `apsim_io.c:ipcperm_h2g` writes all seven;
`apsim_io.c:ipcperm_g2h` reads back only the user-settable `uid`, `gid`, `mode`
(for `IPC_SET`).

### 7.2 msqid_ds / semid_ds / shmid_ds

| struct | function | guest layout (size) |
|---|---|---|
| `msqid_ds` | `msqid_h2g` / `msqid_g2h` | `perm@0` `cbytes@24` `qnum@26` `qbytes@28` `lspid@30` `lrpid@32` `stime@36` `rtime@40` `ctime@44` (48B) |
| `semid_ds` | `semid_h2g` | `perm@0` `nsems@20` `otime@24` `ctime@28` (32B) |
| `shmid_ds` | `shmid_h2g` | `perm@0` `segsz@16` `reg_rw@20` `reg_ro@24` `lpid@28` `cpid@30` `nattch@32` `cnattch@34` `atime@36` `dtime@40` `ctime@44` (48B) |

`cbytes`/`qnum`/`qbytes` are 16-bit on SVR2, so host values (Linux `MSGMNB` is
65536) are run through `apsim_io.c:clamp16` (saturate at 0xffff). `msqid_g2h`
(`IPC_SET`) touches only `perm` + `qbytes`. The shmid region pointers are
kernel-internal and presented as 0.

`apsim_io.c:semcmd_g2h` maps the SVR2 `semctl` command numbers to the host's,
since they differ: 0→`IPC_RMID`, 1→`IPC_SET`, 2→`IPC_STAT`, 3→`GETNCNT`,
4→`GETPID`, 5→`GETVAL`, 6→`GETALL`, 7→`GETZCNT`, 8→`SETVAL`, 9→`SETALL`
(others → −1 = `EINVAL`).

### 7.3 Shared memory: guest pages point into a host segment

Shared memory is the one IPC object that is not just a structure conversion. An
attached segment's **guest pages point directly into a host SysV segment**. The
bookkeeping is `struct shmatt { uint32_t gva, npg; unsigned char *host; int id; }`
and `Shmatt[SHMATT_MAX]` (`SHMATT_MAX` = 16).

On `shmat` (`apsim_syscall.c` case 52, sub-op 0):

1. `shmctl(IPC_STAT)` gets the host segment size; `npg = ⌈segsz/PGSZ⌉`.
2. an attach address is chosen — the guest's requested `addr` (page-aligned, or
   `SHM_RND`-rounded), or the kernel-chosen `Shm_next` (starting `0x50000000`,
   bumped past the segment plus a guard page);
3. overlap with a live attachment is refused (`EINVAL`);
4. `shmat(sid, 0, 0)` attaches on the host side (**always read-write** — apsim
   has no per-page protection, so a host-RO page would turn a guest store into a
   host `SIGSEGV`; `SHM_RDONLY` thus reads correctly but does not trap writes);
5. for each page, `set_page(gva + k·PGSZ, host + k·PGSZ)` points the guest
   page-table slot at the host segment's memory.

From then on every guest process attached to the same id reads and writes the
same physical bytes. Two properties fall out of the guest page table
([01 — The guest machine](01-guest-machine.md#) covers `set_page`/`shm_att_of`):

- **`fork` shares it.** A real host `fork()` inherits the host `shmat` mapping,
  so the child's guest pages point at the same segment — SVR2 `fork` semantics
  for free. Ordinary (`calloc`'d) guest pages stay private to each process.
- **These pointers are never `free`d.** `set_page` and `mem_reset` consult
  `shm_att_of(va)` and skip freeing any page inside an attachment; the memory
  belongs to the host segment, not to `malloc`. `exec` (`mem_reset`) detaches
  every attachment with `shmdt`.

`shmdt` (sub-op 2) reverses it: `set_page(..., 0)` forgets each slot *without*
freeing, then `shmdt` the host mapping. `shmctl IPC_STAT` (sub-op 1) fills the
guest `shmid_ds` via `shmid_h2g`; `shmget` (sub-op 3) passes through.

---

## 8. /proc scanning for ps

With the real-fork model, **every guest process is a host process**, so the
guest's process table is exactly the set of live host processes running this same
apsim binary. `ps` works by synthesizing the process-table sysctl from `/proc` —
NetBSD reads `KERN_PROC2` (§8.2), OpenBSD the older `KERN_PROC` (§8.4), both fed
by the one scanner (§8.1).

### 8.1 hostproc_scan

`apsim_io.c:hostproc_scan(hp, max)` enumerates `/proc`, keeping only entries
whose `/proc/N/exe` symlink equals our own `/proc/self/exe` (read once and
cached) — i.e. other guest processes, not unrelated host processes. For each, it
parses `/proc/N/stat`: the command name is taken from between the parentheses
(located with `strrchr(')')`, since a comm can contain `(`), and the rest is
`sscanf`'d for state, ppid, pgrp, session, tty, utime, stime, and starttime into

```c
struct hostproc { int pid,ppid,pgrp,sess,tty; char st; char comm[32];
                  unsigned long long utime,stime,starttime; };
```

The guest program *name* comes from `/proc/N/comm`, which `load_image` publishes
at every image load via `prctl(PR_SET_NAME)` — so `ps` shows the guest program's
name, not `apsim`.

### 8.2 kp2_fill

`apsim_io.c:kp2_fill(g, h, elemsz)` lays out one NetBSD `struct kinfo_proc2`
(`KP2_SZ` = 680; layout verified identical under 4- and 8-byte alignment, so the
absolute offsets are safe on any host). It zero-fills `elemsz` bytes first, then
writes fields through the bounded `KP2W(off, v)` macro, which stores only when
`off + 4 <= elemsz` — so a guest that asks for a smaller element gets a correct
prefix and never an out-of-bounds write. The notable offsets:

| offset | field | value |
|---:|---|---|
| 104 | `p_eflag`   | `EPROC_CTTY` (0x01) if it has a tty |
| 112 | `p_flag`    | `P_CONTROLT|P_SINTR` (sleeps show `S`, not `D`) |
| 116/120/124/128 | pid / ppid / sess / pgrp | from `hostproc` |
| 132 | `p_tpgid`   | pgrp if it has a tty |
| 136–152 | uid/euid/gid/egid/svgid | `Guid`/`Ggid` |
| 216 | `p_ngroups` | 1 |
| 220 | `p_tdev`    | tty, or `NODEV` (0xffffffff) |
| 228 | `p_cpticks` | (utime+stime)/HZ seconds |
| 360 | `p_stat`    | `R`→7 onproc, `T/t`→4 stop, `Z`→5 zombie, else 3 sleep |
| 363 | `p_nice`    | 20 (`NZERO`; else `ps` flags `<`) |
| 368 | `p_comm`    | name (≤ 23 bytes) |
| 432–444 | vm page counts | fiction (64/16/32/8) |
| 448 | `p_uvalid`  | 1 |
| 456 | `p_ustart_sec` | now − uptime + starttime/HZ |
| 464/472 | user/sys time | seconds |
| 608 | `p_realflag`| `P_CONTROLT` if tty |
| 616/624 | `p_nlwps`/`p_nrlwps` | 1 |
| 632 | `p_realstat`| `SZOMB` (5) or `SACTIVE` (2) |
| 640/644 | `p_svuid`/`p_svgid` | `Guid`/`Ggid` |
| 648 | `p_ename`   | `"netbsd"` |

### 8.3 The sysctl case

`apsim_syscall.c` case 202 (`__sysctl`) recognizes `KERN_PROC2` (top =
`CTL_KERN` 1, sub = 47) with a `{op, arg, elemsz, count}` name tail. It scans
with `hostproc_scan`, filters by `op` (1 = PID, 2 = PGRP, 3 = SESSION, 4 = TTY,
5/6 = UID/RUID matched against `Guid`, else ALL), and copies out with `kp2_fill`.
The count limit caps the copy-out only — the *sizing* call (`kvm_getproc2` passes
a null buffer with count 0) must report everything plus one element of padding,
so `ps`'s buffer absorbs processes that appear between sizing and fetch. A
companion `KERN_LWP` case (sub = 64) reports one LWP per process, because `ps`
cross-checks the two and rejects a process whose LWP list is missing.

### 8.4 kp_fill_obsd — OpenBSD's KERN_PROC

OpenBSD `ps` uses the older `KERN_PROC` node (sub = 66), which returns the
smaller `struct kinfo_proc` (`KP_OBSD_SZ` = 608, different offsets from NetBSD's
`kinfo_proc2`). `apsim_io.c:kp_fill_obsd` marshals it — same `hostproc` source,
same bounded-write discipline, a second layout: `p_pid`@108, `p_tdev`@212 (or
`NODEV`), `p_stat`@304, `p_nice`@307, `p_comm`@312, and crucially `p_uvalid`@400
set nonzero so `ps` trusts the following `p_uutime`/`p_ustime` timevals (else the
`TIME` column stays blank). The case (`__sysctl` sub = 66, gated `Kopenbsd` since
NetBSD reuses 66's neighbours differently) reuses the same `{op, arg, elemsz,
count}` tail and `op` filter as `KERN_PROC2`. The scalar MIBs `ps` probes first
(`KERN_ARND`, `KERN_CCPU`/`KERN_FSCALE`, `HW_PHYSMEM64`) are answered under both
NetBSD and OpenBSD MIB numbers in the same case. This is what makes OpenBSD `ps
-ax`/`aux`/`-lax` render; bare `ps` shows only its header, correctly, because
apsim has no controlling tty for the default filter to match.

---

## 9. kqueue / kevent

A minimal `kqueue` for the handful of guests that use it — chiefly `tail -f`,
which sleeps in `kevent` and re-reads on `NOTE_WRITE`. NetBSD-only.

```c
struct kqev { int live; uint32_t ident,filter,flags,fflags,udata;
              off_t vsize; time_t vmtime; nlink_t vnlink;
              int64_t tnext_ms, tival_ms; };
struct kq   { int fd; struct kqev ev[KQEV_MAX]; };   /* KQEV_MAX = 32 */
struct kq   Kq[KQ_MAX];                              /* KQ_MAX   = 8  */
```

### 9.1 The kqueue fd

`apsim_syscall.c` case 455 (`kqueue`/`kqueue1`) allocates a `Kq` slot and opens a
placeholder host fd — a read-only `/dev/null` (with `O_CLOEXEC` when
`kqueue1(O_CLOEXEC)`) — purely so the guest's fd numbering and `close()` behave
like a real descriptor. The filters live entirely in the side table `Kq[i].ev[]`,
not in any host kqueue. `apsim_io.c:kq_find(fd)` maps an fd back to its
`struct kq` (`fd <= 0` = "free slot, never a kqueue"); `close` clears `q->fd = 0`.

### 9.2 kevent

`apsim_syscall.c` case 435/501 (`__kevent50`/`__kevent100`) reads 28-byte guest
`kevent` records (`ident@0 filter@4 flags@8 fflags@12 data@16(i64) udata@24`).
It first applies the changelist: `EV_DELETE` (flag 0x0002) clears a matching
filter; `EV_ADD` (0x0001) inserts/updates one, capturing a baseline for the
vnode filter (`fstat` size/mtime/nlink) and the interval for the timer.

Then it polls, delivering into the event list:

| filter | value | how it triggers |
|---|---:|---|
| `EVFILT_READ`  | 0 | host `poll(POLLIN)`; `data` = `FIONREAD` bytes available |
| `EVFILT_WRITE` | 1 | host `poll(POLLOUT)` |
| `EVFILT_VNODE` | 3 | `fstat` deltas: size growth → `NOTE_EXTEND|NOTE_WRITE` (0x0002\|0x0004), mtime change → `NOTE_WRITE` (0x0002), `nlink == 0` → `NOTE_DELETE` (0x0001) |
| `EVFILT_TIMER` | 6 | `now_ms() >= tnext_ms`; re-arms by `tival_ms` |

An output record copies back `ident`, `filter`, `flags & EV_CLEAR` (0x0020),
`fflags` (the vnode `NOTE_*` that fired), the 64-bit `data`, and `udata`;
`EV_ONESHOT` (0x0010) clears the filter after firing. The loop breaks on the
first batch of events, on `nev == 0`, or at the timeout `deadline`; otherwise it
sleeps a **100 ms** tick (`nanosleep`, GIL dropped) and re-checks. That 100 ms
re-poll approximates real event delivery closely enough for the actual consumers.

### 9.3 Never restart

`kevent` (435/501) is listed in `apsim_syscall.c:syscall_never_restarts`
alongside `select`/`poll`/`pause`/`sigsuspend`. Any deliverable signal makes it
return `EINTR` rather than being transparently re-issued — the historic BSD
semantics Linux still documents in `signal(7)`. Inside the poll loop, a set
`SigRaised` (or an `EINTR` from the tick `nanosleep`) breaks out with `EINTR`,
and the coordinator then delivers the signal instead of restarting the call. See
[04 — System calls](04-syscalls.md) for the restart/never-restart policy.

---

## 10. The guarded-buffer helpers

Every byte that crosses the guest/host boundary goes through page-table-routed
accessors, never a raw host pointer into guest space.

`apsim_core.c:guest_read(va, dst, n)` and `guest_write(va, src, n)` copy `n`
bytes one at a time through `rb`/`wb`. That means they respect the guest page
table transparently: an unmapped read returns zero (bss and fresh stack read as
zero without faulting), a write allocates a page on demand, and a shm-attached
page is followed into its host segment (§7.3). Host memory outside the guest's
mapping is never touched, whatever address the guest supplies.

`apsim_io.c:iov_gather(iovp, iovc, ptotal)` collects a guest `iovec` array into a
single fresh host buffer for a `writev`/`sendmsg`, and `iov_scatter(iovp, iovc,
b, n)` distributes a received buffer back across a guest `iovec` for a
`readv`/`recvmsg`. Both read the guest `iovec` as `{base@8i, len@8i+4}` pairs.

The bound is `GIOMAX` = 16 MiB — the ceiling on any single guest-driven host
allocation (plain `read`/`write` clamp to it too; see cases 3 and 101).
`iov_gather` clamps the vector count to 1024 (`IOV_MAX`), reads each length as
**signed** so a length `<= 0` is skipped (the running total stays non-negative),
and saturates the total at `GIOMAX` if the next segment would push past it. A
guest that asks for more simply gets a short transfer — always a legal outcome
for `read`/`write`/`readv`. The point is robustness, not policy: a bogus or
extreme guest length can neither overflow a `size_t` computation nor make the
host try to allocate gigabytes, and 16 MiB comfortably covers any real guest I/O.

---

## Cross-references

- [01 — The guest machine](01-guest-machine.md) — the page table, `set_page`,
  and `shm_att_of` that make shm-attached guest pages point into a host segment
  (§7.3).
- [04 — System calls](04-syscalls.md) — `do_syscall`, argument decoding, and the
  restart / never-restart policy governing `kevent` (§9.3) and the GIL-dropped
  blocking socket calls (§6.4).
- [11 — Threat model](11-threat-model.md) — why `APSIM_ROOT` remapping (§2) is a
  convenience and not a sandbox, and what `APSIM_NET` (§6) exposes.
