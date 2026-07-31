# vax11-pcc — design

This explains what `vax11-pcc` is, why it is **universe-agnostic** where the rest
of the toolchain is universe-aware, why it stays K&R, the host-portability bugs
the port had to fix, and how it is built. For how to *use* it, see the
[user guide](user-guide.md).

The machine-independent half is `mip/`; the VAX back end is `vax/`. It is one
pass (`-DONEPASS`): it reads C and writes VAX assembly directly.

---

## 1. Universe-agnostic, and why

A **universe** is two things — a runtime era and an object format (see the
[cc design](../../vax11-cc/docs/design.md)). `vax11-pcc` participates in
*neither*. It has no `__univ`, no era `#ifdef`, no `--universe` flag, and it is
right not to:

- **The VAX C ABI is stable across every era it serves.** `char` 1, `short` 2,
  `int` 4, `long` 4, pointer 4; `float` 4 and `double` 8 in VAX F/D-float; the
  `calls`/`ret` sequence and the argument list it builds. None of that moved
  between System III, 32V, 4.1, 4.3 and Tahoe. So the code pcc emits for a given
  translation unit is the same whatever era it is *for*.
- **The era is applied downstream.** The `#ifdef BSD`/`__STDC__`-style dating is
  `vax11-cpp`'s; the syscall ABI that actually moved is the one `vax11-libc`
  dispatches on `__univ` at run time; the executable format is the one
  `vax11-ld` converts to per era. pcc's output is one **universal** object that
  feeds all of them.

The consequence is a testable claim: a single function pcc compiles links and
runs, with the right answer, under *every* universe — the `neutral` test builds
one object and runs it native in twelve of them.

---

## 2. The dialect is the universe axis — and it is shared

If pcc has an era dimension at all, it is the **source dialect**, and the point is
that the dialect is *one*. The C that 32V, 3BSD, 4.1, 4.2, 4.3 and Tahoe are
written in is K&R — no prototypes, implicit `int`, K&R parameter lists, the loose
pointer/int conversions — and this single compiler is exactly that K&R. It is not
a museum piece kept for one release; it is the common language of the whole
pre-ANSI span, which is why one compiler serves all of them.

**It stays K&R deliberately.** An ANSI prototype is a syntax error here, and that
is correct: this is the 1990 Berkeley pcc, and the userland it compiles predates
prototypes. Rewriting it into C99 would be a different compiler, not a port of
this one. The pcc chain ends at 4.3-Reno; Net/2 and 4.4 and the BSD/Unix ports
that need a real ANSI front end (and 64-bit `off_t`) are gcc's job, not pcc's.

**`long long` is the one place the frozen dialect shows as a diagnostic.**
4.4BSD's `<sys/types.h>` writes `quad_t` as `long long`. `SZLONG` is 32 here (as
it was in Quasijarus, whose `pftn.c` added the *parse* but guarded the code with
an `LONGLONG` it never defines), and the quad code generation was never written.
Accepting `long long` as a plain `long` would compile every `quad_t` to half its
width **in silence** — so pcc names it (`no long long int support`) and stops.
That is support the compiler does not have, reported honestly, not a limitation
to paper over. The `longlong` test pins the message; `longok` pins that ordinary
`long`/`short`/`unsigned` are unaffected.

---

## 3. 1990 K&R C on a 2020s LP64 host

pcc's *own* source is 15,000 lines of pre-ANSI C, and building it with a modern
host compiler is the real hazard — not the C it compiles, but the C it *is*.

- **The KNR warning demotions.** The Makefile demotes implicit-int, implicit
  declarations, int/pointer conversions and the rest to warnings; clang errors on
  them by default. That is deliberate: the sources are what they are, and the
  alternative is rewriting them.
- **`-Wno-pointer-to-int-cast` is *not* demoted, on purpose.** That warning found
  the port's worst bug: the symbol table hashed on a pointer truncated to `int`,
  which crashed about one compile in five on this LP64 host and passed under every
  debugger (they put the heap low enough that the truncation was harmless). The
  `unused`/`unused-rep` tests run the trigger in a loop for exactly this reason —
  running it once proves nothing.
- **The varargs diagnostics.** `uerror`/`werror`/`cerror` take their extra
  arguments K&R-style, so each arrived as an `int` and truncated a `char *` on a
  64-bit host; every diagnostic that carried a name died in `strlen`. A compiler
  that works until it has to complain dies on the first typo, and nothing that
  compiles *valid* C catches it — so `diagname` and `diagwarn` compile *invalid*
  C and check the message survives.

Every one of these was found by **running** the compiler, which is why the suite
runs it rather than reading its output.

---

## 4. How it is built

- **`cgram.c` is committed period-yacc output**, not a build artifact. It is
  generated from `mip/cgram.y` by the actual Johnson yacc pcc was built with, run
  under `vax11-apsim` — because the host `bison` emits an `enum` whose identifiers
  collide with the `PCC_` op macros the grammar needs, while period yacc emits the
  matching `#define`s. The Makefile documents the regeneration recipe; the default
  build never re-runs yacc.
- **`pcclocal.h` is derived**, by grepping the `PCC_` operator macros out of
  `pcc.h` and `vax/localdefs.h` with their prefix stripped. Every `.c` needs it.
- **`common.c` is compiled twice** — pass1 and pass2 share it and it selects its
  half with `PASS1COMMON`.

---

## 5. Testing

Run it, don't read it — every bug that mattered was a runtime crash, not a wrong
instruction a human would spot.

- **`run.sh`** compiles small K&R functions, **assembles, links and executes**
  them under `vax11-apsim`, and checks the numeric answer; a compiler can get
  every symbol right and still emit an image that faults.
- **`corpus`** (`tools/corpus-check.sh`) holds a spread of K&R constructs with
  committed reference assembly and demands the compiler reproduce it **byte for
  byte** — this is what proved a 182-function K&R→prototype source cleanup moved
  no output, and it guards every later change.
- **`neutral`** builds one object and links+runs it native in twelve universes —
  the universe-agnosticism, made concrete.
- **`libc.sh`** compiles real 4.3BSD libc in depth (137 files); **`eras.sh`**
  sweeps the real `libc/gen` of *every* K&R universe (System III / 32V through
  Reno, v8–v10) and fails on a **crash** — the breadth the audit rests on.

---

## 6. For a maintainer

- **It stays K&R.** New ANSI features belong in gcc, not here; the pcc chain ends
  at 4.3-Reno.
- **Do not tie codegen to the environment.** There is no universe here, and there
  should not be: the object is universal and the era is downstream.
- **Keep the pointer-cast warning loud.** `-Wno-pointer-to-int-cast` stays out of
  the KNR demotions — it is the one class that has been a real bug every time.
- **`cgram.c` is source, not output.** Regenerate it only with the period yacc
  recipe in the Makefile, never the host `bison`.
