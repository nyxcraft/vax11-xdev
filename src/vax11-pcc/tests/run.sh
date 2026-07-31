#!/bin/sh
# vax11-pcc regression suite.
#
# A compiler is only correct if the code it emits RUNS, so these compile C,
# assemble it, link it and execute it under vax11-apsim, and check the answer.
# Inspecting the assembly would pass on output that faults; nothing short of
# running it says otherwise.  This repo can do that end to end, which is the
# whole reason to test it this way.
#
# The source is K&R by necessity: this is the 1990 Berkeley pcc, and an ANSI
# prototype is a syntax error to it.  That is not a defect to fix -- it is the
# compiler pcc was, and the one the 4.3BSD userland is written for.
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
CC="$BIN/vax11-pcc" AS="$BIN/vax11-as" LD="$BIN/vax11-ld" SIM="$BIN/vax11-apsim"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# A caller that pushes two arguments, calls the compiled function and exits
# with its return value, so the exit status IS the computed answer.
cat > "$tmp/start.s" <<'EOF'
	.globl	start
start:	.word	0
	pushl	$5
	pushl	$8
	calls	$2,_f
	pushl	r0
	calls	$1,ex
	halt
ex:	.word	0
	chmk	$1
	ret
EOF
"$AS" -melf -o "$tmp/start.o" "$tmp/start.s" 2>/dev/null

# run NAME WANT SOURCE -- compile, assemble, link, execute, compare the answer
run() {
	name=$1 want=$2 src=$3
	printf '%s\n' "$src" > "$tmp/t.c"
	if ! "$CC" < "$tmp/t.c" > "$tmp/t.s" 2>"$tmp/err"; then
		bad "$name" "pcc failed: $(head -1 "$tmp/err")"; return
	fi
	"$AS" -melf -o "$tmp/t.o" "$tmp/t.s" 2>/dev/null || { bad "$name" "as failed"; return; }
	"$LD" -o "$tmp/t" -e start "$tmp/start.o" "$tmp/t.o" 2>/dev/null \
		|| { bad "$name" "ld failed"; return; }
	"$SIM" "$tmp/t" >/dev/null 2>&1; got=$?
	[ "$got" = "$want" ] && ok "$name" "$src -> $want" \
			     || bad "$name" "got $got, wanted $want: $src"
}

# f(8,5) in every case, so the expected value is arithmetic on 8 and 5.
run add    13 'f(a,b) int a,b; { return a+b; }'
run mul    40 'f(a,b) int a,b; { return a*b; }'
run local  42 'f(a,b) int a,b; { int t; t = a*b; return t+2; }'
run sub     3 'f(a,b) int a,b; { return a-b; }'
run shift  64 'f(a,b) int a,b; { return a<<3; }'
run cond    8 'f(a,b) int a,b; { return a>b ? a : b; }'
run loop   40 'f(a,b) int a,b; { int i, s; s = 0; for( i=0; i<b; ++i ) s += a; return s; }'
# A call to another compiled function, both in ONE source file, which is how a
# compiler normally emits them.  This failed until the a.out-to-ELF converter
# stopped mistaking N_TEXT|N_EXT for bss -- see samefile in the ld suite.  pcc
# was never at fault; its output was correct throughout.
run call   42 'g(x) int x; { return x+2; } f(a,b) int a,b; { return g(a*b); }'

# ---- the unused local, which is what the LP64 hash bug showed up as -------
# `int t' declared and never referenced.  With the symbol table hashed on a
# truncated pointer this crashed about one run in five, and passed under every
# debugger, because those put the heap low enough that the truncation was
# harmless.  Running it once proves little; the loop below is the point.
run unused 13 'f(a,b) int a,b; { int t; return a+b; }'

n=0
while [ $n -lt 12 ]; do
	printf 'f(a,b) int a,b; { int t; return a+b; }\n' > "$tmp/u.c"
	"$CC" < "$tmp/u.c" >/dev/null 2>&1 || { bad unused-rep "pcc failed on run $n"; break; }
	n=$((n + 1))
done
[ "$n" = 12 ] && ok unused-rep "twelve consecutive runs, none of them wrong"

# ---- a diagnostic that prints a NAME --------------------------------------
# uerror/cerror/werror took their extra arguments K&R style, so each was an
# int, and an int truncates a char * on a 64-bit host.  Every diagnostic
# carrying a name crashed in strlen.  Nothing above catches it: the tests all
# compile VALID C, and a compiler that works only until it has to complain is
# a compiler that dies on the first typo.
printf 't() { return g1; }\n' > "$tmp/undef.c"
got=$("$CC" < "$tmp/undef.c" 2>&1 >/dev/null); rc=$?
case $got in
*"g1 undefined"*) ok diagname "an error naming an undeclared identifier prints it";;
*) bad diagname "rc=$rc, stderr=[$got]";;
esac

# And a warning, which is the same varargs path with two arguments.
printf 'f(p) char *p; { int i; i = p; return i; }\n' > "$tmp/warn.c"
"$CC" < "$tmp/warn.c" >/dev/null 2>"$tmp/w"
grep -q 'warning' "$tmp/w" \
	&& ok diagwarn "a warning survives the same path" \
	|| bad diagwarn "no warning: [$(cat "$tmp/w")]"

