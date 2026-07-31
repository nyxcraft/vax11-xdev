#!/bin/sh
# Golden-file regression suite for vax11-as.
#
# Each case is cases/NAME.s plus an optional cases/NAME.flags (one line of extra
# assembler flags).  Running it produces a decoded object file (asdump.py) plus
# the exit status and diagnostics; that text is compared against golden/NAME.txt.
#
# The goldens are DESCRIPTIVE: they record what this assembler does today, which
# is what makes them useful as a refactoring net.  They are not an independent
# oracle -- a golden agreeing does not prove the output is correct 4.1BSD, only
# that it has not changed.  When a change is intended, re-bless with --regen and
# read the resulting diff carefully.
#
# Usage:
#   ./run.sh                 run every case
#   ./run.sh expr jxxx       run only the named cases
#   ./run.sh --regen [name]  rewrite goldens instead of comparing
#   AS=/path/to/vax11-as ./run.sh
set -e
here=$(cd "$(dirname "$0")" && pwd)
AS=${AS:-$(cd "$here/../../.." && pwd)/bin/vax11-as}
DUMP=${DUMP:-$here/asdump.py}

[ -x "$AS" ] || { echo "no assembler at $AS (run make first)" >&2; exit 1; }
command -v python3 >/dev/null || { echo "these tests need python3" >&2; exit 1; }

regen=0
if [ "${1:-}" = "--regen" ]; then regen=1; shift; fi

