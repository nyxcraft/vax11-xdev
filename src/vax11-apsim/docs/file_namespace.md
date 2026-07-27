# Native file namespace design

## Status

Proposed design. This document describes a replacement for the current
`APSIM_ROOT` pathname-rewriting scheme; it is not yet implemented.

## Summary

`apsim` should run inside a Linux mount namespace whose root is the selected
guest Unix distribution. Selected host directories can then be bind-mounted
at the same absolute paths they have on the host, and the complete host root
can optionally be exposed read-only at `/mnt/host`.

For example, launching from `/home/alice/project` could produce:

```text
guest path                 source                            mode
/                          4.1BSD distribution overlay       private
/home/alice/project        host /home/alice/project          read-write
/tmp                       private tmpfs                     read-write
/mnt/host                  host /                            read-only
/dev                       minimal private device tree       controlled
```

The real apsim process changes root and current directory before it loads the
guest image. Existing host filesystem calls then operate in the guest
namespace without pathname translation:

```text
/bin/sh                    guest distribution shell
/usr/include/stdio.h       guest distribution header
foo.c                      host working-directory file
/mnt/host/etc/hosts        host file, if host-root exposure is enabled
```

Linux VFS supplies the required pathname semantics: `..` confinement,
absolute and relative symlinks, mount boundaries, read-only errors, hard-link
rules, and `EXDEV` for cross-mount renames. Cgroups are complementary resource
controls; they do not implement filesystem namespaces.

## Motivation

The current implementation maps guest absolute paths by concatenating
`APSIM_ROOT` and the guest pathname. It also passes relative paths through to
the host and makes a special exception for `/dev`. This has several problems:

* `..` components can escape the configured root.
* Intermediate symlinks can resolve outside it.
* Relative paths depend on apsim's uncontrolled host working directory.
* Correct behavior must be recreated separately for every pathname syscall.
* The `/dev` exception exposes more of the host than the guest needs.
* Absolute symlinks require incomplete manual rewriting.

A user-space VFS resolver could address these issues, but every filesystem
operation would remain a security-sensitive integration point. A mount
namespace moves pathname resolution to the kernel and reduces the apsim-side
implementation to a single namespace-construction boundary.

## Goals

1. Make a selected historical Unix distribution appear as guest `/`.
2. Let normal development happen in host directories mounted at their native
   absolute paths.
3. Start the guest in the host launch directory when that directory is
   mounted.
4. Support additional read-write and read-only bind mounts.
5. Optionally expose the host filesystem read-only at `/mnt/host`.
6. Keep guest changes to the distribution private by default.
7. Use ordinary Linux VFS semantics for every existing and future pathname
   syscall.
8. Work without host root privileges when unprivileged user namespaces and
   overlay mounts are available.
9. Fail closed when the requested namespace cannot be constructed.

## Non-goals

* Cgroups are not used to construct the filesystem view.
* The initial implementation will not emulate a VFS on non-Linux hosts.
* Read-only host exposure is not considered confidentiality isolation.
* The namespace does not make unsafe guest-controlled buffer handling safe.
* Persistent overlay management and image distribution are separate features.
* Host `/proc`, `/sys`, `/dev`, and `/run` are not exposed implicitly.

## User interface

The proposed command-line interface is:

```text
vax11-apsim
    --root HOST_DIR
    [--bind HOST_PATH[:GUEST_PATH]]
    [--bind-ro HOST_PATH[:GUEST_PATH]]
    [--bind-cwd | --no-bind-cwd]
    [--cwd GUEST_PATH]
    [--host-root [GUEST_PATH]]
    [--host-root-rw [GUEST_PATH]]
    [--persist-upper HOST_DIR]
    program [args...]
```

Defaults:

* `--root` may initially fall back to `APSIM_ROOT`.
* `--bind-cwd` is enabled when a root is selected.
* An in-place bind uses the same normalized absolute path on both sides.
* The initial guest cwd is the host launch directory when `--bind-cwd` is
  enabled; otherwise it is `/`.
* The distribution overlay is private and disposable.
* `/tmp` is a private tmpfs.
* The host root is not exposed unless explicitly requested.
* `--host-root` uses `/mnt/host` and is read-only.