# ---- `long long' is diagnosed, not misread -------------------------------
# 4.3BSD-Quasijarus pftn.c 1.28 added the parse for a second `long'.  Without
# it the two collide on `adj' and the message is "illegal type combination",
# which says nothing about what is wrong -- and that is exactly what 4.4BSD's
# <sys/types.h> produces on its quad_t.
#
# It is a DIAGNOSTIC, not support.  Quasijarus guards the alternative with
# LONGLONG and never defines it; SZLONG is 32 there as here, and its own QUAD
# note leaves the code generation unwritten.  Accepting `long long' as a long
# would compile every quad_t to half its width in silence.
printf 'typedef long long quad_t;\nf(){ return 1; }\n' > "$tmp/ll.c"
got=$("$CC" < "$tmp/ll.c" 2>&1 >/dev/null)
case $got in
*"no long long int support"*) ok longlong "long long is named in the diagnostic";;
*) bad longlong "[$got]";;
esac

# And ordinary long/short/unsigned still resolve silently.
printf 'f(){ long a; unsigned long b; short c; unsigned d; return a+b+c+d; }\n' > "$tmp/l2.c"
[ -z "$("$CC" < "$tmp/l2.c" 2>&1 >/dev/null)" ] \
	&& ok longok "long, short and unsigned are unaffected" \
	|| bad longok "the ordinary types now warn"

# ---- K&R parameter-decl naming a file-scope symbol -----------------------
# Every 4.xBSD ld.c has `load2td(creloc, position, b1, b2) long creloc, offset;'
# -- the param is `position' (undeclared -> int, K&R), and `offset' is a stray
# type-declaration that names the file-scope `off_t offset', not an argument.
# Historical pcc accepts it: a param-decl for an EXISTING symbol is a benign
# redeclaration, and only a FRESH (UNDEF) name at that level is a "missing
# argument".  We once hoisted that check out of its `stp==UNDEF' guard and
# rejected valid ld.c across 4.0-4.3; this keeps the guard.
printf 'long offset;\nf(creloc, position) long creloc, offset; { return position+creloc; }\n' > "$tmp/krp.c"
[ -z "$("$CC" < "$tmp/krp.c" 2>&1 >/dev/null)" ] \
	&& ok krparam "a param-decl redeclaring a file-scope name is accepted (ld.c)" \
	|| bad krparam "rejected valid K&R: [$("$CC" < "$tmp/krp.c" 2>&1 >/dev/null)]"

# But a param-decl naming a genuinely-absent argument is STILL an error.
printf 'f(creloc, position) long creloc, zzz; { return position+creloc; }\n' > "$tmp/krz.c"
got=$("$CC" < "$tmp/krz.c" 2>&1 >/dev/null)
case $got in
*"declared argument zzz is missing"*) ok krparam-miss "a truly-missing argument still diagnoses";;
*) bad krparam-miss "[$got]";;
esac

# ---- byte-identical codegen regression on a spread of K&R constructs ------
# tools/corpus is a fixed set of K&R functions with committed reference
# assembly (tools/corpus/*.ref).  The compiler must reproduce it instruction
# for instruction: this is what proved the 182-function K&R->prototype source
# cleanup moved no output, and it guards every later change the same way.
if "$here/../tools/corpus-check.sh" >/dev/null 2>&1; then
	ok corpus "the K&R corpus compiles to its committed reference assembly, byte for byte"
else
	bad corpus "corpus assembly drifted from the reference (run tools/corpus-check.sh)"
fi

# ---- pcc output is UNIVERSAL: one object, every K&R universe --------------
# pcc emits no era-specific code -- the VAX ABI (int/long/pointer sizes, the
# calling sequence) is the same across these releases -- so its object is one
# universal format and ld converts the executable to each era's native a.out.
# A single compiled function therefore links and RUNS, with the right answer,
# under every universe pcc serves.  Compile once; link and run per era.
printf 'f(a,b) int a,b; { return a*b - a; }\n' > "$tmp/nz.c"   # f(8,5) = 32
"$AS" -o "$tmp/nstart.o" "$tmp/start.s" 2>/dev/null            # start as a.out
if "$CC" < "$tmp/nz.c" > "$tmp/nz.s" 2>/dev/null \
   && "$AS" -o "$tmp/nz.o" "$tmp/nz.s" 2>/dev/null; then
	neutral=yes
	for u in 32v sys3 svr2 3bsd bsd41 bsd42 bsd43 bsd43tahoe bsd43reno ultrix v8 v10; do
		"$LD" --universe="$u" -o "$tmp/nz" -e start "$tmp/nstart.o" "$tmp/nz.o" 2>/dev/null \
			|| { neutral="$u (link)"; break; }
		"$SIM" --universe="$u" "$tmp/nz" >/dev/null 2>&1; g=$?
		[ "$g" = 32 ] || { neutral="$u (ran $g)"; break; }
	done
	[ "$neutral" = yes ] \
		&& ok neutral "one pcc object links and runs in 12 K&R universes (native a.out)" \
		|| bad neutral "$neutral"
else
	bad neutral "pcc/as failed on the neutral source"
fi

# ---- real era libc, when the trees are on hand --------------------------
# Separate scripts because they need external trees and skip without them.
# libc.sh compiles one release (4.3BSD) in depth; eras.sh sweeps every K&R
# universe pcc serves (System III / 32V through 4.3-Reno, Research v8-v10).
"$here/libc.sh" || fail=1
"$here/eras.sh" || fail=1

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