if [ $# -gt 0 ]; then
	cases=$*
else
	cases=$(cd "$here/cases" && ls *.s | sed 's/\.s$//' | sort)
fi

mkdir -p "$here/golden"
tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT INT TERM

# Run one case into $tmp/got: status line, diagnostics, then the decoded object.
# The source path is deliberately passed as a plain relative name from inside
# the case directory, so a golden never embeds this checkout's location.
render() { # name
	_n=$1
	_flags=""
	[ -f "$here/cases/$_n.flags" ] && _flags=$(cat "$here/cases/$_n.flags")

	rm -f "$tmp/o"
	_rc=0
	(cd "$here/cases" && "$AS" $_flags -o "$tmp/o" "$_n.s") >"$tmp/out" 2>&1 || _rc=$?

	{
		echo "=== exit status: $_rc"
		echo "=== flags: ${_flags:-<none>}"
		echo "=== diagnostics"
		if [ -s "$tmp/out" ]; then sed 's/[[:space:]]*$//' "$tmp/out"; else echo "  <none>"; fi
		echo "=== object"
		if [ -f "$tmp/o" ]; then
			python3 "$DUMP" "$tmp/o" 2>&1
		else
			echo "  <no object file produced>"
		fi
	} >"$tmp/got"
}

pass=0; fail=0; failed=""

# -t takes a directory and the template <dir>/asXXXXXX is built into tmpn1.
# That used to be three unchecked strcat calls into a 32-byte buffer, so a -t
# argument of ~22 characters or more overflowed it and `-t ""' read
# tmpdirprefix[-1].  Neither is a golden case (the output does not depend on
# -t, and a golden must not embed a path), so check the behaviour directly:
# a workable directory must assemble, and abuse must be refused cleanly --
# a diagnostic and a nonzero status, never a crash.
tcheck() { # label dir expect-ok
	printf '%-22s ' "$1"
	rm -f "$tmp/t.o"
	_rc=0
	(cd "$here/cases" && "$AS" -t "$2" -o "$tmp/t.o" addressing.s) >"$tmp/t.err" 2>&1 || _rc=$?
	if [ "$_rc" -ge 128 ]; then
		echo "FAIL  crashed (rc=$_rc)"; fail=$((fail+1)); failed="$failed $1"
	elif [ "$3" = ok ] && { [ "$_rc" -ne 0 ] || [ ! -f "$tmp/t.o" ]; }; then
		echo "FAIL  expected success, rc=$_rc"; sed 's/^/    /' "$tmp/t.err"
		fail=$((fail+1)); failed="$failed $1"
	elif [ "$3" = reject ] && [ "$_rc" -eq 0 ]; then
		echo "FAIL  expected a clean rejection, got success"; fail=$((fail+1)); failed="$failed $1"
	else
		echo "ok"; pass=$((pass+1))
	fi
}

for n in $cases; do
	[ -f "$here/cases/$n.s" ] || { echo "no such case: $n" >&2; exit 1; }
	render "$n"
	g=$here/golden/$n.txt

	if [ $regen -eq 1 ]; then
		cp "$tmp/got" "$g"
		echo "regen $n"
		continue
	fi

	printf '%-22s ' "$n"
	if [ ! -f "$g" ]; then
		echo "FAIL  no golden (run ./run.sh --regen $n)"; fail=$((fail+1)); failed="$failed $n"
	elif diff -u "$g" "$tmp/got" >"$tmp/d" 2>&1; then
		echo "ok"; pass=$((pass+1))
	else
		echo "FAIL"; sed 's/^/    /' "$tmp/d" | head -25; fail=$((fail+1)); failed="$failed $n"
	fi
done

[ $regen -eq 1 ] && exit 0

tdir=$tmp/$(printf 'd%.0s' $(seq 1 40))
mkdir -p "$tdir"
tcheck "tmpdir-short"        "$tmp"                                   ok
tcheck "tmpdir-40char"       "$tdir"                                  ok
tcheck "tmpdir-overlong"     "$tmp/$(printf 'x%.0s' $(seq 1 1200))"   reject
tcheck "tmpdir-empty"        ""                                       reject

# A source path that is not a readable regular file: read() returns -1, which
# used to be mistaken for end of file, turned into a negative buffer offset and
# then dereferenced.  `as <a directory>' dumped core.  It must diagnose instead.
printf '%-22s ' "src-unreadable"
sdir=$tmp/notafile
mkdir -p "$sdir"
srcrc=0
"$AS" -o "$tmp/u.o" "$sdir" >"$tmp/u.err" 2>&1 || srcrc=$?
if [ "$srcrc" -ge 128 ]; then
	echo "FAIL  crashed (rc=$srcrc)"; fail=$((fail+1)); failed="$failed src-unreadable"
elif [ "$srcrc" -eq 0 ]; then
	echo "FAIL  a directory was accepted as source"; fail=$((fail+1)); failed="$failed src-unreadable"
else
	echo "ok"; pass=$((pass+1))
fi

# The universe axis on the assembler.  --std=ultrix is the one universe ld
# already resolved but as did not; Ultrix is 4.3-lineage a.out, so its output is
# byte-identical to --std=bsd43.  --universe/-u are accepted as aliases of --std
# (as has only the object-format axis).  And the RUNTIME universe carried in the
# environment must NOT change the format: the universal libc requires as's output
# to stay one format regardless of it.
printf '\t.text\n\t.globl\t_u\n_u:\t.word\t0\n\tret\n\t.data\n\t.long\t1,2,3\n' > "$tmp/u.s"
uni() {  # $1 label  $2 reference --std ; remaining args are the flags under test
	lbl=$1; want=$2; shift 2
	printf '%-22s ' "$lbl"
	"$AS" "$@" -o "$tmp/a.o" "$tmp/u.s" 2>/dev/null
	"$AS" --std="$want" -o "$tmp/b.o" "$tmp/u.s" 2>/dev/null
	if cmp -s "$tmp/a.o" "$tmp/b.o"; then echo "ok"; pass=$((pass+1))
	else echo "FAIL  differs from --std=$want"; fail=$((fail+1)); failed="$failed $lbl"; fi
}
uni "std-ultrix"    bsd43 --std=ultrix
uni "universe-32v"  32v   --universe=32v
uni "u-flag-32v"    32v   -u 32v
# Period/historical spellings resolve through the shared universe alias table,
# so --std here names the same eras the same way vax11-ld/cpp/apsim do -- and
# each alias is byte-identical to the canonical it maps to.
uni "alias-v7"      32v        --std=v7
uni "alias-4.2"     bsd42      --std=4.2
uni "alias-4.3bsd"  bsd43      --std=4.3bsd
uni "alias-ucb"     bsd43      --std=ucb
uni "alias-tahoe"   bsd43tahoe --std=tahoe
uni "alias-reno"    bsd43reno  --std=reno
uni "alias-lite2"   bsd44lite2 --std=lite2
printf '%-22s ' "env-not-format"
VAX11_UNIVERSE=32v "$AS" -o "$tmp/a.o" "$tmp/u.s" 2>/dev/null
"$AS" -o "$tmp/b.o" "$tmp/u.s" 2>/dev/null
if cmp -s "$tmp/a.o" "$tmp/b.o"; then echo "ok"; pass=$((pass+1))
else echo "FAIL  VAX11_UNIVERSE changed the object format"; fail=$((fail+1)); failed="$failed env-not-format"; fi

echo
if [ $fail -eq 0 ]; then
	echo "vax11-as: ALL PASS ($pass cases)"
else
	echo "vax11-as: $fail of $((pass+fail)) FAILED:$failed"
	exit 1
fi