Examples:

```sh
# Work naturally in the current source tree.
vax11-apsim --root /opt/vax/4.1bsd --bind-cwd /bin/sh

# Also expose a shared source directory in place.
vax11-apsim --root /opt/vax/4.1bsd \
    --bind-cwd --bind /opt/shared/src /bin/sh

# Mount a host directory at a different guest location.
vax11-apsim --root /opt/vax/netbsd \
    --bind "$HOME/vax-work:/work" --cwd /work /bin/sh

# Deliberately make ordinary host files visible read-only.
vax11-apsim --root /opt/vax/4.1bsd \
    --bind-cwd --host-root /bin/sh
```

`--host-root-rw` should be conspicuous and documented as granting the guest
approximately the invoking user's filesystem authority. Read-only host-root
exposure still allows disclosure of SSH keys, source credentials, browser
profiles, and other user-readable data.

Environment-variable equivalents may be added after the command-line format
stabilizes. A structured configuration format is preferable to a
delimiter-heavy `APSIM_MOUNTS` string.

## Namespace architecture

Namespace construction occurs after the host has loaded the apsim executable
and its shared libraries, but before `load_image()` opens the initial guest
program:

```text
parse options and capture host paths
    |
    v
create user namespace and UID/GID mapping
    |
    v
create private mount namespace
    |
    v
construct overlay session root and bind mounts
    |
    v
pivot_root, detach old root, and change cwd
    |
    v
drop setup capabilities and close setup descriptors
    |
    v
load guest image and enter the interpreter
```

The executable and host libraries are already mapped, so they do not need to
exist under the new root. Any host data needed later must either be opened
before the pivot for a narrow internal purpose or explicitly mounted into the
new namespace.

### User namespace

Rootless mount setup requires a user namespace. Namespace UID and GID 0 map
to the invoking host user's UID and GID:

```text
/proc/CHILD/setgroups  = deny
/proc/CHILD/uid_map    = 0 HOST_UID 1
/proc/CHILD/gid_map    = 0 HOST_GID 1
```

The most portable implementation uses a short parent/child handshake:

1. The child creates a user namespace and blocks on a pipe.
2. The parent writes the child's `setgroups`, `uid_map`, and `gid_map`.
3. The parent releases the child.
4. The child creates its mount namespace and continues setup.

The namespace root capabilities exist only with respect to resources governed
by that user namespace. They are used to construct mounts and are dropped
before guest execution.

Some systems disable unprivileged user namespaces. Namespace mode must report
a clear error in that case; it must not silently revert to unsafe string
prefixing. A privileged helper is out of scope for the first implementation.

### Mount propagation

Immediately after entering the mount namespace, make the existing mount tree
private:

```c
mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);
```

This prevents namespace mount and unmount operations from propagating through
shared host mounts.

### Session root

The selected distribution is a read-only overlay lower directory. A private
temporary upper and work directory provide a writable session:

```text
SESSION/lower -> selected distribution (not copied)
SESSION/upper -> private guest changes
SESSION/work  -> overlayfs work directory
SESSION/root  -> merged mount
```

Equivalent mount:

```text
overlay on SESSION/root type overlay
    lowerdir=DISTRIBUTION,
    upperdir=SESSION/upper,
    workdir=SESSION/work
```

The upper layer also allows apsim to create bind-mount targets without
modifying the distribution. By default, it is removed after all namespace
processes exit. `--persist-upper` can retain it for inspection or reuse.

Overlayfs support inside an unprivileged user namespace is kernel- and
configuration-dependent. Fallbacks, in preferred order, are:

1. `fuse-overlayfs`, if explicitly supported by the build or launcher.
2. A reflinked/copy-on-write session copy on a capable filesystem.
3. A prepared writable copy of the distribution.
4. A clear setup failure.

Unsafe pathname rewriting is not a fallback.

### In-place host binds

Before entering the namespace, apsim captures the host launch directory with
`getcwd()` and canonicalizes configured host sources. Under `SESSION/root`, it
creates the corresponding guest mount points in the overlay upper layer and
bind-mounts each source:

