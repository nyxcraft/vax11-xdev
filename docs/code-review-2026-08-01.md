# Project and Code Review — 2026-08-01

## Executive summary

The project is unusually well documented and tested for a cross-development suite that intentionally combines historical C sources with modern host-side tooling. The architecture has several strong foundations: byte-order-aware object readers, centralized universe definitions, extensive personality tests, clear APSIM threat-model documentation, and broad integration coverage. A normal full test run passes when network-related APSIM tests are allowed, and APSIM's AddressSanitizer/UndefinedBehaviorSanitizer suite also passes.

The review nevertheless found several important host-side input-safety defects. The most urgent is command injection in `vax11-objdump -d`: a filename and `VAX11_DAS` are interpolated into a shell command. Confirmed buffer overflows also exist in `vax11-cpp`, and fixed-size dynamic-linker tables can overflow on sufficiently large valid inputs. Several ELF and a.out readers do not fully validate offsets, lengths, or string termination before reading input-controlled data. These tools commonly process untrusted or merely damaged object files, so malformed-input handling should be treated as a security boundary even when the generated VAX programs themselves are not trusted.

The highest-value next steps are:

1. Replace `objdump`'s `popen()` command construction with `fork`/`exec` and an argument vector.
2. Add bounds-aware dynamic storage to CPP and the linker, then add regression tests for the demonstrated cases.
3. Centralize and harden ELF/a.out range and string validation used by `das`, `ld`, `objcopy`, and `strip`.
4. Add build/test and sanitizer jobs to CI; the current workflow validates only the documentation site.
5. Replace predictable temporary paths with securely created same-directory temporary files and check every output operation before rename.

This is a point-in-time engineering review, not a proof of correctness, a complete penetration test, or a legal opinion.

## Remediation status

The input-safety findings were addressed shortly after the review. Each fix landed as its own commit and was verified — AddressSanitizer/UndefinedBehaviorSanitizer reproductions on malformed input where applicable, and a full `make check` after each — with the tool's own suite still passing.

