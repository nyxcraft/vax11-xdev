# 11 — Threat model

This part states plainly what apsim is and is not from a security standpoint,
because the point is easy to get wrong: apsim *looks* like a container (it
presents a guest root, remaps paths, translates identities), but it is **not a
sandbox**, and nothing in it is a security boundary.

## 1. The guest runs with the host user's full privileges

apsim services guest system calls by making the corresponding **host** system
calls, in the same process, with the host user's real credentials. There is no
privilege reduction between guest and host. Consequences:

- A guest `open`/`read`/`write`/`unlink` becomes a host `open`/`read`/`write`/
  `unlink` running as the host user. Any file the host user can touch, the
  guest can touch (subject to path remapping, §2, which a determined guest can
  work around).
- A guest `fork`/`execve` becomes a host `fork`/`execve`. `execve` loads
  another VAX image, but the *process* is a real host process with the host
  user's rights.
- With `APSIM_NET` enabled, a guest `socket`/`connect`/`bind` is a real host
  socket with real host network access.
- `APSIM_UID`/`APSIM_GID` change only what the guest *sees* for its own
  identity and for `stat` ownership (`map_uid`/`map_gid`, see
  [08](08-io-filesystem.md)); they do **not** change the host credentials the
  syscalls actually run under. `APSIM_UID=0` makes the guest believe it is
  root; it does not make apsim root, nor does it grant the guest any host
  privilege it did not already have.

In short: **anything the guest does, the host user could have done directly.**
apsim adds no authority, and — critically — removes none.

## 2. `APSIM_ROOT` is a convenience, not confinement

`APSIM_ROOT` names a host directory under which guest **absolute** paths are
resolved (`hostpath`/`hostpath_nf`, [08](08-io-filesystem.md)), so a bundled
guest root filesystem can be presented to the emulated program. This is a
pathname-prefixing convenience so vintage software finds `/bin`, `/etc`, `/dev`
where it expects them — it is **not** a `chroot` and not a jail:

- It is a userspace string transform, not a kernel-enforced root change.
- Escapes are not prevented in general: symlinks inside the root that point
  outside, path components that climb out, and interfaces that expose real host
  paths (e.g. `/proc` scanning for `ps`, [08](08-io-filesystem.md)) can all
  reach outside the presented root.
- A guest that constructs paths adversarially is not contained by it.

Treat `APSIM_ROOT` as "where the guest's filesystem is mounted for
convenience", never as "the guest cannot get out of here".

## 3. What the hardening *does* protect

The memory-safety work in apsim defends the **emulator** against a *malformed
or hostile guest image crashing or corrupting apsim itself* — it does **not**
sandbox the guest from the host. That distinction is the whole point:

- **`GIOMAX` (16 MiB) cap on each guest-driven buffer allocation**, funnelled
  through two checked allocators — `gbuf(n)` (refuses `n > GIOMAX`) and
  `gbuf_n(count, size)` (checked multiply, refuses the product over `GIOMAX`),
  both returning `NULL` rather than aborting. A guest-supplied length that is
  too large, or a count×size that would overflow, yields `EINVAL`/`ENOMEM` to
  the guest instead of a multi-gigabyte `malloc` or a fatal allocator. The
  covered call sites are the syscall staging buffers whose size a guest
  controls: the scatter/gather path (`iov_gather`,
  `read`/`write`/`readv`/`writev`/`send*`/`recv*`), the System V IPC message
  and semaphore paths (`msgsnd`/`msgrcv`/`semop`/`semctl SETALL`), `poll`,
  `pread`/`pwrite`, the file-backed `mmap` copy-in (chunked so a large mapping
  never demands a mapping-sized host buffer), and the ptrace bulk-I/O channel.
  This was a gap an audit found — several of those paths previously reached a
  bare `malloc` — and closing it is what makes the claim true rather than
  aspirational.
- **Loader size validation** — the `a.out` and ELF loaders validate header
  sizes and segment extents against the actual file length before trusting them
  ([07](07-process-loading.md)), so a truncated or lying header cannot drive an
  out-of-bounds read.
- **Arithmetic UB guards** — `divl`/`ediv` of INT_MIN/-1 (and INT64_MIN/-1) are
  guarded so a guest division cannot raise a host `SIGFPE` and kill apsim; the
  variable shifts (`ashl`/`ashq`) go through unsigned to avoid signed-shift UB
  ([02](02-instruction-set.md)).
- **Checked internal allocators** — `xmalloc`/`xcalloc`/`xrealloc`
  ([01](01-guest-machine.md)) detect size overflow and allocation failure for
  the emulator's own bookkeeping (page tables, directory snapshots) and `die()`
  cleanly rather than dereferencing NULL or leaking on a failed `realloc`.
- **Bounds on guest-supplied counts** — vector lengths, iov counts, and similar
  guest-controlled counts are clamped before use.
- **Authenticated ptrace channel** (opt-in `APSIM_PTRACE`) — the cooperative
  debug channel binds a *predictable* abstract socket `@apsim.pt.<pid>`, so a
  connection is admitted only after `pt_admit` checks the peer's `SO_PEERCRED`
  uid, a `getrandom`-seeded per-tree nonce, and that the peer's self-reported
  pid matches the kernel's — and the unproven-connection reads are bounded by a
  timeout. This stops another *local process* from registering a spoofed tracee
  or stalling the tracer; it is not a guest-facing boundary (tracer and tracee
  are cooperating apsim processes by construction). See [09](09-ptrace.md).

What the caps **do not** provide is an *aggregate* memory bound. `gbuf` limits
any single guest-driven allocation, and guest memory is sparse — an anonymous
`mmap` allocates nothing until the guest touches a page, and `munmap` releases
the pages it touched — so a mapping is only as resident as it is used. But a
guest that actually *writes* a large region still grows apsim's resident memory
by that much, and nothing caps the sum of live pages, open FDs, or LWP stacks.
That is a denial-of-service surface, not a memory-safety one: apsim (or the
host) may be pushed to OOM, but it will not corrupt memory or execute guest
data. Bounding aggregate resident memory belongs to the outer sandbox — run
apsim under a cgroup memory limit or `setrlimit(RLIMIT_AS)` if a hostile guest's
memory use must be contained.

None of this constrains what a *well-formed* guest program can ask the host to
do. It only ensures a broken or malicious guest image degrades to a clean
diagnostic instead of a memory-safety failure in apsim.

## 4. Appropriate and inappropriate uses

**Appropriate:** running trusted or semi-trusted vintage VAX Unix software;
software archaeology and preservation; reproducing historical behaviour;
CTF/security research where the operator controls the environment; teaching. In
all of these the operator already trusts the code, or accepts host-user-level
consequences, or runs apsim inside a *real* sandbox they provide.

**Inappropriate:** using apsim itself as a security boundary to run untrusted
code. It has none of the machinery that would require — no privilege
separation, no syscall filtering policy, no enforced filesystem confinement, no
resource limits beyond the anti-crash bounds above. If you need to run
untrusted guests, run apsim inside a real sandbox (a container, a VM, `seccomp`,
a restricted user) and rely on *that* for isolation.

## 5. Summary

| property | status |
|---|---|
| guest privilege vs host user | none removed, none added — equal |
| `APSIM_ROOT` | pathname convenience, escapable — not a jail |
| `APSIM_UID`/`GID` | affects guest's *view* only, not host credentials |
| network (`APSIM_NET`) | real host network, hence opt-in |
| malformed-guest hardening | present (anti-crash, anti-corruption of apsim) |
| untrusted-code sandbox | **not provided** — use a real sandbox around apsim |

Return to the [index](README.md).