```c
mount(host_source, guest_target, NULL, MS_BIND | MS_REC, NULL);
```

For `--bind-cwd`, host source and guest target are the captured absolute cwd.
After `pivot_root()`, apsim calls `chdir()` to that same guest path. Relative
guest pathname syscalls consequently operate on host project files without
special handling.

Read-only binds must be made recursively read-only. On modern Linux,
`mount_setattr()` is preferred:

```c
struct mount_attr attr = {
    .attr_set = MOUNT_ATTR_RDONLY,
};

mount_setattr(mount_fd, "", AT_EMPTY_PATH | AT_RECURSIVE,
              &attr, sizeof attr);
```

The older bind-remount sequence does not reliably make nested mounts
read-only and is acceptable only when the source is known not to contain
submounts.

Mount configuration is rejected when:

* A guest target is not absolute.
* A source does not exist.
* A file source is requested at a directory target or vice versa.
* Targets overlap in an ambiguous or contradictory way.
* A requested read-only policy cannot be enforced recursively.

More-specific configured mounts may override broader mounts. Their order is
made explicit in setup, but after construction the kernel mount tree is the
source of truth.

### Host root

`--host-root` recursively bind-mounts the pre-pivot host `/` at
`/mnt/host` and applies recursive read-only attributes. This is an explicit
host-integration feature, not a sandbox boundary.

The following descendants are hidden by default using empty, inaccessible
mounts:

```text
/mnt/host/proc
/mnt/host/sys
/mnt/host/dev
/mnt/host/run
```

They contain kernel control interfaces, device nodes, magic links, and
service sockets that are inappropriate for ordinary file access. Future
options may expose individual entries, but there should be no single implicit
"include special filesystems" default.

An explicitly bound development directory takes precedence over host-root
exposure and may be writable even when `/mnt/host` is read-only.

### `/tmp`

Mount a private tmpfs at `/tmp`:

```text
type=tmpfs, mode=1777, nosuid, nodev, size=CONFIGURED_LIMIT
```

The default size should be bounded. A cgroup memory limit is still desirable
because tmpfs and ordinary apsim allocations consume host memory through
different accounting paths.

Historical systems may use `/usr/tmp` or `/var/tmp`. The distribution overlay
can provide them as directories or symlinks to `/tmp`.

### `/dev`

The current arbitrary host `/dev/*` passthrough is removed. The namespace gets
a minimal device tree containing only required entries:

```text
/dev/null
/dev/zero
/dev/tty
/dev/random
/dev/urandom
/dev/stdin
/dev/stdout
/dev/stderr
```

Device nodes can be bind-mounted individually from the host when safe.
`stdin`, `stdout`, and `stderr` should refer to the process descriptors, for
example through controlled `/proc/self/fd` links only if a suitably restricted
procfs is mounted. Direct apsim handling or descriptor duplication avoids
mounting procfs solely for these names.

No guest `mknod()` call should create a usable host device merely because
namespace UID 0 has setup capabilities. `CAP_MKNOD` is dropped before guest
execution, and the private `/dev` mount is `nosuid` and policy-controlled.

### Root switch

Use `pivot_root()` rather than relying only on `chroot()`:

1. Create `SESSION/root/.oldroot`.
2. Change directory to `SESSION/root`.
3. Call `pivot_root(".", ".oldroot")`.
4. Change directory to `/`.
5. Detach `/.oldroot` with `umount2(MNT_DETACH)`.
6. Remove `/.oldroot`.

All setup descriptors referring to the old host root are then closed unless
they have a documented internal purpose. Leaving an old-root directory
descriptor open would undermine the namespace boundary.

The requested guest cwd is validated and entered after the pivot.

## apsim integration

Namespace setup should live in a separate module, for example:

```text
file_namespace.c
file_namespace.h
```

Suggested public interface:

```c
struct fsns_config;

int fsns_parse_option(struct fsns_config *, int argc, char **argv, int *index);
int fsns_prepare(struct fsns_config *);
int fsns_enter(struct fsns_config *);
void fsns_destroy_config(struct fsns_config *);
```

