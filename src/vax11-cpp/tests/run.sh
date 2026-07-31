#!/bin/sh
# vax11-cpp regression suite.
#
# This preprocessor predates ANSI C, and that is the point of it: it is the one
# pcc was built against, so the tests pin PRE-ANSI behaviour rather than what a
# modern cpp would do.  `#x' does not stringify and `a##b' does not paste --
# both pass through untouched -- and a suite that "corrected" those would be
# asserting that this tool should stop being the tool pcc needs.
#
# Everything here compares whole output, not fragments.  The reason is the
# history: the modernisation of this file was verified for a while by counting
# compiler warnings, and a change that took the count to zero silently broke
# character classification so that `defined' no longer lexed.  Only a
# full-output comparison catches that class of thing.
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
CPP="$BIN/vax11-cpp"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# Compare output with the line directives and blank lines stripped: those
# encode input line numbers, so every test would otherwise have to be rewritten
# whenever a line moved.  Test `lineno' below checks them on their own.
run() { "$CPP" "$1" 2>&1 | grep -v '^#' | grep -v '^[[:space:]]*$'; }

expect() {
	name=$1 desc=$2 want=$3
	got=$(run "$tmp/in.c")
	if [ "$got" = "$want" ]; then ok "$name" "$desc"
	else bad "$name" "wanted [$want] got [$got]"; fi
}

# ---- 1: object-like and function-like macros ----------------------------
cat > "$tmp/in.c" <<'EOF'
#define OBJ 42
#define FN(a,b) ((a)+(b))
OBJ FN(1,2)
EOF
expect macro "object-like and function-like macros expand" '42  ((1)+(2))'

# ---- 2: # and ## are NOT operators --------------------------------------
# The pre-ANSI contract.  A later cpp turns these into stringify and paste;
# this one substitutes the argument and leaves the punctuation alone, and pcc
# is built expecting exactly that.
cat > "$tmp/in.c" <<'EOF'
#define STR(x) #x
#define CAT(a,b) a##b
STR(hi) CAT(x,y)
EOF
# The leading space is the substitution's own and is part of the contract.
expect preansi "# does not stringify and ## does not paste" ' #hi  x##y'

# ---- 3: conditionals ----------------------------------------------------
cat > "$tmp/in.c" <<'EOF'
#define OBJ 42
#ifdef OBJ
have
#endif
#ifndef NOPE
absent
#endif
#if OBJ > 40
gt40
#else
le40
#endif
EOF
expect cond "ifdef, ifndef and arithmetic if" 'have
absent
gt40'

# ---- 4: defined(), which is what the COFF regression broke --------------
# `defined' reaches the lexer as an identifier and is matched by name.  When
# the character tables were built at one offset and read at another, the very
# first letter failed to classify: "Illegal character d in preprocessor if".
# Nothing else in this suite exercises that path.
cat > "$tmp/in.c" <<'EOF'
#define A 1
#if defined(A)
paren
#endif
#if defined A && A > 0
bare
#endif
EOF
expect defined "defined() lexes, with and without parentheses" 'paren
bare'

# ---- 5: #undef ----------------------------------------------------------
cat > "$tmp/in.c" <<'EOF'
#define OBJ 1
#undef OBJ
#ifdef OBJ
still
#else
gone
#endif
EOF
expect undef "undef removes the definition" 'gone'

# ---- 6: nested macro expansion ------------------------------------------
cat > "$tmp/in.c" <<'EOF'
#define INNER 7
#define OUTER INNER
#define TWICE(x) ((x)*(x))
OUTER TWICE(INNER)
EOF
expect nested "a macro body expands macros of its own" '7  ((7)*(7))'

# ---- 7: comments are removed --------------------------------------------
cat > "$tmp/in.c" <<'EOF'
before /* comment */ after
EOF
expect comment "a comment is deleted, not passed through" 'before  after'

# ---- 8: -D and -U on the command line -----------------------------------
cat > "$tmp/in.c" <<'EOF'
#ifdef FROMCMD
cmd
#endif
#ifdef GONE
nope
#endif
EOF
got=$("$CPP" -DFROMCMD -DGONE -UGONE "$tmp/in.c" 2>&1 | grep -v '^#' | grep -v '^[[:space:]]*$')
[ "$got" = cmd ] && ok dashD "-D defines and -U undefines" || bad dashD "[$got]"

# ---- 9: -I finds an include, and the file is really read ----------------
mkdir -p "$tmp/inc"
echo 'from-the-include' > "$tmp/inc/hdr.h"
cat > "$tmp/in.c" <<'EOF'
#include "hdr.h"
EOF
got=$("$CPP" -I"$tmp/inc" "$tmp/in.c" 2>&1 | grep -v '^#' | grep -v '^[[:space:]]*$')
[ "$got" = from-the-include ] \
	&& ok include "-I finds a header and its contents are included" \
	|| bad include "[$got]"

# ---- 10: line directives track the input -------------------------------
# Stripped everywhere else, so checked here: the compiler's diagnostics are
# only as good as these, and an off-by-one is invisible in the token stream.
printf 'a\n#define M 1\nb\n' > "$tmp/in.c"
"$CPP" "$tmp/in.c" 2>&1 | grep -q '^# 1 ' \
	&& ok lineno "a line directive names the input file" \
	|| bad lineno "no # 1 directive"

# ---- 11: an unterminated conditional is an error -----------------------
# It must not exit 0: a build that ignores this compiles a truncated file.
printf '#ifdef X\nunclosed\n' > "$tmp/in.c"
"$CPP" "$tmp/in.c" >/dev/null 2>&1
[ $? -ne 0 ] && ok unterm "an unterminated #ifdef fails the run" \
	     || bad unterm "exited 0 on an unterminated conditional"

