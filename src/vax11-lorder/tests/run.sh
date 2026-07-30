#!/bin/sh
# vax11-lorder regression suite.
#
# The output is only useful as tsort(1) input, so most of these check the
# PROPERTY the pairs are supposed to have -- every referenced object sorts
# after the object that references it -- rather than the exact text.
here=$(cd "$(dirname "$0")" && pwd); BIN=$(cd "$here/../../../bin" && pwd)
LO="$BIN/vax11-lorder" AS="$BIN/vax11-as" AR="$BIN/vax11-ar"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# a calls b, b calls c, d stands alone
printf '\t.globl\t_a\n_a:\t.word 0\n\tcalls\t$0,_b\n\tret\n' > "$tmp/a.s"
printf '\t.globl\t_b\n_b:\t.word 0\n\tcalls\t$0,_c\n\tret\n' > "$tmp/b.s"
printf '\t.globl\t_c\n_c:\t.word 0\n\tret\n' > "$tmp/c.s"
printf '\t.globl\t_d\n_d:\t.word 0\n\tret\n' > "$tmp/d.s"
for f in a b c d; do "$AS" -o "$tmp/$f.o" "$tmp/$f.s" 2>/dev/null; done

# ---- the dependency order is what a one-pass linker needs ---------------
# A member is only pulled if something is undefined by the time ld reaches it,
# so a caller must precede what it calls.  Assert exactly that for every pair.
(cd "$tmp" && "$LO" a.o b.o c.o d.o > pairs.txt 2>lo.err)
(cd "$tmp" && "$BIN/vax11-tsort" < pairs.txt > order.txt 2>/dev/null)
bador=
while read x y; do
	[ "$x" = "$y" ] && continue
	ix=$(grep -n "^$x\$" "$tmp/order.txt" | cut -d: -f1)
	iy=$(grep -n "^$y\$" "$tmp/order.txt" | cut -d: -f1)
	[ -n "$ix" ] && [ -n "$iy" ] && [ "$ix" -lt "$iy" ] || bador="$bador $x>$y"
done < "$tmp/pairs.txt"
[ -z "$bador" ] \
	&& ok order "every caller sorts before what it calls" \
	|| bad order "out of order:$bador"

# ---- an object nothing needs must still survive -------------------------
# lorder echoes each file as a pair with itself for this reason; without it an
# object that neither defines nor references anything used would vanish from
# tsort's output and never reach the archive.
grep -q '^d\.o$' "$tmp/order.txt" \
	&& ok isolated "an object with no dependencies still reaches tsort" \
	|| bad isolated "d.o was dropped"

# ---- one argument is a special case -------------------------------------
got=$( (cd "$tmp" && "$LO" a.o) )
[ "$got" = "a.o a.o" ] \
	&& ok single "a single file is named twice" \
	|| bad single "[$got]"

# ---- a common symbol is not a definition --------------------------------
# A common symbol (C) is tentative storage the linker merges, not a definition
# that makes one object depend on another; counting it would invent edges that
# are not there.  Both objects declare `_shared' common and neither defines it,
# so there must be no edge between them.
printf '\t.comm\t_shared,4\n\t.globl\t_e\n_e:\t.word 0\n\tret\n' > "$tmp/e.s"
printf '\t.comm\t_shared,4\n\t.globl\t_f\n_f:\t.word 0\n\tret\n' > "$tmp/f.s"
"$AS" -o "$tmp/e.o" "$tmp/e.s" 2>/dev/null; "$AS" -o "$tmp/f.o" "$tmp/f.s" 2>/dev/null
n=$( (cd "$tmp" && "$LO" e.o f.o) | awk '$1 != $2' | wc -l)
[ "$n" = 0 ] \
	&& ok common "a common symbol does not create a dependency" \
	|| bad common "$n spurious edges from .comm"

# ---- for ELF, a read-only-data definition counts too --------------------
# The a.out lorder matches T and D; NetBSD's adds a global in .rodata (R) and
# small data (G).  This toolchain's own ELF output has no .rodata section (it is
# built from the a.out model), so the objects are hand-made: def.o defines `foo'
# in a read-only section (nm reads R), ref.o references it (U).  Matching only
# T and D would miss the edge; with R counted, it appears.
if python3 "$here/mkelfro.py" "$tmp/def.o" "$tmp/ref.o" 2>/dev/null; then
	(cd "$tmp" && "$LO" ref.o def.o) | grep -q '^ref\.o def\.o$' \
		&& ok rodata "an ELF .rodata definition (R) creates the dependency" \
		|| bad rodata "the R definition was not counted for ELF"
else
	printf '%-11s skip  python3 unavailable\n' rodata
fi

# ---- System III's inline-name symbols are read directly -----------------
# This is lorder's reason for being in this toolchain: System III's period ld
# makes one archive pass, so its objects must be ordered before libc.a is made.
"$AS" --std=sys3 -o "$tmp/s3a.o" "$tmp/a.s" 2>/dev/null
"$AS" --std=sys3 -o "$tmp/s3b.o" "$tmp/b.s" 2>/dev/null
if (cd "$tmp" && "$LO" s3a.o s3b.o) | grep -q '^s3a\.o s3b\.o$'; then
	ok sys3 "16-byte inline-name symbols produce the dependency edge"
else
	bad sys3 "the System III a.out dependency was not found"
fi

# ---- archive members remain distinct graph nodes ------------------------
"$AR" r -f bsd-portable "$tmp/libab.a" "$tmp/a.o" "$tmp/b.o" >/dev/null
if (cd "$tmp" && "$LO" libab.a) | grep -q \
    '^libab\.a(a\.o) libab\.a(b\.o)$'; then
	ok archive "archive members are named and related independently"
else
	bad archive "the archive-member dependency was not found"
fi

# ---- no helper tools are needed to read the object ----------------------
# lorder used to run vax11-nm, sed, sort and join.  The C implementation reads
# the VAX symbols itself, so hiding every helper from PATH changes nothing.
got=$(cd "$tmp" && env -i PATH=/nonexistent "$LO" a.o b.o 2>&1 | head -1)
case $got in
a.o*) ok standalone "objects are read directly without nm/sed/sort/join";;
*) bad standalone "[$got]";;
esac

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