`fsns_prepare()` captures and validates host-side sources while the original
root is available. `fsns_enter()` constructs the namespaces, switches root,
drops setup authority, and changes cwd. On success, no original-root pathname
is used again.

The main startup order becomes:

```c
parse_options();
fsns_prepare(&config);
install_signal_handlers();
initialize_emulator_state();
fsns_enter(&config);
entry = load_image(guest_program_path);
setup_stack(...);
exec();
```

The exact placement of signal and thread initialization must ensure namespace
creation happens while apsim is single-threaded. Creating a user or mount
namespace after host LWP threads exist is unsupported and should be prevented.

### Pathname syscalls

After namespace entry, guest paths are ordinary paths in the process
namespace. Replace uses of:

```text
hostpath()
hostpath_nf()
hostpath_s()
reroot_links()
```

with the unmodified guest string returned by a bounded guest-string helper.
The distinction between following and not following the final symlink remains
the responsibility of `stat` versus `lstat`, `unlink`, `readlink`, and the
corresponding `*at()` calls, exactly as on Linux.

This conversion applies to:

* BSD/V7 pathname syscalls.
* NetBSD `*at()` and modern stat syscalls.
* AF_UNIX socket paths.
* Initial image loading and guest `execve()`.
* ELF `PT_INTERP` loading.
* Directory snapshot creation.
* `statvfs` and related calls.

NetBSD `*at()` calls must preserve their supplied directory descriptor.
They must not run an absolute-path remapper before calling the host `*at()`
operation.

### Initial program and `execve`

After the root switch, the command-line program name is interpreted in the
guest namespace:

* `/bin/sh` loads from the distribution.
* `./a.out` loads from the in-place host cwd bind.
* `/mnt/host/path/program` loads from host-root exposure, if enabled.

Guest `execve()` and ELF interpreter loading use the same namespace
automatically. Absolute interpreter paths therefore resolve inside the guest
distribution without `hostpath_s()`.

### File descriptors

Namespace confinement does not revoke already-open host descriptors. Before
guest execution, close every inherited and setup descriptor except:

* Standard input, output, and error.
* Explicit apsim internal descriptors.
* Descriptors intentionally inherited by documented guest behavior.

Longer term, guest descriptors should be virtualized rather than assumed to
equal host descriptors. That is not required to obtain correct pathname
resolution, but it is required for a stronger overall isolation boundary.

## Security model

### Without host-root exposure

The guest can access:

* The private distribution overlay.
* Explicit bind mounts with their configured modes.
* Private `/tmp`.
* The minimal device set.
* Inherited descriptors.

It cannot escape through `..` or symlinks because Linux resolves paths from
the pivoted root. A bind-mounted host directory deliberately exposes its
entire subtree, including files reached by ordinary relative symlinks within
that namespace.

Absolute symlinks always resolve from guest `/`. A host project symlink such
as `tool -> /usr/bin/tool` therefore refers to the guest distribution's tool,
not the host tool. The host version is reachable only through an explicit
mount such as `/mnt/host/usr/bin/tool`.

### With host-root exposure

`--host-root` intentionally removes host-file confidentiality for ordinary
files readable by the invoking user. Read-only mode protects integrity, not
secrecy. Writable mode grants the guest the invoking user's normal filesystem
write authority and should require explicit confirmation-quality syntax.

User namespaces do not override host DAC permissions: namespace UID 0 maps to
the invoking host user. They must not be presented as making `/mnt/host`
harmless.

### Capability and process hardening

After namespace setup:

* Set `PR_SET_NO_NEW_PRIVS`.
* Drop all setup capabilities.
* Close old-root and inherited descriptors.
* Do not allow guest-controlled namespace or mount syscalls.
* Consider a seccomp policy after the required host syscall set is measured.

Optional PID, IPC, UTS, and network namespaces can further isolate the guest.
They are independent of this filesystem design.

Cgroup v2 should be used separately to limit:

```text
memory.max    host memory and tmpfs pressure
pids.max      fork bombs
cpu.max       CPU consumption
io.max        backing-device traffic, where practical
```

## Compatibility and fallback

Namespace mode is Linux-specific. At startup, probe for:

* User namespace creation.
* Required UID/GID mappings.
* Private mount namespace creation.
* Overlayfs or the selected session-root fallback.
* `pivot_root()`.
* Recursive read-only mount support when requested.

If a required operation fails, terminate with a diagnostic naming the failed
feature and suggesting a supported alternative. Do not continue using
`APSIM_ROOT` concatenation under the same option because that would silently
change both security and pathname semantics.

A temporary explicit option may retain legacy behavior during migration:

```text
--legacy-path-map
```

It must be documented as non-confining and should not be the default once the
namespace implementation is stable.

An external Bubblewrap launcher is useful as a prototype and test oracle, but
integrated setup is preferable. A dynamically linked apsim launched inside a
prebuilt sandbox also needs its host dynamic loader and libraries visible;
integrated setup occurs after those objects are mapped and avoids that
dependency.

## Error handling and cleanup

Namespace construction is transactional from the user's perspective:

* Complete all validation possible before changing root.
* On setup failure, report the failing source, target, operation, and errno.
* Never begin guest execution after partial setup.
* The supervising parent removes the temporary session directory after the
  namespace process tree exits.
* Cleanup must account for guest forks and LWPs.
* Persistent upper layers are never deleted automatically.

The supervising parent should remain outside the namespace only if necessary
for UID/GID mapping and cleanup. It must not become an unintended filesystem
or ptrace control channel for the guest.

## Test plan

### Namespace layout

Verify:

* `/bin`, `/usr`, and `/etc` come from the selected distribution.
* The launch directory appears at the same absolute guest path.
* Relative reads and writes affect the intended host project.
* `/tmp` is private and disappears after the run.
* Distribution changes land only in the overlay upper layer.
* Additional bind mounts select the correct sources and modes.

### Confinement

Attempt:

```text
/../../etc/passwd
/tmp/../../etc/passwd
intermediate relative symlink escapes
intermediate absolute symlink escapes
deep symlink chains
renames across mount boundaries
hard links across mount boundaries
writes through read-only recursive submounts
access through inherited unexpected descriptors
```

Expected results follow kernel namespace semantics: paths remain below guest
`/`, cross-mount rename/link returns `EXDEV`, read-only writes return `EROFS`,
and unexpected inherited descriptors are absent.

### Host-root policy

Verify:

* `/mnt/host` is absent without an explicit option.
* Ordinary host files are readable in read-only mode.
* Writes fail on the root and all nested mounts.
* `/proc`, `/sys`, `/dev`, and `/run` are hidden.
* Explicit writable binds remain writable when host root is read-only.

### Compatibility

Run the existing a.out, NetBSD ELF, job-control, ptrace, LWP, directory, AF_UNIX,
and `execve()` regression suites. Add cases for:

* Distribution absolute symlinks.
* Absolute symlinks inside a host bind.
* Guest `chdir()` and `fchdir()`.
* NetBSD `openat`, `renameat`, `linkat`, and `unlinkat`.
* AF_UNIX sockets under both the distribution and a host bind.
* Dynamic ELF `PT_INTERP`.
* Guest fork followed by namespace-relative file access.

### Unsupported-host behavior

Confirm that disabled user namespaces, unavailable overlay support, and failed
recursive read-only enforcement produce clear setup failures and never invoke
legacy string-prefix mapping implicitly.

## Implementation phases

1. Add option parsing, namespace capability probes, and the standalone setup
   module.
2. Construct a private overlay root, `/tmp`, minimal `/dev`, and `pivot_root()`.
3. Add `--bind-cwd`, general bind mounts, and real guest cwd behavior.
4. Remove pathname rewriting from initial loading and the BSD/V7 syscall set.
5. Convert NetBSD `*at()`, AF_UNIX, statvfs, and ELF interpreter paths.
6. Add recursive read-only host-root exposure and special-filesystem masking.
7. Close inherited descriptors, drop capabilities, and add resource-control
   hooks.
8. Retire legacy `APSIM_ROOT` mapping after compatibility testing.

The implementation is complete only when no guest pathname reaches a host
filesystem call through concatenation or ad hoc rewriting.
