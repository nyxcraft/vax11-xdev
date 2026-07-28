# vax11-apsim test suite

Two harnesses plus an opcode-coverage report.

## Harnesses

- **`run.sh`** — the a.out probe suite. Assembles each `.s` probe with
  `vax11-as`, runs it under `vax11-apsim`, and requires it to print exactly
  `ok` **and** exit 0 (a probe that prints `ok` then crashes fails). Covers job
  control (via a real pty in `jc.c`), SVR2 shared memory + IPC, ptrace, LWP
  create/park/wake/kill, integer/FP/CISC/vector instruction groups, condition-
  code + operand-signature conformance (`cctest`), the divide-by-zero trap
  (`divzero`), the build-flag tripwires, and syscall round-trips.
  Usage: `./run.sh` (auto-locates `../../../bin/vax11-{as,apsim}`), or
  `AS=... APSIM=... ./run.sh`.

- **`netbsd/rescue.sh`** — end-to-end: runs real NetBSD/4.xBSD rescue binaries
  under apsim. Opt-in via `NBRESCUE=<root>` and `NBGDB=<root>`; fetch the sets
  with `netbsd/fetch-sets.sh`, which verifies each download against a pinned
  SHA-512 before use (apsim runs guests with the host user's privileges).

- **`opcov.sh`** — opcode-coverage report. Runs `run.sh` with `APSIM_OPCOV`
  set and reports which of the 388 ISA opcodes (from `common/instrs{,.esc}`)
  the suite exercises, naming the uncovered ones. `-v` also lists the covered
  set. It reports even over a red suite but propagates the suite's exit status
  (and warns), so a coverage run can't be mistaken for a passing one. This is
  *presence* coverage (opcode executed at least once), not semantic coverage of
  addressing modes / initial CC / outcomes.

## Running from make

- `make check` (root or `src/vax11-apsim`) builds the tools and runs `run.sh`.
- `make check-san` rebuilds the simulator with AddressSanitizer + UBSan
  (`make SAN=1`) and runs the suite under it, exercising the hostile-input
  boundaries the threat model hardens (loader, decoder, syscall marshalling),
  then restores a normal build. Leak detection is off by design (apsim never
  frees its global ISA tables / guest address space); the value is memory-
  corruption detection. It also runs `make fuzz-smoke`.
- `make fuzz` / `make fuzz-smoke` fuzz the guest-image parsers (the loader's
  hostile-input boundary) — coverage-guided with clang+libFuzzer, or a fast
  ASan corpus replay. See [fuzz/README.md](fuzz/README.md).

## A caveat on the oracle

These probes assemble with *this project's* `vax11-as`, which shares its ISA
table (`common/vaxisa.h` → `instrs{,.esc}`) with apsim. A shared error — a wrong
opcode, operand width, or access class accepted by the assembler and interpreted
the same way by apsim — is invisible to an assemble-then-run probe. Mitigations
already in the suite: hand-encoded bytes with independently computed results
(`fltlit.s`'s G/H patterns), and results derived from architecture semantics
rather than apsim's output. Stronger still (not yet here): raw `.byte`-encoded
instruction probes independent of the assembler, and differential traces against
another VAX implementation.

## Writing a self-checking probe

Probes are freestanding VAX assembly that self-check and print `ok`. The
assembler has no macros, so each probe repeats a small boilerplate. The
convention:

```
	.text
	.globl	_main
_main:
	.word	0			/* entry mask */
	movab	al,ap			/* ap -> syscall arg list */

	/* --- test 1: <what it checks> --- */
	movl	$1,r11			/* test id; fail exits with this code */
	...instruction under test...
	...compare result / check CC, jXXX fail on mismatch...

	/* --- test 2 --- */
	movl	$2,r11
	...

	/* all passed: write(1,"ok\n",3), exit(0) */
	movl	$3,al
	movl	$1,al+4
	movab	okmsg,r0
	movl	r0,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex
fail:	movl	r11,r0			/* exit status = failing test id */
ex:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0
okmsg:	.byte	111,107,10
	.byte	0
```

Rules that matter:

- **`r11` holds the test id.** On failure the probe exits with it, so a
  failing run tells you *which* check failed (`echo $?`), not just that one
  did.
- **Branch to `fail` with the jump forms** (`jneq`, `jeql`, `jvc`, `jgeq`,
  `jlss`, ...). `fail` is far away; the byte-displacement `bXXX` forms give
  "Branch too far". Short local branches (loop backedges, nearby targets) may
  use `bXXX`.
- **Expected values must be independently derived** from VAX architecture
  semantics — never "compare to whatever apsim currently prints", which would
  pass even when the emulator is wrong. Prefer exact hand-computed results,
  algebraic invariants (round-trips, commutativity, identities), and
  cross-width/cross-type consistency.
- **Run with `VAX11_UNIVERSE=netbsd`** so `chmk $4`/`chmk $1` (write/exit) use
  the expected ABI.
- The CISC string/decimal ops clobber `R0`-`R5`; keep saved state in
  `R6`-`R11`.

To add a probe: write `tests/NAME.s`, add `NAME` to the instruction-probe
loop in `run.sh`, and confirm `./run.sh` stays green and `./opcov.sh` climbs.

## Build-flag tripwires

`arithovf.s` and `memrw.s` pin the observable behaviour the correctness-
required build flags guarantee (`-fwrapv`, `-fno-strict-aliasing`; see the
Makefile's `APSIM_SEMANTIC`), so a regression built without the flag fails
here instead of miscompiling silently.