| Finding | Status |
|---|---|
| Critical — `objdump -d` shell injection | **Fixed** — `das` is spawned with `fork`/`execlp` and an argument vector, no shell; a regression test disassembles a filename holding quotes and a `touch` payload and asserts nothing ran. |
| High — CPP overflows (`stsym`/`dodef`/include/actuals) | **Fixed** — the `-D`, `#include` and actual buffers reject an over-long input; the `#define` body buffer grows; ASan-clean on all four cases. |
| High — fixed-capacity linker tables | **Fixed** — `build_dyn`'s arrays are sized to the `Gsym` capacity (`Ngsym` is kept below it, so overflow is impossible) and `dyn_str` rejects a link exceeding the string-table capacity. |
| High — malformed ELF in `load_shlib` | **Fixed** — `PT_DYNAMIC`'s extent is bounded to the file; `sh_addr2off` proves the covering segment lies in-file and returns a distinct failure (which also revived the previously-dead name-bounds guards). |
| High — shared ELF stripping (`vaxelfstrip.h`) | **Fixed** — section names are proven NUL-terminated before `strcmp`, and the cut length plus each section's source/destination/alignment are bounded before the copy. |
| High — a.out→ELF relocation addend (`vaxelfw.h`) | **Fixed** — the input-controlled address is bounded to its segment and the file before the read. |
| High — `das` string/allocation validation | **Fixed** — each symbol name is copied into a bounded, NUL-terminated string (rejecting a negative/out-of-range `n_strx`, stopping at the image's trailing NUL, capped in length), and the operand/label/instruction render buffers were enlarged. |
| Medium — predictable temporary files | **Fixed** — `strip` and `objcopy` create the temp with `mkstemp` (O_CREAT\|O_EXCL, same directory) and check every write/flush/chmod/close before the rename. |
| Medium — output errors mistaken for success | **Fixed** in the `strip`/`objcopy` writers (checked in the temp-file change above); the remaining tools' writers are unchanged. |
| Medium — target libc `calloc`/`popen` | **Fixed** — `calloc` rejects a wrapping `count*size`; `popen` bounds the fd-indexed table and closes both pipe ends on fork failure. |
| Medium — compiler warning/format debt | **Partial** — the `printf(rwnames[i])`/`printf(cnames[i])` diagnostic dumps use `printf("%s", …)`; the broader per-subsystem warning baseline is not yet established. |
| Low — legacy unsafe libc interfaces | **Not changed** — retained for historical accuracy; a libc-user-guide note remains recommended. |
| Low — `docs/` does not trigger Pages CI | **Fixed** — `docs/**/*.md` was added to the workflow's path trigger. |
| Low — third-party/provenance metadata | **Not done** — a `THIRD_PARTY.md` remains recommended. |

Deferred by design (the review's own structural recommendation): the concrete safety fixes above were made *in place* rather than as part of the larger refactor that would centralize the ELF/a.out range and string validation into shared checked helpers and split `das.c`/`ld.c` into modules. That refactor, a CI build/test/sanitizer matrix, and malformed-object corpora remain the recommended next steps.

## Scope and method

The review covered the tracked source tree and excluded `bootstrap/` as requested. It considered:

- correctness and malformed-input behavior;
- buffer and integer bounds;
- allocation ownership and cleanup;
- command execution, files, networking, and other security boundaries;
- error propagation and partial-output handling;
- style, formatting, readability, comments, and maintainability;
- user and design documentation;
- unit, integration, sanitizer, and fuzz testing;
- build portability and compiler diagnostics;
- CI coverage and release hygiene.

The following checks were run:

- `make check`: all tool tests passed except four APSIM socket tests that cannot create the required sockets inside the restricted review sandbox.
- `src/vax11-apsim/tests/run.sh` outside that restriction: all tests passed, including `nbsock`, `sockaddr`, `sockflag`, and `sock6`.
- `make check-san` outside the ptrace-restricted sandbox: all ASan/UBSan tests passed, including the loader and floating-point fuzz-smoke cases.
- an additional warning and GCC analyzer pass over the modern, single-file host tools;
- targeted ASan reproductions against long CPP command-line definitions and macro replacement text;
- `python3 gh-pages/build_site.py` and `python3 gh-pages/check_links.py`: 94 generated pages and no broken internal links.

The analysis concentrated on host tools and common libraries. Historical PCC and libc code received a focused warning and unsafe-interface review, but not a line-by-line formal audit.

## Findings

### Critical: shell command injection in `vax11-objdump -d`

[`src/vax11-objdump/objdump.c`](../src/vax11-objdump/objdump.c) constructs a command string in `disassemble()` and passes it to `popen()`:

```c
snprintf(cmd, sizeof cmd, "'%s' -O '%s'", Daspath, path);
p = popen(cmd, "r");
```

Single quotes in either the input pathname or `VAX11_DAS` terminate the attempted quoting. Shell metacharacters can then execute arbitrary commands with the privileges of the user running `vax11-objdump`. A malicious archive/object filename is enough to cross this boundary; the object contents need not exploit a parser defect.

Recommended action: create a pipe, `fork()`, redirect the child's standard output, and invoke `execl()`/`execv()` with separate arguments. Validate or resolve the disassembler path without a shell. Propagate child exit and signal status to `objdump`'s final status. Add a regression test whose filename contains spaces, quotes, semicolons, and command-substitution characters and verify that no shell interpretation occurs.

### High: reproducible buffer overflows in CPP

Targeted sanitizer tests confirmed two independent overflows in [`src/vax11-cpp/cpp.c`](../src/vax11-cpp/cpp.c):

- `stsym()` copies a command-line definition into `char buf[BUFSIZ]` with an unbounded loop. A `-D` argument containing 10,000 characters produces an ASan stack-buffer-overflow near line 1432.
- `dodef()` stores replacement text in a `BUFSIZ` allocation without growing it or stopping all writes at capacity. A long `#define` emits “token too long” and then produces an ASan heap-buffer-overflow near line 1200.

Related paths deserve correction in the same change: include-name construction uses unbounded `strcpy()`/`strcat()` into a `BUFSIZ` allocation, and macro actual text uses a fixed `acttxt[BUFSIZ]` buffer with a late/off-by-one capacity test.

Recommended action: introduce a small checked growable string abstraction and use it for definitions, include paths, and macro actual/replacement text. If historical compatibility requires a token limit, reject the token before writing beyond the limit and return a failing status. Add sanitizer regressions for long `-D`, `-I`, include names, macro bodies, and actual parameters.

### High: fixed-capacity linker tables overflow

[`src/vax11-ld/ld.c`](../src/vax11-ld/ld.c) supports up to 8,192 global symbols, but `build_dyn()` uses local arrays holding only 4,096 import symbols, imported data symbols, and copy relocations. The loops append to those arrays without capacity checks. A sufficiently large but otherwise valid link can overwrite the stack.

The same function allocates a fixed 65,536-byte dynamic string table. `dyn_str()` appends with unchecked `strcpy()`. The permitted symbol count and name lengths can require substantially more space.

Recommended action: use checked growable vectors and a growable string table; reject sizes that cannot be represented in the target format. Keep counts and byte-size calculations in `size_t`/`uint64_t` until their target-width encoding is checked. Add stress tests above 4,096 dynamic symbols and above 64 KiB of dynamic strings.

### High: malformed ELF input can drive out-of-bounds reads in the linker

In `load_shlib()` in [`src/vax11-ld/ld.c`](../src/vax11-ld/ld.c), the linker locates `PT_DYNAMIC` but does not prove that the complete dynamic region lies inside the input before iterating over it. `sh_addr2off()` uses zero as a failure result, and callers may consequently read fields near file offset zero as though address translation succeeded. Program-header entry sizes are also not consistently required to be large enough for every field read.

Recommended action: return translation success separately from the offset, validate every `(offset, length)` pair with an overflow-safe helper, require minimum entry sizes, and cap entry counts before allocation or iteration. Add malformed shared-object tests for truncated dynamic tables, unmapped virtual addresses, undersized entries, and arithmetic overflow.

### High: shared ELF stripping trusts section offsets and strings

[`src/common/vaxelfstrip.h`](../src/common/vaxelfstrip.h), used by both `strip` and `objcopy`, validates the section-header table but does not consistently validate the data extent of each section before copying it. It also passes input-derived section-name pointers to `strcmp()`/`strncmp()` without proving that a terminating NUL occurs inside the string table. Alignment values and rebuilt-output capacity need stronger validation as well.

Consequences range from crashes and out-of-bounds reads to writes beyond the allocated output buffer when processing malformed ELF files.

Recommended action: add shared helpers for checked addition, range containment, bounded string lookup, and power-of-two alignment. Perform a complete validation pass before allocating or copying output. Prefer moving this implementation from a large static header into a testable common `.c` module.

### High: a.out-to-ELF relocation conversion trusts relocation addresses

[`src/common/vaxelfw.h`](../src/common/vaxelfw.h) reads a relocation addend at an input-controlled text/data address without first checking that the requested one-, two-, or four-byte value lies inside both the relevant segment and the file image. A malformed relocation can therefore cause an out-of-bounds read during conversion.

Recommended action: validate the relocation width and segment-relative address before forming the pointer. Reject rather than truncate invalid relocations, and add boundary cases for each supported width.

### High: disassembler string and allocation validation is incomplete

[`src/vax11-das/das.c`](../src/vax11-das/das.c) accepts symbol-name offsets that point inside the input image but does not always prove that a NUL terminator occurs before the end of the applicable a.out or ELF string table. Later `strcmp()`, `strlen()`, `strdup()`, and formatting calls may read beyond the mapped input. Several arrays are allocated from input-derived counts without consistently checking multiplication, conversion to `int`, or allocation failure. Fixed formatting buffers then receive those names through `sprintf()`/`strcpy()` paths.

Recommended action: carry `(pointer, length)` pairs for object strings, validate all table extents and terminators during load, use the existing checked-allocation convention everywhere, and replace fixed formatting buffers with bounded/dynamic output. Splitting this 2,600-line file into object loading, symbol handling, decoding, and rendering modules would make these invariants easier to audit and test.

### Medium: predictable temporary files permit races and symlink following

Several tools derive writable temporary names predictably and open them without exclusive creation:

- [`src/vax11-cc/cc.c`](../src/vax11-cc/cc.c) uses a PID-based `ctmNNNNN` prefix under `TMPDIR`.
- [`src/vax11-strip/strip.c`](../src/vax11-strip/strip.c) uses `<path>.strip.tmp`.
- [`src/vax11-objcopy/objcopy.c`](../src/vax11-objcopy/objcopy.c) uses `<path>.objcopy.tmp`.
- `vax11-ranlib` follows the same fixed-suffix pattern.

A local peer can pre-create these paths or symlinks. Opening with `fopen(..., "wb")` may truncate a symlink target before the later rename. An oversized `TMPDIR` can also overflow the compiler driver's fixed pathname buffer.

Recommended action: create a same-directory temporary with `mkstemp()` (or `openat()` with `O_CREAT|O_EXCL|O_NOFOLLOW`), set mode explicitly, and retain the descriptor through writing. For compiler intermediates, use `mkdtemp()` and bounded path construction. Install cleanup handlers for normal errors and signals.

### Medium: output errors can be mistaken for success

Writers in `strip`, `objcopy`, the common ELF writer, and other tools often ignore the return values of `fwrite()`, `fflush()`, `fclose()`, and `chmod()`. On disk-full, quota, I/O, or close-time errors, a tool may report success and rename a truncated file over the original.

Recommended action: make output helpers return a single checked status; verify each write, flush, and close; preserve the original until all output is durable enough for the promised semantics; and remove the temporary on failure. Add a fault-injection test using a short-write stream or a size-limited filesystem.

### Medium: target libc has integer and descriptor bounds defects

[`src/vax11-libc/common/gen/calloc.c`](../src/vax11-libc/common/gen/calloc.c) multiplies element count by element size without checking overflow, so it can return an allocation smaller than requested and clear the wrong amount. Its rounding expression can overflow as well.

[`src/vax11-libc/common/stdio/popen.c`](../src/vax11-libc/common/stdio/popen.c) indexes a fixed `popen_pid[20]` array using a file descriptor. A descriptor of 20 or greater writes out of bounds; the fork-failure path also leaks both pipe descriptors.

These are target-runtime issues rather than host LP64 issues. Pointer/integer conversions in the allocator must be judged against the intended 32-bit VAX ABI, not mechanically rewritten for the host.

Recommended action: use division-based overflow checks in `calloc`, and make the `popen` bookkeeping dynamically sized or explicitly reject descriptors outside a checked bound while closing both ends on every error path. Add target tests that pre-open more than 20 descriptors and exercise near-`UINT_MAX` allocation products.

### Medium: compiler warnings expose real portability and undefined-behavior debt

PCC builds with deliberate compatibility flags and warning suppressions, but its remaining diagnostics include undeclared library functions, pointer values printed with integer formats, target-sized values printed through mismatched variadic formats, and calls such as `printf(rwnames[i])`. The latter strings appear to come from fixed internal tables rather than user input, so this is not presently an exploitable format-string path, but `printf("%s", rwnames[i])` is still the correct form. Format/type mismatches are undefined behavior and missing prototypes are particularly dangerous on LP64 hosts.

CPP's generated parser also emits old-style declaration and malformed preprocessor-comment warnings. The compatibility choices `-fcommon`, `-fwrapv`, and `-fno-strict-aliasing` are reasonable and documented; they should remain explicit rather than hiding unrelated diagnostics.

Recommended action: establish a warning baseline per historical subsystem, fix format/prototype issues first, and fail CI on new warnings relative to that baseline. Do not apply a blanket modernization that obscures historical provenance or changes target arithmetic semantics.

### Low: legacy unsafe libc interfaces need explicit status

The target libc includes historically accurate interfaces such as `gets()`, `tmpnam()`, and `mktemp()`. Their inherent bounds and race problems cannot be repaired without changing their contracts.

Recommended action: retain them when compatibility requires it, but label them unsafe in the libc user guide, ensure safer alternatives such as `fgets()` and `mkstemp()` are available, and avoid using the unsafe interfaces in project-owned programs.

### Low: documentation-only changes under `docs/` do not trigger Pages CI

The Pages builder includes the top-level documentation, but [`.github/workflows/pages.yml`](../.github/workflows/pages.yml) does not include `docs/**/*.md` in its path trigger. A commit that changes only this directory therefore will not rebuild or deploy the site.

Recommended action: add `docs/**/*.md` to the workflow paths and include the site build/link check in pull-request validation.

### Low: third-party/provenance metadata should be more explicit

The licensing material is concise, but generated and imported components deserve a per-component provenance manifest. In particular, the generated CPP parser should record the generator/version, source grammar, regeneration command, and the applicable parser-skeleton exception. This avoids requiring future maintainers to infer licensing from generated-file comments.

Recommended action: add a `THIRD_PARTY.md` or machine-readable provenance table. This recommendation improves auditability; it is not a conclusion that the current tree is license-incompatible.

## Memory management and resource ownership

APSIM generally uses checked allocation wrappers and explicit guest-address/range handling. The project also makes good use of bounded target-format counts in newer code. The older tools are less consistent: some check every allocation, others dereference `malloc()`/`realloc()` results directly, and several calculate allocation sizes in `int`. The review found no sanitizer failure in APSIM, but sanitizer coverage currently excludes the areas where targeted testing found CPP overflows.

Adopt three project-wide conventions for new and maintained host code:

1. checked allocation helpers that detect `count * size` overflow;
2. ownership documented at function boundaries, with one cleanup path for multi-resource operations;
3. dynamic vectors/string builders carrying `size_t length` and `size_t capacity` rather than fixed implementation limits.

The APSIM threat model explicitly excludes aggregate memory, file-descriptor, and LWP denial-of-service controls. That is acceptable for the stated simulator model, but optional resource limits would be useful for automated services.

## Security boundary and APSIM

[`src/vax11-apsim/docs/design/11-threat-model.md`](../src/vax11-apsim/docs/design/11-threat-model.md) correctly and prominently states that APSIM is not a security sandbox. `APSIM_ROOT` is pathname convenience rather than confinement: `..`, symlinks, host device paths, inherited authority, and optional real networking can expose the host user's resources. This candor is a major documentation strength and should remain visible in packaging and user-facing launch instructions.

If untrusted VAX binaries are a future use case, place APSIM inside a separate containment layer with a private mount namespace/root, reduced privileges, syscall filtering, resource limits, and networking disabled by default. That should be an explicit launcher mode, not an implied property of `APSIM_ROOT`.

## Style, readability, and comments

The tree intentionally contains two styles: preserved K&R-era compiler/library sources and modern host-side C. That division is legitimate. New code is generally readable, uses fixed-width types, explains historical format differences, and documents non-obvious compatibility decisions.

The main maintainability concerns are file size and density. `vax11-das/das.c`, `vax11-ld/ld.c`, and major APSIM translation units are difficult to review as single files. APSIM has already improved this with thematically grouped syscall include files. The same approach—or conventional `.c` modules with private headers—would help disassembly, linking, and common object transformation. `das.c` in particular contains compressed multi-statement lines that obscure error branches and buffer invariants. Mechanically format modern code, but preserve historical source layout when comparison with original releases is an explicit maintenance goal.

Comments are often excellent: they explain byte layout, personality differences, architectural constraints, and why compatibility flags exist. Some long implementation essays could move to design documents, leaving short invariant comments at the code that enforces them. A nested-comment warning in `vaxelfstrip.h` should be cleaned up.

## Testing assessment

### Strengths

- Every major command has an executable test suite, and the root `make check` composes them.
- Tests cover all six families and 26 named universes in many relevant paths.
- Archive, object, relocation, dynamic-linking, startup, libc, syscall, signal, thread, and floating-point behavior receive substantial integration coverage.
- APSIM has ASan/UBSan targets and loader/floating-point fuzz-smoke tests.
- The documentation generator and internal-link checker passed across 94 pages.

### Gaps

- GitHub Actions runs only Pages generation; it does not compile or test the project.
- Sanitizer coverage is concentrated in APSIM. The confirmed CPP bugs demonstrate the need for host-tool sanitizer jobs.
- Existing fuzz-smoke corpora are a useful foundation but are small and short-running.
- Large valid inputs are underrepresented, especially dynamic links with thousands of symbols and large string tables.
- Malformed object tests need systematic offset/length, unterminated-string, integer-overflow, and truncated-table mutations.
- The four socket tests are not hermetic in restricted environments and provide limited diagnostics when socket creation is prohibited. Separate fast/hermetic tests from network integration tests, or detect unsupported environments and report a clear skip.
- libc is exercised through compiler/bootstrap-oriented suites, but an explicit top-level libc test target would make coverage and failures easier to discover.

Recommended CI matrix:

- GCC and Clang release builds with `make check`;
- ASan/UBSan host-tool build and regression corpus;
- APSIM sanitizer suite with ptrace and loopback sockets available;
- malformed-object corpus for `das`, `ld`, `objcopy`, `objdump`, `nm`, `ranlib`, and `strip`;
- a scheduled longer fuzz job, retaining minimized crashing inputs;
- Pages build and link check on changes to all Markdown sources, including `docs/`.

## Error handling and diagnostics

Most tools report the current input filename and return nonzero for recognizable format errors. That is good command-line behavior. Error handling is weaker at process and output boundaries: child status, allocation failure, short writes, close failures, and temporary cleanup are inconsistently propagated. Consolidating these operations into common helpers would produce both safer behavior and more uniform messages.

Diagnostics should distinguish malformed input, unsupported target features, host I/O failure, and internal invariant failure. Tests can then assert both status and a stable diagnostic category without becoming coupled to every word of the message.

## Recommended remediation order

### Immediate

- Remove the `objdump` shell invocation.
- Repair and regression-test the confirmed CPP overflows.
- Bound or dynamically allocate linker dynamic tables/string storage.
- Add strict range/string validation to shared object readers and converters.

### Near term

- Secure temporary-file creation and make output replacement failure-safe.
- Fix target `calloc` overflow and `popen` descriptor indexing.
- Add compiler/test CI and broaden sanitizer coverage to all modern host tools.
- Add malformed-object and large-valid-input corpora.

### Maintenance

- Reduce PCC/CPP warning debt with an explicit historical-code baseline.
- Split the densest modern translation units and make shared object-format code independently testable.
- Document unsafe legacy libc APIs and component provenance.
- Correct the documentation workflow trigger.

## Overall assessment

The project has strong architecture, historical awareness, and integration testing, and APSIM in particular has a mature design narrative and good behavioral coverage. The principal weakness is that the newer object-processing tools have grown faster than their hostile-input validation and sanitizer coverage. Addressing the first four findings, followed by continuous sanitizer/malformed-input testing, would materially improve both security and reliability without compromising the project's historical compatibility goals.