# ---- 12: a high-bit byte does not index outside the tables --------------
# COFF is the character tables' midpoint, needed because they are indexed by
# plain char and a signed char runs -128..127.  It was defined twice, in cpp.c
# and in yylex.c, which are separate translation units -- one builds the tables
# and the other reads them, so the two disagreeing meant writing fastab[c+128]
# and reading fastab[c+0].  A byte with the high bit set is what tells the
# difference, and comments are where one legitimately appears.
printf '#define A 1\n/* caf\303\251 */\nA\n' > "$tmp/in.c"
expect highbit "a high-bit byte in a comment preprocesses cleanly" '1'


# ---- 13: the second filename is the OUTPUT file ------------------------
# The documented interface is `cpp [options] [ifile [ofile]]'.  This worked by
# testing "fout == stdout" in the argument loop, which the port broke by moving
# the assignment of stdout to fout until AFTER that loop -- so fout was still
# NULL, the test failed, and every second filename became "extraneous name".
# Invisible to every caller that redirects stdout, which is all of these tests
# and every hand invocation; cc(1) names the file, so the driver could not
# preprocess anything at all.
printf 'int x;\n' > "$tmp/in.c"; rm -f "$tmp/out.i"
"$CPP" "$tmp/in.c" "$tmp/out.i" 2>"$tmp/err"
if [ -s "$tmp/out.i" ] && grep -q 'int x;' "$tmp/out.i" && ! grep -q extraneous "$tmp/err"; then
	ok ofile "a second filename names the output file"
else
	bad ofile "$(head -1 "$tmp/err")"
fi


# ---- 14: --std= selects which release's cpp this is ---------------------
# System III's cpp has NO unterminated-conditional check: its end-of-input path
# tests plvl for an unterminated macro call and nothing else.  CSRG added the
# check between 1980 and 1990, and it is worth having -- test 11 above is the
# reason -- so it stays on by default and --std=sys3 turns it off.  Measured
# against System III's own cpp built from its own sources: rc 0, no message,
# and the same output.  libc/vax/gen/l3.c is the file in the wild that needs
# it; it has four #ifdefs and two #endifs.
printf '#ifdef NOPE\nhidden\n#else\nvisible\n' > "$tmp/in.c"

"$CPP" "$tmp/in.c" >/dev/null 2>&1
strict=$?
"$CPP" --std=sys3 "$tmp/in.c" >"$tmp/o.i" 2>"$tmp/o.err"
relax=$?

if [ "$strict" != 0 ] && [ "$relax" = 0 ] && [ ! -s "$tmp/o.err" ] \
   && grep -q visible "$tmp/o.i"; then
	ok stdsys3 "--std=sys3 accepts an unterminated #ifdef; the default does not"
else
	bad stdsys3 "default rc=$strict, sys3 rc=$relax, err=[$(head -1 "$tmp/o.err")]"
fi

# An unknown release must be refused rather than silently ignored, or a typo
# would quietly select the default and change what the file means.
"$CPP" --std=nosuch "$tmp/in.c" >/dev/null 2>&1 \
	&& bad stdbad "--std=nosuch was accepted" \
	|| ok stdbad "an unknown --std= is refused"

# ---- 15: the --std era boundary is 4.2BSD, not 3BSD --------------------
# The "missing endif" check first shipped in 4.2BSD; 3BSD, 4.0 and 4.1 have
# none, and neither do the AT&T lineages (System III/V, Research V8-V10) that
# never merged it.  So a pre-4.2 or AT&T universe must ACCEPT an unterminated
# conditional (as --std=sys3 does) and 4.2-and-later must reject it.  $tmp/in.c
# is the unterminated conditional from test 14.
"$CPP" --std=bsd41 "$tmp/in.c" >/dev/null 2>&1; pre=$?
"$CPP" --std=svr2  "$tmp/in.c" >/dev/null 2>&1; att=$?
"$CPP" --std=bsd42 "$tmp/in.c" >/dev/null 2>&1; post=$?
{ [ "$pre" = 0 ] && [ "$att" = 0 ] && [ "$post" != 0 ]; } \
	&& ok stdera "pre-4.2 (bsd41) and AT&T (svr2) relax; 4.2BSD keeps the check" \
	|| bad stdera "bsd41=$pre svr2=$att bsd42=$post"

# ---- 16: the same era selected as a universe -- flag and environment ------
# cpp reads the universe too, so the era can come from --universe/-u or from
# the VAX11_UNIVERSE the vax11-universe command exports (what vax11-cc passes
# down), and it means exactly what --std does; an explicit --std still wins.
"$CPP" --universe=32v   "$tmp/in.c" >/dev/null 2>&1; uf=$?
"$CPP" -u 32v           "$tmp/in.c" >/dev/null 2>&1; ud=$?
VAX11_UNIVERSE=32v   "$CPP" "$tmp/in.c" >/dev/null 2>&1; ue=$?
VAX11_UNIVERSE=bsd43 "$CPP" "$tmp/in.c" >/dev/null 2>&1; se=$?
VAX11_UNIVERSE=32v   "$CPP" --std=bsd43 "$tmp/in.c" >/dev/null 2>&1; ov=$?
{ [ "$uf" = 0 ] && [ "$ud" = 0 ] && [ "$ue" = 0 ] && [ "$se" != 0 ] && [ "$ov" != 0 ]; } \
	&& ok universe "--universe/-u/VAX11_UNIVERSE select the era; --std overrides env" \
	|| bad universe "flag=$uf -u=$ud env32v=$ue envbsd43=$se override=$ov"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
