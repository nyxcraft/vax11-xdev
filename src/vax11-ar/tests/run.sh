#!/bin/sh
# vax11-ar regression suite.  Self-contained: every archive is built here, so
# nothing depends on a vintage tree being present.  The host's ar(1) is used as
# an INDEPENDENT witness where it can be -- it writes the System V form with a
# "//" string table for long names, which is a format vax11-ar reads but does
# not write, so agreement there is worth more than agreement with ourselves.
here=$(cd "$(dirname "$0")" && pwd)
AR="$here/../../../bin/vax11-ar"
fail=0
tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT

ok()   { printf '%-10s ok    %s\n' "$1" "$2"; }
bad()  { printf '%-10s FAIL  %s\n' "$1" "$2"; fail=1; }

# three members, one with an odd length so the even-offset padding is exercised
printf 'alpha contents\n'      > "$tmp/one.o"       # 15 bytes, odd
printf 'beta\n'                > "$tmp/two.o"       # 5 bytes, odd
printf 'gamma gamma gamma\n'   > "$tmp/three.o"     # 18 bytes, even

# ---- 1: write and re-read the portable format ------------------------------
(cd "$tmp" && "$AR" r lib1.a one.o two.o three.o)
got=$("$AR" t "$tmp/lib1.a" | tr '\n' ' ')
if [ "$got" = "one.o two.o three.o " ]; then
	ok portable "written, and read back in order"
else
	bad portable "listed [$got]"
fi

# ---- 2: the format is DETECTED, not remembered -----------------------------
got=$("$AR" -i "$tmp/lib1.a" | sed 's/.*: //')
[ "$got" = bsd-portable ] && ok detect "portable identified from its magic" \
			  || bad detect "identified as [$got]"

# ---- 3: extraction returns the bytes that went in --------------------------
mkdir -p "$tmp/x" && (cd "$tmp/x" && "$AR" x ../lib1.a)
if cmp -s "$tmp/one.o" "$tmp/x/one.o" && cmp -s "$tmp/two.o" "$tmp/x/two.o" \
   && cmp -s "$tmp/three.o" "$tmp/x/three.o"; then
	ok extract "all three members byte-identical after a round trip"
else
	bad extract "a member changed"
fi

# ---- 4: the odd-length member did not shift the one after it ---------------
# one.o and two.o are both odd, so two padding bytes are in play; if either is
# mishandled three.o comes out short or offset.
n=$("$AR" p "$tmp/lib1.a" three.o | wc -c)
[ "$n" = 18 ] && ok padding "odd-length members padded without shifting the next" \
	      || bad padding "three.o read back as $n bytes, want 18"

# ---- 5: the old VAX format, written and read -------------------------------
(cd "$tmp" && "$AR" r -f old lib2.a one.o two.o three.o)
got=$("$AR" -i "$tmp/lib2.a" | sed 's/.*: //')
lst=$("$AR" t "$tmp/lib2.a" | tr '\n' ' ')
if [ "$got" = old-vax ] && [ "$lst" = "one.o two.o three.o " ]; then
	ok oldvax "0177545 magic, 32-byte binary headers"
else
	bad oldvax "identified [$got], listed [$lst]"
fi

# ---- 6: the old format's header really is the padded 32-byte struct --------
# 4-byte magic, then the name at 0, date at 16, mode at 24, size at 28.  A
# reader that assumed the unpadded 26-byte PDP-11 struct would still "work" on
# archives it wrote itself, so this checks the BYTES, not the round trip.
sz=$(od -An -tu4 -j32 -N4 "$tmp/lib2.a" | tr -d ' ')
md=$(od -An -to4 -j28 -N4 "$tmp/lib2.a" | tr -d ' ')
if [ "$sz" = 15 ]; then
	ok oldbytes "size at offset 28 of the header, name padded to a longword"
else
	bad oldbytes "size field read $sz, want 15 (mode was $md)"
fi

# ---- 7: read what the host's ar wrote --------------------------------------
# GNU ar uses the System V layout, and a name over 15 characters forces the
# "//" string table -- the path this tool has to resolve.
if command -v ar >/dev/null 2>&1; then
	cp "$tmp/one.o" "$tmp/a-very-long-member-name.o"
	(cd "$tmp" && ar rc host.a a-very-long-member-name.o two.o 2>/dev/null)
	got=$("$AR" t "$tmp/host.a" | tr '\n' ' ')
	fmt=$("$AR" -i "$tmp/host.a" | sed 's/.*: //')
	if [ "$got" = "a-very-long-member-name.o two.o " ]; then
		ok hostar "long names resolved out of the string table ($fmt)"
	else
		bad hostar "listed [$got] from a $fmt archive"
	fi
else
	printf '%-10s skip  no host ar(1) to cross-check against\n' hostar
fi

# ---- 8: a file that is not an archive is refused, not guessed at -----------
printf 'not an archive at all\n' > "$tmp/junk"
if "$AR" t "$tmp/junk" >/dev/null 2>&1; then
	bad reject "accepted a non-archive"
else
	ok reject "a non-archive is refused rather than misread"
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"
exit $fail
