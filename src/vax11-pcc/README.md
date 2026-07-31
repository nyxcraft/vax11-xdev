# vax11-pcc

The last Berkeley **Portable C Compiler** — the 1990 4.3BSD/Quasijarus `ccom`,
VAX target, built to run on your host. It reads C on stdin and writes VAX
assembly on stdout; it is pass 1 of the classic split, between `vax11-cpp` and
`vax11-as`.

```sh
vax11-cpp prog.c | vax11-pcc | vax11-as -o prog.o
```

- **It is K&R, on purpose.** This is the compiler pcc *was*: pre-ANSI, no
  prototypes (an ANSI prototype is a syntax error to it), implicit `int`, the
  loose pointer/int rules. That is not a defect to fix — it is the dialect the
  32V-through-4.3BSD userland is written in, and rewriting it into C99 is a
  different project from porting it.
- **Universe-agnostic by construction.** pcc emits no era-specific code: the VAX
  ABI it targets — `int`/`long`/pointer are 4 bytes, the `calls` sequence, D-float
  `double` — is the same across every release. So its object is one *universal*
  format; the era is applied downstream (`vax11-cpp` macros, the one `vax11-libc`
  dispatching on `__univ`, `vax11-ld` converting to each era's native a.out). One
  compiler compiles **every K&R universe's source** — System III and 32V through
  4.3BSD-Reno, plus Research v8–v10 — verified here against the real trees.
- **The dialect *is* its universe axis, and it is shared.** Where the runtime ABI
  moved across eras (and libc dispatches it), the *source language* did not: the
  K&R that 32V, 4.1, 4.3 and Tahoe are written in is one dialect, and this one
  compiler is it. The pcc chain ends at 4.3-Reno; Net/2 and later are gcc's.
- **`long long` is diagnosed, not misread.** `SZLONG` is 32 here, and the quad
  code generation was never written, so accepting `long long` as a `long` would
  compile every `quad_t` to half its width in silence. pcc names it in the error
  instead — the honest failure.
- **The bugs that mattered were host-portability, found by running.** A symbol
  table hashed on a pointer truncated to `int` crashed ~1 run in 5 on this LP64
  host (and passed under every debugger); K&R varargs diagnostics truncated a
  `char *` to `int` and died in `strlen`. Both are fixed; the tests run code
  rather than read it, because that is what found them.

## Documentation

- **[User guide](docs/user-guide.md)** — how to invoke it, the pipeline, the
  dialect, the `-X` debug flags.
- **[Design](docs/design.md)** — the universe stance, the frozen K&R dialect, the
  LP64 host fixes, and how it is built (period-yacc `cgram.c`, derived
  `pcclocal.h`).

## Build and test

    make          # builds ../../bin/vax11-pcc
    make check    # compiles C, ASSEMBLES, links and RUNS it under apsim and
                  # checks the answer; the K&R corpus (byte-identical codegen);
                  # one object across 12 universes; and real 4.3BSD libc plus a
                  # sweep of every K&R era's libc/gen (tests/eras.sh)

`cgram.c` is committed period-yacc output (see the Makefile), not a build
artifact. The machine-independent half is `mip/`, the VAX back end `vax/`.
